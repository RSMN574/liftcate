// lc_hwport.h : pin-level helpers that differ per chip (used only by lc_hw.cpp)
//   which pins exist, the real pin direction, fast set / clear / open-drain access for
//   bit-banged protocols, interrupts off, a CPU cycle counter, PWM, servo and I2C setup
#pragma once
#include "lc_port.h"

#if defined(LC_ESP8266)
#define LC_NPINS 17
static inline bool portPinOk(int p) { return p >= 0 && p <= 16 && (p < 6 || p > 11); }
static inline bool portEdgeOk(int p) { return portPinOk(p) && p < 16; }
#ifndef HOST_MOCK
static inline bool portIsOut(int p) { return p == 16 ? (GP16E & 1) : ((GPE >> p) & 1); }
static inline uint32_t portIrqOff() { return xt_rsil(15); }
static inline void portIrqOn(uint32_t s) { xt_wsr_ps(s); }
static inline uint32_t portCycles() { return esp_get_cycle_count(); }
static inline void IRAM_ATTR portHigh(int p) { GPOS = 1u << p; }
static inline void IRAM_ATTR portLow(int p) { GPOC = 1u << p; }
static inline bool IRAM_ATTR portIn(int p) { return (GPI >> p) & 1; }
// open drain line: output register low, the driver on pulls low, off releases
static inline void portOdSetup(int p) { pinMode(p, INPUT_PULLUP); GPOC = 1u << p; }
static inline void portOdLow(int p) { GPES = 1u << p; }
static inline void portOdRelease(int p) { GPEC = 1u << p; }
#endif

#elif defined(LC_ESP32)
#include <soc/gpio_reg.h>
#include <soc/soc_caps.h>
#include <esp_cpu.h>
#include <freertos/FreeRTOS.h>
#define LC_NPINS SOC_GPIO_PIN_COUNT
static inline bool portPinOk(int p) {
  if (p < 0 || p >= SOC_GPIO_PIN_COUNT || !GPIO_IS_VALID_GPIO(p)) return false;
#if defined(CONFIG_IDF_TARGET_ESP32)
  return p < 6 || p > 11;              // 6-11: SPI flash
#elif defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3)
  return p < 26 || p > 32;             // 26-32: SPI flash / PSRAM
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
  return p < 12 || p > 17;
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
  return p < 24 || p > 30;
#else
  return true;
#endif
}
static inline bool portEdgeOk(int p) { return portPinOk(p); }
static inline bool portIsOut(int p) {
#if SOC_GPIO_PIN_COUNT > 32
  if (p >= 32) return (REG_READ(GPIO_ENABLE1_REG) >> (p - 32)) & 1;
#endif
  return (REG_READ(GPIO_ENABLE_REG) >> p) & 1;
}
static portMUX_TYPE lcMux = portMUX_INITIALIZER_UNLOCKED;
static inline uint32_t portIrqOff() { portENTER_CRITICAL(&lcMux); return 0; }
static inline void portIrqOn(uint32_t) { portEXIT_CRITICAL(&lcMux); }
static inline uint32_t portCycles() { return esp_cpu_get_cycle_count(); }
static inline void IRAM_ATTR portHigh(int p) {
#if SOC_GPIO_PIN_COUNT > 32
  if (p >= 32) { REG_WRITE(GPIO_OUT1_W1TS_REG, 1u << (p - 32)); return; }
#endif
  REG_WRITE(GPIO_OUT_W1TS_REG, 1u << p);
}
static inline void IRAM_ATTR portLow(int p) {
#if SOC_GPIO_PIN_COUNT > 32
  if (p >= 32) { REG_WRITE(GPIO_OUT1_W1TC_REG, 1u << (p - 32)); return; }
#endif
  REG_WRITE(GPIO_OUT_W1TC_REG, 1u << p);
}
static inline bool IRAM_ATTR portIn(int p) {
#if SOC_GPIO_PIN_COUNT > 32
  if (p >= 32) return (REG_READ(GPIO_IN1_REG) >> (p - 32)) & 1;
#endif
  return (REG_READ(GPIO_IN_REG) >> p) & 1;
}
// open drain with the input still on: writing 1 releases the line
static inline void portOdSetup(int p) { pinMode(p, OUTPUT_OPEN_DRAIN | PULLUP); portHigh(p); }
static inline void portOdLow(int p) { portLow(p); }
static inline void portOdRelease(int p) { portHigh(p); }

#elif defined(LC_RP2040)
#include <hardware/gpio.h>
#include <hardware/sync.h>
#include <hardware/structs/systick.h>
#define LC_NPINS 30
// 23-25 and 29 drive the WiFi chip on the Pico W; LED is a pin of the WiFi chip (LED_BUILTIN)
static inline bool portPinOk(int p) { return (p >= 0 && p <= 22) || (p >= 26 && p <= 28) || p == LED_BUILTIN; }
static inline bool portEdgeOk(int p) { return p >= 0 && p < LC_NPINS && portPinOk(p); }
static inline bool portIsOut(int p) { return p < LC_NPINS ? gpio_get_dir(p) : true; }
static inline uint32_t portIrqOff() { return save_and_disable_interrupts(); }
static inline void portIrqOn(uint32_t s) { restore_interrupts(s); }
// SysTick counts down at the CPU clock (24 bits); portCycles counts up like a cycle counter
static inline uint32_t portCycles() {
  if (!(systick_hw->csr & 1)) { systick_hw->rvr = 0xFFFFFF; systick_hw->cvr = 0; systick_hw->csr = 5; }
  return (0xFFFFFF - systick_hw->cvr) & 0xFFFFFF;
}
#define LC_CYCLE_MASK 0xFFFFFF
static inline void portHigh(int p) { gpio_put(p, 1); }
static inline void portLow(int p) { gpio_put(p, 0); }
static inline bool portIn(int p) { return gpio_get(p); }
static inline void portOdSetup(int p) { pinMode(p, INPUT_PULLUP); gpio_put(p, 0); }
static inline void portOdLow(int p) { gpio_set_dir(p, GPIO_OUT); }
static inline void portOdRelease(int p) { gpio_set_dir(p, GPIO_IN); }
#endif

#ifndef LC_CYCLE_MASK
#define LC_CYCLE_MASK 0xFFFFFFFFu
#endif
