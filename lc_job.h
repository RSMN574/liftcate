// lc_job.h : jobs = processes that run shell scripts (or lpy programs) step by step
#pragma once
#include <Arduino.h>
#include <vector>
#include <memory>
#include "lc_kernel.h"
#include "lc_shell.h"

struct LpyVM;
struct BasicVM;

// Sends a job's output to the terminal it was started from (if still logged in).
class JobOut : public Print {
 public:
  int8_t tty = -1;
  int16_t ttyPid = 0;
#if LC_WITH_CLUSTER
  std::shared_ptr<String> keep;   // the output is collected here (jobs for other boards)
#endif
  String logFile;          // services and cron jobs: output goes to this file instead
  String pending;
  ~JobOut() { flushLog(); }
  void flushLog();
  size_t write(uint8_t c) override;
  size_t write(const uint8_t* b, size_t n) override;
};

// A command that runs in small steps from its job (ping, wifi scan, mqtt sub), so its waiting
// never nests the scheduler. step(): below 0 = call again after waitMs, else the exit code
struct StepCmd {
  virtual ~StepCmd() {}
  virtual int step(Print& out, uint32_t& waitMs) = 0;
};
StepCmd* stepCmdNew(ShellCtx& s, int argc, String* argv);  // nullptr: not a stepping command
int stepCmdRun(StepCmd* t, Print& out);                    // inline callers: run to the end

struct Job {
  enum Engine : uint8_t { SHELL, PYTHON, BASIC, LUA };  // LUA becomes PYTHON once translated
  Engine engine = SHELL;
  // compiled script
  std::vector<String> st;
  std::vector<int16_t> jmp, end, iter;
  int pc = 0;
  bool resume = false;     // re-entering a loop head from done/continue
  bool jumped = false;     // arrived at elif/else by a jump
  // context
  ShellCtx* ctx = nullptr;
  ShellCtx own;
  String args[10];
  uint8_t nargs = 0;
  int lastRc = 0;
  // read builtin
  String readVar;
  bool readWait = false;
  bool childWait = false;  // paused for a child (script, function): take its exit code
  bool again = false, quit = false;  // run the statement again later / exit the script
  Proc* self = nullptr;    // the process running this job (not set for sync jobs)
  int16_t pend = -1;       // bytecode scripts: statement to run again (top, watch, wait...)
  // repeating commands (top, watch, led blink) run as job steps so they never block the scheduler
  char rep = 0;            // 'T' top, 'W' watch, 'L' led blink, 'G' gpio wait
  uint16_t repLeft = 0, repMs = 2000;
  uint32_t repBase = 0, repEnd = 0;  // gpio wait: starting edge count, deadline
  uint8_t repPin = 0;
  char repEdge = 0;
  String repCmd;
  StepCmd* task = nullptr;  // ping, wifi scan, mqtt sub in progress
  // output
  JobOut jout;
  Print* out = nullptr;
  bool sync = false;       // runs inline (inside $(...), &&, time), may block
  LpyVM* py = nullptr;     // PYTHON, or a SHELL script compiled to bytecode
  BasicVM* bas = nullptr;
};

extern Job* curJob;

// Shell scripts with if/while/for run on the lpy VM (one bytecode for Python, BASIC and lsh):
// their control flow is compiled to bytecode, each command calls back here through module _sh.
bool shbcExec(int idx, bool cond);  // false: the job pauses (sleep, child, read...)
void shbcAssign(const String& name, const String& expr);   // NAME=$((expr))
bool shbcTest(String a, const String& op, String b);       // [ a op b ]; false: use the full shell
void shbcOk();                                             // true / :
bool shbcQuit(int& code);
int shbcRc();
void shbcWords(int idx, std::vector<String>& out);
void shbcSet(const String& var, const String& val);
extern int16_t lastBgPid;

// Start a job process. shared != nullptr: run in that context (foreground);
// otherwise in a copy of base (background / subshell).
Proc* jobSpawn(const String& prog, const String& name, ShellCtx* shared, const ShellCtx& base,
               int ppid, int tty, bool fg, const String* args = nullptr, int nargs = 0,
               Job::Engine engine = Job::SHELL);
// Run a script to completion right now (used by $(...), time, scripts inside && / |).
int jobRunSync(const String& prog, ShellCtx& ctx, Print& out, const String* args = nullptr, int nargs = 0);
// Deliver a line typed at the terminal to a job blocked in `read`.
bool jobDeliverLine(Proc& p, const String& line);
String jobArg(int i);
int jobArgCount();
bool isScriptPath(ShellCtx& s, const String& word, String& path);
