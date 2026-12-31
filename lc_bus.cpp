// lc_bus.cpp : modbus (TCP and RTU), coap and can
#include "lc_link.h"
#if LC_WITH_BUS
#include "lc_cmds.h"
#include "lc_job.h"
#include "lc_auto.h"
#include "lc_hw.h"
#include "lc_net.h"
#include <WiFi.h>
#include <WiFiUdp.h>
#include <lwip/sockets.h>
#include <driver/twai.h>
#include <map>

static bool isNum(const String& s) {
  if (!s.length()) return false;
  char* e;
  strtol(s.c_str(), &e, 0);
  return !*e;
}
static inline uint16_t be16(const String& s, int i) { return (uint8_t)s[i] << 8 | (uint8_t)s[i + 1]; }
static void add16(String& s, uint16_t v) { s += (char)(v >> 8); s += (char)v; }

// ================================================================ Modbus
static const char MODBUSD_CONF[] = "/etc/modbusd.conf";   // tcp=502  rtu=1  unit=1
static const int MB_REGS = 256;
static uint16_t* mbRegs;        // the server's hr, ir, co, di: MB_REGS each (coils as 0 / 1)

static int mbKind(const String& k) { return k == F("hr") ? 0 : k == F("ir") ? 1 : k == F("co") ? 2 : k == F("di") ? 3 : -1; }
uint16_t* modbusReg(const String& kind, int addr) {
  int k = mbKind(kind);
  if (k < 0 || addr < 0 || addr >= MB_REGS) return nullptr;
  if (!mbRegs) mbRegs = (uint16_t*)calloc(4 * MB_REGS, 2);
  return mbRegs ? mbRegs + k * MB_REGS + addr : nullptr;
}
static uint16_t mbCrc(const String& s, int n) {
  uint16_t c = 0xFFFF;
  for (int i = 0; i < n; i++) {
    c ^= (uint8_t)s[i];
    for (int b = 0; b < 8; b++) c = c & 1 ? (c >> 1) ^ 0xA001 : c >> 1;
  }
  return c;
}
static String mbFrame(int unit, const String& pdu) {
  String f;
  f += (char)unit;
  f += pdu;
  uint16_t c = mbCrc(f, f.length());
  f += (char)c;
  f += (char)(c >> 8);
  return f;
}
// one request and its answer, without blocking
class ModbusReq {
 public:
  ~ModbusReq() { if (fd >= 0) close(fd); }
  bool begin(const String& target, int unitNo, const String& p, String& err) {
    unit = unitNo;
    pdu = p;
    t0 = millis();
    if (target == F("uart1") || target == F("uart2")) {
      port = target[4] - '0';
      if (!uartReady(port)) { err = String(F("uart ")) + port + F(" is not open (uart open TX RX 9600 8E1 [DE-pin])"); return false; }
      if (serviceRunning("modbusd") && linkConf(fsReadFile(MODBUSD_CONF), "rtu").toInt() == port) { err = F("this port belongs to the Modbus server"); return false; }
      uartRead(port, 4096);
      uartWrite(port, mbFrame(unit, pdu));
      sent = true;
      return true;
    }
    int c = target.lastIndexOf(':'), tcp = c > 0 ? target.substring(c + 1).toInt() : 502;
    String host = c > 0 ? target.substring(0, c) : target;
    IPAddress ip;
    if (!ip.fromString(host) && WiFi.hostByName(host.c_str(), ip) != 1) { err = String(F("unknown host ")) + host; return false; }
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { err = F("no socket"); return false; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = (uint32_t)ip;
    a.sin_port = htons(tcp);
    if (connect(fd, (sockaddr*)&a, sizeof a) < 0 && errno != EINPROGRESS) { err = String(F("cannot connect to ")) + target; return false; }
    return true;
  }
  int poll(String& ans, String& err) {   // 1: ans is the PDU, 0: waiting, -1: failed
    if (fd >= 0 && !sent) {
      fd_set w;
      FD_ZERO(&w);
      FD_SET(fd, &w);
      timeval tv = {0, 0};
      if (select(fd + 1, nullptr, &w, nullptr, &tv) > 0) {
        int e = 0;
        socklen_t n = sizeof e;
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &n);
        String m;
        tid = esp_random();
        add16(m, tid);
        add16(m, 0);
        add16(m, pdu.length() + 1);
        m += (char)unit;
        m += pdu;
        if (e || ::send(fd, m.c_str(), m.length(), 0) != (int)m.length()) { err = F("cannot connect"); return -1; }
        sent = true;
        t0 = millis();
      }
    } else if (fd >= 0) {
      char b[264];
      int n = ::recv(fd, b, sizeof b, 0);
      if (n > 0) rx.concat(b, n);
      if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { err = F("the server closed the connection"); return -1; }
      while (rx.length() >= 8) {
        int len = be16(rx, 4);
        if (len < 2 || len > 254) { err = F("bad answer"); return -1; }
        if ((int)rx.length() < 6 + len) break;
        String m = rx.substring(6, 6 + len);
        bool mine = be16(rx, 0) == tid;
        rx.remove(0, 6 + len);
        if (mine) return check(m.substring(1), ans, err);
      }
    } else {
      rx += uartRead(port, 256);
      int want = rx.length() < 3 ? 5 : (rx[1] & 0x80) ? 5 : (uint8_t)rx[1] <= 4 ? 5 + (uint8_t)rx[2] : 8;
      if ((int)rx.length() >= want && rx.length() >= 3) {
        uint16_t c = mbCrc(rx, want - 2);
        if ((uint8_t)rx[want - 2] != (c & 255) || (uint8_t)rx[want - 1] != c >> 8) { err = F("bad checksum (speed, parity or wiring)"); return -1; }
        if ((uint8_t)rx[0] != unit) { err = F("another unit answered"); return -1; }
        return check(rx.substring(1, want - 2), ans, err);
      }
    }
    if (port && !again && millis() - t0 > 1000) {     // a noisy line: ask once more
      again = true;
      t0 = millis();
      rx = String();
      uartRead(port, 4096);
      uartWrite(port, mbFrame(unit, pdu));
      return 0;
    }
    if (millis() - t0 > (port ? 1000 : sent ? 1500 : 4000)) { err = sent ? F("no answer") : F("cannot connect (no answer)"); return -1; }
    return 0;
  }
 private:
  int check(const String& p, String& ans, String& err) {
    static const char* const EX[] = {"?", "illegal function", "illegal address", "illegal value", "device failure", "acknowledge", "device busy"};
    if (p.length() >= 2 && (uint8_t)p[0] == ((uint8_t)pdu[0] | 0x80)) {
      err = String(F("the device says: exception ")) + (int)p[1] + ' ' + ((uint8_t)p[1] < 7 ? EX[(uint8_t)p[1]] : "");
      return -1;
    }
    if (p[0] != pdu[0]) { err = F("bad answer"); return -1; }
    ans = p;
    return 1;
  }
  int fd = -1, port = 0, unit = 1;
  bool sent = false, again = false;
  uint16_t tid = 0;
  uint32_t t0 = 0;
  String pdu, rx;
};
static bool mbReadPdu(const String& kind, int addr, int count, String& pdu, String& err) {
  static const uint8_t FC[] = {3, 4, 1, 2};
  int k = mbKind(kind);
  if (k < 0) { err = F("the type is hr, ir, co or di"); return false; }
  if (addr < 0 || addr > 65535 || count < 1 || count > (k < 2 ? 125 : 2000) || addr + count > 65536) { err = F("bad address or count"); return false; }
  pdu = String((char)FC[k]);
  add16(pdu, addr);
  add16(pdu, count);
  return true;
}
static bool mbReadValues(const String& kind, int count, const String& a, std::vector<uint16_t>& v, String& err) {
  bool bits = mbKind(kind) >= 2;
  if (a.length() < 2 || (uint8_t)a[1] != a.length() - 2 || (int)a.length() - 2 < (bits ? (count + 7) / 8 : count * 2)) { err = F("short answer"); return false; }
  for (int i = 0; i < count; i++) v.push_back(bits ? ((uint8_t)a[2 + i / 8] >> (i & 7)) & 1 : be16(a, 2 + i * 2));
  return true;
}
static bool mbWritePdu(const String& kind, int addr, const std::vector<uint16_t>& v, String& pdu, String& err) {
  int k = mbKind(kind), n = v.size();
  if (k != 0 && k != 2) { err = F("only hr and co can be written"); return false; }
  if (addr < 0 || n < 1 || n > (k ? 1968 : 123) || addr + n > 65536) { err = F("bad address or count"); return false; }
  pdu = String((char)(n == 1 ? (k ? 5 : 6) : (k ? 15 : 16)));
  add16(pdu, addr);
  if (n == 1) { add16(pdu, k ? (v[0] ? 0xFF00 : 0) : v[0]); return true; }
  add16(pdu, n);
  if (!k) { pdu += (char)(n * 2); for (uint16_t x : v) add16(pdu, x); return true; }
  pdu += (char)((n + 7) / 8);
  for (int i = 0; i < n; i += 8) {
    int b = 0;
    for (int j = 0; j < 8 && i + j < n; j++) if (v[i + j]) b |= 1 << j;
    pdu += (char)b;
  }
  return true;
}
static bool mbWait(ModbusReq& q, String& ans, String& err) {
  int r;
  while (!(r = q.poll(ans, err))) if (!lcSleep(2)) { err = F("stopped"); return false; }
  return r > 0;
}
bool modbusRead(const String& target, int unit, const String& kind, int addr, int count, std::vector<uint16_t>& v, String& err) {
  String pdu, a;
  ModbusReq q;
  return mbReadPdu(kind, addr, count, pdu, err) && q.begin(target, unit, pdu, err) && mbWait(q, a, err) && mbReadValues(kind, count, a, v, err);
}
bool modbusWrite(const String& target, int unit, const String& kind, int addr, const std::vector<uint16_t>& v, String& err) {
  String pdu, a;
  ModbusReq q;
  return mbWritePdu(kind, addr, v, pdu, err) && q.begin(target, unit, pdu, err) && mbWait(q, a, err);
}

