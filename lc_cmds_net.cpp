// lc_cmds_net.cpp : network, OTA and hardware commands
#include "lc_cmds.h"
#include "lc_net.h"
#ifdef LC_ESP8266
#include "lc_wifi.h"
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#else
#include <WiFi.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#define ESPhttpUpdate httpUpdate
#endif
#include <StreamString.h>
#include "lc_job.h"
#include "lc_mqtt.h"
#include "lc_link.h"
#include "lc_engine.h"
StepCmd* devStepNew(int argc, String* argv);  // lc_cmds_dev.cpp
// ping sends real ICMP echo requests: lwIP raw API on ESP8266 / Pico, a raw socket on ESP32.
// The emulator (and `ping -p PORT`) times a TCP connect instead
#ifndef LC_WITH_ICMP
#define LC_WITH_ICMP 1
#endif
#if !LC_WITH_ICMP || defined(HOST_MOCK)
#elif defined(LC_ESP8266) || defined(LC_RP2040)
#define LC_PING_RAW 1
#include <lwip/raw.h>
#include <lwip/icmp.h>
#include <lwip/inet_chksum.h>
#include <lwip/dns.h>
#elif defined(LC_ESP32)
#define LC_PING_SOCK 1
#include <lwip/sockets.h>
#include <lwip/icmp.h>
#include <lwip/inet_chksum.h>
#endif

static const char* encName(uint8_t e) {
  switch (e) {
#if defined(LC_ESP32)
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/3";
#else
    case ENC_TYPE_NONE: return "open";
    case ENC_TYPE_WEP: return "WEP";
    case ENC_TYPE_TKIP: return "WPA";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "WPA/2";
#endif
    default: return "?";
  }
}

int cmd_ifconfig(ARGS) {
  out.printf_P(PSTR("wlan0: flags=<%s>  mtu 1500\n"), WiFi.status() == WL_CONNECTED ? "UP,RUNNING" : "DOWN");
  out.printf_P(PSTR("        inet %s  netmask %s  gateway %s\n"), WiFi.localIP().toString().c_str(),
               WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str());
  out.printf_P(PSTR("        ether %s  ssid \"%s\"  rssi %d dBm  ch %d\n"), WiFi.macAddress().c_str(),
               WiFi.SSID().c_str(), WiFi.RSSI(), WiFi.channel());
  out.printf_P(PSTR("        dns %s\n"), WiFi.dnsIP().toString().c_str());
  if (WiFi.getMode() & WIFI_AP) {
    out.printf_P(PSTR("ap0:   flags=<UP>  ssid \"%s\"\n"), netApName().c_str());
    out.printf_P(PSTR("        inet %s  stations %d  ether %s\n"), WiFi.softAPIP().toString().c_str(),
                 WiFi.softAPgetStationNum(), WiFi.softAPmacAddress().c_str());
  }
  out.println(F("lo:    inet 127.0.0.1"));
  return 0;
}

// wifi scan: start the scan, then look every 100 ms
class ScanTask : public StepCmd {
 public:
  bool started = false;
  int step(Print& out, uint32_t& waitMs) override {
    if (!started) {
      out.println(F("scanning..."));
      out.flush();
      WiFi.scanNetworks(true);
      started = true;
    }
    int n = WiFi.scanComplete();
    if (n < 0 && n != -2) { waitMs = 100; return -1; }
    out.println(F(" #  RSSI  CH  SEC    SSID"));
    for (int i = 0; i < n; i++)
      out.printf_P(PSTR("%2d  %4d  %2d  %-5s  %s\n"), i + 1, WiFi.RSSI(i), WiFi.channel(i),
                   encName(WiFi.encryptionType(i)), String(WiFi.SSID(i)).c_str());
    WiFi.scanDelete();
    return n < 0 ? 1 : 0;
  }
};

