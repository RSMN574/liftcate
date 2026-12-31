// lc_auto.h : "on ..." lines in /etc/rules.conf: run a command when something happens
#pragma once
#include <Arduino.h>
#include "lc_config.h"
#if LC_WITH_AUTO
// tells the rules about an event. src: ws ble espnow uart1 mqtt hook coap. key: which one (topic, name...),
// from: who sent it. true when a rule wants this source and key (its text may still not match)
bool autoEvent(const char* src, const String& key, const String& from, const String& msg);
void autoTick();                        // from svcTick
void autoStop();
String autoCheck(const String& line);   // an error text, "" when the line is fine
void autoShow(Print& out);
bool autoHookKey(const String& name, const String& key);   // the web server: may this caller fire it without a login?
void runAction(const String& cmd, const String* args = nullptr, int nargs = 0);   // lc_svc.cpp
#endif
