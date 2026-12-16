// lc_net.h : WiFi (STA + fallback AP), services: telnetd ntpd mdnsd otad httpd crond
#pragma once
#include <Arduino.h>
#include "lc_config.h"

void netInit();
bool netConnect(const String& ssid, const String& pass, bool save, Print* out);
void netForget();
void netStartAP();
String netApName();
bool netTimeValid();
void cronStart();
void cronTick();

#if LC_WITH_TLS
#include <WiFiClientSecureBearSSL.h>
// A TLS client that checks the server against our root certificates (or not, if insecure).
// Returns nullptr (and prints why) if there isn't enough memory. Caller deletes it.
BearSSL::WiFiClientSecure* netNewTls(const String& host, bool insecure, Print& out);
#endif
