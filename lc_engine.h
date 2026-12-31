// lc_engine.h : programs that run in a task of their own: JavaScript, WebAssembly, SQLite
#pragma once
#include "lc_config.h"
#if LC_WITH_ENGINES
#include <vector>
#include "lc_bg.h"

struct ShellCtx;
// js, wasm, sqlite. in: what is piped to the command
StepCmd* engineStepNew(ShellCtx& s, int argc, String* argv, const String* in);

// A task may not touch the shell, so it asks the main loop (which answers in step()):
// 's' run a shell command, 'r' read, 'w' write, 'a' append to a file. false: `ans` says why not
struct EngState : BgState {
  ShellCtx* ctx = nullptr;
  bool ask(char kind, const String& a, const String& b, String& ans);
  void serve();             // from the main loop
 private:
  volatile char want = 0;
  bool ok = false;
  String qa, qb, qr;
};
typedef std::shared_ptr<EngState> EngPtr;

// ---------------- lc_sql.cpp
StepCmd* sqlStepNew(ShellCtx& s, int argc, String* argv, const String* in);
struct SqlVal { char t; int64_t i; double f; String s; };       // t: 'n' null, 'i', 'f', 's'
struct SqlResult { std::vector<String> cols; std::vector<std::vector<SqlVal>> rows; int changes = 0; int64_t lastId = 0; bool isQuery = false; };
// for Python: these wait until the statement is done (20 s at most)
int sqlOpen(ShellCtx& s, const String& path, String& err);      // a handle, or -1
void sqlClose(int h);
bool sqlRun(int h, const String& sql, const std::vector<SqlVal>& args, bool script, SqlResult& r, String& err);
#endif