int cmd_wifi(ARGS) {
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == "scan") {
    return stepCmdRun(new ScanTask, out);
  }
  if (sub == "connect") {
    if (argc < 3) { out.println(F("usage: wifi connect <ssid> [password]   (quote names with spaces)")); return 1; }
    if (!needRoot(s, out, "wifi")) return 1;
    return netConnect(argv[2], argc > 3 ? argv[3] : String(), true, &out) ? 0 : 1;
  }
  if (sub == "forget") { if (!needRoot(s, out, "wifi")) return 1; netForget(); out.println(F("forgotten.")); return 0; }
  if (sub == "ap") { if (!needRoot(s, out, "wifi")) return 1; netStartAP(); return 0; }
  if (sub == "status") {
    if (WiFi.status() == WL_CONNECTED)
      out.printf_P(PSTR("connected to \"%s\", ip %s, rssi %d dBm\n"), WiFi.SSID().c_str(),
                   WiFi.localIP().toString().c_str(), WiFi.RSSI());
    else out.println(F("not connected"));
    if (WiFi.getMode() & WIFI_AP)
      out.printf_P(PSTR("access point \"%s\" at %s\n"), netApName().c_str(), WiFi.softAPIP().toString().c_str());
    return WiFi.status() == WL_CONNECTED ? 0 : 1;
  }
  out.println(F("usage: wifi scan | connect <ssid> [pass] | status | forget | ap"));
  return 1;
}

int cmd_nslookup(ARGS) {
  if (argc < 2) { out.println(F("usage: nslookup <host>")); return 1; }
  IPAddress ip;
  if (!WiFi.hostByName(argv[1].c_str(), ip)) { out.println(String(F("nslookup: can't resolve ")) + argv[1]); return 1; }
  out.println(String(F("Name:    ")) + argv[1]);
  out.println(String(F("Address: ")) + ip.toString());
  return 0;
}

// ---------------------------------------------------------------- ping (runs in steps)
#if LC_PING_RAW
// lwIP's DNS answers through a callback; the slots outlive a ping that is stopped mid-lookup
struct DnsSlot { uint8_t gen; volatile int8_t state; ip_addr_t addr; };
static DnsSlot dnsSlots[4];
static void dnsDone(const char*, const ip_addr_t* a, void* arg) {
  uintptr_t v = (uintptr_t)arg;
  DnsSlot& d = dnsSlots[v & 3];
  if (d.gen != (uint8_t)(v >> 2)) return;
  if (a) { d.addr = *a; d.state = 1; } else d.state = -1;
}
#endif

