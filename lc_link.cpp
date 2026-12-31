// lc_link.cpp : uart, espnow, ws and usb: links to other boards, programs and computers
#include "lc_link.h"
#if LC_WITH_LINK || LC_WITH_BLE
String linkJoin(int from, int argc, String* argv) {
  String t;
  for (int i = from; i < argc; i++) { if (i > from) t += ' '; t += argv[i]; }
  return t;
}
// \n \r \t \0 \\ \xHH in text given on the command line
String linkUnescape(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c != '\\' || i + 1 >= s.length()) { o += c; continue; }
    c = s[++i];
    if (c == 'n') o += '\n';
    else if (c == 'r') o += '\r';
    else if (c == 't') o += '\t';
    else if (c == '0') o += '\0';
    else if (c == 'x' && i + 2 < s.length() && isxdigit(s[i + 1]) && isxdigit(s[i + 2])) {
      o += (char)strtol(s.substring(i + 1, i + 3).c_str(), nullptr, 16);
      i += 2;
    } else o += c;
  }
  return o;
}
String linkConf(const String& conf, const char* key) {
  String k = String(key) + '=';
  int st = 0;
  while (st < (int)conf.length()) {
    int e = conf.indexOf('\n', st);
    if (e < 0) e = conf.length();
    String l = conf.substring(st, e);
    l.trim();
    if (l.startsWith(k)) return l.substring(k.length());
    st = e + 1;
  }
  return String();
}
#endif

#if LC_WITH_LINK
#include "lc_cmds.h"
#include "lc_job.h"
#include "lc_hw.h"
#include "lc_net.h"
#include "lc_crypto.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <deque>

// ================================================================ UART
static const char UART_CONF[] = "/etc/uart.conf";       // one line per port: 1 17 18 115200 8N1
static const char UARTD_CONF[] = "/etc/uartd.conf";     // port=3001: TCP port of UART 1, the next one is UART 2
static bool uartUp[3];
static struct { int tx, rx; uint32_t baud; String fmt; int de; } uartCfg[3];

static HardwareSerial& uartPort(int u) { return u == 2 ? Serial2 : Serial1; }
static bool uartFormat(const String& f, uint32_t& cfg) {
  if (f.length() != 3 || f[0] < '5' || f[0] > '8' || (f[2] != '1' && f[2] != '2')) return false;
  static const uint32_t N[4][2] = {{SERIAL_5N1, SERIAL_5N2}, {SERIAL_6N1, SERIAL_6N2}, {SERIAL_7N1, SERIAL_7N2}, {SERIAL_8N1, SERIAL_8N2}};
  static const uint32_t E[4][2] = {{SERIAL_5E1, SERIAL_5E2}, {SERIAL_6E1, SERIAL_6E2}, {SERIAL_7E1, SERIAL_7E2}, {SERIAL_8E1, SERIAL_8E2}};
  static const uint32_t O[4][2] = {{SERIAL_5O1, SERIAL_5O2}, {SERIAL_6O1, SERIAL_6O2}, {SERIAL_7O1, SERIAL_7O2}, {SERIAL_8O1, SERIAL_8O2}};
  int b = f[0] - '5', s = f[2] - '1';
  switch (toupper(f[1])) {
    case 'N': cfg = N[b][s]; return true;
    case 'E': cfg = E[b][s]; return true;
    case 'O': cfg = O[b][s]; return true;
  }
  return false;
}
bool uartOpen(int u, int tx, int rx, uint32_t baud, const String& fmt, String& err, int de) {
  uint32_t cfg;
  if (u != 1 && u != 2) { err = F("the port is 1 or 2 (0 is the console)"); return false; }
  if (tx < 0 || rx < 0 || tx == rx) { err = F("bad TX / RX pins"); return false; }
  if (baud < 300 || baud > 5000000) { err = F("bad speed"); return false; }
  if (!uartFormat(fmt, cfg)) { err = F("bad format (8N1, 8E1, 7O2...)"); return false; }
  HardwareSerial& p = uartPort(u);
  if (uartUp[u]) p.end();
  p.setRxBufferSize(4096);
  p.begin(baud, cfg, rx, tx);
  if (de >= 0 && (!p.setPins(-1, -1, -1, de) || !p.setMode(UART_MODE_RS485_HALF_DUPLEX))) { p.end(); uartUp[u] = false; err = F("bad RS-485 enable pin"); return false; }
  uartUp[u] = true;
  uartCfg[u] = {tx, rx, baud, fmt, de};
  return true;
}
bool uartReady(int u) {
  if (u != 1 && u != 2) return false;
  if (uartUp[u]) return true;
  String c = fsReadFile(UART_CONF);
  int st = 0;
  while (st < (int)c.length()) {
    int e = c.indexOf('\n', st);
    if (e < 0) e = c.length();
    int n, tx, rx, de = -1; unsigned baud; char fmt[8];
    if (sscanf(c.substring(st, e).c_str(), "%d %d %d %u %7s %d", &n, &tx, &rx, &baud, fmt, &de) >= 5 && n == u) {
      String err;
      return uartOpen(u, tx, rx, baud, fmt, err, de);
    }
    st = e + 1;
  }
  return false;
}
static void uartSave(int closed = 0) {
  String c;
  for (int u = 1; u <= 2; u++)
    if (u != closed && uartReady(u)) c += String(u) + ' ' + uartCfg[u].tx + ' ' + uartCfg[u].rx + ' ' + uartCfg[u].baud + ' ' + uartCfg[u].fmt + ' ' + uartCfg[u].de + '\n';
  fsWriteFile(UART_CONF, c);
}
void uartClose(int u) {
  if ((u != 1 && u != 2) || !uartUp[u]) return;
  uartPort(u).end();
  uartUp[u] = false;
}
size_t uartWrite(int u, const String& d) { return uartReady(u) ? uartPort(u).write((const uint8_t*)d.c_str(), d.length()) : 0; }
int uartAny(int u) { return uartReady(u) ? uartPort(u).available() : 0; }
String uartRead(int u, int n) {
  String s;
  if (!uartReady(u)) return s;
  HardwareSerial& p = uartPort(u);
  while (n-- > 0 && p.available()) s += (char)p.read();
  return s;
}