// numbers as registers and back. 32-bit values take two, high word first (-w: low word first)
static bool mbWide(const String& f) { return f == F("u32") || f == F("s32") || f == F("f32"); }
static void mbShow(Print& out, const String& kind, int addr, const std::vector<uint16_t>& v, const String& f, bool swap) {
  bool wide = mbWide(f);
  for (size_t i = 0; i + (wide ? 1 : 0) < v.size(); i += wide ? 2 : 1) {
    out.printf_P(PSTR("%s %d: "), kind.c_str(), addr + (int)i);
    if (wide) {
      uint32_t x = swap ? (uint32_t)v[i + 1] << 16 | v[i] : (uint32_t)v[i] << 16 | v[i + 1];
      float fl;
      memcpy(&fl, &x, 4);
      if (f == F("f32")) out.printf_P(PSTR("%g\n"), fl);
      else if (f == F("s32")) out.printf_P(PSTR("%d\n"), (int)x);
      else out.printf_P(PSTR("%u\n"), (unsigned)x);
    } else if (f == F("s16")) out.printf_P(PSTR("%d\n"), (int16_t)v[i]);
    else if (f == F("hex")) out.printf_P(PSTR("0x%04x\n"), v[i]);
    else out.printf_P(PSTR("%u\n"), v[i]);
  }
}
static bool mbParse(const String& t, const String& f, bool swap, std::vector<uint16_t>& v) {
  char* e;
  if (f == F("f32")) {
    float x = strtof(t.c_str(), &e);
    uint32_t u;
    memcpy(&u, &x, 4);
    if (*e || !t.length()) return false;
    v.push_back(swap ? u : u >> 16);
    v.push_back(swap ? u >> 16 : u);
    return true;
  }
  long long x = strtoll(t.c_str(), &e, 0);
  if (*e || !t.length()) return false;
  if (mbWide(f)) {
    if (x < -2147483648LL || x > 4294967295LL) return false;
    v.push_back(swap ? x : x >> 16);
    v.push_back(swap ? x >> 16 : x);
    return true;
  }
  if (x < -32768 || x > 65535) return false;
  v.push_back(x);
  return true;
}
struct MbArgs {
  String sub, target, kind = "hr", fmt = "u16";
  int unit = 1;
  bool swap = false;
  std::vector<String> rest;
  bool parse(int argc, String* argv) {
    sub = argc > 1 ? argv[1] : String();
    for (int i = 2; i < argc; i++) {
      if (i + 1 < argc && argv[i] == F("-i")) unit = argv[++i].toInt();
      else if (i + 1 < argc && argv[i] == F("-t")) kind = argv[++i];
      else if (i + 1 < argc && argv[i] == F("-f")) fmt = argv[++i];
      else if (argv[i] == F("-w")) swap = true;
      else if (!target.length()) target = argv[i];
      else rest.push_back(argv[i]);
    }
    return target.length() && rest.size() && isNum(rest[0]) && unit >= 0 && unit <= 255 &&
           (mbWide(fmt) || fmt == F("u16") || fmt == F("s16") || fmt == F("hex"));
  }
};
class ModbusTask : public StepCmd {
 public:
  MbArgs a;
  int count = 1;
  String pdu, err;
  ModbusReq q;
  bool started = false;
  int step(Print& out, uint32_t& waitMs) override {
    String ans;
    int r = 0;
    if (err.length() || (!started && !q.begin(a.target, a.unit, pdu, err))) r = -1;
    started = true;
    if (!r) r = q.poll(ans, err);
    waitMs = 2;
    if (!r) return -1;
    std::vector<uint16_t> v;
    if (r > 0 && a.sub == F("read")) {
      if (mbReadValues(a.kind, count, ans, v, err)) { mbShow(out, a.kind, strtol(a.rest[0].c_str(), nullptr, 0), v, a.fmt, a.swap); return 0; }
      r = -1;
    }
    if (r < 0) { out.println(String(F("modbus: ")) + err); return 1; }
    return 0;
  }
};
static ModbusTask* modbusTask(int argc, String* argv) {
  if (argc < 4 || (argv[1] != F("read") && argv[1] != F("write"))) return nullptr;
  std::unique_ptr<ModbusTask> t(new ModbusTask);
  if (!t->a.parse(argc, argv)) return nullptr;
  int addr = strtol(t->a.rest[0].c_str(), nullptr, 0);
  if (t->a.sub == F("read")) {
    t->count = t->a.rest.size() > 1 ? t->a.rest[1].toInt() : 1;
    if (mbWide(t->a.fmt)) t->count *= 2;
    mbReadPdu(t->a.kind, addr, t->count, t->pdu, t->err);
  } else {
    std::vector<uint16_t> v;
    if (t->a.rest.size() < 2) return nullptr;
    for (size_t i = 1; i < t->a.rest.size(); i++) if (!mbParse(t->a.rest[i], t->a.fmt, t->a.swap, v)) return nullptr;
    mbWritePdu(t->a.kind, addr, v, t->pdu, t->err);
  }
  return t.release();
}