class PingTask : public StepCmd {
 public:
  String host;
  int count = 4, port = 0;  // port 0: ICMP
  uint16_t seq = 0, got = 0, id;
  uint32_t t0 = 0, nextAt = 0, minUs = 0xffffffff, maxUs = 0;
  uint64_t sumUs = 0;
  uint8_t phase = 0;  // 0 resolve, 1 resolving, 2 send, 3 wait for the reply
  IPAddress ip;
  volatile bool replied = false;
  volatile uint8_t ttl = 0;
#if LC_PING_RAW
  raw_pcb* pcb = nullptr;
  int8_t slot = -1;
#elif LC_PING_SOCK
  int fd = -1;
#endif
  PingTask() { id = (uint16_t)(micros() ^ 0x4c43); }
  ~PingTask() {
#if LC_PING_RAW
    if (pcb) raw_remove(pcb);
    if (slot >= 0) dnsSlots[slot].gen++;
#elif LC_PING_SOCK
    if (fd >= 0) close(fd);
#endif
  }
#if LC_PING_RAW
  static u8_t recvCb(void* arg, raw_pcb*, pbuf* p, const ip_addr_t*) {
    PingTask* t = (PingTask*)arg;
    const uint8_t* d = (const uint8_t*)p->payload;
    if (p->len < 20 + sizeof(icmp_echo_hdr)) return 0;
    unsigned hl = (d[0] & 15) * 4;
    if (p->len < hl + sizeof(icmp_echo_hdr)) return 0;
    const icmp_echo_hdr* e = (const icmp_echo_hdr*)(d + hl);
    if (ICMPH_TYPE(e) != ICMP_ER || e->id != t->id || e->seqno != lwip_htons(t->seq)) return 0;
    t->ttl = d[8];
    t->replied = true;
    pbuf_free(p);
    return 1;
  }
#endif
  // 1 resolved, 0 still waiting, -1 unknown host
  int resolve() {
    if (ip.fromString(host)) return 1;
#if LC_PING_RAW
    if (phase == 0) {
      for (int i = 0; i < 4 && slot < 0; i++) if (dnsSlots[i].state != 2) slot = i;
      if (slot < 0) slot = 0;
      DnsSlot& d = dnsSlots[slot];
      d.gen++;
      d.state = 2;  // in progress
      ip_addr_t a;
      err_t e = dns_gethostbyname(host.c_str(), &a, dnsDone, (void*)(uintptr_t)(slot | (d.gen << 2)));
      if (e == ERR_OK) { ip = IPAddress(&a); d.state = 0; slot = -1; return 1; }
      if (e != ERR_INPROGRESS) { d.state = 0; slot = -1; return -1; }
      t0 = millis();
      return 0;
    }
    DnsSlot& d = dnsSlots[slot];
    if (d.state == 2 && millis() - t0 < 8000) return 0;
    int r = d.state == 1 ? 1 : -1;
    if (r > 0) ip = IPAddress(&d.addr);
    d.gen++;
    d.state = 0;
    slot = -1;
    return r;
#else
    return WiFi.hostByName(host.c_str(), ip) ? 1 : -1;
#endif
  }
  bool open() {
    if (port) return true;
#if LC_PING_RAW
    pcb = raw_new(IP_PROTO_ICMP);
    if (!pcb) return false;
    raw_recv(pcb, recvCb, this);
    raw_bind(pcb, IP_ADDR_ANY);
    return true;
#elif LC_PING_SOCK
    fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (fd < 0) return false;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return true;
#else
    port = 80;  // emulator: TCP
    return true;
#endif
  }
  // ICMP: send one echo request. TCP: connect (this blocks up to 2 s) and report right away
  bool send() {
    seq++;
    replied = false;
    t0 = micros();
    if (port) {
      WiFiClient c;
      c.setTimeout(2000);
      replied = c.connect(ip, port);
      c.stop();
      return true;
    }
#if LC_PING_RAW || LC_PING_SOCK
    uint8_t pkt[sizeof(icmp_echo_hdr) + 32];
    icmp_echo_hdr* e = (icmp_echo_hdr*)pkt;
    ICMPH_TYPE_SET(e, ICMP_ECHO);
    ICMPH_CODE_SET(e, 0);
    e->chksum = 0;
    e->id = id;
    e->seqno = lwip_htons(seq);
    for (unsigned i = 0; i < 32; i++) pkt[sizeof(icmp_echo_hdr) + i] = 'a' + i % 23;
    e->chksum = inet_chksum(pkt, sizeof(pkt));
#if LC_PING_RAW
    pbuf* p = pbuf_alloc(PBUF_IP, sizeof(pkt), PBUF_RAM);
    if (!p) return false;
    memcpy(p->payload, pkt, sizeof(pkt));
    ip_addr_t a;
    IP_ADDR4(&a, ip[0], ip[1], ip[2], ip[3]);
    err_t r = raw_sendto(pcb, p, &a);
    pbuf_free(p);
    return r == ERR_OK;
#elif LC_PING_SOCK
    sockaddr_in to = {};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = (uint32_t)ip;
    return sendto(fd, pkt, sizeof(pkt), 0, (sockaddr*)&to, sizeof(to)) == (int)sizeof(pkt);
#endif
#else
    return false;
#endif
  }
  void poll() {
#if LC_PING_SOCK
    uint8_t b[96];
    int n;
    while (!replied && (n = recv(fd, b, sizeof(b), MSG_DONTWAIT)) > 0) {
      unsigned hl = (b[0] & 15) * 4;
      if (n < (int)(hl + sizeof(icmp_echo_hdr))) continue;
      icmp_echo_hdr* e = (icmp_echo_hdr*)(b + hl);
      if (ICMPH_TYPE(e) == ICMP_ER && e->id == id && e->seqno == lwip_htons(seq)) { ttl = b[8]; replied = true; }
    }
#endif
  }
  int finish(Print& out) {
    out.printf_P(PSTR("--- %s ping statistics ---\n%u packets transmitted, %u received, %u%% packet loss\n"),
                 host.c_str(), seq, got, seq ? (unsigned)((seq - got) * 100 / seq) : 0);
    if (got) out.printf_P(PSTR("rtt min/avg/max = %.1f/%.1f/%.1f ms\n"), minUs / 1000.0, sumUs / 1000.0 / got, maxUs / 1000.0);
    out.flush();
    return got ? 0 : 1;
  }
  int step(Print& out, uint32_t& waitMs) override {
    if (phase <= 1) {
      int r = resolve();
      if (r == 0) { phase = 1; waitMs = 20; return -1; }
      if (r < 0) { out.println(String(F("ping: unknown host ")) + host); return 2; }
      if (!open()) { out.println(F("ping: cannot open an ICMP socket")); return 2; }
      if (port) out.printf_P(PSTR("PING %s (%s) tcp port %d\n"), host.c_str(), ip.toString().c_str(), port);
      else out.printf_P(PSTR("PING %s (%s): 32 data bytes\n"), host.c_str(), ip.toString().c_str());
      out.flush();
      phase = 2;
    }
    if (phase == 2) {
      if ((int32_t)(millis() - nextAt) < 0) { waitMs = nextAt - millis(); return -1; }
      nextAt = millis() + 1000;
      if (!send()) { out.printf_P(PSTR("ping: send failed, seq=%u\n"), seq); out.flush(); }
      phase = 3;
    }
    poll();
    uint32_t us = micros() - t0;
    if (replied) {
      got++;
      if (us < minUs) minUs = us;
      if (us > maxUs) maxUs = us;
      sumUs += us;
      if (port) out.printf_P(PSTR("connected to %s:%d seq=%u time=%.1f ms\n"), ip.toString().c_str(), port, seq, us / 1000.0);
      else out.printf_P(PSTR("40 bytes from %s: icmp_seq=%u ttl=%u time=%.1f ms\n"), ip.toString().c_str(), seq, ttl, us / 1000.0);
    } else if (port || us >= 2000000) {
      if (port) out.printf_P(PSTR("no answer from %s:%d seq=%u\n"), ip.toString().c_str(), port, seq);
      else out.printf_P(PSTR("Request timeout for icmp_seq %u\n"), seq);
      nextAt = millis();
    } else { waitMs = 5; return -1; }
    out.flush();
    if (count > 0 && seq >= count) return finish(out);
    phase = 2;
    waitMs = (int32_t)(nextAt - millis()) > 0 ? nextAt - millis() : 0;
    return -1;
  }
};

