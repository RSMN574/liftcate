// lc_hw.cpp : GPIO, PWM, tone, servo and I2C helpers plus the gpio, tone, servo, i2c* commands
#include "lc_hw.h"
#include "lc_cmds.h"
#include "lc_hwport.h"
#if LC_WITH_I2C && !defined(HOST_MOCK)
#include <Wire.h>
#endif
#if LC_WITH_SERVO && !defined(HOST_MOCK) && !defined(LC_ESP32)
#include <Servo.h>   // the ESP32 drives servos with its LEDC PWM instead
#endif
#if LC_WITH_SPI && !defined(HOST_MOCK)
#include <SPI.h>
#endif

// what liftcate last set each pin to (0 = untouched); the extra slot is for pins past
// LC_NPINS such as the Pico W LED, which sits on the WiFi chip
static char modes[LC_NPINS + 1];
static inline char& M(int p) { return modes[p >= 0 && p < LC_NPINS ? p : LC_NPINS]; }
static volatile uint32_t rises[LC_NPINS], falls[LC_NPINS];  // edge counters (interrupt)
static char edges[LC_NPINS];
#ifdef LC_ESP8266
static const uint8_t DPIN[] PROGMEM = {16, 5, 4, 0, 2, 14, 12, 13, 15};  // NodeMCU D0..D8
#endif
#ifdef LC_RP2040
#define LC_OD OUTPUT_OPENDRAIN
#else
#define LC_OD OUTPUT_OPEN_DRAIN
#endif

bool hwPinOk(int pin) { return portPinOk(pin); }

int hwPin(const String& s0) {
  String s = s0;
  s.toUpperCase();
  int p = -1;
  if (s == F("LED")) p = LED_BUILTIN;
#ifdef LC_ESP8266
  else if (s.length() == 2 && s[0] == 'D' && isdigit(s[1]) && s[1] <= '8') p = pgm_read_byte(DPIN + s[1] - '0');
#endif
  else {
    if (s.startsWith(F("GPIO"))) s.remove(0, 4);
    else if (s.startsWith(F("GP")) || s.startsWith(F("IO"))) s.remove(0, 2);  // Pico GP15, ESP32 IO15
    if (s.length() && isdigit(s[0])) p = s.toInt();
  }
  return hwPinOk(p) ? p : -1;
}

void hwMode(int pin, char m) {
  pinMode(pin, m == 'O' ? OUTPUT : m == 'U' ? INPUT_PULLUP : m == 'D' ? LC_OD : INPUT);
  M(pin) = m;
}
void hwWrite(int pin, int v) {
  if (M(pin) != 'O' && M(pin) != 'D') hwMode(pin, 'O');
#ifdef HOST_MOCK
  // the emulator has no interrupts: count the edges liftcate itself makes
  if (portEdgeOk(pin) && edges[pin] && (digitalRead(pin) != 0) != (v != 0)) { if (v) rises[pin]++; else falls[pin]++; }
#endif
  digitalWrite(pin, v ? HIGH : LOW);
}
int hwToggle(int pin) {
  int v = !digitalRead(pin);
  hwWrite(pin, v);
  return v;
}
void hwPwm(int pin, int duty, int freq) {
  pinMode(pin, OUTPUT);
#if defined(HOST_MOCK)
#elif defined(LC_ESP8266)
  if (freq > 0) analogWriteFreq(constrain(freq, 100, 40000));
#elif defined(LC_ESP32)
  analogWriteResolution(pin, 10);
  if (freq > 0) analogWriteFrequency(pin, constrain(freq, 10, 40000));
#elif defined(LC_RP2040)
  analogWriteRange(1023);
  if (freq > 0) analogWriteFreq(constrain(freq, 100, 40000));
#endif
  analogWrite(pin, constrain(duty, 0, 1023));
  M(pin) = 'P';
}
void hwTone(int pin, int freq, uint32_t ms) {
#ifndef HOST_MOCK
  if (freq <= 0) noTone(pin);
  else tone(pin, (unsigned)freq, ms);
#endif
  M(pin) = freq > 0 ? 'T' : 'O';
}

#if LC_WITH_SERVO && !defined(HOST_MOCK) && defined(LC_ESP32)
// 50 Hz LEDC PWM with 14-bit duty: 544-2400 us pulses like the Servo library
static int8_t servoPin[4] = {-1, -1, -1, -1};
bool hwServo(int pin, int angle) {
  int k = -1, freeK = -1;
  for (int i = 0; i < 4; i++) {
    if (servoPin[i] == pin) k = i;
    else if (servoPin[i] < 0 && freeK < 0) freeK = i;
  }
  if (angle < 0) {
    if (k >= 0) { ledcDetach(pin); servoPin[k] = -1; }
    M(pin) = 'O';
    return true;
  }
  if (k < 0) {
    if (freeK < 0 || !ledcAttach(pin, 50, 14)) return false;
    servoPin[freeK] = pin;
  }
  uint32_t us = 544 + (uint32_t)constrain(angle, 0, 180) * (2400 - 544) / 180;
  ledcWrite(pin, us * 16384 / 20000);
  M(pin) = 'S';
  return true;
}
#else
#if LC_WITH_SERVO && !defined(HOST_MOCK)
static Servo* servos[4];
static int8_t servoPin[4] = {-1, -1, -1, -1};
#endif
bool hwServo(int pin, int angle) {
#if LC_WITH_SERVO && !defined(HOST_MOCK)
  int k = -1, freeK = -1;
  for (int i = 0; i < 4; i++) {
    if (servoPin[i] == pin) k = i;
    else if (servoPin[i] < 0 && freeK < 0) freeK = i;
  }
  if (angle < 0) {
    if (k >= 0) { servos[k]->detach(); delete servos[k]; servos[k] = nullptr; servoPin[k] = -1; }
    M(pin) = 'O';
    return true;
  }
  if (k < 0) {
    if (freeK < 0) return false;
    k = freeK;
    servos[k] = new Servo();
    servos[k]->attach(pin, 544, 2400);
    servoPin[k] = pin;
  }
  servos[k]->write(constrain(angle, 0, 180));
#endif
  M(pin) = angle < 0 ? 'O' : 'S';
  return true;
}
#endif