static void hexOut(Print& out, const String& d) {
  for (unsigned i = 0; i < d.length(); i++) out.printf_P(PSTR("%02x%c"), (uint8_t)d[i], (i & 15) == 15 || i + 1 == d.length() ? '\n' : ' ');
}
// uart recv: until the time is over; uart cmd: also ends when the other side has been quiet for 300 ms
class UartRecvTask : public StepCmd {
 public:
  int u;
  uint32_t end, quietMs = 0, last = 0;
  bool hex = false, any = false;
  String first;
  UartRecvTask(int port, float sec) : u(port) { end = millis() + (uint32_t)(sec * 1000); }
  int step(Print& out, uint32_t& waitMs) override {
    if (first.length()) { uartRead(u, 4096); uartWrite(u, first); first = String(); }
    String d = uartRead(u, 512);
    if (d.length()) {
      any = true;
      last = millis();
      if (hex) hexOut(out, d); else { d.replace("\r\n", "\n"); out.print(d); }
      out.flush();
      waitMs = 0;
      return -1;
    }
    if ((int32_t)(millis() - end) >= 0 || (quietMs && any && millis() - last > quietMs)) return any ? 0 : 1;
    waitMs = 10;
    return -1;
  }
};
static UartRecvTask* uartTask(int argc, String* argv) {
  int u = 1, i = 1;
  if (argc > 2 && argv[1] == F("-u")) { u = argv[2].toInt(); i = 3; }
  if (argc <= i || (argv[i] != F("recv") && argv[i] != F("cmd")) || !uartReady(u)) return nullptr;
  bool cmd = argv[i] == F("cmd");
  if (cmd && argc <= i + 1) return nullptr;
  UartRecvTask* t = new UartRecvTask(u, 5);
  if (cmd) { t->first = linkUnescape(linkJoin(i + 1, argc, argv)) + "\r\n"; t->quietMs = 300; return t; }
  for (int k = i + 1; k < argc; k++) {
    if (argv[k] == F("-x")) t->hex = true;
    else t->end = millis() + (uint32_t)(argv[k].toFloat() * 1000);
  }
  return t;
}

int cmd_uart(ARGS) {
  int u = 1, i = 1;
  if (argc > 2 && argv[1] == F("-u")) { u = argv[2].toInt(); i = 3; }
  String sub = argc > i ? argv[i] : String("status"), err;
  if (sub == F("status")) {
    for (int k = 1; k <= 2; k++) {
      if (!uartReady(k)) { out.printf_P(PSTR("uart %d: closed\n"), k); continue; }
      out.printf_P(PSTR("uart %d: TX=%d RX=%d %u %s%s, %d bytes waiting\n"), k, uartCfg[k].tx, uartCfg[k].rx, uartCfg[k].baud,
                   uartCfg[k].fmt.c_str(), uartCfg[k].de < 0 ? "" : (String(" RS-485 DE=") + uartCfg[k].de).c_str(), uartAny(k));
    }
    out.println(serviceRunning("uartd") ? F("bridge: on (service uartd)") : F("bridge: off"));
    return 0;
  }
  if (sub == F("open") && argc > i + 2) {
    if (!uartOpen(u, hwPin(argv[i + 1]), hwPin(argv[i + 2]), argc > i + 3 ? argv[i + 3].toInt() : 115200,
                  argc > i + 4 ? argv[i + 4] : String("8N1"), err, argc > i + 5 ? hwPin(argv[i + 5]) : -1)) { out.println(String(F("uart: ")) + err); return 1; }
    uartSave();
    return 0;
  }
  if (sub == F("bridge") && argc > i + 1) {
    if (!needRoot(s, out, "uart")) return 1;
    serviceStop("uartd");
    if (argv[i + 1] == F("off")) { fsRemove(UARTD_CONF); return 0; }
    int port = argc > i + 2 ? argv[i + 2].toInt() : 3001;
    if (argv[i + 1] != F("on") || port < 1 || port > 65534) { out.println(F("usage: uart bridge on [tcp-port] | off")); return 1; }
    fsWriteFile(UARTD_CONF, String(F("port=")) + port + '\n');
    serviceStart("uartd");
    out.printf_P(PSTR("tcp %d = uart 1, tcp %d = uart 2. There is no password: use it on a network you trust\n"), port, port + 1);
    return 0;
  }
  if (sub == F("close")) { if (uartReady(u)) { uartSave(u); uartClose(u); } return 0; }
  if (sub == F("send") || sub == F("write") || sub == F("recv") || sub == F("cmd")) {
    if (!uartReady(u)) { out.println(F("uart: not open yet (uart open TX RX [speed])")); return 1; }
    if (sub == F("recv") || sub == F("cmd")) {
      StepCmd* t = uartTask(argc, argv);
      if (t) return stepCmdRun(t, out);
    } else {
      String d = argc > i + 1 ? linkUnescape(linkJoin(i + 1, argc, argv)) : in ? *in : String();
      if (sub == F("send") && !d.endsWith("\n")) d += "\r\n";
      uartWrite(u, d);
      return 0;
    }
  }
  out.println(F("usage: uart [-u 1|2] open TX RX [speed] [8N1] [RS485-DE-pin] | send text | write raw\\x00 | recv [seconds] [-x]\n"
                "       uart [-u 1|2] cmd text (send a line, print the answer) | close | status | bridge on [port] | off"));
  return 1;
}

