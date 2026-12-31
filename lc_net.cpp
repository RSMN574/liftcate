#include "lc_net.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_shell.h"
#include "lc_auth.h"
#include "lc_wifi.h"
#include "lc_svc.h"
#include <time.h>
#if LC_WITH_MDNS
#if defined(LC_RP2040)
#include <SimpleMDNS.h>   // the one ArduinoOTA uses on the Pico
#elif defined(LC_ESP32)
#include <ESPmDNS.h>
#else
#include <ESP8266mDNS.h>
#endif
#endif
#if LC_WITH_OTA
#include <ArduinoOTA.h>
#endif
#if LC_WITH_HTTPD
#include "lc_httpd.h"
#endif
#if LC_WITH_TLS
#include "lc_certs.h"
#endif

#define AP_PASSWORD "liftcate"   // fallback hotspot + Arduino OTA password (>= 8 chars)

static WiFiServer telnetServer(23);
static bool wasConnected = false;
static unsigned long connectStarted = 0;
static bool apStarted = false;

// ---------------- telnetd ----------------
static void telnetStart() { telnetServer.begin(); telnetServer.setNoDelay(true); }
static void telnetStop() {
  telnetServer.stop();
  for (int i = 1; i < sessionCount; i++) if (sessions[i].state != LcSession::OFF) shellKillSession(i);
}
static void telnetTick() {
  if (!telnetServer.hasClient()) return;
  WiFiClient c = telnetServer.accept();
  if (!shellAttachTelnet(c)) {
    c.print(F("liftcate: too many sessions, try later\r\n"));
    c.stop();
  }
}

// ---------------- ntpd ----------------
static void ntpStart() {
  String tz = fsReadFile("/etc/timezone");
  tz.trim();
  if (!tz.length()) tz = "CST-8";
#if defined(LC_ESP8266)
  configTime(tz.c_str(), "pool.ntp.org", "time.google.com", "time.stdtime.gov.tw");
#elif defined(LC_ESP32)
  configTzTime(tz.c_str(), "pool.ntp.org", "time.google.com", "time.stdtime.gov.tw");
#else
  setenv("TZ", tz.c_str(), 1);
  tzset();
  NTP.begin("pool.ntp.org", "time.google.com");
#endif
}

// ---------------- mdnsd ----------------
#if LC_WITH_MDNS
static bool mdnsReady = false;
static void mdnsStart() {
  mdnsReady = MDNS.begin(shellHostname().c_str());
  if (mdnsReady) { MDNS.addService("telnet", "tcp", 23); MDNS.addService("http", "tcp", 80); MDNS.addService("ftp", "tcp", 21); MDNS.addService("ssh", "tcp", 22);
#if LC_WITH_VNC
    MDNS.addService("rfb", "tcp", 5900);
#endif
  }
}
#if defined(LC_ESP8266)
static void mdnsStop() { MDNS.close(); mdnsReady = false; }
static void mdnsTick() { if (mdnsReady) MDNS.update(); }
#else  // ESP32 / Pico answer queries from their own task: nothing to poll
static void mdnsStop() { MDNS.end(); mdnsReady = false; }
static void mdnsTick() {}
#endif
#endif

// ---------------- otad (Arduino IDE / espota network upload) ----------------
#if LC_WITH_OTA
static void otaStart() {
  ArduinoOTA.setHostname(shellHostname().c_str());
  ArduinoOTA.setPassword(AP_PASSWORD);
  ArduinoOTA.onStart([]() { klog(F("ota: network update started")); });
  ArduinoOTA.onEnd([]() { klog(F("ota: update finished, rebooting")); });
  ArduinoOTA.onError([](ota_error_t e) { klog(String(F("ota: error ")) + (int)e); });
#if defined(LC_ESP32)
  ArduinoOTA.setMdnsEnabled(false);   // mdnsd announces us
  ArduinoOTA.begin();
#else
  ArduinoOTA.begin(false);
#endif
}
static void otaTick() { ArduinoOTA.handle(); }
#endif

// ---------------- httpd: static files from /var/www + firmware upload at /update ----------------
#if LC_WITH_HTTPD
ESP8266WebServer* web = nullptr;
void webSetupApps(ESP8266WebServer& w);  // lc_web.cpp: terminal + file manager
void webHook();                           // lc_web.cpp: /hook/NAME
bool webServeWww();                       // lc_web.cpp: /var/www (markdown, folder listings)
String webContentType(const String& path);