void hwReadAll(Print& out) {
#ifdef LC_ESP8266
  out.println(F(" GPIO  NodeMCU  mode     level   (+r/+f/+b: edge counter on)"));
#else
  out.println(F(" GPIO  name     mode     level   (+r/+f/+b: edge counter on)"));
#endif
  for (int pin = 0; pin < LC_NPINS; pin++) {
    if (!hwPinOk(pin)) continue;
    char dn[6] = "  ";
#ifdef LC_ESP8266
    for (int i = 0; i < 9; i++) if (pgm_read_byte(DPIN + i) == pin) { dn[0] = 'D'; dn[1] = '0' + i; }
#elif defined(LC_RP2040)
    snprintf(dn, sizeof dn, "GP%d", pin);
#endif
    PGM_P m;
    char md = M(pin);
    if (!md || ((md == 'I' || md == 'U') && hwIsOut(pin)) || (md == 'O' && !hwIsOut(pin))) md = hwIsOut(pin) ? 'O' : 'I';
    switch (md) {
      case 'I': m = PSTR("in"); break;
      case 'O': m = PSTR("out"); break;
      case 'U': m = PSTR("pullup"); break;
      case 'D': m = PSTR("opendrain"); break;
      case 'P': m = PSTR("pwm"); break;
      case 'T': m = PSTR("tone"); break;
      case 'S': m = PSTR("servo"); break;
      default: m = PSTR("-");
    }
    char mb[10];
    strncpy_P(mb, m, sizeof mb);
    char eg = hwEdgeOf(pin);
    if (eg) { size_t l = strlen(mb); if (l < 7) { mb[l] = '+'; mb[l + 1] = eg == 'R' ? 'r' : eg == 'F' ? 'f' : 'b'; mb[l + 2] = 0; } }
    const char* note = pin == LED_BUILTIN ? (LC_LED_ON ? " (LED)" : " (LED, on when 0)") : "";
#ifdef LC_ESP8266
    if (!*note) note = pin == 0 ? " (FLASH button)" : pin == 15 ? " (boot: keep low)" : pin == 1 ? " (TX)" : pin == 3 ? " (RX)" : "";
#elif defined(LC_RP2040)
    if (!*note) note = pin == 0 ? " (TX)" : pin == 1 ? " (RX)" : pin >= 26 ? " (ADC)" : "";
#elif defined(LC_ESP32) && defined(CONFIG_IDF_TARGET_ESP32)
    if (!*note) note = pin == 1 ? " (TX)" : pin == 3 ? " (RX)" : pin == 0 ? " (BOOT button)" : pin >= 34 ? " (input only)" : "";
#endif
    out.printf_P(PSTR("%5d  %-7s  %-9s%d%s\n"), pin, dn, mb, digitalRead(pin), note);
  }
#ifdef LC_RP2040
  if (LED_BUILTIN >= LC_NPINS) out.printf_P(PSTR("  LED  LED      out      %d (on the WiFi chip)\n"), digitalRead(LED_BUILTIN));
#endif
  out.print(F("    A0  A0       adc      ")); out.println(analogRead(A0));
}

bool hwIsOut(int pin) {
#ifdef HOST_MOCK
  return M(pin) == 'O' || M(pin) == 'D' || M(pin) == 'P' || M(pin) == 'T' || M(pin) == 'S';
#else
  return portIsOut(pin);
#endif
}

// ---------------- edge counters
#ifndef HOST_MOCK
static void IRAM_ATTR edgeIsr(void* arg) {
  int pin = (int)(intptr_t)arg;
  if (portIn(pin)) rises[pin]++;
  else falls[pin]++;
}
#endif
bool hwEdge(int pin, char e) {
  if (!portEdgeOk(pin)) return false;
#ifndef HOST_MOCK
  if (e == 'N') detachInterrupt(digitalPinToInterrupt(pin));
#ifdef LC_RP2040
  else if (!edges[pin]) attachInterruptParam(pin, edgeIsr, CHANGE, (void*)(intptr_t)pin);
#else
  else if (!edges[pin]) attachInterruptArg(digitalPinToInterrupt(pin), edgeIsr, (void*)(intptr_t)pin, CHANGE);
#endif
#endif
  edges[pin] = e == 'N' ? 0 : e;
  return true;
}
char hwEdgeOf(int pin) { return portEdgeOk(pin) ? edges[pin] : 0; }
uint32_t hwCount(int pin, char e) {
  if (!portEdgeOk(pin)) return 0;
  if (!e) e = edges[pin];
  return e == 'R' ? rises[pin] : e == 'F' ? falls[pin] : rises[pin] + falls[pin];
}
void hwCountReset(int pin) {
  if (portEdgeOk(pin)) { rises[pin] = 0; falls[pin] = 0; }
}

