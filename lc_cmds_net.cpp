// lc_cmds_net.cpp : network, OTA and hardware commands
#include "lc_cmds.h"
#include "lc_net.h"
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <StreamString.h>

static const char* encName(uint8_t e) {
  switch (e) {
    case ENC_TYPE_NONE: return "open";
    case ENC_TYPE_WEP: return "WEP";
    case ENC_TYPE_TKIP: return "WPA";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "WPA/2";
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

int cmd_wifi(ARGS) {
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == "scan") {
    out.println(F("scanning..."));
    out.flush();
    WiFi.scanNetworks(true);
    int n;
    while ((n = WiFi.scanComplete()) == WIFI_SCAN_RUNNING) if (!lcSleep(100)) return 130;
    out.println(F(" #  RSSI  CH  SEC    SSID"));
    for (int i = 0; i < n; i++)
      out.printf_P(PSTR("%2d  %4d  %2d  %-5s  %s\n"), i + 1, WiFi.RSSI(i), WiFi.channel(i),
                   encName(WiFi.encryptionType(i)), WiFi.SSID(i).c_str());
    WiFi.scanDelete();
    return 0;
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

// The ESP8266 Arduino core has no ICMP sockets, so ping measures TCP connect time.
int cmd_ping(ARGS) {
  if (argc < 2) { out.println(F("usage: ping [-c count] [-p port] <host>")); return 1; }
  int count = 4, port = 80;
  String host;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-c" && i + 1 < argc) count = argv[++i].toInt();
    else if (argv[i] == "-p" && i + 1 < argc) port = argv[++i].toInt();
    else host = argv[i];
  }
  IPAddress ip;
  if (!WiFi.hostByName(host.c_str(), ip)) { out.println(String(F("ping: unknown host ")) + host); return 2; }
  out.printf_P(PSTR("PING %s (%s) tcp port %d\n"), host.c_str(), ip.toString().c_str(), port);
  int ok = 0;
  for (int i = 0; i < count && !lcKilled(); i++) {
    WiFiClient c;
    c.setTimeout(2000);
    uint32_t t0 = micros();
    bool r = c.connect(ip, port);
    uint32_t us = micros() - t0;
    c.stop();
    if (r) { ok++; out.printf_P(PSTR("connected to %s:%d seq=%d time=%.1f ms\n"), ip.toString().c_str(), port, i + 1, us / 1000.0); }
    else out.printf_P(PSTR("no answer from %s:%d seq=%d\n"), ip.toString().c_str(), port, i + 1);
    out.flush();
    if (i + 1 < count && !lcSleep(1000)) break;
  }
  out.printf_P(PSTR("--- %d sent, %d answered ---\n"), count, ok);
  return ok ? 0 : 1;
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
  std::unique_ptr<BearSSL::WiFiClientSecure> tls;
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
  std::unique_ptr<BearSSL::WiFiClientSecure> tls;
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
static const char* otaVariant() {
  uint32_t mb = ESP.getFlashChipSize() >> 20;
  if (mb <= 1) return "1M";
  if (mb == 2) return "2M";
  if (mb >= 16) return "16M";
  return "4M";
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
  if (base.startsWith(F("https://")) && ESP.getMaxFreeBlockSize() < 22000) {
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
    out.printf_P(PSTR("ota: the manifest has no firmware for %s flash\n"), otaVariant());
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
    std::unique_ptr<BearSSL::WiFiClientSecure> tls(netNewTls(hostOf(url), insecure, out));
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

// ---------------- hardware ----------------
int cmd_gpio(ARGS) {
  if (argc < 3) {
    out.println(F("usage: gpio mode <pin> in|out|pullup"));
    out.println(F("       gpio write <pin> 0|1  |  gpio read <pin>  |  gpio pwm <pin> <0-1023>"));
    out.println(F("NodeMCU: D0=16 D1=5 D2=4 D3=0 D4=2(LED) D5=14 D6=12 D7=13 D8=15"));
    return 1;
  }
  int pin = argv[2].toInt();
  if (pin < 0 || pin > 16 || (pin >= 6 && pin <= 11)) { out.println(F("gpio: invalid pin (6-11 are used by flash)")); return 1; }
  if (argv[1] == "mode" && argc > 3) {
    if (argv[3] == "out") pinMode(pin, OUTPUT);
    else if (argv[3] == "pullup") pinMode(pin, INPUT_PULLUP);
    else pinMode(pin, INPUT);
  } else if (argv[1] == "write" && argc > 3) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, argv[3].toInt() ? HIGH : LOW);
  } else if (argv[1] == "read") {
    int v = digitalRead(pin);
    out.println(v);
    return v ? 0 : 1;
  } else if (argv[1] == "pwm" && argc > 3) {
    pinMode(pin, OUTPUT);
    analogWrite(pin, constrain(argv[3].toInt(), 0, 1023));
  } else {
    out.println(F("gpio: bad arguments"));
    return 1;
  }
  return 0;
}

int cmd_adc(ARGS) { out.println(analogRead(A0)); return 0; }

int cmd_led(ARGS) {
  pinMode(LED_BUILTIN, OUTPUT);
  if (argc < 2) { out.println(F("usage: led on|off|blink [n]")); return 1; }
  if (argv[1] == "on") digitalWrite(LED_BUILTIN, LOW);  // built-in LED is active low
  else if (argv[1] == "off") digitalWrite(LED_BUILTIN, HIGH);
  else if (argv[1] == "blink") {
    int n = argc > 2 ? argv[2].toInt() : 3;
    for (int i = 0; i < n; i++) {
      digitalWrite(LED_BUILTIN, LOW);
      if (!lcSleep(200)) break;
      digitalWrite(LED_BUILTIN, HIGH);
      if (!lcSleep(200)) break;
    }
  }
  return 0;
}
