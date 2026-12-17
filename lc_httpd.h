// lc_httpd.h : each core's web server and firmware updater
#pragma once
#include "lc_config.h"
#if defined(LC_ESP32)
#include <WebServer.h>
#include <Update.h>
typedef WebServer ESP8266WebServer;   // same API for what liftcate uses
#else
#include <ESP8266WebServer.h>         // the Pico core has this name too
#include <Updater.h>
#endif