// ---- the server: registers that a PLC or SCADA program reads and writes
static WiFiServer* mbSrv;
static struct { WiFiClient c; String rx; } mbCl[4];
static int mbUart, mbUnit;
static String mbLine;
static uint32_t mbLast;

static String mbAnswer(const String& p) {   // PDU in, PDU out
  uint8_t fc = p[0];
  auto fail = [&](int code) { String r((char)(fc | 0x80)); r += (char)code; return r; };
  if (p.length() < 5) return fail(3);
  int addr = be16(p, 1), n = be16(p, 3);
  String r((char)fc);
  switch (fc) {
    case 1: case 2: case 3: case 4: {
      const char* k = fc == 1 ? "co" : fc == 2 ? "di" : fc == 3 ? "hr" : "ir";
      if (n < 1 || n > (fc > 2 ? 125 : 2000)) return fail(3);
      if (addr + n > MB_REGS) return fail(2);
      uint16_t* v = modbusReg(k, addr);
      if (!v) return fail(4);
      if (fc > 2) { r += (char)(n * 2); for (int i = 0; i < n; i++) add16(r, v[i]); return r; }
      r += (char)((n + 7) / 8);
      for (int i = 0; i < n; i += 8) {
        int b = 0;
        for (int j = 0; j < 8 && i + j < n; j++) if (v[i + j]) b |= 1 << j;
        r += (char)b;
      }
      return r;
    }
    case 5: case 6: {
      uint16_t* v = modbusReg(fc == 5 ? "co" : "hr", addr);
      if (!v) return fail(2);
      if (fc == 5 && n != 0 && n != 0xFF00) return fail(3);
      *v = fc == 5 ? n != 0 : n;
      return p.substring(0, 5);
    }
    case 15: case 16: {
      int bytes = fc == 16 ? n * 2 : (n + 7) / 8;
      if (n < 1 || n > (fc == 16 ? 123 : 1968) || (int)p.length() < 6 + bytes || (uint8_t)p[5] != bytes) return fail(3);
      if (addr + n > MB_REGS) return fail(2);
      uint16_t* v = modbusReg(fc == 16 ? "hr" : "co", addr);
      if (!v) return fail(4);
      for (int i = 0; i < n; i++) v[i] = fc == 16 ? be16(p, 6 + i * 2) : ((uint8_t)p[6 + i / 8] >> (i & 7)) & 1;
      return p.substring(0, 5);
    }
  }
  return fail(1);
}
void modbusdStart() {
  String c = fsReadFile(MODBUSD_CONF);
  int port = linkConf(c, "tcp").toInt();
  mbUart = linkConf(c, "rtu").toInt();
  mbUnit = linkConf(c, "unit").toInt();
  if (!mbUnit) mbUnit = 1;
  if (!port && !mbUart) port = 502;
  mbLine = String();
  if (port) { mbSrv = new WiFiServer(port); mbSrv->begin(port); mbSrv->setNoDelay(true); }
}
void modbusdStop() {
  for (auto& x : mbCl) { x.c.stop(); x.rx = String(); }
  if (mbSrv) { mbSrv->end(); delete mbSrv; mbSrv = nullptr; }
  mbUart = 0;
}
void modbusdTick() {
  if (mbSrv && mbSrv->hasClient()) {
    WiFiClient c = mbSrv->accept();
    bool ok = false;
    for (auto& x : mbCl) if (!ok && !x.c.connected()) { x.c = c; x.rx = String(); ok = true; }
    if (!ok) c.stop();
  }
  for (auto& x : mbCl) {
    if (!x.c.connected()) continue;
    uint8_t b[264];
    int n = x.c.available();
    if (n > 0 && (n = x.c.read(b, min<int>(n, sizeof b))) > 0) x.rx.concat((const char*)b, n);
    while (x.rx.length() >= 8) {
      int len = be16(x.rx, 4);
      if (len < 2 || len > 254 || be16(x.rx, 2)) { x.c.stop(); x.rx = String(); break; }
      if ((int)x.rx.length() < 6 + len) break;
      String a = mbAnswer(x.rx.substring(7, 6 + len)), m = x.rx.substring(0, 4);
      add16(m, a.length() + 1);
      m += x.rx[6];
      m += a;
      x.rx.remove(0, 6 + len);
      x.c.write((const uint8_t*)m.c_str(), m.length());
    }
  }
  if (mbUart) {
    String d = uartRead(mbUart, 264);
    if (d.length()) { mbLine += d; mbLast = millis(); }
    while (mbLine.length() >= 8) {
      uint8_t fc = mbLine[1];
      int want = fc == 15 || fc == 16 ? 9 + (uint8_t)mbLine[6] : 8;
      if ((int)mbLine.length() < want) break;
      uint16_t c = mbCrc(mbLine, want - 2);
      if ((uint8_t)mbLine[want - 2] != (c & 255) || (uint8_t)mbLine[want - 1] != c >> 8) { mbLine.remove(0, 1); continue; }   // out of step
      int u = (uint8_t)mbLine[0];
      String p = mbLine.substring(1, want - 2);
      mbLine.remove(0, want);
      if (u == mbUnit || !u) {        // 0 is a broadcast: done, but never answered
        String a = mbAnswer(p);
        if (u) uartWrite(mbUart, mbFrame(u, a));
      }
    }
    if (mbLine.length() && millis() - mbLast > 50) mbLine = String();   // the rest of a frame never came
  }
}
bool modbusdWanted() { return LittleFS.exists(MODBUSD_CONF); }