String webUser;  // who logged in for the current request
bool webAuth(bool rootOnly) {
  // HTTP basic auth checked against /etc/passwd
  if (!web->hasHeader("Authorization")) { web->requestAuthentication(BASIC_AUTH, "liftcate"); return false; }
  String h = web->header("Authorization");
  if (!h.startsWith(F("Basic "))) { web->requestAuthentication(BASIC_AUTH, "liftcate"); return false; }
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String enc = h.substring(6), dec;
  uint32_t acc = 0;
  int bits = 0;
  for (unsigned i = 0; i < enc.length(); i++) {
    const char* p = strchr(T, enc[i]);
    if (!p || !enc[i]) continue;
    acc = (acc << 6) | (p - T);
    bits += 6;
    if (bits >= 8) { bits -= 8; dec += (char)((acc >> bits) & 0xff); }
  }
  int c = dec.indexOf(':');
  String u = dec.substring(0, c), pw = dec.substring(c + 1);
  if (c > 0 && (u == "root" || !rootOnly) && authCheck(u, pw)) { webUser = u; return true; }
  klog(String(F("httpd: failed login for ")) + web->uri());
  web->requestAuthentication(BASIC_AUTH, "liftcate");
  return false;
}

static const char UPDATE_PAGE[] PROGMEM =
  "<!doctype html><meta name=viewport content='width=device-width'><title>liftcate update</title>"
  "<body style='font-family:sans-serif;max-width:32em;margin:2em auto'>"
  "<h2>liftcate firmware update</h2><p>Running version: " LC_VERSION "</p>"
  "<form method=POST enctype=multipart/form-data><input type=file name=fw accept=.bin> "
  "<button>Upload &amp; flash</button></form><p>The board reboots when the upload finishes.</p>";

static bool uploadOk = false;
static void webStart() {
  web = new ESP8266WebServer(80);
  // the Authorization header is always collected by ESP8266WebServer
  web->on("/update", HTTP_GET, []() { if (webAuth(true)) web->send_P(200, "text/html", UPDATE_PAGE); });
  web->on("/update", HTTP_POST,
    []() {
      if (!webAuth(true)) return;
      web->send(200, "text/plain", uploadOk ? String(F("OK, rebooting into the new firmware...\n")) : String(F("FAILED: error ")) + Update.getError() + "\n");
      if (uploadOk) { klog(F("ota: web upload done, rebooting")); delay(500); ESP.restart(); }
    },
    []() {
      HTTPUpload& up = web->upload();
      if (up.status == UPLOAD_FILE_START) {
        uploadOk = false;
        if (!webAuth(true)) return;
        klog(String(F("ota: web upload ")) + up.filename);
        uint32_t space = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
        if (!Update.begin(space)) klog(F("ota: not enough space"));
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (Update.isRunning() && Update.write(up.buf, up.currentSize) != up.currentSize) klog(F("ota: write failed"));
      } else if (up.status == UPLOAD_FILE_END) {
        uploadOk = Update.isRunning() && Update.end(true);
      }
      yield();
    });
  webSetupApps(*web);
  web->onNotFound([]() {
#if LC_WITH_AUTO
    if (web->uri().startsWith("/hook/")) { webHook(); return; }
#endif
    if (webServeWww()) return;
    if (web->uri() == "/") {
      web->send(200, "text/html", String(F("<!doctype html><meta name=viewport content='width=device-width'><title>")) + shellHostname() +
                F("</title><body style='font-family:sans-serif;max-width:36em;margin:2em auto;line-height:1.6'><h2>") + shellHostname() +
                F(" &middot; liftcate " LC_VERSION "</h2><ul><li><a href=/term>Terminal</a> (shell in the browser)</li>"
                  "<li><a href=/files>Files</a> (browse, upload, download, preview)</li>"
                  "<li><a href=/update>Firmware update</a></li></ul><p>Put your own site in /var/www (index.html replaces this page).</p>"));
      return;
    }
    web->send(404, "text/plain", F("404 not found\n"));
  });
  web->begin();
}
static void webStop() { if (web) { web->stop(); delete web; web = nullptr; } }
static void webTick() { if (web) web->handleClient(); }
#endif

#if LC_WITH_FTPD
void ftpStart(); void ftpStop(); void ftpTick();  // lc_ftp.cpp
#endif
#if LC_WITH_SSHD
void sshStart(); void sshStop(); void sshTick();  // lc_ssh.cpp
#endif
#if LC_WITH_VNC
void vncStart(); void vncStop(); void vncTick();  // lc_vnc.cpp
#endif

