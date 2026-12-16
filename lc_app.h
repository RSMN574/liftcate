// lc_app.h : write your own liftcate programs in C++.
//
// Put a file named app_<something>.cpp next to liftcate.ino:
//
//   #include "lc_app.h"
//   LC_APP(hello, "say hello") {
//     out.println("hello " + s.user);
//     return 0;                       // exit status ($?)
//   }
//
// After compiling and flashing, `hello` is a command like any other: it can be
// used in pipes, scripts, redirected with >, or run in the background with &.
// Long-running programs must call lcSleep(ms) (or lcIdle()) regularly so the
// rest of the system keeps running; lcSleep() returns false after Ctrl-C/kill.
#pragma once
#include "lc_shell.h"
#include "lc_kernel.h"
#include "lc_fs.h"

struct LcApp {
  Command cmd;
  const char* help;
  LcApp* next;
  LcApp(const char* name, CmdFn fn, const char* h);
};
extern LcApp* lcApps;

#define LC_APP(NAME, HELP)                                                              \
  static int lcapp_##NAME(ShellCtx& s, Print& out, int argc, String* argv, const String* in); \
  static LcApp lcapp_reg_##NAME(#NAME, lcapp_##NAME, HELP);                             \
  static int lcapp_##NAME(ShellCtx& s, Print& out, int argc, String* argv, const String* in)