int cmd_modbus(ARGS) {
  (void)in;
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == F("read") || sub == F("write")) {
    StepCmd* t = modbusTask(argc, argv);
    if (t) return stepCmdRun(t, out);
  } else if (sub == F("status")) {
    if (!serviceRunning("modbusd")) { out.println(F("modbusd is stopped (modbus serve tcp | rtu)")); return 0; }
    int n = 0;
    for (auto& x : mbCl) if (x.c.connected()) n++;
    if (mbSrv) out.printf_P(PSTR("Modbus TCP server, %d clients\n"), n);
    if (mbUart) out.printf_P(PSTR("Modbus RTU server on uart %d, unit %d%s\n"), mbUart, mbUnit, uartReady(mbUart) ? "" : " (the port is not open: uart open)");
    return 0;
  } else if (sub == F("serve") && argc > 2) {
    if (!needRoot(s, out, "modbus")) return 1;
    int a = argc > 3 ? argv[3].toInt() : 0, u = argc > 4 ? argv[4].toInt() : 1;
    String c = fsReadFile(MODBUSD_CONF), tcp = linkConf(c, "tcp"), rtu = linkConf(c, "rtu"), unit = linkConf(c, "unit");
    bool ok = true;
    if (argv[2] == F("tcp")) { tcp = a ? a : 502; ok = a >= 0 && a < 65536; }
    else if (argv[2] == F("rtu")) { rtu = a ? a : 1; unit = u; ok = a >= 0 && a < 3 && u > 0 && u < 248; }
    else if (argv[2] != F("off")) ok = false;
    if (ok) {
      serviceStop("modbusd");
      if (argv[2] == F("off")) { fsRemove(MODBUSD_CONF); return 0; }
      fsWriteFile(MODBUSD_CONF, String(F("tcp=")) + tcp + F("\nrtu=") + rtu + F("\nunit=") + unit + '\n');
      serviceStart("modbusd");
      out.println(F("Modbus has no password: use it on a network you trust"));
      return 0;
    }
  } else if ((sub == F("get") || sub == F("set")) && argc > 3 && isNum(argv[3])) {
    int addr = argv[3].toInt();
    if (sub == F("get")) {
      int n = argc > 4 ? argv[4].toInt() : 1;
      std::vector<uint16_t> v;
      for (int i = 0; i < n; i++) if (uint16_t* r = modbusReg(argv[2], addr + i)) v.push_back(*r); else break;
      if ((int)v.size() == n && n > 0) { mbShow(out, argv[2], addr, v, argc > 5 ? argv[5] : String("u16"), false); return 0; }
    } else if (argc > 4) {
      std::vector<uint16_t> v;
      bool ok = true;
      for (int i = 4; i < argc; i++) ok = ok && mbParse(argv[i], "u16", false, v);
      if (ok && modbusReg(argv[2], addr) && modbusReg(argv[2], addr + v.size() - 1)) {
        for (size_t i = 0; i < v.size(); i++) *modbusReg(argv[2], addr + i) = mbKind(argv[2]) > 1 ? v[i] != 0 : v[i];
        return 0;
      }
    }
    out.println(F("modbus: the server has hr, ir, co and di 0-255"));
    return 1;
  }
  out.println(F("usage: modbus read  HOST[:port]|uart1|uart2 [-i unit] [-t hr|ir|co|di] ADDR [COUNT] [-f u16|s16|hex|u32|s32|f32] [-w]\n"
                "       modbus write HOST[:port]|uart1|uart2 [-i unit] [-t hr|co] ADDR VALUE... [-f ...] [-w]\n"
                "       modbus serve tcp [port] | rtu [uart] [unit] | off;  modbus get|set hr|ir|co|di ADDR [COUNT|VALUE...];  modbus status"));
  return 1;
}

