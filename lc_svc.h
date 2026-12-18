// lc_svc.h : your own services (/etc/services/*.conf), rules (/etc/rules.conf), log files
#pragma once
#include <Arduino.h>

// appends text to a log file; past 16 KB the file moves to <path>.1 (one old copy is kept)
void logAppend(const String& path, const String& text);
String logStamp();                     // "2026-12-18 17:05:03" (or uptime seconds before NTP)

// the svcd daemon (lc_net.cpp services[]): user services and rules
void svcStart();
void svcStop();
void svcTick();
void svcProcExit(int pid, int code);   // from procExit
void cronProcExit(int pid, int code);  // lc_cron.cpp

// user services, for the service command
bool usvcExists(const String& name);
int usvcCommand(const String& name, const String& action, Print& out);  // start stop restart status enable disable log
void usvcList(Print& out);

// rules: `rules` shows them and their values, `rules check` evaluates now
int rulesCommand(const String& arg, Print& out);