#if LC_WITH_LINK
void uartdStart(); void uartdStop(); void uartdTick(); bool uartdWanted();  // lc_link.cpp
void wsdStart(); void wsdStop(); void wsdTick(); bool wsdWanted();
#endif
#if LC_WITH_BUS
void modbusdStart(); void modbusdStop(); void modbusdTick(); bool modbusdWanted();  // lc_bus.cpp
void coapdStart(); void coapdStop(); void coapdTick(); bool coapdWanted();
#endif
#if LC_WITH_CLUSTER
void clusterdStart(); void clusterdStop(); void clusterdTick(); bool clusterdWanted();  // lc_cluster.cpp
#endif
#if LC_WITH_BLE
void bledStart(); void bledStop(); bool bledWanted();  // lc_ble.cpp
#endif

Service services[] = {
  {"telnetd", telnetStart, telnetStop, telnetTick, 0},
  {"ntpd",    ntpStart,    nullptr,    nullptr,    0},
  {"crond",   cronStart,   nullptr,    cronTick,   0},
#if LC_WITH_SVC
  {"svcd",    svcStart,    svcStop,    svcTick,    0},
#endif
#if LC_WITH_MDNS
  {"mdnsd",   mdnsStart,   mdnsStop,   mdnsTick,   0},
#endif
#if LC_WITH_OTA
  {"otad",    otaStart,    nullptr,    otaTick,    0},
#endif
#if LC_WITH_HTTPD
  {"httpd",   webStart,    webStop,    webTick,    0},
#endif
#if LC_WITH_FTPD
  {"ftpd",    ftpStart,    ftpStop,    ftpTick,    0},
#endif
#if LC_WITH_SSHD
  {"sshd",    sshStart,    sshStop,    sshTick,    0},
#endif
#if LC_WITH_VNC
  {"vncd",    vncStart,    vncStop,    vncTick,    0},
#endif
#if LC_WITH_LINK
  {"uartd",   uartdStart,  uartdStop,  uartdTick,  0},
  {"wsd",     wsdStart,    wsdStop,    wsdTick,    0},
#endif
#if LC_WITH_BUS
  {"modbusd", modbusdStart, modbusdStop, modbusdTick, 0},
  {"coapd",   coapdStart,  coapdStop,  coapdTick,  0},
#endif
#if LC_WITH_CLUSTER
  {"clusterd", clusterdStart, clusterdStop, clusterdTick, 0},
#endif
#if LC_WITH_BLE
  {"bled",    bledStart,   bledStop,   nullptr,    0},
#endif
};
const int serviceCount = sizeof(services) / sizeof(services[0]);

// ---------------- TLS ----------------
#if LC_WITH_TLS
#if defined(LC_ESP32)
static String* trustPem = nullptr;   // WiFiClientSecure keeps the pointer, so it must stay
LcTls* netNewTls(const String& host, bool insecure, Print& out) {
  (void)host;
  auto* c = new LcTls();
  if (insecure) c->setInsecure();
  else {
    if (!trustPem) { trustPem = new String(FPSTR(LC_CA_CERTS)); *trustPem += fsReadFile("/etc/ssl/certs.pem"); }
    c->setCACert(trustPem->c_str());
    if (!netTimeValid()) out.println(F("warning: clock not synced yet, certificate check may fail"));
  }
  return c;
}
#else
static BearSSL::X509List* trust = nullptr;
LcTls* netNewTls(const String& host, bool insecure, Print& out) {
  auto* c = new LcTls();
  if (insecure) c->setInsecure();
  else {
    if (!trust) {
      String pem = FPSTR(LC_CA_CERTS);
      trust = new BearSSL::X509List(pem.c_str());
      String extra = fsReadFile("/etc/ssl/certs.pem");
      if (extra.length()) trust->append(extra.c_str());
    }
    c->setTrustAnchors(trust);
    if (!netTimeValid()) out.println(F("warning: clock not synced yet, certificate check may fail"));
  }
  // small buffers if the server supports it, otherwise TLS needs a 16 KB receive buffer
  if (BearSSL::WiFiClientSecure::probeMaxFragmentLength(host, 443, 1024)) c->setBufferSizes(1024, 1024);
  else if (lcMaxInternalBlock() < 22000) {
    out.printf_P(PSTR("tls: not enough memory (%u bytes free, need ~22000). Stop some jobs/services and retry.\n"),
                 ESP.getMaxFreeBlockSize());
    delete c;
    return nullptr;
  } else c->setBufferSizes(16384, 512);
  return c;
}
#endif
#endif