// ================================================================ CoAP (RFC 7252, blocks 7959, observe 7641)
static const char COAPD_CONF[] = "/etc/coapd.conf";
struct CoapMsg {
  uint8_t type = 0, code = 0;     // type: 0 CON, 1 NON, 2 ACK, 3 RST
  uint16_t mid = 0;
  String token, path, query, body;
  int32_t observe = -1, block2 = -1;
  bool bad = false;               // a critical option that is not known here
};
static void coapOpt(String& m, int& last, int num, const String& v) {
  auto nib = [](int x) { return x < 13 ? x : x < 269 ? 13 : 14; };
  auto ext = [&](int x) { if (x >= 269) add16(m, x - 269); else if (x >= 13) m += (char)(x - 13); };
  int d = num - last, n = v.length();
  m += (char)(nib(d) << 4 | nib(n));
  ext(d);
  ext(n);
  m += v;
  last = num;
}
static String coapUint(uint32_t v) {
  String s;
  for (int i = 24; i >= 0; i -= 8) if (v >> i || s.length()) s += (char)(v >> i);
  return s;
}
static String coapHead(int type, int code, uint16_t mid, const String& token) {
  String m;
  m += (char)(0x40 | type << 4 | token.length());
  m += (char)code;
  add16(m, mid);
  m += token;
  return m;
}
static bool coapParse(const String& d, CoapMsg& m) {
  if (d.length() < 4 || ((uint8_t)d[0] >> 6) != 1) return false;
  int tkl = d[0] & 15, i = 4 + tkl, num = 0;
  if (tkl > 8 || i > (int)d.length()) return false;
  m.type = (uint8_t)d[0] >> 4 & 3;
  m.code = d[1];
  m.mid = be16(d, 2);
  m.token = d.substring(4, i);
  int end = d.length();
  while (i < end) {
    uint8_t b = d[i++];
    if (b == 0xFF) { if (i >= end) return false; m.body = d.substring(i); return true; }
    int v[2] = {b >> 4, b & 15};
    for (int& x : v) {
      if (x == 13) { if (i + 1 > end) return false; x = 13 + (uint8_t)d[i++]; }
      else if (x == 14) { if (i + 2 > end) return false; x = 269 + be16(d, i); i += 2; }
      else if (x == 15) return false;
    }
    num += v[0];
    if (i + v[1] > end) return false;
    String o = d.substring(i, i + v[1]);
    i += v[1];
    uint32_t u = 0;
    for (unsigned k = 0; k < o.length() && k < 4; k++) u = u << 8 | (uint8_t)o[k];
    if (num == 11) { m.path += '/'; m.path += o; }
    else if (num == 15) { if (m.query.length()) m.query += '&'; m.query += o; }
    else if (num == 6) m.observe = u;
    else if (num == 23) m.block2 = u;
    else if ((num & 1) && num != 3 && num != 7 && num != 17) m.bad = true;   // host, port and accept are fine
  }
  return true;
}
static String coapCode(int c) {
  static const struct { uint8_t c; const char* n; } N[] = {{0x41, "Created"}, {0x42, "Deleted"}, {0x44, "Changed"}, {0x45, "Content"}, {0x80, "Bad Request"},
    {0x81, "Unauthorized"}, {0x83, "Forbidden"}, {0x84, "Not Found"}, {0x85, "Method Not Allowed"}, {0x8D, "Request Entity Too Large"}, {0xA0, "Internal Server Error"}};
  char b[8];
  snprintf(b, sizeof b, "%d.%02d", c >> 5, c & 31);
  String s = b;
  for (auto& e : N) if (e.c == c) s += String(' ') + e.n;
  return s;
}
class CoapReq {
 public:
  bool begin(int method, const String& url, const String& data, bool obs, String& err) {
    if (!url.startsWith(F("coap://"))) { err = F("the address starts with coap://"); return false; }
    int sl = url.indexOf('/', 7), q;
    String host = url.substring(7, sl < 0 ? url.length() : sl);
    path = sl < 0 ? String() : url.substring(sl + 1);
    if ((q = path.indexOf('?')) >= 0) { query = path.substring(q + 1); path = path.substring(0, q); }
    int c = host.lastIndexOf(':');
    if (c > 0) { port = host.substring(c + 1).toInt(); host = host.substring(0, c); }
    if (data.length() > 1024) { err = F("at most 1024 bytes can be sent"); return false; }
    if (!ip.fromString(host) && WiFi.hostByName(host.c_str(), ip) != 1) { err = String(F("unknown host ")) + host; return false; }
    if (!udp.begin((uint16_t)(49152 + esp_random() % 16000))) { err = F("no socket"); return false; }
    code = method;
    body = data;
    observe = obs;
    for (int i = 0; i < 4; i++) token += (char)esp_random();
    mid = esp_random();
    request();
    return true;
  }
  int poll(CoapMsg& m, String& err) {   // 1: an answer, 0: waiting, -1: failed
    int n = udp.parsePacket();
    if (n > 0) {
      std::unique_ptr<uint8_t[]> b(new uint8_t[n]);
      n = udp.read(b.get(), n);
      String d;
      if (n > 0) d.concat((const char*)b.get(), n);
      m = CoapMsg();
      if (!coapParse(d, m)) return 0;
      if (m.type == 3 && m.mid == mid) { err = F("the server refused the message"); return -1; }
      if (!m.code) { if (m.type == 2 && m.mid == mid) { acked = true; t0 = millis(); } return 0; }   // the answer comes later
      if (m.token != token) return 0;
      if (m.type == 0) sendRaw(coapHead(2, 0, m.mid, String()));
      if (m.block2 >= 0 && (m.block2 >> 4) != blk) return 0;      // a repeated part
      acked = true;
      t0 = millis();
      whole += m.body;
      if (m.block2 >= 0 && (m.block2 & 8) && whole.length() < 65536) { blk++; szx = m.block2 & 7; mid++; acked = false; tries = 0; request(); return 0; }
      m.body = whole;
      whole = String();
      blk = 0;
      got = true;
      return 1;
    }
    if (got) return 0;            // observing: later answers may take any time
    if (acked) { if (millis() - t0 > 20000) { err = F("no answer"); return -1; } return 0; }
    if (millis() - t0 > (2000u << tries)) {
      if (++tries > 2) { err = F("no answer"); return -1; }
      send();
    }
    return 0;
  }
  void cancel() { if (observe && got) { observe = false; sendRaw(build(1)); } }
 private:
  String build(int obs = 0) {
    String m = coapHead(0, code, mid, token);
    int last = 0, st = 0;
    if ((observe && !blk) || obs) coapOpt(m, last, 6, obs ? String((char)1) : String());
    while (st < (int)path.length()) {
      int e = path.indexOf('/', st);
      if (e < 0) e = path.length();
      coapOpt(m, last, 11, path.substring(st, e));
      st = e + 1;
    }
    st = 0;
    while (st < (int)query.length()) {
      int e = query.indexOf('&', st);
      if (e < 0) e = query.length();
      coapOpt(m, last, 15, query.substring(st, e));
      st = e + 1;
    }
    if (blk) coapOpt(m, last, 23, coapUint(blk << 4 | szx));
    if (body.length()) { m += (char)0xFF; m += body; }
    return m;
  }
  void request() { pkt = build(); send(); }
  void send() { t0 = millis(); sendRaw(pkt); }
  void sendRaw(const String& d) { udp.beginPacket(ip, port); udp.write((const uint8_t*)d.c_str(), d.length()); udp.endPacket(); }
  WiFiUDP udp;
  IPAddress ip;
  uint16_t port = 5683, mid = 0;
  String path, query, body, token, pkt, whole;
  int code = 1, tries = 0, blk = 0, szx = 6;
  bool observe = false, acked = false, got = false;
  uint32_t t0 = 0;
};
bool coapCall(int method, const String& url, const String& body, String& answer, String& err) {
  CoapReq q;
  CoapMsg m;
  int r;
  if (!q.begin(method, url, body, false, err)) return false;
  while (!(r = q.poll(m, err))) if (!lcSleep(5)) { err = F("stopped"); return false; }
  if (r > 0 && m.code >> 5 != 2) { err = coapCode(m.code); return false; }
  answer = m.body;
  return r > 0;
}
class CoapTask : public StepCmd {
 public:
  CoapReq q;
  int method = 1;
  String url, body, err;
  bool obs = false, started = false;
  uint32_t end = 0;               // observe: when to stop
  ~CoapTask() { q.cancel(); }
  int step(Print& out, uint32_t& waitMs) override {
    CoapMsg m;
    int r = 0;
    if (!started && !q.begin(method, url, body, obs, err)) r = -1;
    started = true;
    if (!r) r = q.poll(m, err);
    if (r < 0) { out.println(String(F("coap: ")) + err); return 1; }
    if (r > 0) {
      bool ok = m.code >> 5 == 2;
      if (!ok || method != 1) out.println(coapCode(m.code));
      if (m.body.length()) { out.print(m.body); if (!m.body.endsWith("\n")) out.println(); }
      out.flush();
      if (!ok) return 1;
      if (obs && m.observe < 0) { out.println(F("coap: this resource cannot be observed")); return 1; }
      if (!obs) return 0;
    }
    if (obs && end && (int32_t)(millis() - end) >= 0) return 0;
    waitMs = 10;
    return -1;
  }
};
static CoapTask* coapTask(int argc, String* argv, const String* in = nullptr) {
  if (argc < 3) return nullptr;
  static const char* const M[] = {"get", "post", "put", "delete", "observe"};
  int k = -1;
  for (int i = 0; i < 5; i++) if (argv[1] == M[i]) k = i;
  if (k < 0 || (!in && (k == 1 || k == 2) && argc < 4)) return nullptr;
  CoapTask* t = new CoapTask;
  t->method = k == 4 ? 1 : k + 1;
  t->url = argv[2];
  t->obs = k == 4;
  if (t->obs) t->end = argc > 3 ? millis() + (uint32_t)(argv[3].toFloat() * 1000) : 0;
  else t->body = argc > 3 ? linkJoin(3, argc, argv) : in ? *in : String();
  return t;
}

