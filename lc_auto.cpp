// lc_auto.cpp : events for automation. Lines in /etc/rules.conf next to "let" and "when":
//   on gpio 4 rising|falling|change [pullup] [50ms] do CMD
//   on time 07:30 [mon,tue,sat | weekdays | weekend] do CMD
//   on mqtt TOPIC | on ws | on ble [CHAR] | on espnow [MAC] | on uart1 | on coap NAME | on hook NAME [key SECRET]
//      [= TEXT] do CMD
// The command gets the message as $1 and where it came from as $2.
#include "lc_auto.h"
#if LC_WITH_AUTO
#include <time.h>
#include <vector>
#include "lc_cmds.h"
#include "lc_hw.h"
#include "lc_link.h"
#include "lc_mqtt.h"
#include "lc_net.h"
#include "lc_svc.h"

struct AutoRule {
  String src, key, filter, secret, cmd;
  bool hasFilter = false;
  int pin = -1;
  char edge = 0;
  bool pullup = false;
  uint32_t count = 0, quiet = 0, debounce = 50;   // gpio
  int minute = -1, day = -1;                      // time: minute of the day, last day it ran
  uint8_t days = 127;                             // bit 0 = Sunday
  uint32_t window = 0, fired = 0;
  uint8_t inWindow = 0;
};
static std::vector<AutoRule> autoRules;
static String autoText;                 // the file as it was read last
static uint32_t autoNext;
static MqttClient autoMqtt;
static bool mqttUp;
static uint32_t mqttRetry, mqttWait;
static String uartLine[3];

static String word(String& s) {
  s.trim();
  int i = 0;
  while (i < (int)s.length() && s[i] != ' ' && s[i] != '\t') i++;
  String w = s.substring(0, i);
  s = s.substring(i);
  s.trim();
  return w;
}
// "gpio 4 rising do gpio toggle 5" (without the "on"); the reason when it is not understood
static String parse(String l, AutoRule& r) {
  int d = l.indexOf(F(" do "));
  if (d < 0) return F("missing ' do '");
  r.cmd = l.substring(d + 4);
  r.cmd.trim();
  l = l.substring(0, d);
  int eq = l.indexOf(F(" = "));
  if (eq > 0) { r.filter = l.substring(eq + 3); r.filter.trim(); r.hasFilter = true; l = l.substring(0, eq); }
  r.src = word(l);
  if (r.src == "gpio") {
    r.key = word(l);
    r.pin = hwPin(r.key);
    if (r.pin < 0) return "bad pin " + r.key;
    String e = word(l);
    r.edge = edgeArg(e == "change" ? String("both") : e);
    if (r.edge != 'R' && r.edge != 'F' && r.edge != 'B') return F("rising, falling or change?");
    while (l.length()) {
      String w = word(l);
      if (w == "pullup") r.pullup = true;
      else if (w.endsWith("ms") && w.toInt() > 0) r.debounce = w.toInt();
      else return "what is " + w + '?';
    }
  } else if (r.src == "time") {
    String t = word(l);
    int c = t.indexOf(':'), h = t.toInt(), m = c > 0 ? t.substring(c + 1).toInt() : -1;
    if (h < 0 || h > 23 || m < 0 || m > 59) return F("time is HH:MM");
    r.key = t;
    r.minute = h * 60 + m;
    String w = word(l);
    if (w == "weekdays") r.days = 0x3E;
    else if (w == "weekend") r.days = 0x41;
    else if (w.length()) {
      static const char NAMES[] = "sunmontuewedthufrisat";
      r.days = 0;
      for (int i = 0; i < (int)w.length(); i += 4) {
        const char* p = strstr(NAMES, w.substring(i, i + 3).c_str());
        if (!p || (p - NAMES) % 3) return F("days are mon,tue,wed...");
        r.days |= 1 << (p - NAMES) / 3;
      }
    }
  } else if (r.src == "mqtt" || r.src == "coap" || r.src == "hook") {
    r.key = word(l);
    if (!r.key.length()) return r.src + F(" needs a name");
    if (r.src == "hook" && l.startsWith("key ")) { word(l); r.secret = word(l); }
  } else if (r.src == "ws" || r.src == "ble" || r.src == "espnow" || r.src == "uart1" || r.src == "uart2") r.key = word(l);
  else return "unknown event " + r.src;
  if (l.length()) return "what is " + l + '?';
  return r.cmd.length() ? String() : String(F("no command"));
}
String autoCheck(const String& line) { AutoRule r; return parse(line, r); }

static void fire(AutoRule& r, const String& msg, const String& from) {
  uint32_t now = millis();
  if (now - r.window > 1000) { r.window = now; r.inWindow = 0; }
  if (++r.inWindow > 5) {                 // a flood must not fill the process table
    if (r.inWindow == 6) klog(String(F("rules: too many events: on ")) + r.src + ' ' + r.key);
    r.inWindow = 7;
    return;
  }
  r.fired++;
  String a[3] = {"rule", msg, from};     // $0 $1 $2
  runAction(r.cmd, a, 3);
}
static bool topicMatch(const char* f, const char* t) {
  for (;; f++, t++) {
    if (*f == '#') return true;
    if (*f == '+') {
      while (*t && *t != '/') t++;
      f++;
    }
    if (*f != *t) return !*t && !strcmp(f, "/#");
    if (!*f) return true;
  }
}
bool autoEvent(const char* src, const String& key, const String& from, const String& msg) {
  bool any = false;
  for (auto& r : autoRules) {
    if (r.src != src) continue;
    if (r.key.length() && (r.src == "mqtt" ? !topicMatch(r.key.c_str(), key.c_str()) : !r.key.equalsIgnoreCase(key))) continue;
    any = true;
    if (!r.hasFilter || r.filter == msg) fire(r, msg, from);
  }
  return any;
}
bool autoHookKey(const String& name, const String& key) {
  for (auto& r : autoRules) if (r.src == "hook" && r.key.equalsIgnoreCase(name) && r.secret.length() && r.secret == key) return true;
  return false;
}
static bool wants(const char* src) {
  for (auto& r : autoRules) if (r.src == src) return true;
  return false;
}

