// lc_procfs.cpp : virtual files under /proc and /dev (generated on the fly, no flash used)
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_shell.h"
#include "lc_wifi.h"

static const char* const procFiles[] = {"cpuinfo", "meminfo", "uptime", "loadavg", "version",
                                        "mounts", "stat", "net"};

bool procfsIsDir(const String& p) {
  if (p == "/proc" || p == "/dev") return true;
  if (p.startsWith(F("/proc/"))) {
    String rest = p.substring(6);
    return rest.length() && rest.indexOf('/') < 0 && isdigit(rest[0]) && procFind(rest.toInt());
  }
  return false;
}

String procfsRead(const String& p, bool& ok) {
  ok = true;
  char b[160];
  if (p == "/dev/null") return String();
  if (p == "/dev/random" || p == "/dev/urandom") {
    String r;
    for (int i = 0; i < 16; i++) r += (char)(RANDOM_REG32 & 0xff);
    return r;
  }
  if (!p.startsWith(F("/proc/"))) { ok = false; return String(); }
  String f = p.substring(6);
  if (f == "cpuinfo") {
    snprintf_P(b, sizeof(b), PSTR("processor\t: 0\nmodel name\t: " LC_CPU_NAME " (" LC_CHIP ")\ncpu MHz\t\t: %d\n"),
               ESP.getCpuFreqMHz());
    String s = b;
    snprintf_P(b, sizeof(b), PSTR("chip id\t\t: %06x\nflash id\t: %08x\nflash size\t: %u\nsdk\t\t: %s\n"),
               ESP.getChipId(), ESP.getFlashChipId(), ESP.getFlashChipRealSize(), ESP.getSdkVersion());
    return s + b;
  }
  if (f == "meminfo") {
    snprintf_P(b, sizeof(b), PSTR("MemTotal:  %8u kB\nMemFree:   %8u kB\nMaxBlock:  %8u kB\nHeapFrag:  %8u %%\n"),
               LC_RAM_KB, ESP.getFreeHeap() / 1024, ESP.getMaxFreeBlockSize() / 1024, ESP.getHeapFragmentation());
    return b;
  }
  if (f == "uptime") {
    snprintf_P(b, sizeof(b), PSTR("%lu.%02lu\n"), millis() / 1000, (millis() % 1000) / 10);
    return b;
  }
  if (f == "loadavg") {
    int run = 0;
    for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid && procs[i].state == 'R') run++;
    snprintf_P(b, sizeof(b), PSTR("%.2f %.2f %.2f %d/%d\n"), loadAvg[0], loadAvg[1], loadAvg[2], run, procCount());
    return b;
  }
  if (f == "version") {
    return String(F(LC_NAME " version " LC_VERSION " (" LC_CODENAME ") esp8266 core ")) + ESP.getCoreVersion() + "\n";
  }
  if (f == "mounts") return String(F("littlefs / littlefs rw 0 0\nproc /proc proc ro 0 0\n")) + (sdMounted() ? F("sd /sd vfat rw 0 0\n") : F(""));
  if (f == "stat") {
    String s;
    for (int i = 0; i < LC_MAX_PROCS; i++)
      if (procs[i].pid) {
        snprintf_P(b, sizeof(b), PSTR("%d (%s) %c %d %u\n"), procs[i].pid, procs[i].cmd.c_str(), procs[i].state,
                   procs[i].ppid, procs[i].cpuUs / 1000);
        s += b;
      }
    return s;
  }
  if (f == "net") {
    snprintf_P(b, sizeof(b), PSTR("wlan0 %s %s rssi %d\n"), WiFi.localIP().toString().c_str(),
               WiFi.macAddress().c_str(), WiFi.RSSI());
    return b;
  }
  // /proc/<pid>/status, /proc/<pid>/cmdline
  int sl = f.indexOf('/');
  if (sl > 0 && isdigit(f[0])) {
    Proc* pr = procFind(f.substring(0, sl).toInt());
    String what = f.substring(sl + 1);
    if (pr && what == "cmdline") return pr->cmd + "\n";
    if (pr && what == "status") {
      snprintf_P(b, sizeof(b), PSTR("Name:\t%s\nState:\t%c\nPid:\t%d\nPPid:\t%d\nUid:\t%s\nCpuMs:\t%u\n"),
                 pr->cmd.c_str(), pr->state, pr->pid, pr->ppid, pr->user.c_str(), pr->cpuUs / 1000);
      return b;
    }
  }
  ok = false;
  return String();
}

void procfsList(const String& p, Print& out) {
  if (p == "/dev") { out.println(F("console  null  random  tty  urandom")); return; }
  if (p == "/proc") {
    for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) { out.print(procs[i].pid); out.print(F("  ")); }
    for (auto f : procFiles) { out.print(f); out.print(F("  ")); }
    out.println();
    return;
  }
  out.println(F("cmdline  status"));
}