static PingTask* pingNew(int argc, String* argv) {
  PingTask* t = new PingTask;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-c" && i + 1 < argc) t->count = argv[++i].toInt();
    else if (argv[i] == "-p" && i + 1 < argc) t->port = argv[++i].toInt();
    else if (argv[i].startsWith("-")) { delete t; return nullptr; }
    else t->host = argv[i];
  }
  if (!t->host.length()) { delete t; return nullptr; }
  return t;
}

int cmd_ping(ARGS) {
  (void)s; (void)in;
  StepCmd* t = pingNew(argc, argv);
  if (!t) { out.println(F("usage: ping [-c count] [-p tcp-port] <host>   (-c 0: until Ctrl-C)")); return 1; }
  return stepCmdRun(t, out);
}

StepCmd* stepCmdNew(ShellCtx& s, int argc, String* argv) {
  (void)s;
  if (argv[0] == "ping") return pingNew(argc, argv);
  if (argv[0] == "wifi" && argc == 2 && argv[1] == "scan") return new ScanTask;
  if (argv[0] == "mqtt") return mqttSubNew(argc, argv);
#if LC_WITH_IO2
  if (argv[0] == "ir" || argv[0] == "stepper") return devStepNew(argc, argv);
#endif
#if LC_WITH_LINK
  if (StepCmd* t = linkStepNew(argc, argv)) return t;
#endif
#if LC_WITH_BUS
  if (StepCmd* t = busStepNew(argc, argv)) return t;
#endif
#if LC_WITH_BLE
  if (StepCmd* t = bleStepNew(argc, argv)) return t;
#endif
#if LC_WITH_AUDIO
  if (argv[0] == "audio") return audioStepNew(s, argc, argv);
#endif
#if LC_WITH_CLUSTER
  if (argv[0] == "cluster") if (StepCmd* t = clusterStepNew(s, argc, argv)) return t;
#endif
#if LC_WITH_ENGINES
  if (argv[0] == "js" || argv[0] == "wasm" || argv[0] == "sqlite") return engineStepNew(s, argc, argv, nullptr);
#endif
#if LC_WITH_NETTOOLS
  if (StepCmd* t = nettoolStepNew(argc, argv)) return t;
#endif
  return nullptr;
}

