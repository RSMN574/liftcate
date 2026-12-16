// lc_lpy.h : lpy, a small Python subset interpreter for liftcate.
// Programs are compiled to compact bytecode and run in time slices, so a
// Python program is a normal liftcate process: it can run in the background
// (python app.py &), be listed by ps/top, stopped with Ctrl-Z and killed.
#pragma once
#include <Arduino.h>
#include "lc_kernel.h"
#include "lc_shell.h"

struct LpyVM;

LpyVM* lpyCreate(const String& prog, String& err);       // compile; nullptr + err on SyntaxError
void lpyDestroy(LpyVM* vm);
// Run for at most sliceMs. Returns -1 while the program is still running
// (sleeping / waiting for input / out of time), otherwise its exit code.
int lpyStep(LpyVM* vm, ShellCtx& ctx, Print& out, String* args, int nargs, Proc& p, uint32_t sliceMs);
// Run to completion right now (used inside $(...) and pipelines).
int lpyRunSync(const String& prog, ShellCtx& ctx, Print& out, String* argv, int argc);
