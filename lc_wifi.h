// lc_wifi.h : the WiFi header of each board's Arduino core
#pragma once
#include "lc_config.h"
#if defined(LC_ESP32)
#include <WiFi.h>
#else
#include <ESP8266WiFi.h>   // the Pico core has this name too
#endif