// lets HTTPClient::writeToStream() send a download to any Print (terminal, file, pipe)
class PrintStream : public Stream {
 public:
  explicit PrintStream(Print& p) : p_(p) {}
  size_t write(uint8_t c) override { return p_.write(c); }
  size_t write(const uint8_t* b, size_t n) override { return p_.write(b, n); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
 private:
  Print& p_;
};

static String hostOf(const String& url) {
  int a = url.indexOf("://");
  a = a < 0 ? 0 : a + 3;
  int b = url.indexOf('/', a);
  String h = url.substring(a, b < 0 ? url.length() : b);
  int c = h.indexOf(':');
  return c < 0 ? h : h.substring(0, c);
}

static int httpGet(ShellCtx& s, Print& out, const String& url, const String& outFile, bool quiet, bool insecure) {
  if (WiFi.status() != WL_CONNECTED) { out.println(F("network is down")); return 1; }
  HTTPClient http;
  WiFiClient plain;
  bool ok;
#if LC_WITH_TLS
  std::unique_ptr<LcTls> tls;
  if (url.startsWith(F("https://"))) {
    tls.reset(netNewTls(hostOf(url), insecure, out));
    if (!tls) return 1;
    ok = http.begin(*tls, url);
  } else
#endif
  {
    if (url.startsWith(F("https://"))) { out.println(F("https is disabled in this build (LC_WITH_TLS)")); return 1; }
    ok = http.begin(plain, url);
  }
  if (!ok) { out.println(F("bad url")); return 1; }
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setUserAgent(F("liftcate/" LC_VERSION));
  if (!quiet) { out.println(String(F("--> GET ")) + url); out.flush(); }
  int code = http.GET();
  if (code <= 0) { out.println(http.errorToString(code)); http.end(); return 1; }
  if (!quiet) out.printf_P(PSTR("HTTP %d, length %d\n"), code, http.getSize());
  if (outFile == "-") {
    PrintStream ps(out);
    http.writeToStream(&ps);
  } else {
    String p = P(outFile);
    File f = LittleFS.open(p, "w");
    if (!f) { out.println(String(F("cannot write ")) + outFile); http.end(); return 1; }
    int n = http.writeToStream(&f);
    f.close();
    if (!quiet) out.printf_P(PSTR("saved '%s' (%d bytes)\n"), p.c_str(), n);
  }
  http.end();
  return code >= 200 && code < 400 ? 0 : 1;
}

// download url into an absolute path (used by apt)
int netFetchFile(ShellCtx& s, Print& out, const String& url, const String& path, bool quiet, bool insecure) {
  return httpGet(s, out, url, path, quiet, insecure);
}

int cmd_wget(ARGS) {
  String url, outFile;
  bool quiet = false, insecure = false;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-O" && i + 1 < argc) outFile = argv[++i];
    else if (argv[i] == "-q") quiet = true;
    else if (argv[i] == "-k" || argv[i] == "--no-check-certificate") insecure = true;
    else url = argv[i];
  }
  if (!url.length()) { out.println(F("usage: wget [-q] [-k] <url> [-O file|-]")); return 1; }
  if (!outFile.length()) {
    String b = url;
    int q = b.indexOf('?');
    if (q >= 0) b = b.substring(0, q);
    b = fsBasename(b);
    outFile = b.length() && b.indexOf('.') >= 0 ? b : String("index.html");
  }
  return httpGet(s, out, url, outFile, quiet, insecure);
}

