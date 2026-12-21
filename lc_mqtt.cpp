// liftcate - a tiny Linux-like system for ESP8266
// lc_mqtt.cpp : MQTT 3.1.1 client, QoS 0, plus the `mqtt` shell command
#include "lc_mqtt.h"
#include "lc_cmds.h"
#include "lc_fs.h"
#include "lc_kernel.h"
#include "lc_shell.h"
#include "lc_job.h"

static const size_t MQTT_MAX_PKT = 2048;  // bigger incoming messages are dropped

static void putStr(std::vector<uint8_t>& b, const String& s) {
  b.push_back(s.length() >> 8);
  b.push_back(s.length() & 0xff);
  b.insert(b.end(), s.c_str(), s.c_str() + s.length());
}

bool MqttClient::sendPacket(uint8_t type, const std::vector<uint8_t>& body) {
  uint8_t hdr[5];
  int n = 0;
  hdr[n++] = type;
  size_t len = body.size();
  do {
    uint8_t d = len % 128;
    len /= 128;
    hdr[n++] = d | (len ? 0x80 : 0);
  } while (len && n < 5);
  if (cl.write(hdr, n) != (size_t)n) return false;
  if (body.size() && cl.write(body.data(), body.size()) != body.size()) return false;
  lastTx = millis();
  return true;
}

int MqttClient::readPacket(uint8_t& type, std::vector<uint8_t>& body) {
  while (skip && cl.available()) { cl.read(); skip--; }
  if (skip) return cl.connected() ? 0 : -1;
  while (cl.available() && rx.size() < MQTT_MAX_PKT + 5) rx.push_back(cl.read());
  if (rx.size() < 2) return cl.connected() ? 0 : -1;
  size_t len = 0, mul = 1, i = 1;
  for (;; i++) {
    if (i >= rx.size()) return 0;
    if (i > 4) return -1;
    len += (rx[i] & 0x7f) * mul;
    mul *= 128;
    if (!(rx[i] & 0x80)) break;
  }
  size_t total = i + 1 + len;
  if (len > MQTT_MAX_PKT) {  // too big for us: drop it, including the bytes still to come
    size_t have = rx.size() < total ? rx.size() : total;
    skip = total - have;
    rx.erase(rx.begin(), rx.begin() + have);
    return 0;
  }
  if (rx.size() < total) return 0;
  type = rx[0];
  body.assign(rx.begin() + i + 1, rx.begin() + total);
  rx.erase(rx.begin(), rx.begin() + total);
  return 1;
}

bool MqttClient::connect(const MqttConf& c, String& err) {
  close();
  if (WiFi.status() != WL_CONNECTED) { err = F("network is down"); return false; }
  if (!c.host.length()) { err = F("no broker: set host= in /etc/mqtt.conf or use -h"); return false; }
  cl.setTimeout(5000);
  if (!cl.connect(c.host.c_str(), c.port)) { err = "cannot reach " + c.host + ":" + c.port; return false; }
  cl.setNoDelay(true);
  String id = c.clientId.length() ? c.clientId : String(F("liftcate-")) + String(ESP.getChipId(), HEX) + "-" + String(millis() & 0xffff, HEX);
  std::vector<uint8_t> b;
  putStr(b, F("MQTT"));
  b.push_back(4);  // protocol level 3.1.1
  uint8_t flags = 0x02;  // clean session
  if (c.user.length()) flags |= 0x80;
  if (c.user.length() && c.pass.length()) flags |= 0x40;
  b.push_back(flags);
  b.push_back(keepAlive >> 8);
  b.push_back(keepAlive & 0xff);
  putStr(b, id);
  if (flags & 0x80) putStr(b, c.user);
  if (flags & 0x40) putStr(b, c.pass);
  if (!sendPacket(0x10, b)) { err = F("send failed"); close(); return false; }
  uint32_t t0 = millis();
  while (millis() - t0 < 5000) {
    uint8_t type;
    std::vector<uint8_t> body;
    int r = readPacket(type, body);
    if (r < 0) break;
    if (r == 0) { delay(10); continue; }
    if ((type & 0xf0) != 0x20 || body.size() < 2) continue;
    static const char* const WHY[] = {"", "unacceptable protocol version", "client id rejected",
                                      "server unavailable", "bad user name or password", "not authorized"};
    if (body[1] == 0) return true;
    err = String(F("broker refused: ")) + (body[1] < 6 ? WHY[body[1]] : "error");
    close();
    return false;
  }
  err = F("no answer from the broker");
  close();
  return false;
}

bool MqttClient::publish(const String& topic, const String& payload, bool retain) {
  std::vector<uint8_t> b;
  putStr(b, topic);
  b.insert(b.end(), payload.c_str(), payload.c_str() + payload.length());
  return sendPacket(0x30 | (retain ? 1 : 0), b);
}

bool MqttClient::subscribe(const String& topic) {
  std::vector<uint8_t> b;
  uint16_t id = nextId++;
  if (!nextId) nextId = 1;
  b.push_back(id >> 8);
  b.push_back(id & 0xff);
  putStr(b, topic);
  b.push_back(0);  // QoS 0
  return sendPacket(0x82, b);
}

int MqttClient::poll(String& topic, String& payload) {
  if (!cl.connected() && !cl.available()) return -1;
  if (millis() - lastTx > keepAlive * 500UL) sendPacket(0xC0, {});  // PINGREQ at half the keep-alive
  for (;;) {
    uint8_t type;
    std::vector<uint8_t> body;
    int r = readPacket(type, body);
    if (r <= 0) return r;
    if ((type & 0xf0) != 0x30 || body.size() < 2) continue;  // SUBACK, PINGRESP...
    size_t tl = (body[0] << 8) | body[1];
    if (2 + tl > body.size()) continue;
    size_t p = 2 + tl + (((type >> 1) & 3) ? 2 : 0);  // QoS>0 carries a packet id
    if (p > body.size()) continue;
    topic = "";
    topic.concat((const char*)body.data() + 2, tl);
    payload = "";
    payload.concat((const char*)body.data() + p, body.size() - p);
    return 1;
  }
}