// ---- the server: named values under /var, a few read-only ones under /sys
static std::map<String, String> coapVars;
static const size_t COAP_VARS = 64, COAP_LEN = 1024;
struct CoapWatcher { IPAddress ip; uint16_t port; String token, name; uint32_t seq; uint16_t mid; };
static std::vector<CoapWatcher> coapWatch;
static WiFiUDP* coapUdp;
static bool coapRo;
static uint16_t coapMid;

static void coapSend(const IPAddress& ip, uint16_t port, const String& m) {
  if (!coapUdp) return;
  coapUdp->beginPacket(ip, port);
  coapUdp->write((const uint8_t*)m.c_str(), m.length());
  coapUdp->endPacket();
}
bool coapVarGet(const String& n, String& v) {
  auto i = coapVars.find(n);
  if (i == coapVars.end()) return false;
  v = i->second;
  return true;
}
bool coapVarSet(const String& n, const String& v) {
  if (!n.length() || n.length() > 32 || n.indexOf('/') >= 0 || v.length() > COAP_LEN) return false;
  auto i = coapVars.find(n);
  if (i == coapVars.end() && coapVars.size() >= COAP_VARS) return false;
  bool same = i != coapVars.end() && i->second == v;
  coapVars[n] = v;
  if (same) return true;
#if LC_WITH_AUTO
  autoEvent("coap", n, n, v);
#endif
  for (auto& w : coapWatch) {
    if (w.name != n) continue;
    w.mid = ++coapMid;
    String m = coapHead(1, 0x45, w.mid, w.token);
    int last = 0;
    coapOpt(m, last, 6, coapUint(++w.seq & 0xFFFFFF));
    coapOpt(m, last, 12, String());
    if (v.length()) { m += (char)0xFF; m += v; }
    coapSend(w.ip, w.port, m);
  }
  return true;
}
static bool coapSys(const String& p, String& v) {
  if (p == F("/sys/uptime")) v = String(millis() / 1000);
  else if (p == F("/sys/free")) v = String(ESP.getFreeHeap());
  else if (p == F("/sys/temp")) v = String(temperatureRead(), 1);
  else if (p == F("/sys/version")) v = F(LC_NAME " " LC_VERSION);
  else return false;
  return true;
}
static void coapServe(const CoapMsg& q, const IPAddress& ip, uint16_t port) {
  if (q.type == 3) {              // a watcher does not want it any more
    for (size_t i = 0; i < coapWatch.size(); i++) if (coapWatch[i].ip == ip && coapWatch[i].port == port && coapWatch[i].mid == q.mid) { coapWatch.erase(coapWatch.begin() + i); break; }
    return;
  }
  if (q.type == 2) return;
  if (!q.code) { if (q.type == 0) coapSend(ip, port, coapHead(3, 0, q.mid, String())); return; }   // CoAP ping
  if (q.code >> 5) return;
  int code = 0x84, fmt = 0;
  String v, name = q.path.startsWith(F("/var/")) ? q.path.substring(5) : String();
  bool obs = false;
  uint32_t seq = 0;
  if (q.bad) code = 0x82;
  else if (q.code == 1) {
    if (q.path == F("/.well-known/core")) {
      fmt = 40;
      v = F("</sys/uptime>,</sys/free>,</sys/temp>,</sys/version>");
      for (auto& e : coapVars) v += ",</var/" + e.first + ">;obs";
      code = 0x45;
    } else if (coapSys(q.path, v)) code = 0x45;
    else if (name.length() && coapVarGet(name, v)) {
      code = 0x45;
      for (size_t i = 0; i < coapWatch.size() && q.observe >= 0; i++)   // the same watcher again, or its goodbye
        if (coapWatch[i].ip == ip && coapWatch[i].port == port && coapWatch[i].name == name) { coapWatch.erase(coapWatch.begin() + i); break; }
      if (q.observe == 0 && coapWatch.size() < 16) {
        coapWatch.push_back({ip, port, q.token, name, seq = 1, 0});
        obs = true;
      }
    }
  } else if (q.path.startsWith(F("/sys/")) || q.path == F("/.well-known/core")) code = 0x85;
  else if (name.length()) {
    bool had = coapVars.count(name);
    if (coapRo) code = 0x83;
    else if (q.code == 4) { coapVars.erase(name); code = 0x42; }
    else if (q.code > 4) code = 0x85;
    else if (q.body.length() > COAP_LEN) code = 0x8D;
    else code = coapVarSet(name, q.body) ? had ? 0x44 : 0x41 : 0x80;
  }
  bool con = q.type == 0;
  String m = coapHead(con ? 2 : 1, code, con ? q.mid : ++coapMid, q.token);
  int last = 0;
  if (code == 0x45) {
    int szx = q.block2 >= 0 ? min<int>(q.block2 & 7, 6) : 6, size = 16 << szx, num = q.block2 >= 0 ? q.block2 >> 4 : 0;
    if (obs) coapOpt(m, last, 6, coapUint(seq));
    coapOpt(m, last, 12, coapUint(fmt));
    if (q.block2 >= 0 || (int)v.length() > size) {
      bool more = (num + 1) * size < (int)v.length();
      coapOpt(m, last, 23, coapUint(num << 4 | (more ? 8 : 0) | szx));
      v = v.substring(num * size, (num + 1) * size);
    }
    if (v.length()) { m += (char)0xFF; m += v; }
  }
  coapSend(ip, port, m);
}
void coapdStart() {
  String c = fsReadFile(COAPD_CONF);
  int port = linkConf(c, "port").toInt();
  coapRo = linkConf(c, "readonly") == F("1");
  coapMid = esp_random();
  coapUdp = new WiFiUDP;
  coapUdp->begin(port > 0 && port < 65536 ? port : 5683);
}
void coapdStop() {
  coapWatch.clear();
  if (coapUdp) { coapUdp->stop(); delete coapUdp; coapUdp = nullptr; }
}
void coapdTick() {
  int n;
  for (int k = 0; k < 8 && (n = coapUdp->parsePacket()) > 0; k++) {
    std::unique_ptr<uint8_t[]> b(new uint8_t[n]);
    n = coapUdp->read(b.get(), n);
    String d;
    if (n > 0) d.concat((const char*)b.get(), n);
    CoapMsg m;
    if (coapParse(d, m)) coapServe(m, coapUdp->remoteIP(), coapUdp->remotePort());
  }
}
bool coapdWanted() { return LittleFS.exists(COAPD_CONF); }

