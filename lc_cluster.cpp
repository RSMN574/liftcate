// lc_cluster.cpp : several boards that work together. Boards with the same key find each other
// (UDP 5690) and run each other's commands (TCP 5691). Every request and answer carries an
// HMAC-SHA256 over fresh random numbers from both sides, so only holders of the key can use it and
// nothing can be replayed. The content itself is not encrypted.
//
//   server: "LCC1 NONCE\n"      client: "KIND NONCE LEN MAC\n" + payload      server: "RC LEN MAC\n" + output
//   KIND x: run the payload as a command, f: PATH\n and the content of a file
#include "lc_link.h"
#if LC_WITH_CLUSTER
#include <WiFi.h>
#include <WiFiUdp.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <mbedtls/md.h>
#include "lc_cmds.h"
#include "lc_job.h"
#include "lc_net.h"

static const char CL_CONF[] = "/etc/cluster.conf";      // key= name= nodes=IP,IP (boards that broadcasts do not reach)
#define CL_UDP 5690
#define CL_TCP 5691
#define CL_MAX (512 * 1024)       // longest request (a file)
#define CL_SLOTS 2                // jobs at a time for each board

struct ClNode { String name; IPAddress ip; uint32_t seen; int jobs, freeKB; };
struct ClServe {                  // a request from another board
  int fd = -1;
  uint32_t since = 0;
  String ns, nc, rx, tx;
  char kind = 0;
  int need = -1, pid = 0;
  size_t sent = 0;
  std::shared_ptr<String> out;
};
static String clKey, clName, clExtra;
static std::vector<ClNode> clNodes;
static ClServe clServes[6];
static int clListen = -1;
static WiFiUDP clUdp;
static uint32_t clNext;
static bool clUp;

static String hex(const uint8_t* b, int n) {
  String s;
  char t[3];
  for (int i = 0; i < n; i++) { snprintf(t, 3, "%02x", b[i]); s += t; }
  return s;
}
static String nonce() { uint8_t b[16]; esp_fill_random(b, 16); return hex(b, 16); }
static String mac(const String& head, const String& body) {
  uint8_t o[32];
  mbedtls_md_context_t c;
  mbedtls_md_init(&c);
  mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&c, (const uint8_t*)clKey.c_str(), clKey.length());
  mbedtls_md_hmac_update(&c, (const uint8_t*)head.c_str(), head.length());
  mbedtls_md_hmac_update(&c, (const uint8_t*)body.c_str(), body.length());
  mbedtls_md_hmac_finish(&c, o);
  mbedtls_md_free(&c);
  return hex(o, 32);
}
static bool same(const String& a, const String& b) {     // takes as long wherever they differ
  uint8_t d = a.length() != b.length();
  for (size_t i = 0; i < a.length() && i < b.length(); i++) d |= a[i] ^ b[i];
  return !d;
}
static String field(String& s) {
  int i = s.indexOf(' ');
  String f = i < 0 ? s : s.substring(0, i);
  s = i < 0 ? String() : s.substring(i + 1);
  return f;
}
static bool loadConf() {
  String c = fsReadFile(CL_CONF);
  clKey = linkConf(c, "key");
  clName = linkConf(c, "name");
  clExtra = linkConf(c, "nodes");
  if (!clName.length()) clName = shellHostname();
  return clKey.length() >= 8;
}
static void nodeSeen(const String& name, IPAddress ip, int jobs, int kb) {
  for (auto& n : clNodes) if (n.name == name) { n.ip = ip; n.seen = millis(); n.jobs = jobs; n.freeKB = kb; return; }
  if (clNodes.size() < 32) { clNodes.push_back({name, ip, (uint32_t)millis(), jobs, kb}); klog(String(F("clusterd: found ")) + name + ' ' + ip.toString()); }
}
static int busyJobs() {
  int n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) n += procs[i].pid && procs[i].type == P_JOB;
  return n;
}
static std::vector<ClNode> liveNodes() {                 // this board first
  std::vector<ClNode> v;
  v.push_back({clName, IPAddress(127, 0, 0, 1), (uint32_t)millis(), busyJobs(), (int)(ESP.getFreeHeap() / 1024)});
  for (auto& n : clNodes) if (millis() - n.seen < 20000) v.push_back(n);
  return v;
}
static int recvInto(int fd, String& s, int most) {       // bytes read, 0: nothing yet, -1: closed
  int t = 0;
  while (t < most) {
    char b[1024];
    int n = recv(fd, b, min<int>(sizeof b, most - t), MSG_DONTWAIT);
    if (n > 0) { s.concat(b, n); t += n; continue; }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return t;
    return t ? t : -1;
  }
  return t;
}
static bool sendSome(int fd, const String& s, size_t& at) {   // false: broken
  while (at < s.length()) {
    int n = send(fd, s.c_str() + at, min<size_t>(4096, s.length() - at), MSG_DONTWAIT);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOTCONN || errno == EINPROGRESS;
    at += n;
  }
  return true;
}

