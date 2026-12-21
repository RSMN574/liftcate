// lc_cmds.h : helpers shared by the built-in command files
#pragma once
#include "lc_shell.h"
#include "lc_perm.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_auth.h"

#define ARGS ShellCtx& s, Print& out, int argc, String* argv, const String* in
#define P(x) fsResolve(s.cwd, homeOf(s.user), x)

bool hasFlag(int argc, String* argv, const char* f);
String humanSize(uint64_t b);
bool readAny(const String& path, String& text);   // file, /proc/* or /dev/*
bool getInput(ShellCtx& s, Print& out, const char* cmd, const String& fileArg, const String* in, String& text);
bool needRoot(ShellCtx& s, Print& out, const char* cmd);
String procfsRead(const String& path, bool& ok);
void procfsList(const String& p, Print& out);
bool procfsIsDir(const String& p);
LcSession* sessionOf(ShellCtx& s);
void cpuApplyConf();  // /etc/cpu.conf: 80 or 160 MHz
// permission checks that print "cmd: path: Permission denied"
bool chkRead(ShellCtx& s, Print& out, const char* cmd, const String& path);
bool chkWrite(ShellCtx& s, Print& out, const char* cmd, const String& path);
bool chkDelete(ShellCtx& s, Print& out, const char* cmd, const String& path);
