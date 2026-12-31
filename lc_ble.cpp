// lc_ble.cpp : Bluetooth Low Energy on the S3: scan, read / write / notify of other devices (GATT client),
// and this board as a device with a serial service and values of its own (GATT server)
#include "lc_link.h"
#if LC_WITH_BLE
#include "lc_cmds.h"
#include "lc_bg.h"
#include "lc_port.h"
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEServer.h>
#include <BLEClient.h>
#include <host/ble_hs.h>
#include <services/gap/ble_svc_gap.h>
#include <deque>

static const char BLED_CONF[] = "/etc/bled.conf";   // name=...  and  chr=SERVICE CHAR rwn [value]
// the Nordic UART service, which the serial terminal apps on phones know
#define NUS_SERVICE "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_RX      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_TX      "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

static bool bleUp;
static bool bleInit(const String& name, String& err) {
  if (bleUp) return true;
  if (lcFreeInternal() < 65000) { err = F("not enough internal RAM (stop a service, e.g. vncd)"); return false; }
  BLEDevice::init(name);
  bleUp = BLEDevice::getInitialized();
  if (!bleUp) { err = F("Bluetooth did not start"); return false; }
  BLEDevice::setMTU(247);
  return true;
}

// ================================================================ client: one job at a time
static volatile bool bleBusy;
struct BlePeer { String addr, name; uint8_t type; int rssi; String info; };
static std::vector<BlePeer> peers;       // from the last scan (used by the worker task only)
static BLEClient* bleCl;

