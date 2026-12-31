#include "lc_dev.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_limits.h"

// ---------------- kernel log ----------------
static const int KLOG_LINES = 24;
static String klogBuf[KLOG_LINES];
static int klogHead = 0, klogCount = 0;

void klog(const String& msg) {
  unsigned long ms = millis();
  char ts[20];
  snprintf_P(ts, sizeof(ts), PSTR("[%5lu.%03lu] "), ms / 1000, ms % 1000);
  String line = String(ts) + msg;
  klogBuf[klogHead] = line;
  klogHead = (klogHead + 1) % KLOG_LINES;
  if (klogCount < KLOG_LINES) klogCount++;
  Serial.print(line);
  Serial.print(F("\r\n"));
}

void klogPrint(Print& out) {
  int start = (klogHead - klogCount + KLOG_LINES) % KLOG_LINES;
  for (int i = 0; i < klogCount; i++) out.println(klogBuf[(start + i) % KLOG_LINES]);
}

String uptimeString() {
  unsigned long s = millis() / 1000;
  unsigned long d = s / 86400; s %= 86400;
  unsigned long h = s / 3600;  s %= 3600;
  unsigned long m = s / 60;    s %= 60;
  char buf[40];
  if (d) snprintf_P(buf, sizeof(buf), PSTR("%lu day%s, %02lu:%02lu:%02lu"), d, d > 1 ? "s" : "", h, m, s);
  else   snprintf_P(buf, sizeof(buf), PSTR("%02lu:%02lu:%02lu"), h, m, s);
  return String(buf);
}

// ---------------- process table ----------------
Proc procs[LC_MAX_PROCS];
Proc* curProc = nullptr;
float loadAvg[3] = {0, 0, 0};
int32_t shellMem = 0;

// heap accounting. heapBegin() saves the free heap; heapEnd() charges what was
// allocated since then to *acct, minus what nested accounted calls already took.
static int32_t heapNested = 0;
static int32_t heapStack[8];
static uint8_t heapDepth = 0;
int32_t heapBegin() {
  if (heapDepth < 8) heapStack[heapDepth] = heapNested;
  heapDepth++;
  heapNested = 0;
  return (int32_t)ESP.getFreeHeap();
}
void heapEnd(int32_t token, int32_t* acct) {
  int32_t d = token - (int32_t)ESP.getFreeHeap();
  if (acct) *acct += d - heapNested;
  heapDepth--;
  heapNested = (heapDepth < 8 ? heapStack[heapDepth] : 0) + d;
}
#if defined(HOST_MOCK)
uint32_t staticRam() { return 0; }
#elif defined(LC_ESP8266)
extern "C" char _heap_start[];
uint32_t staticRam() { return (uint32_t)&_heap_start[0] - 0x3FFE8000u; }
#elif defined(LC_RP2040)
uint32_t staticRam() { return (uint32_t)&__bss_end__ - 0x20000000u; }  // declared by the Pico core
#else
uint32_t staticRam() { return 0; }
#endif
static int16_t nextPid = 2;

Proc* procAlloc(ProcType t, const String& cmd, const String& user, int ppid) {
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    if (procs[i].pid) continue;
    Proc& p = procs[i];
    p = Proc();
    p.pid = (t == P_INIT) ? 1 : nextPid++;
    if (nextPid > 30000) nextPid = 2;
    p.ppid = ppid;
    p.type = t;
    p.cmd = cmd;
    p.user = user;
    p.startMs = millis();
    return &p;
  }
  return nullptr;
}

Proc* procFind(int pid) {
  if (pid <= 0) return nullptr;
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid == pid) return &procs[i];
  return nullptr;
}

int procCount() {
  int n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) n++;
  return n;
}

