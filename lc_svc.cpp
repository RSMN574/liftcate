// lc_svc.cpp : the svcd daemon - your own background services and automation rules
//
// /etc/services/<name>.conf (one file per service):
//   exec    = python /root/logger.py     the command (a script, python, basic, any command)
//   user    = root                       runs as this user, in their home directory
//   restart = on-failure                 always | on-failure | no
//   delay   = 5                          seconds before a restart
//   enabled = yes                        start at boot
// Output goes to /var/log/<name>.log. `service <name> start|stop|restart|status|enable|disable|log`.
// A service that fails 5 times within a minute is given up (like systemd's start limit).
//
// /etc/rules.conf (checked every few seconds):
//   interval 5                           seconds between checks
//   let temp = dht 4                     a value: the first number the command prints
//   let hum[2] = dht 4                   [2]: the second number
//   when temp > 30 do gpio write 5 1     runs once each time the condition becomes true
//   when temp < 28 and hour >= 8 do gpio write 5 0
// Built-in values: hour minute weekday (local time), uptime (s), heap (bytes free).
// Operators: < <= > >= == != , joined with and / or. `rules` shows values, `rules check` runs now.
#include "lc_config.h"
#include "lc_svc.h"
#include <vector>
#include <time.h>
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_job.h"
#include "lc_shell.h"
#include "lc_auth.h"
#include "lc_auto.h"

static const char SVC_DIR[] PROGMEM = "/etc/services";
static const char RULES[] PROGMEM = "/etc/rules.conf";

// ------------------------------------------------------------ logs
String logStamp() {
  time_t t = time(nullptr);
  char b[24];
  if (t > 1600000000) strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", localtime(&t));
  else snprintf_P(b, sizeof b, PSTR("+%lus"), (unsigned long)(millis() / 1000));
  return String(b);
}

void logAppend(const String& path, const String& text) {
  File f = LittleFS.open(path, "a");
  if (!f) return;
  if (f.size() > 16384) {  // rotate: keep one old copy
    f.close();
    String old = path + ".1";
    LittleFS.remove(old);
    LittleFS.rename(path, old);
    f = LittleFS.open(path, "a");
    if (!f) return;
  }
  f.print(text);
  f.close();
}

#if LC_WITH_SVC
// ------------------------------------------------------------ config files
static String confGet(const String& conf, const char* key, const char* def) {
  int at = 0;
  while (at < (int)conf.length()) {
    int e = conf.indexOf('\n', at);
    if (e < 0) e = conf.length();
    String l = conf.substring(at, e);
    at = e + 1;
    l.trim();
    if (!l.length() || l[0] == '#') continue;
    int eq = l.indexOf('=');
    if (eq < 0) continue;
    String k = l.substring(0, eq);
    k.trim();
    if (k != key) continue;
    String v = l.substring(eq + 1);
    v.trim();
    return v;
  }
  return String(def);
}
static String confPath(const String& name) { return String(FPSTR(SVC_DIR)) + '/' + name + F(".conf"); }
static bool yes(const String& v) { return v == F("yes") || v == F("true") || v == F("1") || v == F("on"); }

// ------------------------------------------------------------ user services
struct USvc {
  String name;
  int16_t pid = 0;
  bool want = false;        // should be running
  uint32_t restartAt = 0;   // millis of the next start, 0 none
  uint32_t failStart = 0;   // first failure in the current minute
  uint8_t fails = 0;
  int lastRc = 0;
  uint16_t starts = 0;
};
static std::vector<USvc> usvcs;
static bool svcUp = false;

static USvc* usvcFind(const String& name, bool create) {
  for (auto& u : usvcs) if (u.name == name) return &u;
  if (!create || usvcs.size() >= 12) return nullptr;
  usvcs.push_back(USvc());
  usvcs.back().name = name;
  return &usvcs.back();
}

bool usvcExists(const String& name) {
  if (!name.length() || name.indexOf('/') >= 0) return false;
  String p = confPath(name);
  return LittleFS.exists(p) && !fsIsDir(p);
}