long hwPulse(int pin, int level, uint32_t timeoutUs) {
#ifdef HOST_MOCK
  (void)pin; (void)level; (void)timeoutUs;
  return -1;
#else
  unsigned long v = pulseIn(pin, level ? HIGH : LOW, timeoutUs);
  return v ? (long)v : -1;
#endif
}

uint32_t hwShift(int data, int clk, uint32_t v, int bits, bool lsb, bool in) {
  if (M(clk) != 'O') hwMode(clk, 'O');
  if (in) { if (M(data) != 'I' && M(data) != 'U') hwMode(data, 'I'); }
  else if (M(data) != 'O') hwMode(data, 'O');
  uint32_t r = 0;
  for (int i = 0; i < bits; i++) {
    int b = lsb ? i : bits - 1 - i;
    if (in) {
      digitalWrite(clk, HIGH);
      if (digitalRead(data)) r |= 1u << b;
      digitalWrite(clk, LOW);
    } else {
      digitalWrite(data, (v >> b) & 1);
      digitalWrite(clk, HIGH);
      digitalWrite(clk, LOW);
    }
  }
  return in ? r : v;
}

// ---------------- sensors and LEDs
#if LC_WITH_SENSORS && !defined(HOST_MOCK)
// the line is open drain: output register low, then switch the driver on (pull low) or off (released)
#define OW_LOW(m) portOdLow(m)
#define OW_REL(m) portOdRelease(m)
#define OW_IN(m) portIn(m)
static uint32_t owPrep(int pin) {
  portOdSetup(pin);
  return pin;  // the helpers below take the pin number
}
// how long the line stays at lvl, in us; -1 if longer than maxUs
static int32_t IRAM_ATTR lineFor(uint32_t m, bool lvl, uint32_t maxUs) {
  uint32_t t0 = micros();
  while (OW_IN(m) == lvl)
    if (micros() - t0 > maxUs) return -1;
  return micros() - t0;
}

static uint32_t dhtAt[2];
static float dhtT[2], dhtH[2];
static int8_t dhtPin[2] = {-1, -1};
int hwDht(int pin, int type, float* t, float* h) {
  if (!portEdgeOk(pin)) return -1;
  int slot = dhtPin[0] == pin ? 0 : dhtPin[1] == pin ? 1 : (dhtAt[0] <= dhtAt[1] ? 0 : 1);
  if (dhtPin[slot] == pin && millis() - dhtAt[slot] < 2000) { *t = dhtT[slot]; *h = dhtH[slot]; return 0; }  // sensor needs 2 s
  uint32_t m = owPrep(pin);
  uint8_t d[5] = {0};
  OW_LOW(m);
  delay(type == 11 ? 20 : 2);
  uint32_t ps = portIrqOff();
  OW_REL(m);
  bool ok = lineFor(m, true, 100) >= 0 && lineFor(m, false, 100) >= 0 && lineFor(m, true, 100) >= 0;
  for (int i = 0; ok && i < 40; i++) {
    int32_t hi;
    if (lineFor(m, false, 100) < 0 || (hi = lineFor(m, true, 100)) < 0) ok = false;
    else if (hi > 40) d[i / 8] |= 0x80 >> (i % 8);
  }
  portIrqOn(ps);
  if (!ok) return -1;
  if ((uint8_t)(d[0] + d[1] + d[2] + d[3]) != d[4]) return -2;
  if (type == 11) { *h = d[0] + d[1] / 10.0f; *t = (d[2] & 0x7F) + d[3] / 10.0f; if (d[2] & 0x80) *t = -*t; }
  else { *h = (d[0] << 8 | d[1]) / 10.0f; *t = ((d[2] & 0x7F) << 8 | d[3]) / 10.0f; if (d[2] & 0x80) *t = -*t; }
  dhtPin[slot] = pin; dhtAt[slot] = millis(); dhtT[slot] = *t; dhtH[slot] = *h;
  return 0;
}