void MqttClient::close() {
  if (cl.connected()) {
    uint8_t d[2] = {0xE0, 0};
    cl.write(d, 2);
  }
  cl.stop();
  rx.clear();
}

MqttConf mqttLoadConf() {
  MqttConf c;
  String t = fsReadFile("/etc/mqtt.conf");
  int st = 0;
  while (st < (int)t.length()) {
    int e = t.indexOf('\n', st);
    if (e < 0) e = t.length();
    String line = t.substring(st, e);
    st = e + 1;
    line.trim();
    int q = line.indexOf('=');
    if (line.startsWith("#") || q < 0) continue;
    String k = line.substring(0, q), v = line.substring(q + 1);
    k.trim();
    v.trim();
    if (k == F("host")) c.host = v;
    else if (k == F("port")) c.port = v.toInt();
    else if (k == F("user")) c.user = v;
    else if (k == F("pass")) c.pass = v;
    else if (k == F("client")) c.clientId = v;
  }
  return c;
}

// ---------------------------------------------------------------- shell command
static void mqttUsage(Print& out) {
  out.println(F("usage: mqtt pub [-r] <topic> <message...>   publish (-r: retained)"));
  out.println(F("       mqtt sub <topic> [topic...]          print messages until Ctrl-C (+ and # wildcards)"));
  out.println(F("       mqtt config                          show /etc/mqtt.conf settings"));
  out.println(F("options: -h host  -p port  -u user  -P password  -i client-id"));
  out.println(F("example /etc/mqtt.conf:  host=192.168.0.10  port=1883  user=..  pass=.."));
}

static void mqttArgs(int argc, String* argv, MqttConf& c, bool& retain, std::vector<String>& pos) {
  for (int i = 1; i < argc; i++) {
    const String& a = argv[i];
    bool hasVal = i + 1 < argc;
    if (a == "-h" && hasVal) c.host = argv[++i];
    else if (a == "-p" && hasVal) c.port = argv[++i].toInt();
    else if (a == "-u" && hasVal) c.user = argv[++i];
    else if (a == "-P" && hasVal) c.pass = argv[++i];
    else if (a == "-i" && hasVal) c.clientId = argv[++i];
    else if (a == "-r") retain = true;
    else pos.push_back(a);
  }
}

// mqtt sub: connect and subscribe in the first step, then look for messages every 50 ms
class MqttSubTask : public StepCmd {
 public:
  MqttConf c;
  std::vector<String> topics;
  MqttClient m;
  bool up = false;
  ~MqttSubTask() { m.close(); }
  int step(Print& out, uint32_t& waitMs) override {
    if (!up) {
      String err;
      if (!m.connect(c, err)) { out.println(String(F("mqtt: ")) + err); return 1; }
      for (auto& t : topics)
        if (!m.subscribe(t)) { out.println(F("mqtt: subscribe failed")); return 1; }
      out.printf_P(PSTR("mqtt: listening on %s:%u, Ctrl-C to stop\n"), c.host.c_str(), c.port);
      out.flush();
      up = true;
    }
    for (int n = 0; n < 8; n++) {
      String t, p;
      int r = m.poll(t, p);
      if (r < 0) { out.println(F("mqtt: connection lost")); return 1; }
      if (r == 0) break;
      out.print(t);
      out.print(' ');
      out.println(p);
      out.flush();
    }
    waitMs = 50;
    return -1;
  }
};

StepCmd* mqttSubNew(int argc, String* argv) {
  MqttSubTask* t = new MqttSubTask;
  t->c = mqttLoadConf();
  bool retain = false;
  mqttArgs(argc, argv, t->c, retain, t->topics);
  if (t->topics.size() < 2 || t->topics[0] != "sub") { delete t; return nullptr; }
  t->topics.erase(t->topics.begin());
  return t;
}

int cmd_mqtt(ARGS) {
  (void)s;
  MqttConf c = mqttLoadConf();
  bool retain = false;
  std::vector<String> pos;
  mqttArgs(argc, argv, c, retain, pos);
  if (pos.empty()) { mqttUsage(out); return 1; }
  String op = pos[0];
  if (op == "config") {
    out.printf_P(PSTR("host=%s\nport=%u\nuser=%s\npass=%s\n"), c.host.c_str(), c.port, c.user.c_str(),
                 c.pass.length() ? "(set)" : "");
    return 0;
  }
  if ((op != "pub" && op != "sub") || pos.size() < 2 || (op == "pub" && pos.size() < 3 && !in)) {
    mqttUsage(out);
    return 1;
  }
  if (op == "sub") return stepCmdRun(mqttSubNew(argc, argv), out);
  MqttClient m;
  String err;
  if (!m.connect(c, err)) { out.println(String(F("mqtt: ")) + err); return 1; }
  String msg;
  if (pos.size() >= 3) {
    for (size_t i = 2; i < pos.size(); i++) { if (i > 2) msg += ' '; msg += pos[i]; }
  } else {
    msg = *in;  // `echo 24.5 | mqtt pub room/temp`
    msg.trim();
  }
  bool ok = m.publish(pos[1], msg, retain);
  m.close();
  if (!ok) { out.println(F("mqtt: publish failed")); return 1; }
  return 0;
}