// ---------------------------------------------------------------- the service
bool clusterdWanted() { return LittleFS.exists(CL_CONF); }
static void drop(ClServe& c) {
  if (c.pid) { int p = c.pid; c.pid = 0; procKill(p, 9); }    // nobody waits for it any more
  if (c.fd >= 0) close(c.fd);
  c = ClServe();
}
static void answer(ClServe& c, int rc, const String& out) {
  String h = String(rc) + ' ' + out.length();
  c.tx = h + ' ' + mac("R " + c.ns + ' ' + c.nc + ' ' + h + '\n', out) + '\n' + out;
  c.rx = String();
  c.since = millis();
}
void clusterProcExit(int pid, int code) {
  for (auto& c : clServes) if (c.pid == pid && c.fd >= 0) { c.pid = 0; answer(c, code, *c.out); c.out.reset(); }
}
void clusterdStart() {
  if (clUp) return;
  if (!loadConf()) { klog(F("clusterd: no key: cluster join KEY")); return; }
  clListen = socket(AF_INET, SOCK_STREAM, 0);
  int on = 1;
  setsockopt(clListen, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(CL_TCP);
  if (clListen < 0 || bind(clListen, (sockaddr*)&a, sizeof a) || listen(clListen, 4)) { klog(F("clusterd: port is in use")); if (clListen >= 0) close(clListen); clListen = -1; return; }
  fcntl(clListen, F_SETFL, fcntl(clListen, F_GETFL, 0) | O_NONBLOCK);
  clUdp.begin(CL_UDP);
  clNext = millis();
  clUp = true;
}
void clusterdStop() {
  if (!clUp) return;
  clUp = false;
  for (auto& c : clServes) drop(c);
  close(clListen);
  clListen = -1;
  clUdp.stop();
  clNodes.clear();
}
static void announce(IPAddress to, const String& t) {
  if (to == IPAddress()) return;
  clUdp.beginPacket(to, CL_UDP);
  clUdp.write((const uint8_t*)t.c_str(), t.length());
  clUdp.endPacket();
}
static void request(ClServe& c, const String& body) {
  if (c.kind == 'x') {
    ShellCtx ctx;
    ctx.user = "root";
    ctx.cwd = "/root";
    c.out = std::make_shared<String>();
    Proc* p = jobSpawn(body, body, nullptr, ctx, 1, -1, false);
    if (!p || !p->job) { answer(c, 126, F("cluster: no free process\n")); return; }
    p->job->jout.keep = c.out;
    c.pid = p->pid;
    return;
  }
  int nl = body.indexOf('\n');
  String path = nl > 0 ? body.substring(0, nl) : String();
  bool ok = path.startsWith("/") && path.indexOf("..") < 0 && fsMkdirs(fsDirname(path)) && fsWriteFile(path, body.substring(nl + 1));
  answer(c, ok ? 0 : 1, ok ? String() : "cannot write " + path + '\n');
}
static void serve(ClServe& c) {
  if (c.tx.length()) {
    if (!sendSome(c.fd, c.tx, c.sent)) { drop(c); return; }
    if (c.sent < c.tx.length()) { if (millis() - c.since > 30000) drop(c); return; }
    c.tx = String();
    c.sent = 0;
    if (c.nc.length()) drop(c);          // that was the answer
    return;
  }
  char b;
  if (c.pid) { int n = recv(c.fd, &b, 1, MSG_DONTWAIT); if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) drop(c); return; }
  if (recvInto(c.fd, c.rx, 32768) < 0 || millis() - c.since > (c.need < 0 ? 5000 : 60000)) { drop(c); return; }
  static String wantMac[6];
  String& want = wantMac[&c - clServes];
  if (c.need < 0) {
    int nl = c.rx.indexOf('\n');
    if (nl < 0) { if (c.rx.length() > 256) drop(c); return; }
    String h = c.rx.substring(0, nl);
    c.rx.remove(0, nl + 1);
    String k = field(h);
    c.nc = field(h);
    c.need = field(h).toInt();
    want = h;
    c.kind = k[0];
    if (k.length() != 1 || (c.kind != 'x' && c.kind != 'f') || c.nc.length() != 32 || c.need < 0 || c.need > CL_MAX) { drop(c); return; }
  }
  if ((int)c.rx.length() < c.need) return;
  String body = std::move(c.rx);
  c.rx = String();
  body.remove(c.need);
  if (!same(mac(String("Q ") + c.ns + ' ' + c.nc + ' ' + c.kind + ' ' + c.need + '\n', body), want)) {
    klog(F("clusterd: refused a request with a wrong key"));
    drop(c);
    return;
  }
  request(c, body);
}
void clusterdTick() {
  if (!clUp) return;
  uint32_t now = millis();
  if ((int32_t)(now - clNext) >= 0) {
    clNext = now + 5000;
    String t = String(F("LCC1 ")) + clName + ' ' + busyJobs() + ' ' + ESP.getFreeHeap() / 1024;
    t += ' ' + mac("A " + t, String());
    if (WiFi.status() == WL_CONNECTED) announce(WiFi.broadcastIP(), t);
    if (WiFi.getMode() & WIFI_AP) announce(WiFi.softAPBroadcastIP(), t);
    String l = clExtra;
    while (l.length()) {
      int k = l.indexOf(',');
      IPAddress ip;
      if (ip.fromString(k < 0 ? l : l.substring(0, k))) announce(ip, t);
      l = k < 0 ? String() : l.substring(k + 1);
    }
  }
  for (int i = 0; i < 8 && clUdp.parsePacket() > 0; i++) {
    char b[200];
    int n = clUdp.read(b, sizeof b - 1);
    if (n <= 0) continue;
    b[n] = 0;
    String t(b);
    int sp = t.lastIndexOf(' ');
    if (sp < 0 || !t.startsWith("LCC1 ") || !same(t.substring(sp + 1), mac("A " + t.substring(0, sp), String()))) continue;
    t = t.substring(5, sp);
    String name = field(t);
    int jobs = field(t).toInt();
    if (name != clName && name.length()) nodeSeen(name, clUdp.remoteIP(), jobs, t.toInt());
  }
  int fd = accept(clListen, nullptr, nullptr);
  if (fd >= 0) {
    ClServe* f = nullptr;
    for (auto& c : clServes) if (c.fd < 0) f = &c;
    if (!f) close(fd);
    else {
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
      *f = ClServe();
      f->fd = fd;
      f->since = now;
      f->ns = nonce();
      f->tx = "LCC1 " + f->ns + '\n';
    }
  }
  for (auto& c : clServes) if (c.fd >= 0) serve(c);
}