// uartd: raw TCP <-> UART, one client per port
static WiFiServer* bridgeSrv[2];
static WiFiClient bridgeCl[2];
void uartdStart() {
  int port = linkConf(fsReadFile(UARTD_CONF), "port").toInt();
  if (port < 1 || port > 65534) port = 3001;
  for (int k = 0; k < 2; k++) {
    if (!bridgeSrv[k]) bridgeSrv[k] = new WiFiServer(port + k);
    bridgeSrv[k]->begin(port + k);
    bridgeSrv[k]->setNoDelay(true);
  }
}
void uartdStop() {
  for (int k = 0; k < 2; k++) {
    bridgeCl[k].stop();
    if (bridgeSrv[k]) { bridgeSrv[k]->end(); delete bridgeSrv[k]; bridgeSrv[k] = nullptr; }
  }
}
void uartdTick() {
  for (int k = 0; k < 2; k++) {
    if (bridgeSrv[k]->hasClient()) {
      WiFiClient c = bridgeSrv[k]->accept();
      if (bridgeCl[k].connected() || !uartReady(k + 1)) c.stop();
      else bridgeCl[k] = c;
    }
    if (!bridgeCl[k].connected()) continue;
    uint8_t b[256];
    HardwareSerial& p = uartPort(k + 1);
    if (!uartReady(k + 1)) { bridgeCl[k].stop(); continue; }
    int n = bridgeCl[k].available();
    if (n > 0 && (n = bridgeCl[k].read(b, min<int>(min<int>(n, sizeof b), p.availableForWrite()))) > 0) p.write(b, n);
    n = 0;
    while (n < (int)sizeof b && p.available()) b[n++] = p.read();
    if (n) bridgeCl[k].write(b, n);
  }
}
bool uartdWanted() { return LittleFS.exists(UARTD_CONF); }

// ================================================================ ESP-NOW
struct NowMsg { uint8_t mac[6]; int8_t rssi; uint8_t len; uint8_t data[250]; };
static QueueHandle_t nowQ;
static bool nowUp = false;
static const uint8_t NOW_ALL[6] = {255, 255, 255, 255, 255, 255};