static String uuidText(BLEUUID u) {
  String s = u.toString();
  s.toLowerCase();
  if (s.startsWith("0000") && s.endsWith("-0000-1000-8000-00805f9b34fb")) return s.substring(4, 8);
  return s;
}
static bool uuidOk(const String& s) {
  if (s.length() != 4 && s.length() != 36) return false;
  for (unsigned i = 0; i < s.length(); i++) if (!isxdigit(s[i]) && !(s.length() == 36 && s[i] == '-')) return false;
  return true;
}
static const char* uuidName(const String& u) {
  static const struct { const char *u, *n; } N[] = {{"1800", "Generic Access"}, {"1801", "Generic Attribute"}, {"180a", "Device Information"}, {"180d", "Heart Rate"},
    {"180f", "Battery"}, {"1809", "Health Thermometer"}, {"181a", "Environmental Sensing"}, {"1812", "HID"}, {"2a00", "Device Name"}, {"2a01", "Appearance"},
    {"2a19", "Battery Level"}, {"2a24", "Model Number"}, {"2a25", "Serial Number"}, {"2a26", "Firmware Revision"}, {"2a29", "Manufacturer"},
    {"2a37", "Heart Rate Measurement"}, {"2a6e", "Temperature"}, {"2a6f", "Humidity"}, {NUS_SERVICE, "Nordic UART"}, {NUS_RX, "UART RX (write here)"}, {NUS_TX, "UART TX (notifies)"}};
  for (auto& e : N) if (u == e.u) return e.n;
  return "";
}
static String bleText(const String& d, bool hex) {
  for (unsigned i = 0; i < d.length() && !hex; i++) if ((uint8_t)d[i] < 32 && d[i] != '\n' && d[i] != '\r' && d[i] != '\t') hex = !(d[i] == 0 && i + 1 == d.length());
  if (!hex) return d;
  String o;
  char b[4];
  for (unsigned i = 0; i < d.length(); i++) { snprintf(b, sizeof b, i ? " %02x" : "%02x", (uint8_t)d[i]); o += b; }
  return o;
}
class ScanCb : public BLEAdvertisedDeviceCallbacks {
 public:
  void onResult(BLEAdvertisedDevice) override {}
};
// want: stop as soon as this address or name was seen
static bool bleScanFor(BgState& st, int sec, const String& want) {
  peers.clear();
  BLEScan* s = BLEDevice::getScan();
  s->clearResults();
  s->setActiveScan(true);
  s->setInterval(100);
  s->setWindow(60);              // leaves air time for WiFi
  if (!s->start(sec, nullptr, false)) { st.print(F("ble: the scan did not start\n")); return false; }
  uint32_t t0 = millis();
  bool found = false;
  auto match = [&](BLEAdvertisedDevice& d) { return d.getAddress().toString().equalsIgnoreCase(want) || (d.haveName() && d.getName() == want); };
  while (s->isScanning() && !st.stop && !found && millis() - t0 < (uint32_t)sec * 1000 + 1000) {
    delay(200);
    if (!want.length()) continue;
    // the list grows in the Bluetooth task: only look at it while the scan is stopped
    if (millis() - t0 > 1500) {
      s->stop();
      BLEScanResults* r = s->getResults();
      for (int i = 0; i < r->getCount() && !found; i++) { BLEAdvertisedDevice d = r->getDevice(i); found = match(d); }
      if (!found && !s->start(max(1, sec - (int)((millis() - t0) / 1000)), nullptr, true)) break;
      if (!found) delay(1000);
    }
  }
  if (s->isScanning()) s->stop();
  BLEScanResults* r = s->getResults();
  for (int i = 0; i < r->getCount(); i++) {
    BLEAdvertisedDevice d = r->getDevice(i);
    BlePeer p;
    p.addr = d.getAddress().toString();
    p.type = d.getAddressType();
    p.name = d.haveName() ? d.getName() : String();
    p.rssi = d.getRSSI();
    for (int k = 0; k < d.getServiceUUIDCount(); k++) { p.info += ' '; p.info += uuidText(d.getServiceUUID(k)); }
    peers.push_back(p);
  }
  s->clearResults();
  return true;
}
static bool bleConnect(BgState& st, const String& target) {
  auto look = [&]() -> const BlePeer* { for (auto& p : peers) if (p.addr.equalsIgnoreCase(target) || (p.name.length() && p.name == target)) return &p; return nullptr; };
  const BlePeer* p = look();
  if (!p) { if (!bleScanFor(st, 8, target)) return false; p = look(); }
  if (st.stop) return false;
  if (!p) { st.print(String(F("ble: ")) + target + F(" was not found (switched on, near, not connected to a phone?)\n")); return false; }
  if (!bleCl) bleCl = BLEDevice::createClient();
  if (bleCl && bleCl->connect(BLEAddress(p->addr, p->type), p->type, 8000)) return true;
  st.print(F("ble: cannot connect\n"));
  peers.clear();                 // look for it again next time: the address may have changed
  return false;
}
static void bleDrop() {
  if (!bleCl || !bleCl->isConnected()) return;
  bleCl->disconnect();
  for (int i = 0; i < 100 && bleCl->isConnected(); i++) delay(10);
}
static BLERemoteCharacteristic* bleFind(BgState& st, const String& chr) {
  BLEUUID u(chr);
  auto* m = bleCl->getServices();
  if (m) for (auto& e : *m) {
    auto* c = e.second->getCharacteristics();
    if (c) for (auto& x : *c) if (x.second->getUUID().equals(u)) return x.second;
  }
  st.print(String(F("ble: the device has no characteristic ")) + chr + F(" (ble services shows them)\n"));
  return nullptr;
}
static int bleWork(BgState& st, const String& op, const String& target, const String& chr, const String& data, int sec, bool hex) {
  if (op == F("scan")) {
    if (!bleScanFor(st, sec, String())) return 1;
    std::sort(peers.begin(), peers.end(), [](const BlePeer& a, const BlePeer& b) { return a.rssi > b.rssi; });
    st.print(F("ADDRESS            RSSI  NAME, services\n"));
    for (auto& p : peers) { char b[32]; snprintf(b, sizeof b, "%-17s  %4d  ", p.addr.c_str(), p.rssi); st.print(b + p.name + p.info + '\n'); }
    st.print(String((int)peers.size()) + F(" devices\n"));
    return peers.empty();
  }
  if (!bleConnect(st, target)) return 1;
  int rc = 1;
  if (op == F("services")) {
    rc = 0;
    auto* m = bleCl->getServices();
    if (m) for (auto& e : *m) {
      String u = uuidText(e.second->getUUID());
      st.print(u + ' ' + uuidName(u) + '\n');
      auto* c = e.second->getCharacteristics();
      if (c) for (auto& x : *c) {
        auto* r = x.second;
        String cu = uuidText(r->getUUID()), l = "  " + cu + "  ";
        if (r->canRead()) l += F("read ");
        if (r->canWrite() || r->canWriteNoResponse()) l += F("write ");
        if (r->canNotify() || r->canIndicate()) l += F("notify ");
        st.print(l + ' ' + uuidName(cu) + '\n');
      }
    }
  } else if (BLERemoteCharacteristic* r = bleFind(st, chr)) {
    if (op == F("read")) {
      if (!r->canRead()) st.print(F("ble: it cannot be read (notify?)\n"));
      else { st.print(bleText(r->readValue(), hex) + '\n'); rc = 0; }
    } else if (op == F("write")) {
      if (!r->canWrite() && !r->canWriteNoResponse()) st.print(F("ble: it cannot be written\n"));
      else if (r->writeValue((uint8_t*)data.c_str(), data.length(), r->canWrite())) rc = 0;
      else st.print(F("ble: the device refused the value\n"));
    } else if (!r->canNotify() && !r->canIndicate()) st.print(F("ble: it does not notify (ble read)\n"));
    else {
      static BgState* volatile to;       // the callback runs in the Bluetooth task and may come late
      static bool asHex;
      to = &st;
      asHex = hex;
      r->registerForNotify([](BLERemoteCharacteristic*, uint8_t* d, size_t n, bool) {
        BgState* s = to;
        if (!s) return;
        String v;
        v.concat((const char*)d, n);
        s->print(bleText(v, asHex) + '\n');
      }, r->canNotify());
      uint32_t t0 = millis();
      while (!st.stop && bleCl->isConnected() && (!sec || millis() - t0 < (uint32_t)sec * 1000)) delay(50);
      rc = bleCl->isConnected() ? 0 : 1;
      if (rc) st.print(F("ble: the connection was lost\n"));
      to = nullptr;
      delay(20);
    }
  }
  bleDrop();
  return rc;
}
static bool hexBytes(String h, String& o) {
  h.replace(" ", "");
  if (!h.length() || h.length() & 1) return false;
  for (unsigned i = 0; i < h.length(); i += 2) {
    if (!isxdigit(h[i]) || !isxdigit(h[i + 1])) return false;
    o += (char)strtoul(h.substring(i, i + 2).c_str(), nullptr, 16);
  }
  return true;
}
// nullptr with err: a problem; nullptr without: not a client command
static StepCmd* bleClientTask(int argc, String* argv, String& err) {
  if (argc < 2) return nullptr;
  String op = argv[1], target, chr, data;
  bool hex = false;
  std::vector<String> a;
  for (int i = 2; i < argc; i++) if (argv[i] == F("-x")) hex = true; else a.push_back(argv[i]);
  int sec = 5;
  if (op == F("scan")) { if (a.size()) sec = constrain(a[0].toInt(), 1L, 60L); }
  else if (op == F("services")) { if (a.size() != 1) return nullptr; }
  else if (op == F("read") || op == F("write") || op == F("notify")) {
    if (a.size() < (op == F("write") ? 3 : 2)) return nullptr;
    chr = a[1];
    if (!uuidOk(chr)) { err = F("a characteristic is 4 hex digits (2a19) or a full UUID"); return nullptr; }
    if (op == F("write")) {
      data = linkJoin(2, a.size(), a.data());
      if (hex) { String t; if (!hexBytes(data, t)) { err = F("bad hex bytes"); return nullptr; } data = t; }
      else data = linkUnescape(data);
      if (data.length() > 244) { err = F("at most 244 bytes"); return nullptr; }
    } else if (op == F("notify")) sec = a.size() > 2 ? a[2].toInt() : 0;
  } else return nullptr;
  if (a.size()) target = a[0];
  if (bleBusy) { err = F("another Bluetooth command is still running"); return nullptr; }
  if (!bleInit(linkConf(fsReadFile(BLED_CONF), "name"), err)) return nullptr;
  bleBusy = true;
  BgPtr st = bgStart("ble", 6144, [=](BgState& s) { int rc = bleWork(s, op, target, chr, data, sec, hex); bleBusy = false; return rc; });
  if (!st) { bleBusy = false; err = F("no memory"); return nullptr; }
  return new BgTask(st);
}