int cmd_coap(ARGS) {
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == F("status")) {
    if (serviceRunning("coapd")) out.printf_P(PSTR("coapd is running%s, %u values, %u watchers\n"), coapRo ? " (read only)" : "", (unsigned)coapVars.size(), (unsigned)coapWatch.size());
    else out.println(F("coapd is stopped (coap serve on)"));
    return 0;
  }
  if (sub == F("serve") && argc > 2 && (argv[2] == F("on") || argv[2] == F("off"))) {
    if (!needRoot(s, out, "coap")) return 1;
    serviceStop("coapd");
    if (argv[2] == F("off")) { fsRemove(COAPD_CONF); return 0; }
    bool ro = argv[argc - 1] == F("ro");
    int port = argc > 3 && isNum(argv[3]) ? argv[3].toInt() : 5683;
    fsWriteFile(COAPD_CONF, String(F("port=")) + port + F("\nreadonly=") + (ro ? '1' : '0') + '\n');
    serviceStart("coapd");
    out.printf_P(PSTR("coap://%s:%d/.well-known/core%s\n"), WiFi.localIP().toString().c_str(), port, ro ? "" : "   (anybody on the network can change /var values; add ro to forbid it)");
    return 0;
  }
  if (sub == F("var")) {
    String v;
    if (argc == 2) { for (auto& e : coapVars) out.println(e.first + '=' + e.second); return 0; }
    if (argc == 3 && !in) { if (!coapVarGet(argv[2], v)) { out.println(F("coap: no such value")); return 1; } out.println(v); return 0; }
    v = argc > 3 ? linkJoin(3, argc, argv) : *in;
    if (coapVarSet(argv[2], v)) return 0;
    out.println(F("coap: the name has 1-32 letters without /, a value at most 1024 bytes, 64 values"));
    return 1;
  }
  StepCmd* t = coapTask(argc, argv, in);
  if (t) return stepCmdRun(t, out);
  out.println(F("usage: coap get|delete URL;  coap put|post URL text;  coap observe URL [seconds]      URL: coap://host[:port]/path\n"
                "       coap serve on [port] [ro] | off;  coap var [NAME [VALUE]] (values of this board's server);  coap status"));
  return 1;
}

