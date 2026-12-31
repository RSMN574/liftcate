// lc_port.h : the few things that differ between the boards liftcate runs on
//   LC_ESP8266  ESP8266 / ESP8285 (esp8266 Arduino core 3.1)
//   LC_ESP32    ESP32, ESP32-S2, ESP32-S3, ESP32-C3, ESP32-C6 (arduino-esp32 3.x)
//   LC_RP2040   Raspberry Pi Pico W / Pico 2 W (arduino-pico 4+)
// Code written for the ESP8266 core uses ESP.getFreeHeap() and friends; on the other
// boards ESP is the small LcEsp class below that answers the same questions.
#pragma once
#include <Arduino.h>

#if defined(ESP8266)
#define LC_ESP8266 1
#define LC_BOARD_FAMILY "ESP8266"
#elif defined(ARDUINO_ARCH_ESP32)
#define LC_ESP32 1
#define LC_BOARD_FAMILY CONFIG_IDF_TARGET
#elif defined(ARDUINO_ARCH_RP2040)
#define LC_RP2040 1
#if defined(PICO_RP2350)
#define LC_BOARD_FAMILY "RP2350"
#else
#define LC_BOARD_FAMILY "RP2040"
#endif
#elif !defined(HOST_MOCK)
#error "liftcate builds for the ESP8266, ESP32 and RP2040 (Pico W) Arduino cores"
#endif
#if defined(HOST_MOCK) && !defined(LC_BOARD_FAMILY)
#define LC_ESP8266 1
#define LC_BOARD_FAMILY "ESP8266"
#endif

#define LC_STR2(x) #x
#define LC_STR(x) LC_STR2(x)
// names for uname, lscpu, /proc/cpuinfo and friends
#if defined(LC_ESP8266)
#define LC_CORE_NAME "esp8266"
#define LC_ARCH "xtensa"
#define LC_CPU_NAME "xtensa-lx106"
#define LC_CHIP "ESP8266"
#define LC_RAM_KB 80
#elif defined(LC_ESP32)
#define LC_CORE_NAME "esp32"
#define LC_CHIP CONFIG_IDF_TARGET
#if defined(CONFIG_IDF_TARGET_ARCH_RISCV)
#define LC_ARCH "riscv32"
#define LC_CPU_NAME "riscv32-esp"
#elif defined(CONFIG_IDF_TARGET_ESP32)
#define LC_ARCH "xtensa"
#define LC_CPU_NAME "xtensa-lx6"
#else
#define LC_ARCH "xtensa"
#define LC_CPU_NAME "xtensa-lx7"
#endif
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define LC_RAM_KB 512
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
#define LC_RAM_KB 400
#else
#define LC_RAM_KB 320
#endif
#elif defined(LC_RP2040)
#define LC_CORE_NAME "rp2040"
#define LC_ARCH "arm"
#if defined(PICO_RP2350)
#define LC_CPU_NAME "cortex-m33"
#define LC_CHIP "RP2350"
#define LC_RAM_KB 520
#else
#define LC_CPU_NAME "cortex-m0plus"
#define LC_CHIP "RP2040"
#define LC_RAM_KB 264
#endif
#endif

// the on-board LED: the ESP-12 one is on when its pin is low, the others when high
#ifdef LC_ESP8266
#define LC_LED_ON LOW
#else
#define LC_LED_ON HIGH
#endif
#if defined(LC_ESP32) && !defined(LED_BUILTIN)
#define LED_BUILTIN 2
#endif
// SD card chip select: the board's SPI SS pin (ESP8266 GPIO15 = D8, ESP32 GPIO5, Pico GP17)
#if defined(SS)
#define LC_SD_CS SS
#else
#define LC_SD_CS 15
#endif

#ifndef LC_ESP8266
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#ifndef ICACHE_RAM_ATTR
#define ICACHE_RAM_ATTR IRAM_ATTR
#endif
#ifndef PSTR
#define PSTR(s) (s)
#endif
class LcEsp {
 public:
  uint32_t getFreeHeap();
  uint32_t getMaxFreeBlockSize();
  uint8_t getHeapFragmentation();
  uint32_t getChipId();
  uint32_t getFlashChipRealSize();
  uint32_t getFlashChipSize() { return getFlashChipRealSize(); }
  uint32_t getFlashChipId();
  uint32_t getFlashChipSpeed();
  uint8_t getCpuFreqMHz();
  void restart();
  void reset() { restart(); }
  String getCoreVersion();
  const char* getSdkVersion();
  uint32_t getFreeSketchSpace();
  uint32_t getSketchSize();
  String getResetReason();
  uint32_t getCycleCount();
  uint32_t getFreeContStack();
  void deepSleep(uint64_t us);
  bool rtcUserMemoryRead(uint32_t offset, uint32_t* data, size_t size);
  bool rtcUserMemoryWrite(uint32_t offset, uint32_t* data, size_t size);
  bool flashRead(uint32_t addr, uint8_t* data, size_t size);
  bool flashRead(uint32_t addr, uint32_t* data, size_t size) { return flashRead(addr, (uint8_t*)data, size); }
};
extern LcEsp lcEsp;
#ifdef ESP
#undef ESP
#endif
#define ESP lcEsp
#endif

