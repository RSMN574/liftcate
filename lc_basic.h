// lc_basic.h : a small line-numbered BASIC for liftcate.
// Like lpy, a BASIC program is a normal process that runs in time slices:
//   basic game.bas        run a program        basic        interactive (LIST, RUN, SAVE ...)
#pragma once
#include <Arduino.h>
#include "lc_kernel.h"
#include "lc_shell.h"

struct BasicVM;

// prog empty: interactive mode. file: name used by SAVE / LOAD without an argument.
BasicVM* basicCreate(const String& prog, const String& file, String& err);
void basicDestroy(BasicVM* vm);
// Run for at most sliceMs. -1 while running / sleeping / waiting for input, else the exit code.
int basicStep(BasicVM* vm, ShellCtx& ctx, Print& out, Proc* p, uint32_t sliceMs);
// Run to completion right now (pipelines, $(...)); INPUT reads empty lines.
int basicRunSync(const String& prog, ShellCtx& ctx, Print& out);
