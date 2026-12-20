// lc_limits.cpp : per-user limits so several people can share one board
//   /etc/limits.conf    who  jobs  mem(KB)  disk(KB)     (0 or - = no limit)
//     *        4    24    512        everybody except root
//     @users   ...                   members of a group
//     nick     8    32    1024       one user (the most specific line wins)
// jobs: background jobs (`cmd &`, cron, services) a user runs at the same time; mem: heap one job may hold (it is killed past
// that); disk: size of /home/<user> (writes there are refused once it is full).
// `ulimit -u N` / `ulimit -m KB` lower the limits for one shell and the jobs it starts.
#include "lc_config.h"
#if LC_WITH_LIMITS
#include "lc_limits.h"
#include "lc_shell.h"
#include "lc_kernel.h"
#include "lc_job.h"
#include "lc_fs.h"
#include "lc_perm.h"
#include "lc_cmds.h"
#include "lc_port.h"
#include <LittleFS.h>

static String conf;
static uint32_t confAt = 0;
static bool confLoaded = false;
static bool quotaHit = false;

static const String& confText() {
  if (!confLoaded || millis() - confAt > 5000) {
    conf = fsReadFile(F("/etc/limits.conf"));
    confAt = millis();
    confLoaded = true;
  }
  return conf;
}

static bool isRoot(const String& u) { return strcmp_P(u.c_str(), PSTR("root")) == 0; }
static int num(const String& w) { return w == "-" ? 0 : (int)w.toInt(); }

UserLimits limitsFor(const String& user, const ShellCtx* ctx) {
  UserLimits L;
  if (isRoot(user)) return L;
  const String& c = confText();
  int best = -1;  // 0 = *, 1 = @group, 2 = the user's own line
  int i = 0, n = c.length();
  while (i < n) {
    int e = c.indexOf('\n', i);
    if (e < 0) e = n;
    String l = c.substring(i, e);
    i = e + 1;
    int h = l.indexOf('#');
    if (h >= 0) l.remove(h);
    l.replace('\t', ' ');
    l.trim();
    if (!l.length()) continue;
    String w[4];
    int k = 0, p = 0;
    while (k < 4 && p < (int)l.length()) {
      while (p < (int)l.length() && l[p] == ' ') p++;
      int q = l.indexOf(' ', p);
      if (q < 0) q = l.length();
      if (q > p) w[k++] = l.substring(p, q);
      p = q;
    }
    int rank = w[0] == user ? 2 : w[0] == "*" ? 0 : (w[0].startsWith("@") && userInGroup(user, w[0].substring(1))) ? 1 : -1;
    if (rank < 0 || rank < best) continue;
    best = rank;
    L.jobs = num(w[1]);
    L.memKB = num(w[2]);
    L.diskKB = num(w[3]);
  }
  if (ctx) {
    if (ctx->ulJobs && (!L.jobs || ctx->ulJobs < L.jobs)) L.jobs = ctx->ulJobs;
    if (ctx->ulMemKB && (!L.memKB || ctx->ulMemKB < L.memKB)) L.memKB = ctx->ulMemKB;
  }
  return L;
}

static int jobsOf(const String& user) {
  int n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++)
    if (procs[i].pid && procs[i].type == P_JOB && !procs[i].fg && procs[i].user == user) n++;
  return n;
}

bool limitsJobAllowed(const String& user, const ShellCtx& ctx, Print& err) {
  if (isRoot(user)) return true;
  UserLimits L = limitsFor(user, &ctx);
  if (!L.jobs || jobsOf(user) < L.jobs) return true;
  err.println(String(F("lsh: fork: job limit reached (")) + L.jobs + F(" background jobs at once, see ulimit -a)"));
  return false;
}

bool limitsMemCheck(Proc& p) {
  if (p.type != P_JOB || !p.job || isRoot(p.user)) return true;
  UserLimits L = limitsFor(p.user, p.job->ctx);
  if (!L.memKB || p.mem <= (int32_t)L.memKB * 1024) return true;
  if (p.job->out) p.job->out->println(String(F("Killed: job ")) + p.pid + F(" used ") + (p.mem / 1024) + F(" KB, the memory limit is ") + L.memKB + F(" KB (ulimit -a)"));
  return false;
}

// home directory sizes, recounted after a write or every 3 seconds
struct Usage { String user; long bytes = 0; uint32_t at = 0; };
static Usage usage[4];

