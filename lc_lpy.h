// lc_lpy.h : lpy, a small Python subset interpreter for liftcate.
// Programs are compiled to compact bytecode and run in time slices, so a
// Python program is a normal liftcate process: it can run in the background
// (python app.py &), be listed by ps/top, stopped with Ctrl-Z and killed.
#pragma once
#include <Arduino.h>
#include "lc_kernel.h"
#include "lc_shell.h"
#include <vector>

struct LpyVM;

// compile; nullptr + err on SyntaxError. dir: where `import mymodule` looks first (then /lib)
LpyVM* lpyCreate(const String& prog, String& err, const String& dir = String());
void lpyDestroy(LpyVM* vm);
// Run for at most sliceMs. Returns -1 while the program is still running
// (sleeping / waiting for input / out of time), otherwise its exit code.
int lpyStep(LpyVM* vm, ShellCtx& ctx, Print& out, String* args, int nargs, Proc& p, uint32_t sliceMs);
// Run to completion right now (used inside $(...) and pipelines).
int lpyRunSync(const String& prog, ShellCtx& ctx, Print& out, String* argv, int argc);

// BASIC (lc_basic.cpp) compiles to Python-like source with __label / __goto / __jf and the _b module.
// lineMap: source line -> BASIC line number, used for "?error in line N".
LpyVM* lpyCreateLua(const String& py, const std::vector<uint16_t>& lineMap, String& err, const String& dir = String());
int lpyRunSyncLua(const String& src, ShellCtx& ctx, Print& out, String* argv, int argc);
LpyVM* lpyCreateBasic(const String& py, const std::vector<uint16_t>& lineMap, String& err);
// p == nullptr: run to the end now. Returns -1 while running, else the exit code.
int lpyRunBasic(LpyVM* vm, ShellCtx& ctx, Print& out, Proc* p, uint32_t sliceMs);
bool lpyBasicQuit(LpyVM* vm);    // SYSTEM was executed
uint8_t lpyBasicCol(LpyVM* vm);  // print column

// regular expressions (Python re syntax) for shell tools
struct LcRegex;
LcRegex* lcReNew(const String& pat, bool icase, String& err);
void lcReFree(LcRegex* r);
bool lcReSearch(LcRegex* r, const String& s, int from, int* caps, int ncaps);