// 1-Wire (standard timings)
static bool owReset(uint32_t m) {
  OW_LOW(m);
  delayMicroseconds(480);
  uint32_t ps = portIrqOff();
  OW_REL(m);
  delayMicroseconds(70);
  bool present = !OW_IN(m);
  portIrqOn(ps);
  delayMicroseconds(410);
  return present;
}
static void owBit(uint32_t m, int b) {
  uint32_t ps = portIrqOff();
  OW_LOW(m);
  delayMicroseconds(b ? 6 : 60);
  OW_REL(m);
  portIrqOn(ps);
  delayMicroseconds(b ? 64 : 10);
}
static int owRead(uint32_t m) {
  uint32_t ps = portIrqOff();
  OW_LOW(m);
  delayMicroseconds(3);
  OW_REL(m);
  delayMicroseconds(10);
  int b = OW_IN(m);
  portIrqOn(ps);
  delayMicroseconds(53);
  return b;
}
static void owWrite(uint32_t m, uint8_t v) { for (int i = 0; i < 8; i++) owBit(m, (v >> i) & 1); }
static uint8_t owByte(uint32_t m) { uint8_t v = 0; for (int i = 0; i < 8; i++) v |= owRead(m) << i; return v; }
static uint8_t crc8(const uint8_t* p, int n) {
  uint8_t c = 0;
  while (n--) {
    uint8_t b = *p++;
    for (int i = 0; i < 8; i++) { uint8_t mix = (c ^ b) & 1; c >>= 1; if (mix) c ^= 0x8C; b >>= 1; }
  }
  return c;
}
int hwDs18b20(int pin, uint8_t (*rom)[8], float* temp, int max) {
  if (!portEdgeOk(pin)) return -1;
  uint32_t m = owPrep(pin);
  // ROM search: find every device on the wire
  int n = 0, last = 0;
  uint8_t r[8] = {0};
  do {
    if (!owReset(m)) break;
    owWrite(m, 0xF0);
    int zero = 0;
    bool bad = false;
    for (int b = 1; b <= 64; b++) {
      int id = owRead(m), cmp = owRead(m), dir;
      if (id && cmp) { bad = true; break; }
      if (id != cmp) dir = id;
      else {
        dir = b < last ? (r[(b - 1) / 8] >> ((b - 1) % 8)) & 1 : b == last;
        if (!dir) zero = b;
      }
      if (dir) r[(b - 1) / 8] |= 1 << ((b - 1) % 8); else r[(b - 1) / 8] &= ~(1 << ((b - 1) % 8));
      owBit(m, dir);
    }
    if (bad) break;
    last = zero;
    if (crc8(r, 7) == r[7]) memcpy(rom[n++], r, 8);
  } while (last && n < max);
  if (!n) return -1;
  // every sensor converts at once (up to 750 ms at 12 bits); a finished sensor reads back 1
  owReset(m);
  owWrite(m, 0xCC);
  owWrite(m, 0x44);
  uint32_t t0 = millis();
  while (!owRead(m) && millis() - t0 < 800) delay(10);
  for (int i = 0; i < n; i++) {
    uint8_t sp[9];
    owReset(m);
    owWrite(m, 0x55);
    for (int k = 0; k < 8; k++) owWrite(m, rom[i][k]);
    owWrite(m, 0xBE);
    for (int k = 0; k < 9; k++) sp[k] = owByte(m);
    int16_t raw = sp[1] << 8 | sp[0];
    if (crc8(sp, 8) != sp[8]) temp[i] = NAN;
    else temp[i] = rom[i][0] == 0x10 ? raw / 2.0f : raw / 16.0f;  // DS18S20 has half-degree steps
  }
  return n;
}

// WS2812: 0 bit = 0.4 us high, 1 bit = 0.8 us high, 1.25 us per bit, timed with the CPU cycle counter
static void IRAM_ATTR wsSend(uint32_t m, const uint8_t* p, int n, uint32_t t0, uint32_t t1, uint32_t per) {
  uint32_t start = portCycles(), c;
  uint32_t ps = portIrqOff();
  for (int i = 0; i < n; i++) {
    uint8_t v = p[i];
    for (int b = 0; b < 8; b++, v <<= 1) {
      uint32_t t = (v & 0x80) ? t1 : t0;
      while ((((c = portCycles()) - start) & LC_CYCLE_MASK) < per);
      portHigh(m);
      start = c;
      while (((portCycles() - start) & LC_CYCLE_MASK) < t);
      portLow(m);
    }
  }
  while (((portCycles() - start) & LC_CYCLE_MASK) < per);
  portIrqOn(ps);
}
bool hwNeopixel(int pin, const uint8_t* grb, int n) {
  if (!portEdgeOk(pin) || n < 1 || n > 256) return false;
  if (M(pin) != 'O') hwMode(pin, 'O');
  digitalWrite(pin, LOW);
  uint32_t f = ESP.getCpuFreqMHz();
  wsSend(pin, grb, n * 3, f * 4 / 10, f * 8 / 10, f * 125 / 100);
  delayMicroseconds(60);  // latch
  return true;
}
#else
int hwDht(int, int, float*, float*) { return -1; }
int hwDs18b20(int, uint8_t (*)[8], float*, int) { return -1; }
bool hwNeopixel(int pin, const uint8_t*, int n) { if (!portEdgeOk(pin) || n < 1 || n > 256) return false; M(pin) = 'O'; return true; }
#endif

#if LC_WITH_SPI && !defined(HOST_MOCK)
bool hwSpi(uint8_t* buf, int n, uint32_t hz, int mode, int cs) {
  static bool up = false;
  if (!up) { SPI.begin(); up = true; }
  if (cs >= 0) { hwWrite(cs, 1); hwWrite(cs, 0); }
  SPI.beginTransaction(SPISettings(hz, MSBFIRST, mode == 1 ? SPI_MODE1 : mode == 2 ? SPI_MODE2 : mode == 3 ? SPI_MODE3 : SPI_MODE0));
  SPI.transfer(buf, n);
  SPI.endTransaction();
  if (cs >= 0) hwWrite(cs, 1);
  return true;
}
#else
bool hwSpi(uint8_t* buf, int n, uint32_t, int, int) { memset(buf, 0, n); return LC_WITH_SPI; }
#endif