int cmd_curl(ARGS) {
  String url, outFile = "-";
  bool insecure = false;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-o" && i + 1 < argc) outFile = argv[++i];
    else if (argv[i] == "-k") insecure = true;
    else if (argv[i].startsWith("-")) continue;  // -s -L etc. are the default here
    else url = argv[i];
  }
  if (!url.length()) { out.println(F("usage: curl [-k] [-o file] <url>")); return 1; }
  return httpGet(s, out, url, outFile, true, insecure);
}

// Used by the Python requests module. headers: "Name: value\n" lines. Returns 0 on success.
int netHttp(const String& method, const String& url, const String& body, const String& headers, int& code,
            String& resp, String& err) {
  if (WiFi.status() != WL_CONNECTED) { err = F("network is down"); return 1; }
  HTTPClient http;
  WiFiClient plain;
  bool ok;
  StreamString msg;
#if LC_WITH_TLS
  std::unique_ptr<LcTls> tls;
  if (url.startsWith(F("https://"))) {
    tls.reset(netNewTls(hostOf(url), false, msg));
    if (!tls) { err = msg; err.trim(); return 1; }
    ok = http.begin(*tls, url);
  } else
#endif
  {
    if (url.startsWith(F("https://"))) { err = F("https is disabled in this build (LC_WITH_TLS)"); return 1; }
    ok = http.begin(plain, url);
  }
  if (!ok) { err = F("bad url"); return 1; }
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setUserAgent(F("liftcate/" LC_VERSION));
  http.setTimeout(10000);
  int st = 0;
  while (st < (int)headers.length()) {
    int e = headers.indexOf('\n', st);
    if (e < 0) e = headers.length();
    String line = headers.substring(st, e);
    int c = line.indexOf(':');
    if (c > 0) {
      String v = line.substring(c + 1);
      v.trim();
      http.addHeader(line.substring(0, c), v);
    }
    st = e + 1;
  }
  code = http.sendRequest(method.c_str(), (uint8_t*)body.c_str(), body.length());
  if (code <= 0) { err = http.errorToString(code); http.end(); return 1; }
  int size = http.getSize();
  if (size > 12288) { err = F("response too large for memory (> 12 KB); use wget -O file"); http.end(); return 1; }
  resp = http.getString();
  if (resp.length() > 12288) resp.remove(12288);
  http.end();
  return 0;
}

int cmd_httpd(ARGS) {
#if LC_WITH_HTTPD
  if (argc > 1 && (argv[1] == "start" || argv[1] == "stop")) {
    if (!needRoot(s, out, "httpd")) return 1;
    argv[1] == "start" ? serviceStart("httpd") : serviceStop("httpd");
    return 0;
  }
  out.printf_P(PSTR("httpd is %s. Web root: /var/www   Firmware upload: http://%s/update (user root)\n"),
               serviceRunning("httpd") ? "running" : "stopped", WiFi.localIP().toString().c_str());
  return 0;
#else
  out.println(F("httpd is disabled in this build (LC_WITH_HTTPD)"));
  return 1;
#endif
}