static bool usvcLaunch(USvc& u) {
  String conf = fsReadFile(confPath(u.name));
  String cmd = confGet(conf, "exec", "");
  if (!cmd.length()) { klog(String(F("svcd: ")) + u.name + F(": no exec= line")); return false; }
  ShellCtx ctx;
  ctx.user = confGet(conf, "user", "root");
  if (!authUserExists(ctx.user)) { klog(String(F("svcd: ")) + u.name + F(": no such user ") + ctx.user); return false; }
  ctx.cwd = homeOf(ctx.user);
  Proc* p = jobSpawn(cmd, u.name, nullptr, ctx, 1, -1, false);
  if (!p) { klog(String(F("svcd: ")) + u.name + F(": no free process slot")); return false; }
  String log = String(F("/var/log/")) + u.name + F(".log");
  if (p->job) p->job->jout.logFile = log;
  u.pid = p->pid;
  u.starts++;
  logAppend(log, String(F("-- ")) + logStamp() + F(" started (pid ") + p->pid + F("): ") + cmd + '\n');
  klog(String(F("svcd: started ")) + u.name + F(" (pid ") + p->pid + ')');
  return true;
}

static void usvcStop(USvc& u) {
  u.want = false;
  u.restartAt = 0;
  if (u.pid) {
    int pid = u.pid;
    u.pid = 0;  // not a failure: don't restart
    procKill(pid, 15);
    klog(String(F("svcd: stopped ")) + u.name);
  }
}

void svcProcExit(int pid, int code) {
  for (auto& u : usvcs) {
    if (u.pid != pid) continue;
    u.pid = 0;
    u.lastRc = code;
    String log = String(F("/var/log/")) + u.name + F(".log");
    logAppend(log, String(F("-- ")) + logStamp() + F(" exited with code ") + code + '\n');
    if (!u.want || !svcUp) return;
    String conf = fsReadFile(confPath(u.name));
    String pol = confGet(conf, "restart", "on-failure");
    if (pol == F("no") || (pol != F("always") && code == 0)) { u.want = false; return; }
    uint32_t now = millis();
    if (!u.fails || now - u.failStart > 60000) { u.failStart = now; u.fails = 0; }
    if (++u.fails >= 5) {
      u.want = false;
      klog(String(F("svcd: ")) + u.name + F(" failed 5 times in a minute, giving up (service ") + u.name + F(" start)"));
      logAppend(log, F("-- giving up: failed 5 times in a minute\n"));
      return;
    }
    uint32_t d = confGet(conf, "delay", "5").toInt();
    u.restartAt = now + (d ? d : 1) * 1000;
    if (!u.restartAt) u.restartAt = 1;
    return;
  }
}

int usvcCommand(const String& name, const String& action, Print& out) {
  if (!usvcExists(name)) { out.println(String(F("service: unknown service ")) + name); return 1; }
  USvc* u = usvcFind(name, true);
  if (!u) { out.println(F("service: too many services")); return 1; }
  if (action == F("status")) {
    out.print(name);
    if (u->pid) out.printf_P(PSTR(" is running (pid %d, started %u times)\n"), u->pid, u->starts);
    else if (u->restartAt) out.println(F(" is waiting to restart"));
    else out.printf_P(PSTR(" is stopped (last exit code %d)\n"), u->lastRc);
    String conf = fsReadFile(confPath(name));
    out.println(String(F("  exec: ")) + confGet(conf, "exec", "") + F("\n  restart: ") + confGet(conf, "restart", "on-failure") +
                F("  at boot: ") + (yes(confGet(conf, "enabled", "no")) ? F("yes") : F("no")) + F("\n  log: /var/log/") + name + F(".log"));
    return u->pid ? 0 : 3;
  }
  if (action == F("log")) {
    String t = fsReadFile(String(F("/var/log/")) + name + F(".log"));
    if (t.length() > 2000) t = t.substring(t.length() - 2000);
    out.print(t);
    return 0;
  }
  if (action == F("enable") || action == F("disable")) {
    String p = confPath(name), conf = fsReadFile(p), v = action == F("enable") ? F("yes") : F("no"), outc;
    bool found = false;
    int at = 0;
    while (at < (int)conf.length()) {
      int e = conf.indexOf('\n', at);
      if (e < 0) e = conf.length();
      String l = conf.substring(at, e), t = l;
      at = e + 1;
      t.trim();
      if (t.startsWith(F("enabled")) && t.indexOf('=') > 0) { l = String(F("enabled = ")) + v; found = true; }
      outc += l + '\n';
    }
    if (!found) outc += String(F("enabled = ")) + v + '\n';
    fsWriteFile(p, outc);
    out.println(name + (v == "yes" ? F(" will start at boot") : F(" will not start at boot")));
    return 0;
  }
  if (action == F("stop") || action == F("restart")) usvcStop(*u);
  if (action == F("start") || action == F("restart")) {
    if (u->pid) { out.println(name + F(" is already running")); return 0; }
    u->want = true;
    u->fails = 0;
    u->restartAt = 0;
    if (!usvcLaunch(*u)) { u->want = false; out.println(String(F("service: cannot start ")) + name + F(" (see dmesg)")); return 1; }
    if (!svcUp) out.println(F("note: svcd is stopped, so it will not be restarted if it exits (service svcd start)"));
  }
  if (action != F("start") && action != F("stop") && action != F("restart")) {
    out.println(F("usage: service <name> start|stop|restart|status|enable|disable|log"));
    return 1;
  }
  return 0;
}