// ---------------- low level
// RTC user memory: words 0-31 hold the OTA boot command, 96-127 the crash record (lc_wdog.cpp);
// slots 0-63 here are words 32-95
#ifdef HOST_MOCK
static uint32_t rtcMock[64];
#endif
bool hwRtcMem(int slot, uint32_t* v, int n, bool write) {
  if (slot < 0 || n < 1 || slot + n > 64) return false;
#ifdef HOST_MOCK
  if (write) memcpy(rtcMock + slot, v, n * 4); else memcpy(v, rtcMock + slot, n * 4);
  return true;
#else
  return write ? ESP.rtcUserMemoryWrite(32 + slot, v, n * 4) : ESP.rtcUserMemoryRead(32 + slot, v, n * 4);
#endif
}
bool hwFlashRead(uint32_t addr, uint8_t* buf, int n) {
#ifdef HOST_MOCK
  (void)addr;
  memset(buf, 0xFF, n);  // the emulator has no flash chip behind it
  return true;
#else
  return ESP.flashRead(addr, buf, n);
#endif
}
void hwDeepSleep(uint32_t ms) {
#ifdef HOST_MOCK
  (void)ms;
#else
  ESP.deepSleep((uint64_t)ms * 1000);
#endif
}

// ---------------- I2C
#if LC_WITH_I2C && !defined(HOST_MOCK)
static bool i2cUp = false;
static void i2cBegin() {
  if (i2cUp) return;
#ifdef LC_ESP8266
  int sda = 4, scl = 5;
#else
  int sda = SDA, scl = SCL;  // the board's usual I2C pins
#endif
  String c = fsReadFile(F("/etc/i2c.conf"));
  int i = c.indexOf(F("sda="));
  if (i >= 0) { int p = hwPin(c.substring(i + 4, c.indexOf('\n', i) < 0 ? c.length() : c.indexOf('\n', i))); if (p >= 0) sda = p; }
  i = c.indexOf(F("scl="));
  if (i >= 0) { int p = hwPin(c.substring(i + 4, c.indexOf('\n', i) < 0 ? c.length() : c.indexOf('\n', i))); if (p >= 0) scl = p; }
#if defined(LC_ESP8266)
  Wire.begin(sda, scl);
  Wire.setClockStretchLimit(1500);
#elif defined(LC_RP2040)
  Wire.setSDA(sda);
  Wire.setSCL(scl);
  Wire.begin();
#else
  Wire.begin(sda, scl);
#endif
  i2cUp = true;
}
int hwI2cScan(uint8_t* found, int max) {
  i2cBegin();
  int n = 0;
  for (uint8_t a = 0x03; a <= 0x77; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0 && n < max) found[n++] = a;
    yield();
  }
  return n;
}
int hwI2cRead(uint8_t addr, int reg, uint8_t* buf, int n) {
  i2cBegin();
  if (reg >= 0) {
    Wire.beginTransmission(addr);
    Wire.write((uint8_t)reg);
    if (Wire.endTransmission(false)) return -1;
  }
  int got = Wire.requestFrom(addr, (uint8_t)n);
  for (int i = 0; i < got; i++) buf[i] = Wire.read();
  return got ? got : -1;
}
bool hwI2cWrite(uint8_t addr, const uint8_t* buf, int n) {
  i2cBegin();
  Wire.beginTransmission(addr);
  Wire.write(buf, n);
  return Wire.endTransmission() == 0;
}
#else
int hwI2cScan(uint8_t*, int) { return 0; }
int hwI2cRead(uint8_t, int, uint8_t*, int) { return -1; }
bool hwI2cWrite(uint8_t, const uint8_t*, int) { return false; }
#endif

// ---------------- commands
static int pinArg(Print& out, const char* cmd, const String& s) {
  int p = hwPin(s);
  if (p < 0) { out.print(cmd); out.println(F(": invalid pin (use 0-5, 12-16, D0-D8 or LED; 6-11 are the flash)")); }
  return p;
}

// rising/falling/both/none/high/low -> R F B N H L, 0 if unknown
char edgeArg(const String& a) {
  return a == F("rising") ? 'R' : a == F("falling") ? 'F' : a == F("both") ? 'B' : a == F("none") ? 'N'
       : a == F("high") || a == F("1") ? 'H' : a == F("low") || a == F("0") ? 'L' : 0;
}
// true when what `gpio wait` waits for has happened since base was taken
bool hwWaitDone(int pin, char e, uint32_t base) {
  if (e == 'H' || e == 'L') return digitalRead(pin) == (e == 'H');
  return hwCount(pin, e) != base;
}
uint32_t hwWaitStart(int pin, char e) {
  if (e != 'H' && e != 'L' && !hwEdgeOf(pin)) hwEdge(pin, 'B');  // counts both; we compare the edge we want
  return e == 'H' || e == 'L' ? 0 : hwCount(pin, e);
}
int hwWaitSync(int pin, char e, uint32_t ms) {
  if (e != 'H' && e != 'L' && !portEdgeOk(pin)) return 2;
  uint32_t base = hwWaitStart(pin, e), t0 = millis();
  while (!hwWaitDone(pin, e, base)) {
    if (millis() - t0 >= ms) return 1;
    delay(1);
  }
  return 0;
}