// ---------------------------------------------------------------- run, map, push
struct ClTask { String body; int pin = -1, tries = 0, rc = 0; char st = 'w'; String out, node; };   // st: w waits, r runs, d done
struct ClConn { int fd = -1, task = -1, node = -1; uint32_t since = 0; String rx, tx, ns, nc; size_t sent = 0; };

class ClusterTask : public StepCmd {
 public:
  char kind = 'x', show = 'p';           // show: p plain, h with the name of the board, j JSON
  uint32_t limit = 60000;
  std::vector<ClTask> tasks;
  std::vector<ClNode> nodes = liveNodes();
  std::vector<uint8_t> bad = std::vector<uint8_t>(nodes.size());
  ~ClusterTask() { for (auto& c : conns) if (c.fd >= 0) close(c.fd); }

  int step(Print& out, uint32_t& waitMs) override {
    waitMs = 5;
    for (auto& c : conns) if (c.fd >= 0) work(c);
    for (int i = 0; i < (int)tasks.size(); i++) if (tasks[i].st == 'w' && !start(i)) break;
    while (shown < tasks.size() && tasks[shown].st == 'd') {      // in order
      ClTask& t = tasks[shown];
      if (show == 'j') out.print(String(shown ? ",\n" : "[") + "{\"node\":" + quote(t.node) + ",\"rc\":" + t.rc + ",\"out\":" + quote(t.out) + '}');
      else {
        if (show == 'h') out.println("== " + t.node + (t.rc ? " (exit " + String(t.rc) + ")" : String()));
        else if (t.rc && !t.out.length()) out.println("cluster: " + t.node + ": exit " + t.rc);
        out.print(t.out);
        if (t.out.length() && !t.out.endsWith("\n")) out.println();
      }
      out.flush();
      worst = max(worst, t.rc);
      t.body = t.out = String();
      shown++;
    }
    if (shown < tasks.size()) return -1;
    if (show == 'j') out.println(']');
    return worst > 255 ? 1 : worst;
  }
  static String quote(const String& s) {
    String o = "\"";
    for (size_t i = 0; i < s.length(); i++) {
      uint8_t c = s[i];
      if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
      else if (c == '\n') o += "\\n";
      else if (c < 32) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
      else o += (char)c;
    }
    return o + '"';
  }