int otaGithub(Print& out, int argc, String* argv, bool insecure);
int otaFlash(Print& out, const String& url, bool insecure);

int cmd_ota(ARGS) {
  if (argc < 2 || argv[1] == "status") {
    out.printf_P(PSTR("running %s %s, %u bytes; free space for a new firmware: %u bytes\n"), LC_NAME, LC_VERSION,
                 ESP.getSketchSize(), ESP.getFreeSketchSpace());
    out.println(F("update from GitHub:     ota github   (ota check: only look for a new version)"));
    out.println(F("update from a URL:      ota http://host/liftcate.bin   (https too)"));
#if LC_WITH_HTTPD
    out.printf_P(PSTR("update from a browser:  http://%s/update   (user root)\n"), WiFi.localIP().toString().c_str());
#endif
#if LC_WITH_OTA
    out.printf_P(PSTR("update from Arduino IDE: network port '%s' (password liftcate)\n"), shellHostname().c_str());
#endif
    return 0;
  }
  if (!needRoot(s, out, "ota")) return 1;
  bool insecure = hasFlag(argc, argv, "-k");
  if (WiFi.status() != WL_CONNECTED) { out.println(F("ota: network is down")); return 1; }
  if (argv[1] == "github" || argv[1] == "check") return otaGithub(out, argc, argv, insecure);
  return otaFlash(out, argv[argc - 1], insecure);
}

// Flash sizes map to the firmware files that CI publishes in firmware/.
static const char* otaVariant() {  // the manifest key of this board's firmware
#if LC_S3_16M
  return "esp32s3-16M";        // other partition table and flash mode: never mix with esp32s3
#elif defined(LC_ESP32)
  return CONFIG_IDF_TARGET;   // esp32, esp32s2, esp32s3, esp32c3
#elif defined(LC_RP2040) && defined(PICO_RP2350)
  return "pico2w";
#elif defined(LC_RP2040)
  return "picow";
#endif
  uint32_t mb = ESP.getFlashChipSize() >> 20;
  if (mb <= 1) return "1M";
  if (mb == 2) return "2M";
  if (mb >= 16) return "16M";
  return LC_HW_BUILD ? "4M-hw" : "4M";
}

// compares "0.3.10" and "0.4.0" numerically, returns <0, 0, >0
static int otaVersionCmp(const String& a, const String& b) {
  int i = 0, j = 0;
  while (i < (int)a.length() || j < (int)b.length()) {
    long x = 0, y = 0;
    while (i < (int)a.length() && isdigit(a[i])) x = x * 10 + (a[i++] - '0');
    while (j < (int)b.length() && isdigit(b[j])) y = y * 10 + (b[j++] - '0');
    if (x != y) return x < y ? -1 : 1;
    i++; j++;
  }
  return 0;
}

// Services that can be stopped for a moment to make room for the TLS buffers.
static const char* const OTA_SPARE_SERVICES[] = {"sshd", "ftpd"};

