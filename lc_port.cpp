// lc_port.cpp : LcEsp, the ESP8266-style system calls on the ESP32 and RP2040 boards
#include "lc_port.h"
#ifdef LC_ESP8266
#ifndef HOST_MOCK
#include <user_interface.h>
#endif
bool lcSetCpuMHz(int mhz) {
#ifndef HOST_MOCK
  return (mhz == 80 || mhz == 160) && system_update_cpu_freq(mhz);
#else
  return mhz == 80 || mhz == 160;
#endif
}
#else
#undef ESP
LcEsp lcEsp;

// RTC user memory: 128 words that survive a reset (and deep sleep on the ESP32)
#if defined(LC_ESP32)
#include <esp_system.h>
#include <esp_sleep.h>
#include <esp_mac.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
static RTC_NOINIT_ATTR uint32_t rtcWords[128];
#elif defined(LC_RP2040)
#include <pico/unique_id.h>
#include <hardware/flash.h>
#include <hardware/clocks.h>
static uint32_t rtcWords[128] __attribute__((section(".uninitialized_data")));
extern "C" uint8_t __flash_binary_end;
#endif

uint32_t LcEsp::getFreeHeap() {
#if defined(LC_ESP32)
  return ::ESP.getFreeHeap();
#else
  return rp2040.getFreeHeap();
#endif
}
uint32_t LcEsp::getMaxFreeBlockSize() {
#if defined(LC_ESP32)
  return ::ESP.getMaxAllocHeap();
#else
  return rp2040.getFreeHeap();  // newlib does not say; the heap is one region
#endif
}
uint8_t LcEsp::getHeapFragmentation() {
  uint32_t f = getFreeHeap(), m = getMaxFreeBlockSize();
  return f ? 100 - (uint64_t)m * 100 / f : 0;
}
uint32_t LcEsp::getChipId() {
#if defined(LC_ESP32)
  uint8_t mac[6];
  esp_efuse_mac_get_default(mac);
  return mac[3] << 16 | mac[4] << 8 | mac[5];  // like the ESP8266: last 3 MAC bytes
#else
  pico_unique_board_id_t id;
  pico_get_unique_board_id(&id);
  return id.id[5] << 16 | id.id[6] << 8 | id.id[7];
#endif
}
uint32_t LcEsp::getFlashChipRealSize() {
#if defined(LC_ESP32)
  return ::ESP.getFlashChipSize();
#else
  return PICO_FLASH_SIZE_BYTES;
#endif
}
uint32_t LcEsp::getFlashChipId() {
#if defined(LC_ESP32)
  uint32_t id = 0;
  esp_flash_read_id(nullptr, &id);
  return id;
#else
  return 0;
#endif
}
uint32_t LcEsp::getFlashChipSpeed() {
#if defined(LC_ESP32)
  return ::ESP.getFlashChipSpeed();
#else
  return 0;
#endif
}
uint8_t LcEsp::getCpuFreqMHz() {
#if defined(LC_ESP32)
  return ::ESP.getCpuFreqMHz();
#else
  return rp2040.f_cpu() / 1000000;
#endif
}
void LcEsp::restart() {
#if defined(LC_ESP32)
  ::ESP.restart();
#else
  rp2040.reboot();
#endif
}
String LcEsp::getCoreVersion() {
#if defined(LC_ESP32)
  return String(ESP_ARDUINO_VERSION_MAJOR) + '.' + ESP_ARDUINO_VERSION_MINOR + '.' + ESP_ARDUINO_VERSION_PATCH;
#else
  return F(ARDUINO_PICO_VERSION_STR);
#endif
}
const char* LcEsp::getSdkVersion() {
#if defined(LC_ESP32)
  return esp_get_idf_version();
#else
  return PICO_SDK_VERSION_STRING;
#endif
}
uint32_t LcEsp::getSketchSize() {
#if defined(LC_ESP32)
  return ::ESP.getSketchSize();
#else
  return (uint32_t)&__flash_binary_end - XIP_BASE;
#endif
}
uint32_t LcEsp::getFreeSketchSpace() {
#if defined(LC_ESP32)
  return ::ESP.getFreeSketchSpace();
#else
  return 0;  // Pico updates go through the file system (PicoOTA)
#endif
}
String LcEsp::getResetReason() {
#if defined(LC_ESP32)
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return F("Power on");
    case ESP_RST_SW: return F("Software/System restart");
    case ESP_RST_PANIC: return F("Exception");
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return F("Watchdog");
    case ESP_RST_DEEPSLEEP: return F("Deep-Sleep Wake");
    case ESP_RST_BROWNOUT: return F("Brownout");
    case ESP_RST_EXT: return F("External System");
    default: return F("Unknown");
  }
#else
  return rp2040.getResetReason() == RP2040::WDT_RESET ? F("Watchdog") : F("Power on / reset");
#endif
}
uint32_t LcEsp::getCycleCount() {
#if defined(LC_ESP32)
  return ::ESP.getCycleCount();
#else
  return rp2040.getCycleCount();
#endif
}
uint32_t LcEsp::getFreeContStack() {
#if defined(LC_ESP32)
  return uxTaskGetStackHighWaterMark(nullptr);
#else
  return rp2040.getFreeStack();
#endif
}
void LcEsp::deepSleep(uint64_t us) {
#if defined(LC_ESP32)
  if (us) esp_sleep_enable_timer_wakeup(us);
  esp_deep_sleep_start();
#else
  // the Pico has no deep sleep that keeps the program: wait, then start again like an ESP would
  if (us) delay(us / 1000);
  else while (true) delay(1000);
  rp2040.reboot();
#endif
}
bool lcSetCpuMHz(int mhz) {
#if defined(LC_ESP32)
  return (mhz == 80 || mhz == 160 || mhz == 240) && setCpuFrequencyMhz(mhz);
#else
  return mhz >= 50 && mhz <= 250 && set_sys_clock_khz(mhz * 1000, false);
#endif
}
bool LcEsp::rtcUserMemoryRead(uint32_t offset, uint32_t* data, size_t size) {
  if (offset * 4 + size > sizeof rtcWords) return false;
  memcpy(data, (uint8_t*)rtcWords + offset * 4, size);
  return true;
}
bool LcEsp::rtcUserMemoryWrite(uint32_t offset, uint32_t* data, size_t size) {
  if (offset * 4 + size > sizeof rtcWords) return false;
  memcpy((uint8_t*)rtcWords + offset * 4, data, size);
  return true;
}
bool LcEsp::flashRead(uint32_t addr, uint8_t* data, size_t size) {
  if (addr + size > getFlashChipRealSize()) return false;
#if defined(LC_ESP32)
  return esp_flash_read(nullptr, data, addr, size) == ESP_OK;
#else
  memcpy(data, (const void*)(XIP_BASE + addr), size);
  return true;
#endif
}
#endif