// ================================================================ server
struct BleChr { String uuid; BLECharacteristic* c; bool notify; };
static BLEServer* bleSrv;
static bool bleServing;
static BLECharacteristic* nusTx;
static std::vector<BleChr> srvChrs;
struct BleIn { String chr, data; };
static std::deque<BleIn> bleQ;
static SemaphoreHandle_t bleMx;

class SrvWrite : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* c) override {     // in the Bluetooth task
    BleIn m = {uuidText(c->getUUID()), c->getValue()};
    if (m.chr == NUS_RX) m.chr = "uart";
    xSemaphoreTake(bleMx, portMAX_DELAY);
    if (bleQ.size() < 32) bleQ.push_back(std::move(m));
    xSemaphoreGive(bleMx);
  }
};
bool bleNext(String& chr, String& data) {
  if (!bleMx) return false;
  xSemaphoreTake(bleMx, portMAX_DELAY);
  bool ok = !bleQ.empty();
  if (ok) { chr = bleQ.front().chr; data = bleQ.front().data; bleQ.pop_front(); }
  xSemaphoreGive(bleMx);
  return ok;
}
static void bleAdvertise(const String& name) {
  BLEAdvertising* a = BLEDevice::getAdvertising();
  BLEAdvertisementData d, r;
  d.setFlags(0x06);
  d.setCompleteServices(BLEUUID(NUS_SERVICE));
  r.setName(name.substring(0, 29));
  a->setAdvertisementData(d);
  a->setScanResponseData(r);
  bleSrv->advertiseOnDisconnect(true);
  a->start();
}
bool bleServe(const String& want, String& err) {
  String conf = fsReadFile(BLED_CONF), name = want.length() ? want : linkConf(conf, "name");
  if (!name.length()) name = F("liftcate");
  if (!bleInit(name, err)) return false;
  ble_svc_gap_device_name_set(name.c_str());
  if (bleSrv) { bleServing = true; bleAdvertise(name); return true; }     // services stay as they are until a reboot
  if (!bleMx) bleMx = xSemaphoreCreateMutex();
  static SrvWrite cb;
  bleSrv = BLEDevice::createServer();
  BLEService* n = bleSrv->createService(NUS_SERVICE);
  nusTx = n->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_READ);
  n->createCharacteristic(NUS_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR)->setCallbacks(&cb);
  std::vector<std::pair<String, BLEService*>> svcs;
  int st = 0;
  while (st < (int)conf.length()) {
    int e = conf.indexOf('\n', st);
    if (e < 0) e = conf.length();
    String l = conf.substring(st, e);
    st = e + 1;
    if (!l.startsWith(F("chr="))) continue;
    char su[40], cu[40], fl[8];
    int used = 0;
    if (sscanf(l.c_str() + 4, "%39s %39s %7s%n", su, cu, fl, &used) != 3 || !uuidOk(su) || !uuidOk(cu)) continue;
    String val = l.substring(4 + used);
    val.trim();
    BLEService* sv = nullptr;
    for (auto& x : svcs) if (x.first == su) sv = x.second;
    if (!sv) { sv = bleSrv->createService(BLEUUID(String(su)), 40); svcs.push_back({su, sv}); }
    uint32_t p = 0;
    if (strchr(fl, 'r')) p |= BLECharacteristic::PROPERTY_READ;
    if (strchr(fl, 'w')) p |= BLECharacteristic::PROPERTY_WRITE;
    if (strchr(fl, 'n')) p |= BLECharacteristic::PROPERTY_NOTIFY;
    BLECharacteristic* c = sv->createCharacteristic(BLEUUID(String(cu)), p);
    c->setCallbacks(&cb);
    c->setValue(val);
    srvChrs.push_back({cu, c, strchr(fl, 'n') != nullptr});
  }
  n->start();
  for (auto& x : svcs) x.second->start();
  bleServing = true;
  bleAdvertise(name);
  return true;
}
bool bleSend(const String& d, String& err) {
  if (!bleServing) { err = F("the server is off (ble serve on)"); return false; }
  if (!bleSrv->getConnectedCount()) { err = F("nobody is connected"); return false; }
  for (unsigned i = 0; i < d.length(); i += 20) {   // 20 bytes fit in every connection
    nusTx->setValue(d.substring(i, i + 20));
    nusTx->notify();
    delay(4);
  }
  return true;
}
static BleChr* srvChr(String u) {
  u.toLowerCase();
  for (auto& c : srvChrs) if (c.uuid == u) return &c;
  return nullptr;
}
bool bleSet(const String& chr, const String& v, String& err) {
  BleChr* c = srvChr(chr);
  if (!c) { err = String(F("this board has no characteristic ")) + chr + F(" (ble add, then ble serve on)"); return false; }
  c->c->setValue(v);
  if (c->notify && bleSrv->getConnectedCount()) c->c->notify();
  return true;
}
bool bleGet(const String& chr, String& v) {
  BleChr* c = srvChr(chr);
  if (c) v = c->c->getValue();
  return c;
}
void bledStart() { String err; if (!bleServe(String(), err)) klog(String(F("bled: ")) + err); }
void bledStop() {
  if (!bleServing) return;
  bleServing = false;
  bleSrv->advertiseOnDisconnect(false);
  BLEDevice::getAdvertising()->stop();
  for (auto& p : bleSrv->getPeerDevices(false)) bleSrv->disconnect(p.first);
}
bool bledWanted() { return linkConf(fsReadFile(BLED_CONF), "on") == F("1"); }