int otaGithub(Print& out, int argc, String* argv, bool insecure) {
  String base = F(LC_OTA_REPO);
  String conf = fsReadFile("/etc/ota.conf");
  int at = conf.indexOf(F("repo="));
  if (at >= 0) {
    int e = conf.indexOf('\n', at);
    base = conf.substring(at + 5, e < 0 ? conf.length() : e);
    base.trim();
  }
  while (base.endsWith("/")) base.remove(base.length() - 1);
  bool checkOnly = argv[1] == "check" || hasFlag(argc, argv, "-n");
  bool force = hasFlag(argc, argv, "-f");

  // TLS needs one ~22 KB block; stop the file servers for a moment if the heap is short
  bool stopped[2] = {false, false};
  if (base.startsWith(F("https://")) && lcMaxInternalBlock() < 22000) {
    for (int i = 0; i < 2; i++)
      if (serviceRunning(OTA_SPARE_SERVICES[i])) { serviceStop(OTA_SPARE_SERVICES[i]); stopped[i] = true; }
    if (stopped[0] || stopped[1]) out.println(F("ota: stopped sshd/ftpd for a moment to free memory"));
  }
  auto restart = [&]() {
    for (int i = 0; i < 2; i++) if (stopped[i]) serviceStart(OTA_SPARE_SERVICES[i]);
  };

  out.println(String(F("ota: checking ")) + base + F("/manifest.txt"));
  out.flush();
  int code = 0;
  String body, err;
  if (netHttp(F("GET"), base + F("/manifest.txt"), "", "", code, body, err) || code != 200) {
    out.println(String(F("ota: could not read the manifest: ")) + (err.length() ? err : String(F("HTTP ")) + code));
    restart();
    return 1;
  }
  String latest, file, key = String(otaVariant()) + "=";
  int st = 0;
  while (st < (int)body.length()) {
    int e = body.indexOf('\n', st);
    if (e < 0) e = body.length();
    String line = body.substring(st, e);
    line.trim();
    if (line.startsWith(F("version="))) latest = line.substring(8);
    else if (line.startsWith(key)) file = line.substring(key.length());
    st = e + 1;
  }
  if (!latest.length() || !file.length()) {
    out.printf_P(PSTR("ota: the manifest has no firmware for %s\n"), otaVariant());
    restart();
    return 1;
  }
  int cmp = otaVersionCmp(LC_VERSION, latest);
  out.printf_P(PSTR("installed %s, latest %s (%s flash: %s)\n"), LC_VERSION, latest.c_str(), otaVariant(), file.c_str());
  if (checkOnly || (cmp >= 0 && !force)) {
    if (!checkOnly) out.println(F("ota: already up to date (use -f to reinstall)"));
    else if (cmp < 0) out.println(F("an update is available: run  ota github"));
    restart();
    return 0;
  }
  int r = otaFlash(out, base + "/" + file, insecure);
  restart();  // only reached when the update failed
  return r;
}

int otaFlash(Print& out, const String& url, bool insecure) {
  out.println(String(F("ota: downloading ")) + url);
  out.flush();
  klog(String(F("ota: update from ")) + url);
  ESPhttpUpdate.rebootOnUpdate(false);
  static Print* po;
  static int lastPct;
  po = &out;
  lastPct = -10;
  ESPhttpUpdate.onProgress([](int cur, int total) {
    int pct = total ? cur * 100 / total : 0;
    if (pct >= lastPct + 10) { lastPct = pct; po->printf_P(PSTR("  %3d%%  %d/%d bytes\n"), pct, cur, total); po->flush(); }
  });
  t_httpUpdate_return r;
  WiFiClient plain;
#if LC_WITH_TLS
  if (url.startsWith(F("https://"))) {
    std::unique_ptr<LcTls> tls(netNewTls(hostOf(url), insecure, out));
    if (!tls) return 1;
    r = ESPhttpUpdate.update(*tls, url, LC_VERSION);
  } else
#endif
    r = ESPhttpUpdate.update(plain, url, LC_VERSION);
  if (r == HTTP_UPDATE_OK) {
    out.println(F("ota: update written. Rebooting into the new firmware..."));
    out.flush();
    klog(F("ota: success, rebooting"));
    lcSleep(500);
    ESP.restart();
    return 0;
  }
  if (r == HTTP_UPDATE_NO_UPDATES) { out.println(F("ota: server says no update")); return 0; }
  out.println(String(F("ota: failed: ")) + ESPhttpUpdate.getLastErrorString());
  return 1;
}