int cmd_gpio(ARGS) {
  if (argc < 2 || argv[1] == F("readall")) { hwReadAll(out); return 0; }
  const String& c = argv[1];
  if (argc < 3 || c == F("help")) {
    out.println(F("usage: gpio [readall]                  all pins and their levels\n"
                  "       gpio mode <pin> in|out|pullup|opendrain\n"
                  "       gpio write <pin> 0|1  |  gpio toggle <pin>  |  gpio read <pin>\n"
                  "       gpio pwm <pin> <0-1023> [freq Hz]\n"
                  "       gpio edge <pin> rising|falling|both|none    count edges in the background\n"
                  "       gpio count <pin> [-r]                       edges so far (-r: then reset)\n"
                  "       gpio wait <pin> rising|falling|both|high|low [timeout s]   exit 1 on timeout\n"
                  "       gpio pulse <pin> 0|1 [timeout ms]           length of one pulse in us\n"
                  "       gpio shiftout <data> <clk> <value> [bits] [lsb]  |  gpio shiftin <data> <clk> [bits] [lsb]\n"
                  "pins: 0-5, 12-16, NodeMCU names D0-D8, or LED\n"
                  "NodeMCU: D0=16 D1=5 D2=4 D3=0 D4=2(LED) D5=14 D6=12 D7=13 D8=15"));
    return 1;
  }
  int pin = pinArg(out, "gpio", argv[2]);
  if (pin < 0) return 1;
  if (c == F("mode") && argc > 3) {
    const String& m = argv[3];
    hwMode(pin, m == F("out") ? 'O' : m == F("pullup") ? 'U' : m == F("opendrain") ? 'D' : 'I');
  } else if (c == F("write") && argc > 3) hwWrite(pin, argv[3].toInt());
  else if (c == F("toggle")) out.println(hwToggle(pin));
  else if (c == F("read")) {
    int v = digitalRead(pin);
    out.println(v);
    return v ? 0 : 1;
  } else if (c == F("pwm") && argc > 3) hwPwm(pin, argv[3].toInt(), argc > 4 ? argv[4].toInt() : 0);
  else if (c == F("edge") && argc > 3) {
    char e = edgeArg(argv[3]);
    if (!e || e == 'H' || e == 'L') { out.println(F("gpio: edge is rising, falling, both or none")); return 1; }
    if (!hwEdge(pin, e)) { out.println(F("gpio: GPIO16 (D0) has no interrupts")); return 1; }
  } else if (c == F("count")) {
    if (!hwEdgeOf(pin)) { out.println(F("gpio: no edge counter on this pin (gpio edge <pin> rising|falling|both)")); return 1; }
    out.println(hwCount(pin, 0));
    if (hasFlag(argc, argv, "-r")) hwCountReset(pin);
  } else if (c == F("wait") && argc > 3) {
    // a job step waits without blocking (lc_job.cpp); this runs inside $(...) or a pipe
    char e = edgeArg(argv[3]);
    if (!e || e == 'N') { out.println(F("gpio: wait for rising, falling, both, high or low")); return 1; }
    uint32_t ms = argc > 4 ? (uint32_t)(argv[4].toFloat() * 1000) : 10000;
    return hwWaitSync(pin, e, ms > 10000 ? 10000 : ms);
  } else if (c == F("pulse") && argc > 3) {
    uint32_t ms = argc > 4 ? argv[4].toInt() : 1000;
    long us = hwPulse(pin, argv[3].toInt(), (ms > 3000 ? 3000 : ms) * 1000);
    if (us < 0) { out.println(F("timeout")); return 1; }
    out.println(us);
  } else if ((c == F("shiftout") && argc > 4) || (c == F("shiftin") && argc > 3)) {
    bool in = c == F("shiftin");
    int clk = pinArg(out, "gpio", argv[3]);
    if (clk < 0) return 1;
    int k = in ? 4 : 5;
    int bits = argc > k && isdigit(argv[k][0]) ? constrain(argv[k].toInt(), 1, 32) : 8;
    bool lsb = argv[argc - 1] == F("lsb");
    uint32_t v = hwShift(pin, clk, in ? 0 : strtoul(argv[4].c_str(), nullptr, 0), bits, lsb, in);
    if (in) out.println(v);
  } else { out.println(F("gpio: bad arguments (gpio help)")); return 1; }
  return 0;
}

int cmd_adc(ARGS) {
  int v = analogRead(A0);
  if (hasFlag(argc, argv, "-v")) out.printf_P(PSTR("%d (%.2f V on a NodeMCU A0 pin)\n"), v, v * 3.2f / 1023);
  else out.println(v);
  return 0;
}

int cmd_led(ARGS) {
  pinMode(LED_BUILTIN, OUTPUT);
  if (argc < 2) { out.println(F("usage: led on|off|toggle|blink [n]")); return 1; }
  if (argv[1] == F("on")) digitalWrite(LED_BUILTIN, LOW);  // built-in LED is active low
  else if (argv[1] == F("off")) digitalWrite(LED_BUILTIN, HIGH);
  else if (argv[1] == F("toggle")) digitalWrite(LED_BUILTIN, !digitalRead(LED_BUILTIN));
  else if (argv[1] == F("blink")) {  // as a job step it blinks n times (lc_job.cpp); here, inside $(...) or a pipe, once
    digitalWrite(LED_BUILTIN, LOW);
    delay(100);
    digitalWrite(LED_BUILTIN, HIGH);
  } else { out.println(F("usage: led on|off|toggle|blink [n]")); return 1; }
  return 0;
}

