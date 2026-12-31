// lc_config.h : build-time feature switches. Turn features off to make the
// firmware smaller (each line shows roughly how much flash it costs).
#pragma once

// LC_HW_BUILD=1: the ESP8266 "4M-hw" firmware. Trades VNC, FTP and git for the display,
// ir / stepper / encoder, nano and /secret, which do not all fit next to them in 1 MB of code
#if defined(LC_HW_BUILD) && LC_HW_BUILD
#define LC_WITH_VNC     0
#define LC_WITH_FTPD    0
#define LC_WITH_GIT     0
#define LC_WITH_DISPLAY 1
#define LC_WITH_IO2     1
#define LC_WITH_NANO    1
#define LC_WITH_SECRET  1
#else
#define LC_HW_BUILD 0
#endif

// LC_S3_16M=1: the ESP32-S3 firmware for 16 MB flash + 8 MB PSRAM (N16R8 modules), built by
// tools/build-s3-16m.sh. Its app slots are 4 MB, so it has room for what the 4 MB boards leave out
#ifndef LC_S3_16M
#define LC_S3_16M 0
#endif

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
// ESP8266 has 1 MB for code and the standard build is nearly full: the 0.13 hardware extras
// are off there by default. The 4M-hw firmware turns them on and leaves out VNC, FTP and git
#if defined(ARDUINO_ARCH_ESP8266) && !defined(HOST_MOCK)
#define LC_NEW_DEF 0
#else
#define LC_NEW_DEF 1
#endif
#ifndef LC_WITH_SD
#if defined(ARDUINO_ARCH_RP2040) && !defined(PICO_RP2350)
#define LC_WITH_SD    0   // Pico W: its 1 MB for code is full
#else
#define LC_WITH_SD    LC_NEW_DEF   // mount an SD card at /sd (SPI; SdFat ~ +20 KB)
#endif
#endif
#ifndef LC_WITH_SECRET
#if defined(ARDUINO_ARCH_RP2040) && !defined(PICO_RP2350)
#define LC_WITH_SECRET 0  // Pico W: no room
#else
#define LC_WITH_SECRET LC_NEW_DEF  // /secret: files encrypted on flash (ChaCha20)
#endif
#endif
#ifndef LC_WITH_DISPLAY
#define LC_WITH_DISPLAY LC_NEW_DEF // display: SSD1306 / SH1106 OLED (I2C) and ST7789 colour LCD (SPI)
#endif
#ifndef LC_WITH_IO2
#define LC_WITH_IO2   LC_NEW_DEF   // ir (NEC remotes), stepper motors, rotary encoders
#endif
#ifndef LC_WITH_BLE
#define LC_WITH_BLE   LC_S3_16M   // ble scan (ESP32, S3, C3): ~340 KB, too big next to the rest; needs a bigger app partition
#endif
#ifndef LC_WITH_LINK
#define LC_WITH_LINK  LC_S3_16M   // uart, espnow, ws: other boards and programs (~ +45 KB)
#endif
#ifndef LC_WITH_USB
#define LC_WITH_USB   LC_S3_16M   // usb: keyboard and mouse on the native USB port (needs USBMode=default)
#endif
#ifndef LC_WITH_NETTOOLS
#define LC_WITH_NETTOOLS LC_S3_16M   // arp netstat nmap traceroute dig nc iperf wol
#endif
#ifndef LC_WITH_BUS
#define LC_WITH_BUS   LC_S3_16M   // modbus, coap, can (uses the uart code of LC_WITH_LINK)
#endif
#ifndef LC_WITH_AUDIO
#define LC_WITH_AUDIO LC_S3_16M   // audio: I2S amplifier, tones, WAV, MP3, Chinese speech
#endif
#ifndef LC_WITH_AUTO
#define LC_WITH_AUTO  LC_S3_16M   // "on gpio/mqtt/ws/ble/hook/time ... do" and "when ... for 30s do" in rules.conf
#endif
#ifndef LC_WITH_CLUSTER
#define LC_WITH_CLUSTER LC_S3_16M   // cluster: commands and files on several boards
#endif
#ifndef LC_WITH_ENGINES
#define LC_WITH_ENGINES LC_S3_16M   // sqlite, js, wasm: C code in src/, put there by tools/vendor-s3.sh; needs PSRAM
#endif
#ifndef LC_WITH_NANO
#define LC_WITH_NANO  LC_NEW_DEF   // nano: full-screen text editor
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
