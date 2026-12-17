// lc_hw.h : GPIO, PWM, tone, servo and I2C helpers shared by the shell commands, Python and BASIC
#pragma once
#include <Arduino.h>
#include "lc_config.h"

int hwPin(const String& s);              // "4", "D2", "GPIO4", "LED" -> 4; -1 if not a usable pin
bool hwPinOk(int pin);                   // 0-5, 12-16 (6-11 are the flash)
void hwMode(int pin, char m);            // 'I' input, 'O' output, 'U' input pull-up, 'D' open drain
void hwWrite(int pin, int v);
int hwToggle(int pin);                   // returns the new level
void hwPwm(int pin, int duty, int freq); // duty 0-1023, freq 0 = keep (shared by all PWM pins)
void hwTone(int pin, int freq, uint32_t ms);  // freq 0 stops
bool hwServo(int pin, int angle);        // angle < 0 detaches; false if no free servo slot
void hwReadAll(Print& out);              // table of all pins
// I2C (pins from /etc/i2c.conf: sda=4 scl=5, the NodeMCU D2/D1 default)
int hwI2cScan(uint8_t* found, int max);
int hwI2cRead(uint8_t addr, int reg, uint8_t* buf, int n);  // reg < 0: no register write first
bool hwI2cWrite(uint8_t addr, const uint8_t* buf, int n);
// real pin direction from the GPIO_ENABLE registers (true = output)
bool hwIsOut(int pin);
// edge counters: an interrupt counts rising and falling edges (pins 0-15)
bool hwEdge(int pin, char e);            // 'R' rising, 'F' falling, 'B' both, 'N' none; false for pin 16
char hwEdgeOf(int pin);                  // what hwEdge set (0 = off)
uint32_t hwCount(int pin, char e);       // e 'R', 'F', 'B', or 0 for the configured edge
void hwCountReset(int pin);
long hwPulse(int pin, int level, uint32_t timeoutUs);   // pulse length in us, -1 on timeout
uint32_t hwShift(int data, int clk, uint32_t v, int bits, bool lsb, bool in);  // shift out v, or in when in
// sensors and LEDs (LC_WITH_SENSORS)
int hwDht(int pin, int type, float* t, float* h);       // 0 ok, -1 no answer, -2 bad checksum
int hwDs18b20(int pin, uint8_t (*rom)[8], float* temp, int max);  // sensors found, -1 none
bool hwNeopixel(int pin, const uint8_t* grb, int n);    // n LEDs, 3 bytes each in G,R,B order
bool hwSpi(uint8_t* buf, int n, uint32_t hz, int mode, int cs);  // full duplex, buf is replaced by what came in
// low level
bool hwRtcMem(int slot, uint32_t* v, int n, bool write);  // 64 user slots that survive deep sleep and reset
bool hwFlashRead(uint32_t addr, uint8_t* buf, int n);
void hwDeepSleep(uint32_t ms);
char edgeArg(const String& a);           // rising falling both none high low -> R F B N H L (0 = bad)
uint32_t hwWaitStart(int pin, char e);   // gpio wait: take the starting count
bool hwWaitDone(int pin, char e, uint32_t base);
int hwWaitSync(int pin, char e, uint32_t ms);  // 0 happened, 1 timeout
