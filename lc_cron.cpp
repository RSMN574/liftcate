// lc_cron.cpp : crond - runs commands from /etc/crontab
//
//   # min hour day month weekday  command        (standard 5-field format)
//   */5  *    *   *     *        led blink 1
//   0    7    *   *     1-5      echo good morning >> /tmp/log
//   @reboot                      wifi status
//   @hourly / @daily / @weekly / @monthly / @yearly / @midnight   cmd
//   @every 30                    sh /bin/check     (liftcate extra: every N seconds)
// Every run is written to /var/log/cron.log: the start, the command's output, its exit code.
#include "lc_net.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_job.h"
#include "lc_svc.h"
#include <time.h>

static uint32_t lastSec = 0;
static int lastMinute = -1;
static bool bootDone = false;
static uint32_t everyLast[16];

// does field like "*", "5", "1-5", "*/15", "1,3,5" match value v?
static bool fieldMatch(const String& f, int v) {
  int start = 0;
  while (start <= (int)f.length()) {
    int comma = f.indexOf(',', start);
    if (comma < 0) comma = f.length();
    String part = f.substring(start, comma);
    int step = 1;
    int sl = part.indexOf('/');
    if (sl >= 0) { step = part.substring(sl + 1).toInt(); part = part.substring(0, sl); if (step < 1) step = 1; }
    int lo, hi;
    if (part == "*") { lo = 0; hi = 59; }
    else if (part.indexOf('-') > 0) { lo = part.toInt(); hi = part.substring(part.indexOf('-') + 1).toInt(); }
    else { lo = hi = part.toInt(); if (sl >= 0) hi = 59; }
    if (v >= lo && v <= hi && (v - lo) % step == 0) return true;
    start = comma + 1;
  }
  return false;
}

static const char CRON_LOG[] PROGMEM = "/var/log/cron.log";
static int16_t cronPids[8];

static void runCmd(String cmd) {
  cmd.trim();
  ShellCtx ctx;
  ctx.user = "root";
  ctx.cwd = "/root";
  Proc* p = jobSpawn(cmd, cmd, nullptr, ctx, 1, -1, false);
  if (!p) {
    klog(String(F("crond: no free process slot for: ")) + cmd);
    logAppend(FPSTR(CRON_LOG), String(F("-- ")) + logStamp() + F(" FAILED to start (no free process slot): ") + cmd + '\n');
    return;
  }
  if (p->job) p->job->jout.logFile = FPSTR(CRON_LOG);
  logAppend(FPSTR(CRON_LOG), String(F("-- ")) + logStamp() + F(" [") + p->pid + F("] ") + cmd + '\n');
  for (auto& c : cronPids) if (!c) { c = p->pid; break; }
}

void cronProcExit(int pid, int code) {
  for (auto& c : cronPids)
    if (c == pid) {
      c = 0;
      logAppend(FPSTR(CRON_LOG), String(F("-- ")) + logStamp() + F(" [") + pid + F("] exit ") + code + '\n');
    }
}

// @hourly and friends as the 5 standard fields
static String nickname(const String& l, String& cmd) {
  static const char* const nk[][2] = {{"@yearly", "0 0 1 1 *"}, {"@annually", "0 0 1 1 *"}, {"@monthly", "0 0 1 * *"},
                                      {"@weekly", "0 0 * * 0"}, {"@daily", "0 0 * * *"}, {"@midnight", "0 0 * * *"},
                                      {"@hourly", "0 * * * *"}};
  for (auto& n : nk)
    if (l.startsWith(n[0]) && (l.length() == strlen(n[0]) || l[strlen(n[0])] == ' ')) {
      cmd = l.substring(strlen(n[0]));
      cmd.trim();
      return n[1];
    }
  return String();
}

void cronStart() {
  if (!LittleFS.exists("/etc/crontab"))
    fsWriteFile("/etc/crontab",
                "# min hour day month weekday command   (see: crontab -e)\n"
                "# */5 * * * * led blink 1\n"
                "# @every 60 logger still alive\n"
                "# @hourly date\n"
                "# @reboot echo booted\n"
                "# output and exit codes: /var/log/cron.log\n");
  for (auto& e : everyLast) e = 0;
}

void cronTick() {
  uint32_t now = millis() / 1000;
  if (now == lastSec) return;
  lastSec = now;
  String tab = fsReadFile("/etc/crontab");
  time_t t = time(nullptr);
  struct tm tmv = *localtime(&t);
  bool clockOk = t > 1600000000;
  bool newMinute = clockOk && tmv.tm_min != lastMinute;
  if (newMinute) lastMinute = tmv.tm_min;
  int line = 0, i = 0;
  while (i < (int)tab.length()) {
    int j = tab.indexOf('\n', i);
    if (j < 0) j = tab.length();
    String l = tab.substring(i, j);
    i = j + 1;
    l.trim();
    if (!l.length() || l[0] == '#') continue;
    line++;
    if (l.startsWith(F("@reboot"))) {
      if (!bootDone) runCmd(l.substring(7));
      continue;
    }
    if (l.startsWith(F("@every"))) {
      String rest = l.substring(6);
      rest.trim();
      int sp = rest.indexOf(' ');
      uint32_t every = rest.substring(0, sp).toInt();
      if (sp < 0 || every == 0 || line > 16) continue;
      if (everyLast[line - 1] == 0) everyLast[line - 1] = now;
      if (now - everyLast[line - 1] >= every) { everyLast[line - 1] = now; runCmd(rest.substring(sp + 1)); }
      continue;
    }
    if (!newMinute) continue;
    String nkCmd, nk = nickname(l, nkCmd);
    if (nk.length()) l = nk + ' ' + nkCmd;
    String f[5];
    int pos = 0;
    for (int k = 0; k < 5; k++) {
      while (pos < (int)l.length() && l[pos] == ' ') pos++;
      int e = l.indexOf(' ', pos);
      if (e < 0) { e = l.length(); }
      f[k] = l.substring(pos, e);
      pos = e;
    }
    String cmd = l.substring(pos);
    cmd.trim();
    if (!cmd.length()) continue;
    if (fieldMatch(f[0], tmv.tm_min) && fieldMatch(f[1], tmv.tm_hour) && fieldMatch(f[2], tmv.tm_mday) &&
        fieldMatch(f[3], tmv.tm_mon + 1) && fieldMatch(f[4], tmv.tm_wday))
      runCmd(cmd);
  }
  bootDone = true;
}
