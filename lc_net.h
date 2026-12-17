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
#if defined(LC_ESP32)
#include <WiFiClientSecure.h>      // mbedTLS
typedef WiFiClientSecure LcTls;
#else
#include <WiFiClientSecureBearSSL.h>
typedef BearSSL::WiFiClientSecure LcTls;
#endif
// A TLS client that checks the server against our root certificates (or not, if insecure).
// Returns nullptr (and prints why) if there isn't enough memory. Caller deletes it.
LcTls* netNewTls(const String& host, bool insecure, Print& out);
// the last TLS error code, with its text in buf
static inline int netTlsError(LcTls* c, char* buf, size_t n) {
#if defined(LC_ESP32)
  return c->lastError(buf, n);
#else
  return c->getLastSSLError(buf, n);
#endif
}
#endif