int cmd_tone(ARGS) {
  if (argc < 3) { out.println(F("usage: tone <pin> <Hz> [ms]   |   tone <pin> off")); return 1; }
  int pin = pinArg(out, "tone", argv[1]);
  if (pin < 0) return 1;
  hwTone(pin, argv[2] == F("off") ? 0 : argv[2].toInt(), argc > 3 ? argv[3].toInt() : 0);
  return 0;
}

int cmd_servo(ARGS) {
  if (argc < 3) { out.println(F("usage: servo <pin> <0-180>   |   servo <pin> off   (up to 4 servos)")); return 1; }
  int pin = pinArg(out, "servo", argv[1]);
  if (pin < 0) return 1;
  if (!hwServo(pin, argv[2] == F("off") ? -1 : argv[2].toInt())) { out.println(F("servo: 4 servos already in use")); return 1; }
  return 0;
}

// Linux i2c-tools style: i2cdetect [-y] [bus], i2cget [-y] [bus] ADDR [REG [b|w]], i2cset [-y] [bus] ADDR REG VALUE...
static int i2cArgs(int argc, String* argv, int need, String* a) {
  int n = 0;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == F("-y") || argv[i] == F("-f")) continue;
    if (n < 8) a[n++] = argv[i];
  }
  // a leading bus number ("1" in i2cget -y 1 0x48): there is only one bus
  if (n > need && n > 0 && a[0].length() == 1 && isdigit(a[0][0])) { for (int i = 1; i < n; i++) a[i - 1] = a[i]; n--; }
  return n;
}
static long num(const String& s) { return strtol(s.c_str(), nullptr, 0); }

int cmd_i2cdetect(ARGS) {
  uint8_t f[112];
  int n = hwI2cScan(f, sizeof f);
  out.println(F("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f"));
  for (int row = 0; row < 8; row++) {
    out.printf_P(PSTR("%02x:"), row * 16);
    for (int c = 0; c < 16; c++) {
      int a = row * 16 + c;
      bool hit = false;
      for (int i = 0; i < n; i++) hit |= f[i] == a;
      if (a < 3 || a > 0x77) out.print(F("   "));
      else if (hit) out.printf_P(PSTR(" %02x"), a);
      else out.print(F(" --"));
    }
    out.println();
  }
  return 0;
}

int cmd_i2cget(ARGS) {
  String a[8];
  int n = i2cArgs(argc, argv, 3, a);
  if (n < 1) { out.println(F("usage: i2cget [-y] [bus] <addr> [reg [b|w]]")); return 1; }
  bool word = n > 2 && a[2] == F("w");
  uint8_t b[2];
  int got = hwI2cRead(num(a[0]), n > 1 ? num(a[1]) : -1, b, word ? 2 : 1);
  if (got < (word ? 2 : 1)) { out.println(F("Error: Read failed")); return 1; }
  if (word) out.printf_P(PSTR("0x%04x\n"), b[0] | b[1] << 8);
  else out.printf_P(PSTR("0x%02x\n"), b[0]);
  return 0;
}

int cmd_i2cset(ARGS) {
  String a[8];
  int n = i2cArgs(argc, argv, 3, a);
  if (n < 3) { out.println(F("usage: i2cset [-y] [bus] <addr> <reg> <value> [value...]")); return 1; }
  uint8_t b[8];
  for (int i = 1; i < n; i++) b[i - 1] = num(a[i]);
  if (!hwI2cWrite(num(a[0]), b, n - 1)) { out.println(F("Error: Write failed")); return 1; }
  return 0;
}

#if LC_WITH_SENSORS
static bool parseColor(String t, uint8_t* grb) {
  // r,g,b or #rrggbb
  uint32_t v;
  if (t.startsWith("#") && t.length() == 7) v = strtoul(t.c_str() + 1, nullptr, 16);
  else {
    int a = t.indexOf(','), b = t.indexOf(',', a + 1);
    if (a < 0 || b < 0) return false;
    v = constrain(t.toInt(), 0, 255) << 16 | constrain(t.substring(a + 1).toInt(), 0, 255) << 8 | constrain(t.substring(b + 1).toInt(), 0, 255);
  }
  grb[0] = v >> 8; grb[1] = v >> 16; grb[2] = v;
  return true;
}

int cmd_neopixel(ARGS) {
  if (argc < 3) {
    out.println(F("usage: neopixel <pin> <r,g,b|#rrggbb|off>...   one color per LED\n"
                  "       neopixel <pin> -n <count> <color>        the same color on count LEDs\n"
                  "WS2812/SK6812 strips on GPIO 0-15 (5 V strips: a level shifter helps)"));
    return 1;
  }
  int pin = pinArg(out, "neopixel", argv[1]);
  if (pin < 0) return 1;
  int fill = 0, first = 2;
  if (argv[2] == F("-n") && argc > 4) { fill = constrain(argv[3].toInt(), 1, 256); first = 4; }
  int n = fill ? fill : argc - first;
  uint8_t* buf = (uint8_t*)malloc(n * 3);
  if (!buf) { out.println(F("neopixel: out of memory")); return 1; }
  for (int i = 0; i < n; i++) {
    const String& t = argv[fill ? first : first + i];
    if (t == F("off")) memset(buf + i * 3, 0, 3);
    else if (!parseColor(t, buf + i * 3)) { free(buf); out.print(F("neopixel: bad color ")); out.println(t); return 1; }
  }
  bool ok = hwNeopixel(pin, buf, n);
  free(buf);
  if (!ok) { out.println(F("neopixel: use GPIO 0-15 and 1-256 LEDs")); return 1; }
  return 0;
}