class BleRecvTask : public StepCmd {
 public:
  uint32_t end;
  bool any = false;
  int step(Print& out, uint32_t& waitMs) override {
    String c, d;
    while (bleNext(c, d)) {
      any = true;
      if (c != F("uart")) out.print(c + F(": "));
      out.print(bleText(d, false));
      if (!d.endsWith("\n")) out.println();
    }
    out.flush();
    if ((int32_t)(millis() - end) >= 0) return any ? 0 : 1;
    waitMs = 20;
    return -1;
  }
};
static StepCmd* bleTask(int argc, String* argv, String& err) {
  if (argc > 1 && argv[1] == F("recv")) {
    if (!bleServing) { err = F("the server is off (ble serve on)"); return nullptr; }
    BleRecvTask* t = new BleRecvTask;
    t->end = millis() + (uint32_t)((argc > 2 ? argv[2].toFloat() : 5) * 1000);
    return t;
  }
  return bleClientTask(argc, argv, err);
}
StepCmd* bleStepNew(int argc, String* argv) {
  if (argv[0] != F("ble")) return nullptr;
  String err;
  return bleTask(argc, argv, err);    // problems: cmd_ble tries again and shows them
}
int cmd_ble(ARGS) {
  (void)in;
  String sub = argc > 1 ? argv[1] : String("status"), err;
  if (sub == F("status")) {
    if (!bleUp) { out.println(F("Bluetooth is off (it starts with the first ble command)")); return 0; }
    out.print(F("address "));
    out.println(BLEDevice::getAddress().toString());
    if (bleServing) out.printf_P(PSTR("server on, %u connected, %u own values\n"), (unsigned)bleSrv->getConnectedCount(), (unsigned)srvChrs.size());
    else out.println(F("server off"));
    return 0;
  }
  if (sub == F("serve") && argc > 2 && (argv[2] == F("on") || argv[2] == F("off"))) {
    if (!needRoot(s, out, "ble")) return 1;
    String c = fsReadFile(BLED_CONF), o, name = argc > 3 ? linkJoin(3, argc, argv) : linkConf(c, "name");
    bool on = argv[2] == F("on");
    int st = 0;
    while (st < (int)c.length()) { int e = c.indexOf('\n', st); if (e < 0) e = c.length(); String l = c.substring(st, e); if (l.startsWith(F("chr="))) o += l + '\n'; st = e + 1; }
    fsWriteFile(BLED_CONF, String(F("on=")) + (on ? '1' : '0') + F("\nname=") + name + '\n' + o);
    serviceStop("bled");
    if (!on) return 0;
    if (!bleServe(name, err)) { out.println(String(F("ble: ")) + err); return 1; }
    serviceStart("bled");
    out.println(F("visible to every phone nearby, without a password. A Bluetooth serial app sees text from `ble send`"));
    return 0;
  }
  if (sub == F("add") && argc > 4) {
    if (!needRoot(s, out, "ble")) return 1;
    String su = argv[2], cu = argv[3], fl = argv[4];
    su.toLowerCase();
    cu.toLowerCase();
    for (unsigned i = 0; i < fl.length(); i++) if (!strchr("rwn", fl[i])) err = F("the access is made of r, w and n");
    if (!uuidOk(su) || !uuidOk(cu)) err = F("a UUID is 4 hex digits or the full form");
    if (err.length()) { out.println(String(F("ble: ")) + err); return 1; }
    fsWriteFile(BLED_CONF, fsReadFile(BLED_CONF) + F("chr=") + su + ' ' + cu + ' ' + fl + ' ' + linkJoin(5, argc, argv) + '\n');
    if (bleSrv) out.println(F("ble: this is there after the next reboot"));
    return 0;
  }
  bool ok = false;
  if (sub == F("send") && argc > 2) { ok = bleSend(linkUnescape(linkJoin(2, argc, argv)) + '\n', err); if (ok) return 0; }
  else if (sub == F("set") && argc > 3) { ok = bleSet(argv[2], linkUnescape(linkJoin(3, argc, argv)), err); if (ok) return 0; }
  else if (sub == F("get") && argc > 2) {
    String v;
    if (bleGet(argv[2], v)) { out.println(bleText(v, false)); return 0; }
    err = F("no such value on this board");
  } else {
    StepCmd* t = bleTask(argc, argv, err);
    if (t) return stepCmdRun(t, out);
  }
  if (err.length()) { out.println(String(F("ble: ")) + err); return 1; }
  out.println(F("usage: ble scan [seconds] | services DEV | read DEV CHAR [-x] | write DEV CHAR text (-x hex) | notify DEV CHAR [seconds] [-x]\n"
                "       ble serve on [name] | off;  ble send text;  ble recv [seconds];  ble add SERVICE CHAR rwn [value];  ble set|get CHAR [value]\n"
                "       ble status      DEV: address or name from the scan, CHAR: 2a19 or a full UUID"));
  return 1;
}
#endif