#if defined(LC_RP2040)
// the ESP8266 core can add a flash string and a String; ArduinoCore-API cannot
inline String operator+(const __FlashStringHelper* a, const String& b) { String s(a); s += b; return s; }
#endif
bool lcSetCpuMHz(int mhz);  // false if this board cannot run at that speed
#if defined(LC_ESP32)
#define RANDOM_REG32 esp_random()
#elif defined(LC_RP2040)
#define RANDOM_REG32 rp2040.hwrand32()
#endif

// the RAM that getFreeHeap() is measured against: on the ESP32 only the heap itself, on the
// others all of it (static data included, see staticRam())
inline uint32_t lcRamTotal() {
#if defined(LC_ESP32)
  return heap_caps_get_total_size(MALLOC_CAP_INTERNAL) + heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
#else
  return LC_RAM_KB * 1024;
#endif
}
// The RAM inside the chip. WiFi, TLS and the SSH key exchange need it even when there is PSRAM,
// so "is there enough memory" checks for those ask here
inline uint32_t lcFreeInternal() {
#if defined(LC_ESP32)
  return heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
#else
  return ESP.getFreeHeap();
#endif
}
inline uint32_t lcMaxInternalBlock() {
#if defined(LC_ESP32)
  return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
  return ESP.getMaxFreeBlockSize();
#endif
}
#if defined(LC_ESP32) && defined(BOARD_HAS_PSRAM)
#define LC_PSRAM 1
bool lcHasPsram();
void lcHeapTune();   // from the main loop: small blocks move to PSRAM when the internal RAM gets short
#else
#define LC_PSRAM 0
inline bool lcHasPsram() { return false; }
inline void lcHeapTune() {}
#endif

// directory listing: the ESP8266 and Pico cores have LittleFS.openDir(); the ESP32 core only
// walks a directory with File::openNextFile(), so LcDir wraps that in the same next() loop
#include <FS.h>
#include <LittleFS.h>
#include "lc_vfs.h"
#if LC_WITH_SD || LC_WITH_SECRET
#define LittleFS lcVfs   // every file access goes through lc_vfs (/sd, /secret)
#endif
#if defined(LC_ESP32)
class LcDir {
  File _d, _f;
 public:
  explicit LcDir(File d) : _d(d) {}
  bool next() { if (!_d || !_d.isDirectory()) return false; _f = _d.openNextFile(); return (bool)_f; }
  String fileName() { String n = _f.name(); int s = n.lastIndexOf('/'); return s >= 0 ? n.substring(s + 1) : n; }
  bool isDirectory() { return _f && _f.isDirectory(); }
  bool isFile() { return _f && !_f.isDirectory(); }
  size_t fileSize() { return _f ? _f.size() : 0; }
  time_t fileTime() { return _f ? _f.getLastWrite() : 0; }
};
inline LcDir fsOpenDir(const String& p) { return LcDir(LittleFS.open(p.length() ? p : String("/"))); }
struct FSInfo { size_t totalBytes, usedBytes, blockSize, pageSize, maxOpenFiles, maxPathLength; };
inline bool fsInfo(FSInfo& i) {
  i.totalBytes = LittleFS.totalBytes(); i.usedBytes = LittleFS.usedBytes();
  i.blockSize = 4096; i.pageSize = 256; i.maxOpenFiles = 10; i.maxPathLength = 255;
  return true;
}
inline time_t fsCtime(File& f) { return f.getLastWrite(); }  // LittleFS here keeps no birth time
#else
inline bool fsInfo(FSInfo& i) { return LittleFS.info(i); }
inline time_t fsCtime(File& f) { return f.getCreationTime(); }
typedef fs::Dir LcDir;
inline fs::Dir fsOpenDir(const String& p) { return LittleFS.openDir(p); }
#endif
