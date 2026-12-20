// lc_config.h : build-time feature switches. Turn features off to make the
// firmware smaller (each line shows roughly how much flash it costs).
#pragma once

#ifndef LC_WITH_TLS
#define LC_WITH_TLS   1   // https (ai, wget https://, ota https://)  (~ +110 KB flash)
#endif
#ifndef LC_WITH_AI
#define LC_WITH_AI    LC_WITH_TLS   // `ai` command (Claude API), needs TLS
#endif
#ifndef LC_WITH_HTTPD
#define LC_WITH_HTTPD 1   // web server: /var/www + firmware upload page (~ +25 KB)
#endif
#ifndef LC_WITH_FTPD
#define LC_WITH_FTPD  1   // FTP server on port 21 (~ +8 KB)
#endif
#ifndef LC_WITH_SSHD
#define LC_WITH_SSHD  1   // SSH server on port 22: shell, exec, scp, sftp (~ +25 KB, more without TLS)
#endif
#ifndef LC_WITH_VNC
#define LC_WITH_VNC   1   // graphical desktop over VNC on port 5900 (~ +14 KB)
#endif
#ifndef LC_WITH_OTA
#define LC_WITH_OTA   1   // Arduino IDE network upload (espota); `ota github` and /update work without it (~ +15 KB with mDNS)
#endif
// where `ota github` looks for manifest.txt and the firmware files
#ifndef LC_OTA_REPO
#define LC_OTA_REPO "https://raw.githubusercontent.com/RSMN574/liftcate/main/firmware"
#endif
#ifndef LC_WITH_MDNS
#define LC_WITH_MDNS  1   // reach the board as name.local (~ +25 KB)
#endif
#ifndef LC_WITH_I2C
#define LC_WITH_I2C   1   // i2cdetect / i2cget / i2cset and Python gpio.i2c_* (~ +4 KB)
#endif
#ifndef LC_WITH_SERVO
#define LC_WITH_SERVO 1   // servo command and gpio.servo (~ +2 KB)
#endif
#ifndef LC_WITH_SENSORS
#define LC_WITH_SENSORS 1 // dht, ds18b20, neopixel commands and Python drivers
#endif
#ifndef LC_WITH_SPI
#define LC_WITH_SPI   1   // spi command and gpio.spi (HSPI: SCK 14, MISO 12, MOSI 13)
#endif
#ifndef LC_WITH_GIT
#define LC_WITH_GIT   1   // git lite: clone / pull from GitHub (~ +8 KB)
#endif
#ifndef LC_WITH_SVC
#define LC_WITH_SVC   1   // svcd: your services (/etc/services/*.conf) and rules (/etc/rules.conf) (~ +8 KB)
#endif
#ifndef LC_WITH_LIMITS
#define LC_WITH_LIMITS 1  // /etc/limits.conf, ulimit, quota: per-user job, memory and home size limits (~ +3 KB)
#endif
#ifndef LC_WITH_LUA
#if (defined(ARDUINO_ARCH_ESP8266) && !defined(HOST_MOCK)) || (defined(ARDUINO_ARCH_RP2040) && !defined(PICO_RP2350))
#define LC_WITH_LUA   0   // ~55 KB: the 1 MB app slots of the ESP8266 and the Pico W have no room for it
#else
#define LC_WITH_LUA   1   // lua: Lua 5.3 programs translated to the Python bytecode (~55 KB with /lib/_lua.py on the ESP8266)
#endif
#endif
#ifndef LC_WITH_PYLIB
#define LC_WITH_PYLIB 1   // /lib/enum.py, abc.py, io.py, datetime.py (~ +6 KB)
#endif
#ifndef LC_WITH_WGET
#define LC_WITH_WGET  1   // wget / curl over http       (~ +20 KB)
#endif

#define LC_MAX_PROCS   16   // process table size
#define LC_MAX_TELNET  3    // simultaneous telnet + web terminal logins
#define LC_SLICE_MS    15   // max time a job may run before the scheduler switches

#include "lc_port.h"   // which board family, and ESP.* on the non-ESP8266 boards