static void load(const String& t) {
  for (auto& r : autoRules) if (r.pin >= 0) hwEdge(r.pin, 'N');
  autoRules.clear();
  if (mqttUp) autoMqtt.close();
  mqttUp = false;
  mqttRetry = millis();
  mqttWait = 5000;
  for (int at = 0; at < (int)t.length();) {
    int e = t.indexOf('\n', at);
    if (e < 0) e = t.length();
    String l = t.substring(at, e);
    at = e + 1;
    int hash = l.indexOf(F(" #"));
    if (hash >= 0) l = l.substring(0, hash);
    l.trim();
    if (!l.startsWith("on ")) continue;
    AutoRule r;
    String err = parse(l.substring(3), r);
    if (err.length() || autoRules.size() >= 32) { klog(String(F("rules: ")) + (err.length() ? err : String(F("more than 32 events"))) + ": " + l); continue; }
    if (r.pin >= 0) {
      hwMode(r.pin, r.pullup ? 'U' : 'I');
      hwEdge(r.pin, 'B');
      r.count = hwCount(r.pin, r.edge);
    }
    autoRules.push_back(r);
  }
}
static void mqttTick() {
  if (mqttUp) {
    String t, m;
    int k;
    for (int i = 0; i < 8 && (k = autoMqtt.poll(t, m)) == 1; i++) autoEvent("mqtt", t, t, m);
    if (k >= 0) return;
    autoMqtt.close();
    mqttUp = false;
    klog(F("rules: MQTT connection lost"));
    mqttRetry = millis() + mqttWait;
  }
  if ((int32_t)(millis() - mqttRetry) < 0 || WiFi.status() != WL_CONNECTED) return;
  MqttConf c = mqttLoadConf();
  if (!c.host.length()) { mqttRetry = millis() + 60000; return; }
  if (c.clientId.length()) c.clientId += F("-rules");      // the mqtt command may be connected as well
  String err;
  if (!autoMqtt.connect(c, err)) {
    klog(String(F("rules: MQTT: ")) + err);
    mqttRetry = millis() + mqttWait;
    mqttWait = min<uint32_t>(300000, mqttWait * 2);         // connecting stops everything else for a moment
    return;
  }
  mqttUp = true;
  mqttWait = 5000;
  for (auto& r : autoRules) if (r.src == "mqtt") autoMqtt.subscribe(r.key);
}
void autoTick() {
  uint32_t now = millis();
  if ((int32_t)(now - autoNext) >= 0) {
    autoNext = now + 2000;
    String t = LittleFS.exists(F("/etc/rules.conf")) ? fsReadFile(F("/etc/rules.conf")) : String();
    if (t != autoText) { autoText = t; load(t); }
    if (wants("time") && netTimeValid()) {
      time_t c = time(nullptr);
      struct tm tm;
      localtime_r(&c, &tm);
      for (auto& r : autoRules)
        if (r.minute == tm.tm_hour * 60 + tm.tm_min && (r.days >> tm.tm_wday & 1) && r.day != tm.tm_yday) { r.day = tm.tm_yday; fire(r, r.key, "time"); }
    }
  }
  if (autoRules.empty()) return;
  for (auto& r : autoRules) {
    if (r.pin < 0) continue;
    uint32_t c = hwCount(r.pin, r.edge);
    if (c == r.count) continue;
    bool quiet = (int32_t)(now - r.quiet) < 0;
    r.count = c;
    r.quiet = now + r.debounce;           // contacts bounce: start the pause again
    String v(digitalRead(r.pin));
    if (!quiet && (!r.hasFilter || r.filter == v)) fire(r, v, "gpio" + String(r.pin));
  }
#if LC_WITH_LINK
  int id, rssi;
  String a, b;
  if (wants("ws")) for (int i = 0; i < 8 && wsNext(id, b); i++) autoEvent("ws", String(), String(id), b);
  if (wants("espnow")) for (int i = 0; i < 8 && espnowRecv(a, b, rssi); i++) autoEvent("espnow", a, a, b);
  for (int u = 1; u <= 2; u++) {
    const char* src = u == 1 ? "uart1" : "uart2";
    if (!wants(src) || !uartReady(u)) continue;
    uartLine[u] += uartRead(u, 256);
    for (int e; (e = uartLine[u].indexOf('\n')) >= 0;) {
      String l = uartLine[u].substring(0, e);
      uartLine[u].remove(0, e + 1);
      l.trim();
      if (l.length()) autoEvent(src, String(), src, l);
    }
    if (uartLine[u].length() > 1024) uartLine[u] = String();
  }
#endif
#if LC_WITH_BLE
  if (wants("ble")) for (int i = 0; i < 8 && bleNext(a, b); i++) autoEvent("ble", a, a, b);
#endif
  if (wants("mqtt")) mqttTick();
}
void autoStop() {
  load(String());
  autoText = String();
  autoNext = 0;
}
void autoShow(Print& out) {
  for (auto& r : autoRules) out.printf_P(PSTR("on %s %s: %lu times\n"), r.src.c_str(), r.key.c_str(), (unsigned long)r.fired);
  if (wants("mqtt")) out.println(mqttUp ? F("(MQTT connected)") : F("(MQTT not connected)"));
}
#endif