static void nowRecvCb(const esp_now_recv_info_t* i, const uint8_t* d, int n) {   // runs in the WiFi task
  if (n < 0 || n > 250) return;
  NowMsg m;
  memcpy(m.mac, i->src_addr, 6);
  m.rssi = i->rx_ctrl ? i->rx_ctrl->rssi : 0;
  m.len = n;
  memcpy(m.data, d, n);
  xQueueSend(nowQ, &m, 0);
}
static bool parseMac(const String& s, uint8_t* m) {
  if (s == F("all")) { memcpy(m, NOW_ALL, 6); return true; }
  unsigned v[6];
  char end;
  if (sscanf(s.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c", v, v + 1, v + 2, v + 3, v + 4, v + 5, &end) != 6 &&
      sscanf(s.c_str(), "%2x-%2x-%2x-%2x-%2x-%2x%c", v, v + 1, v + 2, v + 3, v + 4, v + 5, &end) != 6) return false;
  for (int i = 0; i < 6; i++) m[i] = v[i];
  return true;
}
static String macStr(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof b, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
  return b;
}
bool espnowOn(int channel, String& err) {
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  if (channel) {
    if (channel < 1 || channel > 13) { err = F("the channel is 1-13"); return false; }
    if (WiFi.status() == WL_CONNECTED && WiFi.channel() != channel) {
      err = String(F("WiFi is connected on channel ")) + WiFi.channel() + F(", ESP-NOW has to use that one");
      return false;
    }
    if (WiFi.status() != WL_CONNECTED && esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) != ESP_OK) { err = F("cannot change the channel"); return false; }
  }
  if (nowUp) return true;
  if (!nowQ) nowQ = xQueueCreate(16, sizeof(NowMsg));
  if (!nowQ || esp_now_init() != ESP_OK) { err = F("ESP-NOW did not start"); return false; }
  esp_now_register_recv_cb(nowRecvCb);
  nowUp = true;
  return true;
}
void espnowOff() {
  if (!nowUp) return;
  esp_now_unregister_recv_cb();
  esp_now_deinit();
  nowUp = false;
}
bool espnowPeer(const String& mac, const String& pass, String& err) {
  uint8_t m[6];
  if (!parseMac(mac, m)) { err = F("bad address (aa:bb:cc:dd:ee:ff, or all)"); return false; }
  if (!espnowOn(0, err)) return false;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, m, 6);
  p.channel = 0;  // whatever the radio is on
  p.ifidx = (WiFi.getMode() & WIFI_STA) ? WIFI_IF_STA : WIFI_IF_AP;
  if (pass.length()) {
    if (!memcmp(m, NOW_ALL, 6)) { err = F("broadcasts cannot be encrypted"); return false; }
    uint8_t h[32];
    br_sha256_context c;
    br_sha256_init(&c);
    br_sha256_update(&c, pass.c_str(), pass.length());
    br_sha256_out(&c, h);
    memcpy(p.lmk, h, 16);
    p.encrypt = true;
  }
  esp_err_t e = esp_now_is_peer_exist(m) ? esp_now_mod_peer(&p) : esp_now_add_peer(&p);
  if (e != ESP_OK) { err = String(F("cannot add the peer: ")) + esp_err_to_name(e); return false; }
  return true;
}
bool espnowSend(const String& mac, const String& data, String& err) {
  uint8_t m[6];
  if (!parseMac(mac, m)) { err = F("bad address (aa:bb:cc:dd:ee:ff, or all)"); return false; }
  if (!data.length() || data.length() > 250) { err = F("a message is 1-250 bytes"); return false; }
  if (!espnowOn(0, err)) return false;
  if (!esp_now_is_peer_exist(m) && !espnowPeer(mac, String(), err)) return false;
  esp_err_t e = esp_now_send(m, (const uint8_t*)data.c_str(), data.length());
  if (e != ESP_OK) { err = esp_err_to_name(e); return false; }
  return true;
}
bool espnowRecv(String& mac, String& data, int& rssi) {
  NowMsg m;
  if (!nowQ || xQueueReceive(nowQ, &m, 0) != pdTRUE) return false;
  mac = macStr(m.mac);
  rssi = m.rssi;
  data = String();
  data.concat((const char*)m.data, m.len);
  return true;
}
class NowRecvTask : public StepCmd {
 public:
  uint32_t end;
  bool forever, any = false;
  explicit NowRecvTask(float sec) : end(millis() + (uint32_t)(sec * 1000)), forever(sec <= 0) {}
  int step(Print& out, uint32_t& waitMs) override {
    String m, d;
    int rssi;
    while (espnowRecv(m, d, rssi)) { any = true; out.printf_P(PSTR("%s %d "), m.c_str(), rssi); out.println(d); out.flush(); }
    if (!forever && (int32_t)(millis() - end) >= 0) return any ? 0 : 1;
    waitMs = 20;
    return -1;
  }
};
static NowRecvTask* nowTask(int argc, String* argv) {
  String err;
  if (argc < 2 || argv[1] != F("recv") || !espnowOn(0, err)) return nullptr;
  return new NowRecvTask(argc > 2 ? argv[2].toFloat() : 0);
}
int cmd_espnow(ARGS) {
  (void)s;
  String sub = argc > 1 ? argv[1] : String("status"), err;
  bool ok = true;
  if (sub == F("status")) {
    out.printf_P(PSTR("espnow: %s, my address %s, channel %d\n"), nowUp ? "on" : "off", WiFi.macAddress().c_str(), (int)WiFi.channel());
    esp_now_peer_info_t p;
    if (nowUp) for (bool head = true; esp_now_fetch_peer(head, &p) == ESP_OK; head = false)
      out.printf_P(PSTR("peer %s%s\n"), macStr(p.peer_addr).c_str(), p.encrypt ? " (encrypted)" : "");
    return 0;
  }
  if (sub == F("on")) ok = espnowOn(argc > 2 ? argv[2].toInt() : 0, err);
  else if (sub == F("off")) espnowOff();
  else if (sub == F("peer") && argc > 2) ok = espnowPeer(argv[2], argc > 3 ? argv[3] : String(), err);
  else if (sub == F("send") && (argc > 3 || (argc > 2 && in))) {
    String d = argc > 3 ? linkUnescape(linkJoin(3, argc, argv)) : *in;
    if (argc == 3) d.trim();
    ok = espnowSend(argv[2], d, err);
  } else if (sub == F("recv")) {
    StepCmd* t = nowTask(argc, argv);
    if (t) return stepCmdRun(t, out);
    err = F("ESP-NOW did not start");
    ok = false;
  } else {
    out.println(F("usage: espnow on [channel] | off | send MAC|all text | recv [seconds] | peer MAC [passphrase] | status"));
    return 1;
  }
  if (!ok) { out.println(String(F("espnow: ")) + err); return 1; }
  return 0;
}