void usvcList(Print& out) {
  LcDir d = fsOpenDir(FPSTR(SVC_DIR));
  while (d.next()) {
    String f = d.fileName();
    if (!f.endsWith(F(".conf"))) continue;
    String n = f.substring(0, f.length() - 5);
    USvc* u = usvcFind(n, false);
    bool boot = yes(confGet(fsReadFile(confPath(n)), "enabled", "no"));
    out.printf_P(PSTR(" [ %s ]  %-8s (your service%s)\n"), u && u->pid ? "+" : "-", n.c_str(), boot ? ", starts at boot" : "");
  }
}

// ------------------------------------------------------------ rules
struct RVal { String name; float v; bool ok; };
static std::vector<RVal> rvals;
static std::vector<uint8_t> rstate;  // per when-rule: 1 = was true at the last check
static uint32_t rulesNext = 0;

static float firstNumber(const String& s, int nth, bool& ok) {
  const char* p = s.c_str();
  ok = false;
  while (*p) {
    if (isdigit((unsigned char)*p) || ((*p == '-' || *p == '.') && isdigit((unsigned char)p[1]))) {
      char* e;
      float v = strtof(p, &e);
      if (--nth <= 0) { ok = true; return v; }
      p = e;
    } else p++;
  }
  return 0;
}

static bool rValue(const String& tok, float& v) {
  if (!tok.length()) return false;
  char* e;
  v = strtof(tok.c_str(), &e);
  if (!*e) return true;
  for (auto& r : rvals) if (r.name == tok) { v = r.v; return r.ok; }
  time_t t = time(nullptr);
  struct tm tmv = *localtime(&t);
  bool clk = t > 1600000000;
  if (tok == F("hour") && clk) { v = tmv.tm_hour; return true; }
  if (tok == F("minute") && clk) { v = tmv.tm_min; return true; }
  if (tok == F("weekday") && clk) { v = tmv.tm_wday; return true; }
  if (tok == F("uptime")) { v = millis() / 1000; return true; }
  if (tok == F("heap")) { v = ESP.getFreeHeap(); return true; }
  return false;
}

// "a op b [and|or a op b ...]", evaluated left to right; false if a value is unknown
static bool rCond(String c, bool& known) {
  known = true;
  bool acc = false;
  String join;
  while (c.length()) {
    String a, op, b, rest;
    int sp = c.indexOf(' ');
    a = sp < 0 ? c : c.substring(0, sp);
    c = sp < 0 ? String() : c.substring(sp + 1);
    c.trim();
    sp = c.indexOf(' ');
    op = sp < 0 ? c : c.substring(0, sp);
    c = sp < 0 ? String() : c.substring(sp + 1);
    c.trim();
    sp = c.indexOf(' ');
    b = sp < 0 ? c : c.substring(0, sp);
    c = sp < 0 ? String() : c.substring(sp + 1);
    c.trim();
    float x, y;
    bool r = false;
    if (!rValue(a, x) || !rValue(b, y)) known = false;
    else if (op == "<") r = x < y;
    else if (op == "<=") r = x <= y;
    else if (op == ">") r = x > y;
    else if (op == ">=") r = x >= y;
    else if (op == "==" || op == "=") r = x == y;
    else if (op == "!=") r = x != y;
    else known = false;
    acc = !join.length() ? r : join == F("and") ? (acc && r) : (acc || r);
    if (!c.length()) break;
    sp = c.indexOf(' ');
    join = sp < 0 ? c : c.substring(0, sp);
    c = sp < 0 ? String() : c.substring(sp + 1);
    c.trim();
    if (join != F("and") && join != F("or")) { known = false; break; }
  }
  return known && acc;
}