// ---------------- wifi ----------------
String netApName() {
  char buf[24];
  snprintf_P(buf, sizeof(buf), PSTR("liftcate-%06X"), ESP.getChipId());
  return String(buf);
}

void netStartAP() {
  if (apStarted) return;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(netApName().c_str(), AP_PASSWORD);
  apStarted = true;
  klog(String(F("wlan: access point '")) + netApName() + F("' up at ") + WiFi.softAPIP().toString() +
       F(" (password: " AP_PASSWORD ")"));
}

bool netConnect(const String& ssid, const String& pass, bool save, Print* out) {
  if (save) fsWriteFile("/etc/wifi.conf", ssid + "\n" + pass + "\n");
  WiFi.mode(apStarted ? WIFI_AP_STA : WIFI_STA);
  WiFi.hostname(shellHostname().c_str());
  WiFi.begin(ssid.c_str(), pass.c_str());
  connectStarted = millis();
  klog(String(F("wlan: connecting to '")) + ssid + "'");
  if (!out) return true;
  out->print(F("connecting"));
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) {
    if (!lcSleep(250)) break;
    if (i % 4 == 0) { out->print('.'); out->flush(); }
  }
  out->println();
  if (WiFi.status() == WL_CONNECTED) {
    out->println(String(F("connected, ip ")) + WiFi.localIP().toString());
    return true;
  }
  out->println(F("not connected yet (will keep trying in background)"));
  return false;
}

void netForget() {
  fsRemove("/etc/wifi.conf");
  WiFi.disconnect(true);
  klog(F("wlan: saved network forgotten"));
}

bool netTimeValid() { return time(nullptr) > 1600000000; }

void netInit() {
  WiFi.persistent(false);
#ifndef LC_RP2040
  WiFi.setAutoReconnect(true);
#endif
  String conf = fsReadFile("/etc/wifi.conf");
  int nl = conf.indexOf('\n');
  String ssid = nl < 0 ? conf : conf.substring(0, nl);
  String pass = nl < 0 ? String() : conf.substring(nl + 1);
  ssid.trim();
  pass.trim();
  if (ssid.length()) netConnect(ssid, pass, false, nullptr);
  else {
    klog(F("wlan: no saved network (use 'wifi connect <ssid> <password>')"));
    netStartAP();
  }
  serviceAutostart("telnetd");
  serviceAutostart("ntpd");
  serviceAutostart("crond");
#if LC_WITH_SVC
  serviceAutostart("svcd");
#endif
#if LC_WITH_HTTPD
  serviceAutostart("httpd");
#endif
#if LC_WITH_FTPD
  serviceAutostart("ftpd");
#endif
#if LC_WITH_SSHD
  serviceAutostart("sshd");
#endif
#if LC_WITH_VNC
  serviceAutostart("vncd");
#endif
#if LC_WITH_LINK
  if (uartdWanted()) serviceAutostart("uartd");   // `uart bridge on` / `ws serve on` leave a config file
  if (wsdWanted()) serviceAutostart("wsd");
#endif
#if LC_WITH_BUS
  if (modbusdWanted()) serviceAutostart("modbusd");
  if (coapdWanted()) serviceAutostart("coapd");
#endif
#if LC_WITH_CLUSTER
  if (clusterdWanted()) serviceAutostart("clusterd");
#endif
#if LC_WITH_BLE
  if (bledWanted()) serviceAutostart("bled");
#endif
}

void netLoop() {
  bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wasConnected) {
    klog(String(F("wlan: connected, ip ")) + WiFi.localIP().toString() + F(", rssi ") + WiFi.RSSI() + F(" dBm"));
#if LC_WITH_MDNS
    serviceAutostart("mdnsd");
#endif
#if LC_WITH_OTA
    serviceAutostart("otad");
#endif
    if (apStarted) {
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      apStarted = false;
      klog(F("wlan: access point stopped"));
    }
  } else if (!up && wasConnected) {
    klog(F("wlan: link down"));
    connectStarted = millis();
  }
  wasConnected = up;
  // fall back to an access point if we can't connect for 30 s
  if (!up && !apStarted && connectStarted && millis() - connectStarted > 30000) netStartAP();
}