// ================================================================ WebSocket
static const size_t WS_MAX = 32768;   // longest message
static String wsB64(const uint8_t* d, size_t n) {
  static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
    o += A[v >> 18];
    o += A[(v >> 12) & 63];
    o += i + 1 < n ? A[(v >> 6) & 63] : '=';
    o += i + 2 < n ? A[v & 63] : '=';
  }
  return o;
}
static String wsAcceptKey(const String& key) {
  String t = key + F("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
  uint8_t h[20];
  br_sha1_context c;
  br_sha1_init(&c);
  br_sha1_update(&c, t.c_str(), t.length());
  br_sha1_out(&c, h);
  return wsB64(h, 20);
}
// the value of a header in a block of "Name: value\r\n" lines (names in any case)
static String wsHeader(const String& head, const char* name) {
  String low = head, k = String("\r\n") + name + ':';
  low.toLowerCase();
  k.toLowerCase();
  int a = low.indexOf(k);
  if (a < 0) return String();
  a += k.length();
  int e = head.indexOf("\r\n", a);
  String v = head.substring(a, e < 0 ? head.length() : e);
  v.trim();
  return v;
}
bool WsConn::connect(const String& url, bool insecure, Print& log) {
  bool tls = url.startsWith(F("wss://"));
  if (!tls && !url.startsWith(F("ws://"))) { err = F("the address starts with ws:// or wss://"); return false; }
  int a = tls ? 6 : 5, sl = url.indexOf('/', a);
  String host = url.substring(a, sl < 0 ? url.length() : sl), path = sl < 0 ? String("/") : url.substring(sl), name = host;
  int port = tls ? 443 : 80, col = host.lastIndexOf(':');
  if (col > 0) { port = host.substring(col + 1).toInt(); name = host.substring(0, col); }
  if (!name.length() || port < 1 || port > 65535) { err = F("bad address"); return false; }
#if LC_WITH_TLS
  if (tls) {
    LcTls* t = netNewTls(name, insecure, log);
    if (!t) { err = F("no memory for TLS"); return false; }
    cl.reset(t);
  } else
#endif
  cl.reset(new WiFiClient);
  if (tls && !LC_WITH_TLS) { err = F("wss is not in this build"); return false; }
  client = true;
  if (!cl->connect(name.c_str(), port, 8000)) { cl.reset(); err = String(F("cannot connect to ")) + host; return false; }
  cl->setNoDelay(true);
  uint8_t k[16];
  esp_fill_random(k, 16);
  key = wsB64(k, 16);
  cl->print(String(F("GET ")) + path + F(" HTTP/1.1\r\nHost: ") + host + F("\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ") + key + F("\r\nUser-Agent: liftcate/" LC_VERSION "\r\n\r\n"));
  waiting = true;
  since = millis();
  return true;
}
int WsConn::handshake() {
  while (cl->available() && !rx.endsWith("\r\n\r\n") && rx.length() < 4096) rx += (char)cl->read();
  if (!rx.endsWith("\r\n\r\n") && rx.length() < 4096 && cl->connected() && millis() - since < 8000) return 0;
  if (rx.indexOf(F(" 101")) != 8 || wsHeader(rx, "Sec-WebSocket-Accept") != wsAcceptKey(key)) {
    int e = rx.indexOf('\r');
    err = rx.length() ? String(F("the server refused: ")) + rx.substring(0, e < 0 ? 60 : e) : String(F("no answer from the server"));
    cl->stop();
    cl.reset();
    return -1;
  }
  rx = String();
  waiting = false;
  for (auto& m : pending) write(m, 1);
  pending.clear();
  return 1;
}
bool WsConn::send(const String& d, uint8_t op) {
  if (!cl) return false;
  if (!waiting) return write(d, op);
  if (op != 1 || pending.size() >= 16) return false;
  pending.push_back(d);
  return true;
}
bool WsConn::write(const String& d, uint8_t op) {
  if (!cl || !cl->connected()) return false;
  uint8_t h[14];
  int n = 0;
  size_t len = d.length();
  h[n++] = 0x80 | op;
  uint8_t mbit = client ? 0x80 : 0;
  if (len < 126) h[n++] = mbit | len;
  else if (len < 65536) { h[n++] = mbit | 126; h[n++] = len >> 8; h[n++] = len; }
  else { h[n++] = mbit | 127; for (int i = 7; i >= 0; i--) h[n++] = i > 3 ? 0 : len >> (8 * i); }
  uint8_t mask[4];
  if (client) { esp_fill_random(mask, 4); memcpy(h + n, mask, 4); n += 4; }
  std::vector<uint8_t> b(h, h + n);
  b.insert(b.end(), d.c_str(), d.c_str() + len);
  if (client) for (size_t i = 0; i < len; i++) b[n + i] ^= mask[i & 3];
  return cl->write(b.data(), b.size()) == b.size();
}
void WsConn::close() {
  if (!cl) return;
  send(String("\x03\xe8", 2), 8);  // 1000: normal end
  cl->stop();
  cl.reset();
}
int WsConn::poll(String& msg) {
  if (!cl) return -1;
  if (waiting) { int h = handshake(); if (h <= 0) return h; }
  uint8_t b[256];
  int n;
  while (rx.length() < WS_MAX + 14 && (n = cl->available()) > 0) {
    n = cl->read(b, min<int>(n, sizeof b));
    if (n <= 0) break;
    rx.concat((const char*)b, n);
  }
  while (true) {
    const uint8_t* p = (const uint8_t*)rx.c_str();
    size_t have = rx.length();
    if (have < 2) break;
    size_t len = p[1] & 127, o = 2;
    if (len == 126) { if (have < 4) break; len = p[2] << 8 | p[3]; o = 4; }
    else if (len == 127) {
      if (have < 10) break;
      if (p[2] | p[3] | p[4] | p[5]) { close(); return -1; }
      len = (size_t)p[6] << 24 | p[7] << 16 | p[8] << 8 | p[9];
      o = 10;
    }
    bool masked = p[1] & 128;
    // RFC 6455: a client masks what it sends, a server does not
    if (len > WS_MAX || part.length() + len > WS_MAX || masked == client) { close(); return -1; }
    if (masked) o += 4;
    if (have < o + len) break;
    uint8_t op = p[0] & 15;
    bool fin = p[0] & 128;
    String d;
    d.concat((const char*)p + o, len);
    if (masked) for (size_t i = 0; i < len; i++) d.setCharAt(i, d[i] ^ p[o - 4 + (i & 3)]);
    rx.remove(0, o + len);
    if (op == 8) { send(d.substring(0, 2), 8); cl->stop(); cl.reset(); return -1; }
    if (op == 9) { send(d, 10); continue; }
    if (op == 10) continue;
    if (op > 2) { close(); return -1; }
    part += d;
    if (!fin) continue;
    msg = part;
    part = String();
    return 1;
  }
  if (!cl->connected() && !cl->available()) { cl.reset(); return -1; }
  return 0;
}

// wsd: a WebSocket server. Every message a client sends is queued for `ws recv` / Python;
// `ws send` goes to all clients. /etc/wsd.conf: port=81, key=secret (clients add ?key=secret)
static const char WSD_CONF[] = "/etc/wsd.conf";
static const int WS_CLIENTS = 6;
struct WsSlot { WsConn ws; bool open = false; String head; uint32_t since = 0, id = 0; };
static WsSlot* wsSlots;
static WiFiServer* wsSrv;
static uint32_t wsIds = 0;
static String wsKey;
static std::deque<std::pair<int, String>> wsQueue;

void wsdStart() {
  String c = fsReadFile(WSD_CONF);
  int port = linkConf(c, "port").toInt();
  if (port < 1 || port > 65535) port = 81;
  wsKey = linkConf(c, "key");
  wsSlots = new WsSlot[WS_CLIENTS];
  wsSrv = new WiFiServer(port);
  wsSrv->begin(port);
  wsSrv->setNoDelay(true);
}
void wsdStop() {
  if (!wsSrv) return;
  for (int i = 0; i < WS_CLIENTS; i++) if (wsSlots[i].ws.cl) wsSlots[i].ws.close();
  delete[] wsSlots;
  wsSlots = nullptr;
  wsSrv->end();
  delete wsSrv;
  wsSrv = nullptr;
}
static void wsHandshake(WsSlot& c) {
  WiFiClient& k = *c.ws.cl;
  while (k.available() && !c.head.endsWith("\r\n\r\n") && c.head.length() < 2048) c.head += (char)k.read();
  if (!c.head.endsWith("\r\n\r\n")) {
    if (!k.connected() || c.head.length() >= 2048 || millis() - c.since > 5000) { k.stop(); c.ws.cl.reset(); }
    return;
  }
  String key = wsHeader(c.head, "Sec-WebSocket-Key"), path = c.head.substring(4, c.head.indexOf(' ', 4)), up = wsHeader(c.head, "Upgrade");
  up.toLowerCase();
  const char* bad = nullptr;
  if (!c.head.startsWith(F("GET ")) || !key.length() || up != F("websocket")) bad = "400 Bad Request";
  else if (wsKey.length()) {
    String q = path.substring(path.indexOf('?') + 1) + '&', want = String(F("key=")) + wsKey + '&';
    if (path.indexOf('?') < 0 || !(q.startsWith(want) || q.indexOf('&' + want) >= 0)) bad = "403 Forbidden";
  }
  if (bad) {
    k.print(String(F("HTTP/1.1 ")) + bad + F("\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"));
    k.stop();
    c.ws.cl.reset();
    return;
  }
  k.print(String(F("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ")) +
          wsAcceptKey(key) + F("\r\n\r\n"));
  c.head = String();
  c.open = true;
}
void wsdTick() {
  if (wsSrv->hasClient()) {
    WiFiClient c = wsSrv->accept();
    int i = 0;
    while (i < WS_CLIENTS && wsSlots[i].ws.cl) i++;
    if (i == WS_CLIENTS) c.stop();
    else { wsSlots[i] = WsSlot(); wsSlots[i].ws.accept(c); wsSlots[i].since = millis(); wsSlots[i].id = ++wsIds; }
  }
  for (int i = 0; i < WS_CLIENTS; i++) {
    WsSlot& c = wsSlots[i];
    if (!c.ws.cl) continue;
    if (!c.open) { wsHandshake(c); continue; }
    String m;
    if (c.ws.poll(m) == 1) {
      if (wsQueue.size() >= 32) wsQueue.pop_front();
      wsQueue.push_back({(int)c.id, m});
    }
  }
}
int wsClients() {
  int n = 0;
  for (int i = 0; wsSlots && i < WS_CLIENTS; i++) n += wsSlots[i].ws.cl && wsSlots[i].open;
  return n;
}
int wsBroadcast(const String& d) {
  int n = 0;
  for (int i = 0; wsSlots && i < WS_CLIENTS; i++) if (wsSlots[i].ws.cl && wsSlots[i].open) n += wsSlots[i].ws.send(d);
  return n;
}
bool wsNext(int& id, String& m) {
  if (wsQueue.empty()) return false;
  id = wsQueue.front().first;
  m = wsQueue.front().second;
  wsQueue.pop_front();
  return true;
}
bool wsdWanted() { return LittleFS.exists(WSD_CONF); }

class WsRecvTask : public StepCmd {     // ws recv: messages that arrived at wsd
 public:
  uint32_t end;
  bool forever, any = false;
  explicit WsRecvTask(float sec) : end(millis() + (uint32_t)(sec * 1000)), forever(sec <= 0) {}
  int step(Print& out, uint32_t& waitMs) override {
    int id;
    String m;
    while (wsNext(id, m)) { any = true; out.printf_P(PSTR("#%d "), id); out.println(m); out.flush(); }
    if (!forever && (int32_t)(millis() - end) >= 0) return any ? 0 : 1;
    waitMs = 20;
    return -1;
  }
};
class WsClientTask : public StepCmd {   // ws connect URL
 public:
  String url, text;
  bool insecure = false, up = false;
  int left = 0;
  float sec = 0;
  uint32_t end = 0;
  WsConn ws;
  ~WsClientTask() { ws.close(); }
  int step(Print& out, uint32_t& waitMs) override {
    if (!up) {
      if (!ws.connect(url, insecure, out)) { out.println(String(F("ws: ")) + ws.err); return 1; }
      up = true;
      end = millis() + (uint32_t)(sec * 1000);
      if (text.length()) ws.send(text);
    }
    String m;
    int r;
    while ((r = ws.poll(m)) == 1) {
      out.println(m);
      out.flush();
      if (left && !--left) return 0;
    }
    if (r < 0) { out.println(String(F("ws: ")) + (ws.err.length() ? ws.err : String(F("closed by the server")))); return 1; }
    if (sec > 0 && (int32_t)(millis() - end) >= 0) return left ? 1 : 0;
    waitMs = 20;
    return -1;
  }
};
static StepCmd* wsTask(int argc, String* argv) {
  if (argc > 1 && argv[1] == F("recv")) return new WsRecvTask(argc > 2 ? argv[2].toFloat() : 0);
  if (argc < 3 || argv[1] != F("connect")) return nullptr;
  WsClientTask* t = new WsClientTask;
  for (int i = 2; i < argc; i++) {
    if (argv[i] == F("-m") && i + 1 < argc) t->text = argv[++i];
    else if (argv[i] == F("-n") && i + 1 < argc) t->left = argv[++i].toInt();
    else if (argv[i] == F("-t") && i + 1 < argc) t->sec = argv[++i].toFloat();
    else if (argv[i] == F("-k")) t->insecure = true;
    else t->url = argv[i];
  }
  return t;
}
int cmd_ws(ARGS) {
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == F("status")) {
    if (serviceRunning("wsd")) out.printf_P(PSTR("wsd is running, %d clients, %u messages waiting%s\n"), wsClients(), (unsigned)wsQueue.size(), wsKey.length() ? ", key needed" : "");
    else out.println(F("wsd is stopped (ws serve on)"));
    return 0;
  }
  if (sub == F("serve") && argc > 2) {
    if (!needRoot(s, out, "ws")) return 1;
    serviceStop("wsd");
    if (argv[2] == F("off")) { fsRemove(WSD_CONF); return 0; }
    int port = argc > 3 ? argv[3].toInt() : 81;
    if (argv[2] != F("on") || port < 1 || port > 65535) { out.println(F("usage: ws serve on [port] [key] | off")); return 1; }
    fsWriteFile(WSD_CONF, String(F("port=")) + port + F("\nkey=") + (argc > 4 ? argv[4] : String()) + '\n');
    serviceStart("wsd");
    out.printf_P(PSTR("ws://%s:%d/%s\n"), WiFi.localIP().toString().c_str(), port, argc > 4 ? "?key=..." : "   (no key: anybody on the network can connect)");
    return 0;
  }
  if (sub == F("send") && (argc > 2 || in)) {
    String d = argc > 2 ? linkJoin(2, argc, argv) : *in;
    if (argc == 2) d.trim();
    if (!serviceRunning("wsd")) { out.println(F("ws: the server is stopped (ws serve on)")); return 1; }
    out.printf_P(PSTR("sent to %d clients\n"), wsBroadcast(d));
    return 0;
  }
  StepCmd* t = wsTask(argc, argv);
  if (t) return stepCmdRun(t, out);
  out.println(F("usage: ws connect ws://host/path [-m text] [-n messages] [-t seconds] [-k]\n"
                "       ws serve on [port] [key] | off;  ws send text (to every client);  ws recv [seconds];  ws status"));
  return 1;
}