void procExit(Proc* p, int code) {
  if (!p || !p->pid) return;
  p->exitCode = code;
  int pid = p->pid;
  // orphans are adopted by init, like on Linux
  for (int i = 0; i < LC_MAX_PROCS; i++)
    if (procs[i].pid && procs[i].ppid == pid) procs[i].ppid = 1;
  // wake a parent that is waiting for us
  Proc* parent = procFind(p->ppid);
  if (parent && parent->waitPid == pid) {
    parent->waitPid = 0;
    if (parent->state == 'S') parent->state = 'R';
    parent->exitCode = code;
  }
  shellOnProcExit(*p);
  if (p->type == P_JOB) { svcProcExit(pid, code); cronProcExit(pid, code); }
#if LC_WITH_CLUSTER
  if (p->type == P_JOB) clusterProcExit(pid, code);
#endif
  if (p->job) { jobDestroy(p->job); p->job = nullptr; }
  p->pid = 0;
  p->cmd = String();
  p->user = String();
}

bool procKill(int pid, int sig) {
  Proc* p = procFind(pid);
  if (!p || p->type == P_INIT) return false;
  if (sig == 19 || sig == 18) {  // stop / continue the job and everything it started
    if (sig == 19 && p->type == P_JOB) p->state = 'T';
    if (sig == 18 && p->state == 'T') p->state = 'R';
    for (int i = 0; i < LC_MAX_PROCS; i++)
      if (procs[i].pid && procs[i].ppid == pid && procs[i].type == P_JOB) procKill(procs[i].pid, sig);
    return true;
  }
  if (p->type == P_DAEMON) {
    for (int i = 0; i < serviceCount; i++)
      if (services[i].pid == pid) return serviceStop(services[i].name);
    return false;
  }
  if (p->type == P_SESSION) {
    shellKillSession(p->tty);
    return true;
  }
  // job: kill its children too
  for (int i = 0; i < LC_MAX_PROCS; i++)
    if (procs[i].pid && procs[i].ppid == pid && procs[i].type == P_JOB) procKill(procs[i].pid, sig);
  if (p->inStep) { p->killed = true; return true; }  // finished after it yields
  procExit(p, 128 + sig);
  return true;
}

// ---------------- scheduler ----------------
static uint32_t lastStat = 0, lastLoad = 0;

static void accountStats() {
  uint32_t now = millis();
  if (now - lastStat >= 2000) {
    uint32_t win = (now - lastStat) * 1000;
    for (int i = 0; i < LC_MAX_PROCS; i++) {
      if (!procs[i].pid) continue;
      uint32_t pct = (uint64_t)procs[i].winUs * 100 / (win ? win : 1);
      procs[i].pct = pct > 100 ? 100 : pct;
      procs[i].winUs = 0;
    }
    lastStat = now;
  }
  if (now - lastLoad >= 5000) {  // Linux-style exponentially damped load average
    int running = 0;
    for (int i = 0; i < LC_MAX_PROCS; i++)
      if (procs[i].pid && procs[i].type == P_JOB && procs[i].state == 'R') running++;
    const float e[3] = {0.920044f, 0.983471f, 0.994459f};  // exp(-5/60), exp(-5/300), exp(-5/900)
    for (int k = 0; k < 3; k++) loadAvg[k] = loadAvg[k] * e[k] + running * (1 - e[k]);
    lastLoad = now;
  }
}

bool procRunnable() {
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid || p.type != P_JOB || !p.job || p.state == 'T') continue;
    if (p.state == 'R' && !p.waitPid) return true;
    if (p.state == 'S' && p.wakeAt && (int32_t)(millis() - p.wakeAt) >= 0) return true;
  }
  return false;
}

void schedTick() {
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid || p.inStep) continue;
    if (p.type == P_JOB && p.job) {
      if (p.state == 'T') continue;
      if (p.waitPid && procFind(p.waitPid)) continue;
      if (p.waitPid) { p.waitPid = 0; p.state = 'R'; }
      if (p.state == 'S' && p.wakeAt && (int32_t)(millis() - p.wakeAt) < 0) continue;
      if (p.state == 'S' && p.wakeAt) { p.wakeAt = 0; p.state = 'R'; }
      if (p.state != 'R') continue;
    } else if (!(p.type == P_DAEMON && p.tick)) {
      continue;
    }
    uint32_t t0 = micros();
    int32_t h0 = heapBegin();
    if (p.type == P_DAEMON) {
      p.tick();
    } else {
      p.inStep = true;
      Proc* saved = curProc;
      curProc = &p;
      jobStep(p);
      curProc = saved;
      p.inStep = false;
    }
    heapEnd(h0, p.pid ? &p.mem : nullptr);
    lcHeapTune();
    if (p.type == P_JOB && p.pid && p.killed) procExit(&p, 130);
