// lc_limits.h : per-user limits (/etc/limits.conf), ulimit and the home directory quota
#pragma once
#include <Arduino.h>
#include "lc_config.h"

struct ShellCtx;
struct Proc;

// a limit of 0 means "no limit"; root is never limited
struct UserLimits {
  int jobs = 0;     // background jobs at the same time
  int memKB = 0;    // heap one job may hold
  int diskKB = 0;   // size of /home/<user>
};

#if LC_WITH_LIMITS
UserLimits limitsFor(const String& user, const ShellCtx* ctx);  // /etc/limits.conf, lowered by ulimit
bool limitsJobAllowed(const String& user, const ShellCtx& ctx, Print& err);  // before a new background job starts
bool limitsMemCheck(Proc& p);          // after a job step: false (and a message) when the job must die
bool limitsDiskFull(const String& user, const String& path);  // writing path would go over the quota
bool limitsQuotaHit();                 // the last permCanWrite refusal was the quota
long limitsHomeUsage(const String& user);
#else
inline bool limitsDiskFull(const String&, const String&) { return false; }
inline bool limitsQuotaHit() { return false; }
#endif