// ================================================================ USB keyboard and mouse
#if LC_WITH_USB
#include <USB.h>
#include <USBHIDKeyboard.h>
#include <USBHIDMouse.h>
#include <USBHIDConsumerControl.h>
#include <tusb.h>
static USBHIDKeyboard usbKbd;
static USBHIDMouse usbMs;
static USBHIDConsumerControl usbCc;
static bool usbUp = false;
static void usbStart() {
  if (usbUp) return;
  usbKbd.begin();
  usbMs.begin();
  usbCc.begin();
  USB.manufacturerName("liftcate");
  USB.productName("liftcate keyboard and mouse");
  USB.begin();
  usbUp = true;
}
bool usbReady(String& err) {
  usbStart();
  if (tud_mounted()) return true;
  err = F("no computer on the native USB port (GPIO19/20), or it is still detecting the keyboard");
  return false;
}
void usbTypeChar(char c) { if (c != '\r') usbKbd.write((uint8_t)c); }
bool usbKey(const String& combo, String& err) {
  static const struct { const char* n; uint8_t k; } K[] = {
    {"CTRL", KEY_LEFT_CTRL}, {"SHIFT", KEY_LEFT_SHIFT}, {"ALT", KEY_LEFT_ALT}, {"GUI", KEY_LEFT_GUI}, {"WIN", KEY_LEFT_GUI}, {"CMD", KEY_LEFT_GUI},
    {"RCTRL", KEY_RIGHT_CTRL}, {"RSHIFT", KEY_RIGHT_SHIFT}, {"ALTGR", KEY_RIGHT_ALT}, {"ENTER", KEY_RETURN}, {"RETURN", KEY_RETURN}, {"ESC", KEY_ESC},
    {"TAB", KEY_TAB}, {"SPACE", KEY_SPACE}, {"BACKSPACE", KEY_BACKSPACE}, {"DEL", KEY_DELETE}, {"DELETE", KEY_DELETE}, {"INSERT", KEY_INSERT},
    {"HOME", KEY_HOME}, {"END", KEY_END}, {"PAGEUP", KEY_PAGE_UP}, {"PAGEDOWN", KEY_PAGE_DOWN}, {"UP", KEY_UP_ARROW}, {"DOWN", KEY_DOWN_ARROW},
    {"LEFT", KEY_LEFT_ARROW}, {"RIGHT", KEY_RIGHT_ARROW}, {"CAPSLOCK", KEY_CAPS_LOCK}, {"PRINTSCREEN", KEY_PRINT_SCREEN}, {"MENU", KEY_MENU}};
  std::vector<uint8_t> ks;
  String rest = combo;
  while (rest.length()) {
    int p = rest.length() == 1 ? -1 : rest.indexOf('+', 1);
    String w = p < 0 ? rest : rest.substring(0, p), up = w;
    rest = p < 0 ? String() : rest.substring(p + 1);
    up.toUpperCase();
    int k = -1;
    if (w.length() == 1) k = (uint8_t)w[0];
    for (auto& e : K) if (k < 0 && up == e.n) k = e.k;
    int f = up[0] == 'F' && up.length() > 1 ? up.substring(1).toInt() : 0;
    if (k < 0 && f >= 1 && f <= 12) k = KEY_F1 + f - 1;
    if (k < 0) { err = String(F("unknown key ")) + w; return false; }
    ks.push_back(k);
  }
  if (ks.empty() || ks.size() > 6) { err = F("1 to 6 keys"); return false; }
  for (uint8_t k : ks) { usbKbd.press(k); delay(5); }
  delay(10);
  usbKbd.releaseAll();
  return true;
}
bool usbMouse(int dx, int dy, int wheel) {
  do {
    int x = constrain(dx, -127, 127), y = constrain(dy, -127, 127), w = constrain(wheel, -127, 127);
    usbMs.move(x, y, w);
    dx -= x; dy -= y; wheel -= w;
    if (dx || dy || wheel) delay(8);
  } while (dx || dy || wheel);
  return true;
}
bool usbClick(const String& b) {
  uint8_t m = b == F("right") ? MOUSE_RIGHT : b == F("middle") ? MOUSE_MIDDLE : b == F("left") || !b.length() ? MOUSE_LEFT : 0;
  if (!m) return false;
  usbMs.press(m);
  delay(15);
  usbMs.release(m);
  return true;
}
bool usbMedia(const String& k) {
  uint16_t c = k == F("play") ? CONSUMER_CONTROL_PLAY_PAUSE : k == F("next") ? CONSUMER_CONTROL_SCAN_NEXT : k == F("prev") ? CONSUMER_CONTROL_SCAN_PREVIOUS
             : k == F("mute") ? CONSUMER_CONTROL_MUTE : k == F("volup") ? CONSUMER_CONTROL_VOLUME_INCREMENT : k == F("voldown") ? CONSUMER_CONTROL_VOLUME_DECREMENT : 0;
  if (!c) return false;
  usbCc.press(c);
  delay(10);
  usbCc.release();
  return true;
}
// usb type: a few keys per step; waits up to 5 s for the computer to see the keyboard first
class UsbTypeTask : public StepCmd {
 public:
  String text;
  unsigned pos = 0;
  uint32_t t0 = millis();
  bool ready = false;
  int step(Print& out, uint32_t& waitMs) override {
    String err;
    if (!ready) {
      if (!usbReady(err)) {
        if (millis() - t0 > 5000) { out.println(String(F("usb: ")) + err); return 1; }
        waitMs = 100;
        return -1;
      }
      ready = true;
    }
    if (!tud_mounted()) { out.println(F("usb: unplugged")); return 1; }
    for (int i = 0; i < 4 && pos < text.length(); i++) usbTypeChar(text[pos++]);
    waitMs = 2;
    return pos < text.length() ? -1 : 0;
  }
};
int cmd_usb(ARGS) {
  if (!needRoot(s, out, "usb")) return 1;
  String sub = argc > 1 ? argv[1] : String("status"), err;
  if (sub == F("on")) { usbStart(); return 0; }
  if (sub == F("status")) {
    out.println(!usbUp ? F("usb: off (usb on)") : tud_mounted() ? F("usb: keyboard and mouse connected to a computer") : F("usb: on, no computer yet"));
    return 0;
  }
  if (sub == F("type") && (argc > 2 || in)) {
    UsbTypeTask* t = new UsbTypeTask;
    t->text = argc > 2 ? linkUnescape(linkJoin(2, argc, argv)) : *in;
    for (unsigned i = 0; i < t->text.length(); i++)
      if ((uint8_t)t->text[i] > 126) { delete t; out.println(F("usb: only plain ASCII can be typed (US keyboard layout)")); return 1; }
    return stepCmdRun(t, out);
  }
  bool ok = false;
  if ((sub == F("key") || sub == F("move") || sub == F("scroll") || sub == F("click") || sub == F("media")) && !usbReady(err)) {
    uint32_t t0 = millis();
    while (!tud_mounted() && millis() - t0 < 3000 && lcSleep(50)) {}
    if (!tud_mounted()) { out.println(String(F("usb: ")) + err); return 1; }
  }
  if (sub == F("key") && argc > 2) {
    ok = true;
    for (int i = 2; i < argc && ok; i++) ok = usbKey(argv[i], err);
    if (!ok) { out.println(String(F("usb: ")) + err); return 1; }
  } else if (sub == F("move") && argc > 3) ok = usbMouse(argv[2].toInt(), argv[3].toInt(), 0);
  else if (sub == F("scroll") && argc > 2) ok = usbMouse(0, 0, argv[2].toInt());
  else if (sub == F("click")) ok = usbClick(argc > 2 ? argv[2] : String());
  else if (sub == F("media") && argc > 2) ok = usbMedia(argv[2]);
  if (ok) return 0;
  out.println(F("usage: usb on | type text\\n | key CTRL+ALT+DEL [key...] | move DX DY | click [left|right|middle] | scroll N\n"
                "       usb media play|next|prev|mute|volup|voldown | status      (native USB port, US keyboard layout)"));
  return 1;
}
#endif

StepCmd* linkStepNew(int argc, String* argv) {
  if (argv[0] == F("uart")) return uartTask(argc, argv);
  if (argv[0] == F("espnow")) return nowTask(argc, argv);
  if (argv[0] == F("ws")) return wsTask(argc, argv);
  return nullptr;
}
#endif