int cmd_dht(ARGS) {
  if (argc < 2) { out.println(F("usage: dht <pin> [11|22]   DHT11 or DHT22/AM2302 (default 22)")); return 1; }
  int pin = pinArg(out, "dht", argv[1]);
  if (pin < 0) return 1;
  float t, h;
  int r = hwDht(pin, argc > 2 && argv[2] == F("11") ? 11 : 22, &t, &h);
  if (r == -2) { out.println(F("dht: checksum error, try again")); return 1; }
  if (r < 0) { out.println(F("dht: no answer (check wiring, a 10k pull-up and the type)")); return 1; }
  out.printf_P(PSTR("temperature %.1f C  humidity %.1f %%\n"), t, h);
  return 0;
}

int cmd_ds18b20(ARGS) {
  if (argc < 2) { out.println(F("usage: ds18b20 <pin>   every DS18B20/DS18S20 on that 1-Wire pin (4.7k pull-up)")); return 1; }
  int pin = pinArg(out, "ds18b20", argv[1]);
  if (pin < 0) return 1;
  uint8_t rom[8][8];
  float t[8];
  int n = hwDs18b20(pin, rom, t, 8);
  if (n < 0) { out.println(F("ds18b20: no sensor found (check wiring and the 4.7k pull-up)")); return 1; }
  for (int i = 0; i < n; i++) {
    // Linux w1 style name: family-serial
    out.printf_P(PSTR("%02x-%02x%02x%02x%02x%02x%02x  "), rom[i][0], rom[i][6], rom[i][5], rom[i][4], rom[i][3], rom[i][2], rom[i][1]);
    if (isnan(t[i])) out.println(F("CRC error"));
    else out.printf_P(PSTR("%.2f C\n"), t[i]);
  }
  return 0;
}

#endif

int cmd_spi(ARGS) {
  int cs = 15, mode = 0;
  uint32_t hz = 1000000;
  uint8_t buf[64];
  int n = 0;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == F("-c") && i + 1 < argc) { cs = argv[i + 1] == F("none") ? -1 : hwPin(argv[i + 1]); i++; if (cs < -1) cs = -1; }
    else if (argv[i] == F("-f") && i + 1 < argc) hz = strtoul(argv[++i].c_str(), nullptr, 0);
    else if (argv[i] == F("-m") && i + 1 < argc) mode = argv[++i].toInt() & 3;
    else if (n < 64) buf[n++] = strtoul(argv[i].c_str(), nullptr, 0);
  }
  if (!n) {
    out.println(F("usage: spi [-c CS|none] [-f HZ] [-m 0-3] BYTE...   prints the bytes read back\n"
                  "HSPI pins: SCK 14 (D5), MISO 12 (D6), MOSI 13 (D7), CS 15 (D8) by default"));
    return 1;
  }
  if (!hwSpi(buf, n, hz, mode, cs)) { out.println(F("spi: not in this build")); return 1; }
  for (int i = 0; i < n; i++) out.printf_P(PSTR("%02x%c"), buf[i], i + 1 < n ? ' ' : '\n');
  return 0;
}

int cmd_rtcmem(ARGS) {
  if (argc < 3) {
    out.println(F("usage: rtcmem read <slot> [count]  |  rtcmem write <slot> <value>...\n"
                  "64 slots (0-63) of 32 bits that survive reset and deep sleep, not power off"));
    return 1;
  }
  int slot = argv[2].toInt();
  if (argv[1] == F("write")) {
    uint32_t v[64];
    int n = 0;
    for (int i = 3; i < argc && n < 64; i++) v[n++] = strtoul(argv[i].c_str(), nullptr, 0);
    if (!n || !hwRtcMem(slot, v, n, true)) { out.println(F("rtcmem: slots are 0-63")); return 1; }
    return 0;
  }
  int n = argc > 3 ? argv[3].toInt() : 1;
  uint32_t v[64];
  if (!hwRtcMem(slot, v, n, false)) { out.println(F("rtcmem: slots are 0-63")); return 1; }
  for (int i = 0; i < n; i++) out.printf_P(PSTR("%2d: %u (0x%08x)\n"), slot + i, (unsigned)v[i], (unsigned)v[i]);
  return 0;
}

int cmd_deepsleep(ARGS) {
  if (argc < 2) {
    out.println(F("usage: deepsleep <seconds>   (0 = until reset)\n"
                  "to wake up by itself, GPIO16 (D0) must be wired to RST; the board then boots again"));
    return 1;
  }
  if (!needRoot(s, out, "deepsleep")) return 1;
  float sec = argv[1].toFloat();
  out.printf_P(PSTR("deep sleep for %.1f s (wire D0 to RST to wake up)...\n"), sec);
  out.flush();
  delay(100);
  hwDeepSleep((uint32_t)(sec * 1000));
  return 0;
}
