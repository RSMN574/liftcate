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