#if LC_WITH_LIMITS
    else if (p.type == P_JOB && p.pid && !limitsMemCheck(p)) procExit(&p, 137);
#endif
    if (p.pid) {
      uint32_t dt = micros() - t0;
      p.cpuUs += dt;
      p.winUs += dt;
    }
    yield();
  }
  accountStats();
}

static uint8_t idleDepth = 0;
void lcIdle() {
  if (idleDepth >= 2) { delay(1); return; }
  idleDepth++;
  netLoop();
  int32_t h = heapBegin();
  shellLoop();
  heapEnd(h, &shellMem);
  schedTick();
  devPoll();
  idleDepth--;
  delay(1);
}

bool lcKilled() { return curProc && curProc->killed; }

bool lcSleep(uint32_t ms) {
  uint32_t end = millis() + ms;
  while ((int32_t)(end - millis()) > 0) {
    if (lcKilled()) return false;
    lcIdle();
  }
  return !lcKilled();
}

// ---------------- services ----------------
Service* findService(const String& name) {
  for (int i = 0; i < serviceCount; i++) if (name == services[i].name) return &services[i];
  return nullptr;
}

bool serviceRunning(const String& name) {
  Service* s = findService(name);
  return s && s->pid;
}

// /etc/services.conf: "disabled=ftpd mdnsd" keeps those from starting at boot. Without the
// file, the unencrypted and memory-hungry ones stay off: `service <name> enable` turns them on
static String disabledList() {
  String c = fsReadFile(F("/etc/services.conf"));
  int at = c.indexOf(F("disabled="));
  if (at < 0) return String(F(" telnetd ftpd vncd "));
  int e = c.indexOf('\n', at);
  String l = " " + c.substring(at + 9, e < 0 ? c.length() : e) + " ";
  l.replace(',', ' ');
  return l;
}
bool serviceEnabled(const String& name) { return disabledList().indexOf(" " + name + " ") < 0; }
bool serviceSetEnabled(const String& name, bool on) {
  if (!findService(name)) return false;
  String l = disabledList();
  l.replace(" " + name + " ", " ");
  if (!on) l += name + " ";
  l.trim();
  while (l.indexOf(F("  ")) >= 0) l.replace(F("  "), F(" "));
  return fsWriteFile(F("/etc/services.conf"), String(F("# services that do not start at boot\ndisabled=")) + l + '\n');
}
bool serviceAutostart(const String& name) {
  if (!serviceEnabled(name)) { klog(String(F("init: ")) + name + F(" is disabled")); return false; }
  return serviceStart(name);
}

bool serviceStart(const String& name) {
  Service* s = findService(name);
  if (!s) return false;
  if (s->pid) return true;
  Proc* p = procAlloc(P_DAEMON, s->name, "root", 1);
  if (!p) return false;
  p->state = 'S';
  p->tick = s->tick;
  s->pid = p->pid;
  int32_t h = heapBegin();
  if (s->start) s->start();
  heapEnd(h, &p->mem);
  klog(String(F("init: started ")) + s->name + F(" (pid ") + p->pid + ')');
  return true;
}

bool serviceStop(const String& name) {
  Service* s = findService(name);
  if (!s || !s->pid) return false;
  if (s->stop) s->stop();
  Proc* p = procFind(s->pid);
  if (p) { p->pid = 0; p->cmd = String(); p->user = String(); }
  s->pid = 0;
  klog(String(F("init: stopped ")) + s->name);
  return true;
}