 private:
  ClConn conns[8];
  size_t shown = 0;
  int worst = 0;

  bool start(int i) {                    // false: no free connection now
    ClTask& t = tasks[i];
    ClConn* f = nullptr;
    int used[33] = {}, best = -1;
    for (auto& c : conns) { if (c.fd < 0) f = &c; else used[c.node]++; }
    if (!f) return false;
    bool any = false;
    for (int n = 0; n < (int)nodes.size(); n++) {
      if (bad[n] > 1 || (t.pin >= 0 && t.pin != n)) continue;
      any = true;
      if (used[n] < CL_SLOTS && (best < 0 || used[n] < used[best])) best = n;
    }
    if (!any || t.tries > 3) { t.st = 'd'; t.rc = 255; if (!t.out.length()) t.out = F("no board could do it\n"); return true; }
    if (best < 0) return t.pin >= 0;     // its board is busy, but the next one may wait for another
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(CL_TCP);
    a.sin_addr.s_addr = (uint32_t)nodes[best].ip;
    *f = ClConn();
    f->fd = fd;
    f->task = i;
    f->node = best;
    f->since = millis();
    t.st = 'r';
    t.node = nodes[best].name;
    t.tries++;
    if (connect(fd, (sockaddr*)&a, sizeof a) < 0 && errno != EINPROGRESS) fail(*f, F("no connection"));
    return true;
  }
  void fail(ClConn& c, const String& why) {
    ClTask& t = tasks[c.task];
    close(c.fd);
    c.fd = -1;
    bad[c.node]++;
    t.out = t.node + ": " + why + '\n';
    t.st = 'w';                          // another board tries it, if one may
    if (t.pin >= 0) { t.st = 'd'; t.rc = 255; }
  }
  void work(ClConn& c) {
    ClTask& t = tasks[c.task];
    uint32_t age = millis() - c.since;
    int got = recvInto(c.fd, c.rx, 32768);
    if (got < 0 && errno == ENOTCONN && age < 4000) return;      // still connecting
    if (!c.ns.length()) {
      int nl = c.rx.indexOf('\n');
      if (nl < 0) { if (got < 0 || age > 4000) fail(c, F("no answer")); return; }
      if (!c.rx.startsWith("LCC1 ") || nl != 37) { fail(c, F("not a cluster board")); return; }
      c.ns = c.rx.substring(5, nl);
      c.rx.remove(0, nl + 1);
      c.nc = nonce();
      String h = String(kind) + ' ' + c.nc + ' ' + t.body.length();
      c.tx = h + ' ' + mac(String("Q ") + c.ns + ' ' + c.nc + ' ' + kind + ' ' + t.body.length() + '\n', t.body) + '\n' + t.body;
      c.since = millis();
    }
    if (c.sent < c.tx.length() && !sendSome(c.fd, c.tx, c.sent)) { fail(c, F("connection lost (is the key the same?)")); return; }
    int nl = c.rx.indexOf('\n');
    if (nl > 0) {
      String h = c.rx.substring(0, nl);
      int a = h.indexOf(' '), b = h.lastIndexOf(' '), len = h.substring(a + 1).toInt();
      if (a < 1 || b <= a || len < 0 || len > 70000) { fail(c, F("bad answer")); return; }
      if ((int)c.rx.length() - nl - 1 >= len) {
        String body = c.rx.substring(nl + 1, nl + 1 + len);
        if (!same(mac("R " + c.ns + ' ' + c.nc + ' ' + h.substring(0, b) + '\n', body), h.substring(b + 1))) { fail(c, F("the answer has a wrong signature")); return; }
        t.rc = h.toInt();
        t.out = std::move(body);
        t.st = 'd';
        close(c.fd);
        c.fd = -1;
        return;
      }
    }
    if (got < 0) { fail(c, F("connection lost (is the key the same?)")); return; }
    if (millis() - c.since > limit) {    // the command hangs: elsewhere it would too
      close(c.fd);
      c.fd = -1;
      t.st = 'd';
      t.rc = 124;
      t.out = t.node + F(": no result in time (-t SEC)\n");
    }
  }
};
struct ClMsg : StepCmd {
  String m;
  explicit ClMsg(const String& t) : m(t) {}
  int step(Print& out, uint32_t&) override { out.println(m); return 1; }
};
static bool plainItem(const String& s) {
  for (size_t i = 0; i < s.length(); i++) if (strchr("'\"`$;|&<>()\\\n", s[i])) return false;
  return true;
}
StepCmd* clusterStepNew(ShellCtx& s, int argc, String* argv) {
  String sub = argc > 1 ? argv[1] : String(), node;
  if (sub != "run" && sub != "map" && sub != "push") return nullptr;
  if (s.user != "root") return new ClMsg(F("cluster: permission denied (are you root?)"));
  if (!clUp) return new ClMsg(F("cluster: not running: cluster join KEY"));
  std::unique_ptr<ClusterTask> t(new ClusterTask);
  if (sub != "map") t->show = 'h';
  int i = 2;
  for (; i < argc && argv[i][0] == '-'; i++) {
    if (argv[i] == "-json") t->show = 'j';
    else if (argv[i] == "-n" && i + 1 < argc) node = argv[++i];
    else if (argv[i] == "-t" && i + 1 < argc) t->limit = max(1L, argv[++i].toInt()) * 1000;
    else { i = argc; break; }
  }
  if (i >= argc || (sub == "map" && i + 1 >= argc))
    return new ClMsg(F("usage: cluster run [-n BOARD] [-t SEC] [-json] COMMAND...      on every board (or one)\n"
                       "       cluster map [-t SEC] [-json] \"COMMAND {}\" ITEM...        once per item, shared among the boards; 1..100 is a range\n"
                       "       cluster push [-n BOARD] FILE [PATH]                      copy a file to every other board"));
  int pin = -1;
  if (node.length()) {
    for (int k = 0; k < (int)t->nodes.size(); k++) if (t->nodes[k].name == node) pin = k;
    if (pin < 0) return new ClMsg("cluster: no board named " + node + F(" (cluster nodes)"));
  }
  if (sub == "map") {
    String cmd = argv[i++];
    if (cmd.indexOf("{}") < 0) cmd += " {}";
    for (; i < argc; i++) {
      int d = argv[i].indexOf("..");
      long a = argv[i].toInt(), b = d > 0 ? argv[i].substring(d + 2).toInt() : 0;
      bool range = d > 0 && isDigit(argv[i][d - 1]) && isDigit(argv[i][argv[i].length() - 1]);
      if (range && labs(b - a) > 9999) return new ClMsg(F("cluster: at most 10000 items"));
      for (long k = a;; k += b < a ? -1 : 1) {
        String item = range ? String(k) : argv[i];
        if (!plainItem(item)) return new ClMsg("cluster: an item cannot contain quotes or $;|&<>(): " + item);
        ClTask c;
        c.body = cmd;
        c.body.replace("{}", item);
        t->tasks.push_back(c);
        if (!range || k == b) break;
      }
    }
    return t.release();
  }
  String body;
  if (sub == "run") body = i + 1 == argc ? argv[i] : linkJoin(i, argc, argv);
  else {
    String from = P(argv[i]), to = i + 1 < argc ? argv[i + 1] : from;
    if (!to.startsWith("/")) to = P(to);
    String data;
    if (!LittleFS.exists(from) || fsIsDir(from)) return new ClMsg("cluster: " + from + F(": No such file"));
    data = fsReadFile(from);
    body = to + '\n' + data;
    if (body.length() > CL_MAX) return new ClMsg(F("cluster: at most 512 KB"));
    t->kind = 'f';
  }
  for (int k = 0; k < (int)t->nodes.size(); k++) {
    if (pin >= 0 ? k != pin : sub == "push" && k == 0) continue;
    ClTask c;
    c.body = body;
    c.pin = k;
    t->tasks.push_back(c);
  }
  if (t->tasks.empty()) return new ClMsg(F("cluster: no other board is there"));
  return t.release();
}
int cmd_cluster(ARGS) {
  (void)in;
  if (StepCmd* t = clusterStepNew(s, argc, argv)) return stepCmdRun(t, out);
  String sub = argc > 1 ? argv[1] : String();
  if (sub == "nodes" || sub == "status") {
    if (!clUp) { out.println(F("cluster: not running: cluster join KEY")); return 1; }
    bool js = argc > 2 && argv[2] == "-json";
    int n = 0;
    for (auto& k : liveNodes()) {
      if (js) out.print(String(n ? "," : "[") + "{\"node\":" + ClusterTask::quote(k.name) + ",\"ip\":\"" + k.ip.toString() + "\",\"jobs\":" + k.jobs + ",\"free_kb\":" + k.freeKB + '}');
      else out.printf_P(PSTR("%-20s %-15s %2d jobs %6d KB free%s\n"), k.name.c_str(), n ? k.ip.toString().c_str() : WiFi.localIP().toString().c_str(), k.jobs, k.freeKB, n ? "" : "  (this board)");
      n++;
    }
    if (js) out.println(']');
    return 0;
  }
  if (!needRoot(s, out, "cluster")) return 1;
  if (sub == "join" && argc > 2) {
    if (argv[2].length() < 8 || argv[2].indexOf('\n') >= 0) { out.println(F("cluster: the key needs 8 characters or more")); return 1; }
    String name = argc > 3 ? argv[3] : shellHostname();
    if (name.indexOf(' ') >= 0 || name.length() > 32) { out.println(F("cluster: bad name")); return 1; }
    String c = "key=" + argv[2] + "\nname=" + name + "\nnodes=" + linkConf(fsReadFile(CL_CONF), "nodes") + '\n';
    if (!fsWriteFile(CL_CONF, c)) { out.println(F("cluster: cannot write the settings")); return 1; }
    permSet(CL_CONF, 0600, "root", "root");
    serviceStop("clusterd");
    serviceStart("clusterd");
    out.println("joined as " + name + F(". Every board needs the same key and a name of its own.\nWhoever has the key can run commands as root on all of them."));
    return 0;
  }
  if (sub == "add" && argc > 2) {        // a board in another network
    IPAddress ip;
    if (!ip.fromString(argv[2])) { out.println(F("cluster: an IP address, please")); return 1; }
    String old = fsReadFile(CL_CONF), l = linkConf(old, "nodes");
    if (!old.length()) { out.println(F("cluster: join first")); return 1; }
    fsWriteFile(CL_CONF, "key=" + linkConf(old, "key") + "\nname=" + linkConf(old, "name") + "\nnodes=" + (l.length() ? l + ',' : String()) + argv[2] + '\n');
    loadConf();
    return 0;
  }
  if (sub == "leave") { serviceStop("clusterd"); LittleFS.remove(CL_CONF); return 0; }
  out.println(F("usage: cluster join KEY [NAME] | add IP | leave | nodes [-json]\n"
                "       cluster run | map | push   (each explains itself)"));
  return 1;
}
#endif