#if LC_WITH_AUTO
static std::vector<uint32_t> rsince;   // "for 30s": when the condition became true, 0 = it is not
// takes " for 30s" off the end of a condition: the time in ms, 0 when there is none
static uint32_t ruleHold(String& cond) {
  int f = cond.lastIndexOf(F(" for "));
  if (f < 0 || !isDigit(cond[f + 5])) return 0;
  uint32_t n = cond.substring(f + 5).toInt();
  char u = cond[cond.length() - 1];
  cond = cond.substring(0, f);
  return n * (u == 'h' ? 3600000 : u == 'm' ? 60000 : 1000);
}
void runAction(const String& cmd, const String* args, int nargs) {
#else
static void runAction(const String& cmd, const String* args = nullptr, int nargs = 0) {
#endif
  ShellCtx ctx;
  ctx.user = "root";
  ctx.cwd = "/root";
  Proc* p = jobSpawn(cmd, cmd, nullptr, ctx, 1, -1, false, args, nargs);
  if (p && p->job) p->job->jout.logFile = F("/var/log/rules.log");
  logAppend(F("/var/log/rules.log"), String(F("-- ")) + logStamp() + (p ? F(" run: ") : F(" no free process for: ")) + cmd + '\n');
}

// one pass over /etc/rules.conf; out != nullptr: print what happens (rules check)
static uint32_t rulesPass(Print* out, bool fire) {
  String t = fsReadFile(FPSTR(RULES));
  uint32_t every = 5;
  int at = 0, wi = 0;
  ShellCtx ctx;
  ctx.user = "root";
  ctx.cwd = "/root";
  while (at < (int)t.length()) {
    int e = t.indexOf('\n', at);
    if (e < 0) e = t.length();
    String l = t.substring(at, e);
    at = e + 1;
    int hash = l.indexOf(F(" #"));
    if (hash >= 0) l = l.substring(0, hash);
    l.trim();
    if (!l.length() || l[0] == '#') continue;
    if (l.startsWith(F("interval "))) { every = max(1L, l.substring(9).toInt()); continue; }
    if (l.startsWith(F("let "))) {
      int eq = l.indexOf('=');
      if (eq < 0) continue;
      String name = l.substring(4, eq), cmd = l.substring(eq + 1);
      name.trim();
      cmd.trim();
      int nth = 1, br = name.indexOf('[');
      if (br > 0) { nth = name.substring(br + 1).toInt(); name = name.substring(0, br); }
      StringOut so;
      String rc = envGet("?");  // the shell's $? is global: don't let the checks change it
      jobRunSync(cmd, ctx, so);
      envSet("?", rc);
      bool ok;
      float v = firstNumber(so.buf, nth, ok);
      RVal* r = nullptr;
      for (auto& x : rvals) if (x.name == name) r = &x;
      if (!r && rvals.size() < 16) { rvals.push_back(RVal{name, 0, false}); r = &rvals.back(); }
      if (r) { r->v = v; r->ok = ok; }
      if (out) out->printf_P(PSTR("let %s = %s\n"), name.c_str(), ok ? String(v, 2).c_str() : "? (no number in the output)");
      continue;
    }
    if (l.startsWith(F("when "))) {
      int d = l.indexOf(F(" do "));
      if (d < 0) { if (out) out->println(String(F("rules: missing ' do ': ")) + l); continue; }
      String cond = l.substring(5, d), cmd = l.substring(d + 4);
      cond.trim();
      cmd.trim();
#if LC_WITH_AUTO
      uint32_t hold = ruleHold(cond);
#endif
      bool known, now = rCond(cond, known);
      if (wi >= (int)rstate.size()) rstate.resize(wi + 1, 0);
#if LC_WITH_AUTO
      if (wi >= (int)rsince.size()) rsince.resize(wi + 1, 0);
      if (!now || !known) rsince[wi] = 0;
      else if (!rsince[wi]) rsince[wi] = max<uint32_t>(1, millis());
      if (hold && now && known && millis() - rsince[wi] < hold) {
        if (out) out->printf_P(PSTR("when %s: true for %lu of %lu s\n"), cond.c_str(), (unsigned long)(millis() - rsince[wi]) / 1000, (unsigned long)hold / 1000);
        wi++;
        continue;
      }
#endif
      bool was = rstate[wi];
      if (known) rstate[wi] = now;
      if (out) out->printf_P(PSTR("when %s: %s%s\n"), cond.c_str(), !known ? "unknown" : now ? "true" : "false",
                             known && now && !was ? (fire ? " -> runs" : " -> would run") : "");
      if (fire && known && now && !was) runAction(cmd);
      wi++;
      continue;
    }
#if LC_WITH_AUTO
    if (l.startsWith(F("on "))) {
      String err = autoCheck(l.substring(3));
      if (out) out->println(err.length() ? String(F("rules: ")) + err + ": " + l : l.substring(0, l.indexOf(F(" do "))) + F(": ok, waits for the event"));
      continue;
    }
#endif
    if (out) out->println(String(F("rules: not understood: ")) + l);
  }
  return every;
}

int rulesCommand(const String& arg, Print& out) {
  if (!LittleFS.exists(FPSTR(RULES))) {
    out.println(F("no /etc/rules.conf yet. Example:\n"
                  "  let temp = dht 4\n  when temp > 30 do gpio write 5 1\n  when temp < 28 do gpio write 5 0\n"
                  "Edit it with: edit /etc/rules.conf   (svcd checks it every 5 seconds)"));
    return 1;
  }
  if (arg == F("check") || arg == F("run")) { rulesPass(&out, arg == F("run")); return 0; }
  if (arg.length() && arg != F("show")) { out.println(F("usage: rules [show|check|run]")); return 1; }
  out.print(fsReadFile(FPSTR(RULES)));
  out.println(F("-- values:"));
  for (auto& r : rvals) out.printf_P(PSTR("%s = %s\n"), r.name.c_str(), r.ok ? String(r.v, 2).c_str() : "?");
#if LC_WITH_AUTO
  autoShow(out);
#endif
  out.println(svcUp ? F("(svcd is running)") : F("(svcd is stopped: service svcd start)"));
  return 0;
}

// ------------------------------------------------------------ daemon
void svcStart() {
  svcUp = true;
  fsMkdirs(FPSTR(SVC_DIR));
  if (!LittleFS.exists(confPath(F("example")))) {
    fsWriteFile(confPath(F("example")),
                F("# a service of your own: copy this file to /etc/services/<name>.conf\n"
                  "exec = sh /root/hello-service.sh\n"
                  "user = root\n"
                  "restart = on-failure   # always | on-failure | no\n"
                  "delay = 5              # seconds before a restart\n"
                  "enabled = no           # yes: start at boot\n"));
  }
  LcDir d = fsOpenDir(FPSTR(SVC_DIR));
  while (d.next()) {
    String f = d.fileName();
    if (!f.endsWith(F(".conf"))) continue;
    String n = f.substring(0, f.length() - 5);
    if (!yes(confGet(fsReadFile(confPath(n)), "enabled", "no"))) continue;
    USvc* u = usvcFind(n, true);
    if (!u || u->pid) continue;
    u->want = true;
    u->restartAt = millis() + 2000;  // a moment after boot, when the network may be up
  }
  rulesNext = millis() + 3000;
}

void svcStop() {
  svcUp = false;
#if LC_WITH_AUTO
  autoStop();
#endif
  for (auto& u : usvcs) u.restartAt = 0;  // services keep running, they just are not restarted
}

void svcTick() {
#if LC_WITH_AUTO
  autoTick();
#endif
  uint32_t now = millis();
  for (auto& u : usvcs)
    if (u.want && !u.pid && u.restartAt && (int32_t)(now - u.restartAt) >= 0) {
      u.restartAt = 0;
      if (!usvcLaunch(u)) u.want = false;
    }
  if ((int32_t)(now - rulesNext) >= 0) {
    uint32_t every = 5;
    if (LittleFS.exists(FPSTR(RULES))) every = rulesPass(nullptr, true);
    rulesNext = now + every * 1000;
  }
}
#else  // !LC_WITH_SVC
void svcProcExit(int, int) {}
bool usvcExists(const String&) { return false; }
int usvcCommand(const String&, const String&, Print&) { return 1; }
void usvcList(Print&) {}
int rulesCommand(const String&, Print& out) { out.println(F("rules: not in this build (LC_WITH_SVC=0)")); return 1; }
#endif