static long dirSize(const String& path, int depth) {
  long t = 0;
  LcDir d = fsOpenDir(path);
  while (d.next()) {
    if (d.isDirectory()) { if (depth < 8) t += dirSize(fsJoin(path, d.fileName()), depth + 1); }
    else t += d.fileSize();
  }
  return t;
}

long limitsHomeUsage(const String& user) {
  Usage* slot = nullptr;
  for (auto& u : usage) if (u.user == user) { slot = &u; break; }
  if (slot && slot->at && millis() - slot->at < 3000) return slot->bytes;
  if (!slot) {
    slot = &usage[0];
    for (auto& u : usage) if (u.at < slot->at) slot = &u;  // oldest
    slot->user = user;
  }
  slot->bytes = fsIsDir(homeOf(user)) ? dirSize(homeOf(user), 0) : 0;
  slot->at = millis();
  if (!slot->at) slot->at = 1;
  return slot->bytes;
}

bool limitsDiskFull(const String& user, const String& path) {
  quotaHit = false;
  if (isRoot(user)) return false;
  String home = homeOf(user);
  if (!(path == home || path.startsWith(home + "/"))) return false;
  UserLimits L = limitsFor(user, nullptr);
  if (!L.diskKB) return false;
  if (limitsHomeUsage(user) < (long)L.diskKB * 1024) {
    for (auto& u : usage) if (u.user == user) u.at = 0;  // this write changes the size: count again next time
    return false;
  }
  quotaHit = true;
  return true;
}

bool limitsQuotaHit() { return quotaHit; }

static String lim(int v, const __FlashStringHelper* unit) {
  return v ? String(v) + unit : String(F("unlimited"));
}

int cmd_ulimit(ARGS) {
  if (argc >= 3 && (argv[1] == "-u" || argv[1] == "-m")) {
    bool jobs = argv[1] == "-u";
    int v = argv[2] == "unlimited" ? 0 : (int)argv[2].toInt();
    if (v < 0 || (!v && argv[2] != "unlimited" && argv[2] != "0")) { out.println(F("ulimit: bad number")); return 1; }
    UserLimits file = limitsFor(s.user, nullptr);
    int cap = jobs ? file.jobs : file.memKB;
    if (!isRoot(s.user) && cap && (!v || v > cap)) {
      out.println(String(F("ulimit: can't raise above ")) + cap + F(" (/etc/limits.conf)"));
      return 1;
    }
    if (jobs) s.ulJobs = v; else s.ulMemKB = v;
    return 0;
  }
  if (argc > 1 && argv[1] != "-a") { out.println(F("usage: ulimit [-a] [-u jobs] [-m KB]")); return 1; }
  UserLimits L = limitsFor(s.user, &s);
  out.println(String(F("background jobs (-u) ")) + lim(L.jobs, F("")) + F("   now ") + jobsOf(s.user));
  out.println(String(F("memory per job  (-m) ")) + lim(L.memKB, F(" KB")));
  String q = String(F("home quota           ")) + lim(L.diskKB, F(" KB"));
  if (!isRoot(s.user)) q += String(F("   used ")) + (limitsHomeUsage(s.user) / 1024) + F(" KB");
  out.println(q);
  if (isRoot(s.user)) out.println(F("(root has no limits; others: /etc/limits.conf)"));
  return 0;
}

static void quotaLine(Print& out, const String& u) {
  UserLimits L = limitsFor(u, nullptr);
  long used = limitsHomeUsage(u);
  out.printf_P(PSTR("%-10s %8ld KB  %10s  %s\n"), u.c_str(), used / 1024, lim(L.diskKB, F(" KB")).c_str(),
               L.diskKB && used >= (long)L.diskKB * 1024 ? "full" : "");
}

int cmd_quota(ARGS) {
  bool all = argc > 1 && argv[1] == "-a";
  String u = argc > 1 && !all ? argv[1] : s.user;
  if ((all || u != s.user) && !isRoot(s.user)) { out.println(F("quota: only root can look at other users")); return 1; }
  out.println(F("user          used        quota"));
  if (all) {
    LcDir d = fsOpenDir(F("/home"));
    while (d.next()) if (d.isDirectory()) quotaLine(out, d.fileName());
    return 0;
  }
  quotaLine(out, u);
  return 0;
}
#endif
