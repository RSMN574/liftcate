// liftcate - a tiny Linux-like system for ESP8266
// lc_kernel.h : version, kernel log, process table, cooperative scheduler, services
#pragma once
#include <Arduino.h>
#include "lc_config.h"

#define LC_NAME      "liftcate"
#define LC_VERSION "0.13.0"
#define LC_CODENAME "willow"

// ---- kernel log (dmesg) ----
void klog(const String& msg);
void klogPrint(Print& out);
String uptimeString();

// ---- processes ----
// ESP8266 has one core and no MMU, so liftcate multitasks cooperatively:
// every job runs for a short time slice (LC_SLICE_MS) and then hands the CPU
// back to the scheduler, which runs daemons, other jobs and terminals.
enum ProcType : uint8_t { P_INIT, P_DAEMON, P_SESSION, P_JOB };

struct Job;
struct Proc {
  int16_t pid = 0;          // 0 = free slot
  int16_t ppid = 0;
  ProcType type = P_JOB;
  char state = 'R';         // R running, S sleeping, T stopped
  bool fg = false;          // foreground job of its terminal
  bool killed = false;      // kill requested while the job was running
  bool inStep = false;      // currently executing (don't re-enter)
  int8_t tty = -1;          // session index that receives output; -1 none, -2 console
  int16_t ttyPid = 0;       // pid of that session (detects logout)
  int16_t waitPid = 0;      // waiting for this child to exit
  int exitCode = 0;
  uint32_t startMs = 0, wakeAt = 0;
  uint32_t cpuUs = 0, winUs = 0;
  uint8_t pct = 0;
  int32_t mem = 0;          // heap this process allocated and still holds (approximate)
  String cmd, user;
  void (*tick)() = nullptr; // daemons
  Job* job = nullptr;       // jobs
};

extern Proc procs[LC_MAX_PROCS];
extern Proc* curProc;       // the job being executed right now
extern float loadAvg[3];

Proc* procAlloc(ProcType t, const String& cmd, const String& user, int ppid);
Proc* procFind(int pid);
bool procRunnable();
void wdogBoot();                        // crash log from the previous boot
void wdogTick();                        // low-memory watchdog
uint32_t wdogMinHeap();
// heap accounting: run fn and charge the heap it keeps to *acct (nested calls are charged to themselves)
int32_t heapBegin();
void heapEnd(int32_t token, int32_t* acct);
extern int32_t shellMem;                // heap held by login sessions
uint32_t staticRam();                   // bytes of RAM used by .data/.bss (0 on the host)                    // a job is ready to run right now
void procExit(Proc* p, int code);       // job finished: notify parent / terminal, free slot
bool procKill(int pid, int sig);        // 9/15/2 terminate, 19 stop, 18 continue
int  procCount();
void schedTick();                       // run daemons and runnable jobs once
void lcIdle();                          // keep the system alive while blocking
bool lcSleep(uint32_t ms);              // sleep without freezing others; false if killed
bool lcKilled();                        // has the current job been killed (Ctrl-C)?

// ---- services (daemons) ----
struct Service {
  const char* name;
  void (*start)();
  void (*stop)();
  void (*tick)();
  int16_t pid;
};
extern Service services[];
extern const int serviceCount;
Service* findService(const String& name);
bool serviceStart(const String& name);
bool serviceEnabled(const String& name);     // not listed in /etc/services.conf disabled=
bool serviceSetEnabled(const String& name, bool on);
bool serviceAutostart(const String& name);   // start at boot unless disabled
bool serviceStop(const String& name);
bool serviceRunning(const String& name);

// hooks implemented elsewhere
void jobStep(Proc& p);                  // lc_job.cpp
void jobDestroy(Job* j);                // lc_job.cpp
void shellOnProcExit(Proc& p);          // lc_shell.cpp (prompt after fg job)
void clusterProcExit(int pid, int code);   // lc_cluster.cpp
void svcProcExit(int pid, int code);    // lc_svc.cpp (restart services)
void cronProcExit(int pid, int code);   // lc_cron.cpp (log the exit code)
void shellKillSession(int idx);         // lc_shell.cpp
void netLoop();                         // lc_net.cpp
void shellLoop();                       // lc_shell.cpp
