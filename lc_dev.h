// lc_dev.h : displays (SSD1306 / SH1106 OLED, ST7789 LCD), IR remotes (NEC), stepper motors,
// rotary encoders, ESP32 touch pins and BLE scan. Used by the shell commands, Python and Lua.
#pragma once
#include <Arduino.h>
#include "lc_config.h"

// ---------------- display
bool dispInit(const String& type, int a, int b, int c, int w, int h, String& err);
bool dispReady();
bool dispAuto();                           // set up the display named in /etc/display.conf
bool dispColor();                          // a colour LCD (colours are RGB565), else 1-bit OLED
int dispWidth();
int dispHeight();
void dispFill(uint32_t c);
void dispPixel(int x, int y, uint32_t c);
void dispLine(int x0, int y0, int x1, int y1, uint32_t c);
void dispRect(int x, int y, int w, int h, uint32_t c, bool fill);
void dispText(int x, int y, const String& s, int size, uint32_t fg, int32_t bg);   // bg < 0: clear
void dispPrint(const String& s);           // console style: line by line, scrolls
void dispShow();                           // send the frame buffer (OLED); the LCD draws at once
void dispPower(bool on);
bool dispDump(Print& out);                 // the OLED picture as # and . (serial console, tests)
uint32_t dispRgb(int r, int g, int b);     // RGB565 (or 1 for any colour on an OLED)
bool dispParseColor(const String& s, uint32_t& c);   // white red ... #rrggbb or a number

// ---------------- IR remotes (NEC protocol, 38 kHz)
bool irListen(int pin);                    // start decoding on a receiver (TSOP38238, VS1838B)
bool irRead(uint16_t& addr, uint8_t& cmd, bool& repeat);   // next code since the last read
bool irSend(int pin, uint16_t addr, uint8_t cmd);           // an IR LED (through a transistor)

// ---------------- stepper motors (2): 4 coils through a ULN2003 (28BYJ-48) or STEP/DIR drivers
bool stepInit(int m, const int* pins, int n);             // n = 4 (coils) or 2 (step, dir)
bool stepMove(int m, int32_t steps, int speed);           // steps per second; runs in the background
int32_t stepLeft(int m);
int32_t stepPos(int m);
void stepStop(int m, bool release);

// ---------------- rotary encoders (2)
bool encInit(int e, int a, int b);
int32_t encRead(int e);
void encReset(int e);
int encFind(int a);                        // which encoder uses pin a, -1 none

// ---------------- ESP32 touch pins and BLE
int touchValue(int pin);                   // -1: not a touch pin / not this chip
bool bleScan(int sec, Print& out, String& err);

void devPoll();                            // from the main loop: stepper steps, IR decoding
const char* devCores();                    // where the drivers run
