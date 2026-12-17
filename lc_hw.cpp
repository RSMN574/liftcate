// lc_hw.cpp : GPIO, PWM, tone, servo and I2C helpers plus the gpio, tone, servo, i2c* commands
#include "lc_hw.h"
#include "lc_cmds.h"
#if LC_WITH_I2C && !defined(HOST_MOCK)
#include <Wire.h>
#endif
#if LC_WITH_SERVO && !defined(HOST_MOCK)
#include <Servo.h>
#endif

static char modes[17];  // what liftcate last set each pin to (0 = untouched)
static const uint8_t DPIN[] PROGMEM = {16, 5, 4, 0, 2, 14, 12, 13, 15};  // NodeMCU D0..D8

bool hwPinOk(int pin) { return pin >= 0 && pin <= 16 && (pin < 6 || pin > 11); }

int hwPin(const String& s0) {
  String s = s0;
  s.toUpperCase();
  int p = -1;
  if (s == F("LED")) p = LED_BUILTIN;
  else if (s.length() == 2 && s[0] == 'D' && isdigit(s[1]) && s[1] <= '8') p = pgm_read_byte(DPIN + s[1] - '0');
  else {
    if (s.startsWith(F("GPIO"))) s.remove(0, 4);
    if (s.length() && isdigit(s[0])) p = s.toInt();
  }
  return hwPinOk(p) ? p : -1;
}

void hwMode(int pin, char m) {
  pinMode(pin, m == 'O' ? OUTPUT : m == 'U' ? INPUT_PULLUP : m == 'D' ? OUTPUT_OPEN_DRAIN : INPUT);
  modes[pin] = m;
}
void hwWrite(int pin, int v) {
  if (modes[pin] != 'O' && modes[pin] != 'D') hwMode(pin, 'O');
  digitalWrite(pin, v ? HIGH : LOW);
}
int hwToggle(int pin) {
  int v = !digitalRead(pin);
  hwWrite(pin, v);
  return v;
}
void hwPwm(int pin, int duty, int freq) {
#ifndef HOST_MOCK
  if (freq > 0) analogWriteFreq(constrain(freq, 100, 40000));
#endif
  pinMode(pin, OUTPUT);
  analogWrite(pin, constrain(duty, 0, 1023));
  modes[pin] = 'P';
}
void hwTone(int pin, int freq, uint32_t ms) {
#ifndef HOST_MOCK
  if (freq <= 0) noTone(pin);
  else tone(pin, (unsigned)freq, ms);
#endif
  modes[pin] = freq > 0 ? 'T' : 'O';
}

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
    modes[pin] = 'O';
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
  modes[pin] = angle < 0 ? 'O' : 'S';
  return true;
}

void hwReadAll(Print& out) {
  out.println(F(" GPIO  NodeMCU  mode     level"));
  for (int pin = 0; pin <= 16; pin++) {
    if (!hwPinOk(pin)) continue;
    int d = -1;
    for (int i = 0; i < 9; i++) if (pgm_read_byte(DPIN + i) == pin) d = i;
    char dn[4] = "  ";
    if (d >= 0) { dn[0] = 'D'; dn[1] = '0' + d; }
    PGM_P m;
    switch (modes[pin]) {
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
    out.printf_P(PSTR("%5d  %-7s  %-9s%d%s\n"), pin, dn, mb, digitalRead(pin),
                 pin == LED_BUILTIN ? " (LED, on when 0)" : pin == 0 ? " (FLASH button)" : pin == 15 ? " (boot: keep low)"
                 : pin == 1 ? " (TX)" : pin == 3 ? " (RX)" : "");
  }
  out.println(F("    A0  A0       adc      ") + String(analogRead(A0)));
}

// ---------------- I2C
#if LC_WITH_I2C && !defined(HOST_MOCK)
static bool i2cUp = false;
static void i2cBegin() {
  if (i2cUp) return;
  int sda = 4, scl = 5;
  String c = fsReadFile(F("/etc/i2c.conf"));
  int i = c.indexOf(F("sda="));
  if (i >= 0) { int p = hwPin(c.substring(i + 4, c.indexOf('\n', i) < 0 ? c.length() : c.indexOf('\n', i))); if (p >= 0) sda = p; }
  i = c.indexOf(F("scl="));
  if (i >= 0) { int p = hwPin(c.substring(i + 4, c.indexOf('\n', i) < 0 ? c.length() : c.indexOf('\n', i))); if (p >= 0) scl = p; }
  Wire.begin(sda, scl);
  Wire.setClockStretchLimit(1500);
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

int cmd_gpio(ARGS) {
  if (argc < 2 || argv[1] == F("readall")) { hwReadAll(out); return 0; }
  const String& c = argv[1];
  if (argc < 3 || c == F("help")) {
    out.println(F("usage: gpio [readall]                  all pins and their levels\n"
                  "       gpio mode <pin> in|out|pullup|opendrain\n"
                  "       gpio write <pin> 0|1  |  gpio toggle <pin>  |  gpio read <pin>\n"
                  "       gpio pwm <pin> <0-1023> [freq Hz]\n"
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
  else { out.println(F("gpio: bad arguments (gpio help)")); return 1; }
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