// ================================================================ CAN (TWAI)
static bool canUp;
static char canMode;
static int canSpeed, canPins[2];
bool canOpen(int tx, int rx, int kbit, char mode, String& err) {
  static const struct { int k; twai_timing_config_t t; } T[] = {
    {25, TWAI_TIMING_CONFIG_25KBITS()}, {50, TWAI_TIMING_CONFIG_50KBITS()}, {100, TWAI_TIMING_CONFIG_100KBITS()}, {125, TWAI_TIMING_CONFIG_125KBITS()},
    {250, TWAI_TIMING_CONFIG_250KBITS()}, {500, TWAI_TIMING_CONFIG_500KBITS()}, {800, TWAI_TIMING_CONFIG_800KBITS()}, {1000, TWAI_TIMING_CONFIG_1MBITS()}};
  if (tx < 0 || rx < 0) { err = F("bad TX / RX pins"); return false; }
  const twai_timing_config_t* t = nullptr;
  for (auto& e : T) if (e.k == kbit) t = &e.t;
  if (!t) { err = F("the speed is 25 50 100 125 250 500 800 or 1000 kbit/s"); return false; }
  canClose();
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT((gpio_num_t)tx, (gpio_num_t)rx, mode == 'l' ? TWAI_MODE_LISTEN_ONLY : mode == 't' ? TWAI_MODE_NO_ACK : TWAI_MODE_NORMAL);
  g.rx_queue_len = 64;
  g.tx_queue_len = 8;
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  esp_err_t e = twai_driver_install(&g, t, &f);
  if (e == ESP_OK && (e = twai_start()) != ESP_OK) twai_driver_uninstall();
  if (e != ESP_OK) { err = String(F("the CAN controller did not start: ")) + esp_err_to_name(e); return false; }
  canUp = true;
  canMode = mode;
  canSpeed = kbit;
  canPins[0] = tx;
  canPins[1] = rx;
  return true;
}
void canClose() {
  if (!canUp) return;
  twai_stop();
  twai_driver_uninstall();
  canUp = false;
}
static void canRecover() {        // bus-off: 128 quiet bit groups, then start again
  twai_status_info_t i;
  if (twai_get_status_info(&i) != ESP_OK) return;
  if (i.state == TWAI_STATE_BUS_OFF) twai_initiate_recovery();
  else if (i.state == TWAI_STATE_STOPPED) twai_start();
}
bool canSend(const CanFrame& f, String& err) {
  if (!canUp) { err = F("not open yet (can open TX RX speed)"); return false; }
  if (canMode == 'l') { err = F("opened for listening only"); return false; }
  canRecover();
  twai_message_t m = {};
  m.identifier = f.id;
  m.extd = f.ext;
  m.rtr = f.rtr;
  m.self = canMode == 't';
  m.data_length_code = f.len;
  memcpy(m.data, f.data, 8);
  esp_err_t e = twai_transmit(&m, pdMS_TO_TICKS(20));
  if (e != ESP_OK) { err = e == ESP_ERR_TIMEOUT ? String(F("the send queue is full: nothing on the bus acknowledges")) : String(F("cannot send: ")) + esp_err_to_name(e); return false; }
  twai_status_info_t i;
  uint32_t t0 = millis();
  while (twai_get_status_info(&i) == ESP_OK && i.msgs_to_tx && i.state == TWAI_STATE_RUNNING && millis() - t0 < 60) delay(1);
  if (!i.msgs_to_tx && i.state == TWAI_STATE_RUNNING) return true;
  err = F("nobody acknowledged the frame (speed, wiring, transceiver, 120 ohm ends?)");
  return false;
}
bool canRecv(CanFrame& f) {
  twai_message_t m;
  if (!canUp) return false;
  if (twai_receive(&m, 0) != ESP_OK) { canRecover(); return false; }
  f.id = m.identifier;
  f.ext = m.extd;
  f.rtr = m.rtr;
  f.len = min<int>(m.data_length_code, 8);
  memcpy(f.data, m.data, 8);
  return true;
}
// candump / cansend text: 123#DEADBEEF, 1ABCDEFF#01.02 (8 digits: extended), 123#R
static bool canParse(const String& t, CanFrame& f) {
  int h = t.indexOf('#');
  if (h < 1 || h > 8) return false;
  memset(&f, 0, sizeof f);
  for (int i = 0; i < h; i++) if (!isxdigit(t[i])) return false;
  f.id = strtoul(t.substring(0, h).c_str(), nullptr, 16);
  f.ext = h > 3;
  if (f.id > (f.ext ? 0x1FFFFFFFu : 0x7FFu)) return false;
  String d = t.substring(h + 1);
  d.replace(".", "");
  if (d.length() && (d[0] == 'R' || d[0] == 'r')) { f.rtr = true; f.len = d.substring(1).toInt(); return f.len <= 8; }
  if (d.length() & 1 || d.length() > 16) return false;
  for (unsigned i = 0; i < d.length(); i++) if (!isxdigit(d[i])) return false;
  f.len = d.length() / 2;
  for (int i = 0; i < f.len; i++) f.data[i] = strtoul(d.substring(i * 2, i * 2 + 2).c_str(), nullptr, 16);
  return true;
}
class CanRecvTask : public StepCmd {
 public:
  uint32_t end;
  int left = 0;                   // -n: stop after so many
  bool any = false, filter = false;
  uint32_t id = 0;
  int step(Print& out, uint32_t& waitMs) override {
    CanFrame f;
    for (int k = 0; k < 32 && canRecv(f); k++) {
      if (filter && f.id != id) continue;
      any = true;
      out.printf_P(f.ext ? PSTR("%08X  [%d] ") : PSTR("%03X  [%d] "), (unsigned)f.id, f.len);
      if (f.rtr) out.print(F(" remote request"));
      else for (int i = 0; i < f.len; i++) out.printf_P(PSTR(" %02X"), f.data[i]);
      out.println();
      if (left && !--left) return 0;
    }
    out.flush();
    if ((int32_t)(millis() - end) >= 0) return any ? 0 : 1;
    waitMs = 5;
    return -1;
  }
};
static StepCmd* canTask(int argc, String* argv) {
  if (!canUp || argc < 2 || argv[1] != F("recv")) return nullptr;
  CanRecvTask* t = new CanRecvTask;
  float sec = 5;
  for (int i = 2; i < argc; i++) {
    if (argv[i] == F("-n") && i + 1 < argc) t->left = argv[++i].toInt();
    else if (argv[i] == F("-i") && i + 1 < argc) { t->filter = true; t->id = strtoul(argv[++i].c_str(), nullptr, 16); }
    else sec = argv[i].toFloat();
  }
  t->end = millis() + (uint32_t)(sec * 1000);
  return t;
}
int cmd_can(ARGS) {
  (void)s; (void)in;
  String sub = argc > 1 ? argv[1] : String("status"), err;
  if (sub == F("open") && argc > 3) {
    char mode = argv[argc - 1] == F("-l") ? 'l' : argv[argc - 1] == F("-t") ? 't' : 0;
    if (canOpen(hwPin(argv[2]), hwPin(argv[3]), argc > 4 && argv[4][0] != '-' ? argv[4].toInt() : 500, mode, err)) return 0;
  } else if (sub == F("close")) { canClose(); return 0; }
  else if (sub == F("send") && argc > 2) {
    bool ok = true;
    for (int i = 2; i < argc && ok; i++) {
      CanFrame f;
      if (!canParse(argv[i], f)) { ok = false; err = F("a frame looks like 123#DEADBEEF (hex; more than 3 digits before #: extended ID), or 123#R"); }
      else ok = canSend(f, err);
    }
    if (ok) return 0;
  } else if (sub == F("recv")) {
    StepCmd* t = canTask(argc, argv);
    if (t) return stepCmdRun(t, out);
    err = F("not open yet (can open TX RX speed)");
  } else if (sub == F("status")) {
    static const char* const ST[] = {"stopped", "running", "bus-off (too many errors)", "recovering"};
    twai_status_info_t i;
    if (!canUp || twai_get_status_info(&i) != ESP_OK) { out.println(F("can: closed")); return 0; }
    out.printf_P(PSTR("can: TX=%d RX=%d %d kbit/s%s, %s\nwaiting %u, missed %u, errors: send %u, receive %u, bus %u\n"), canPins[0], canPins[1], canSpeed,
                 canMode == 'l' ? " listen only" : canMode == 't' ? " self test" : "", ST[i.state & 3], (unsigned)i.msgs_to_rx, (unsigned)i.rx_missed_count,
                 (unsigned)i.tx_error_counter, (unsigned)i.rx_error_counter, (unsigned)i.bus_error_count);
    return 0;
  }
  if (err.length()) { out.println(String(F("can: ")) + err); return 1; }
  out.println(F("usage: can open TX RX [kbit/s: 500] [-l listen only | -t self test, TX wired to RX] | send 123#DEADBEEF... | recv [seconds] [-n frames] [-i id]\n"
                "       can status | close      (needs a CAN transceiver such as SN65HVD230 or TJA1051)"));
  return 1;
}

StepCmd* busStepNew(int argc, String* argv) {
  if (argv[0] == F("modbus")) return modbusTask(argc, argv);
  if (argv[0] == F("coap")) return coapTask(argc, argv);
  if (argv[0] == F("can")) return canTask(argc, argv);
  return nullptr;
}
#endif
