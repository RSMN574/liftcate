// lc_dev.cpp : displays, IR remotes, stepper motors, rotary encoders, ESP32 touch and BLE
#include "lc_dev.h"
#include "lc_hw.h"
#include "lc_hwport.h"
#ifdef HOST_MOCK
static inline void portWrite(int p, bool v) { digitalWrite(p, v); }
static inline bool portIn(int p) { return digitalRead(p); }
#elif defined(LC_ESP8266)
static inline void IRAM_ATTR portWrite(int p, bool v) { if (p == 16) digitalWrite(p, v); else if (v) portHigh(p); else portLow(p); }
#else
static inline void IRAM_ATTR portWrite(int p, bool v) { if (v) portHigh(p); else portLow(p); }
#endif
#if LC_WITH_DISPLAY && LC_WITH_SPI && !defined(HOST_MOCK)
#include <SPI.h>
#endif
#if defined(LC_ESP32) && !defined(CONFIG_FREERTOS_UNICORE)
#define LC_DUAL_CORE 1
#endif
#if defined(LC_ESP32)
#include <soc/soc_caps.h>
#endif

// ================================================================ display
#if LC_WITH_DISPLAY
// 5x7 font, ASCII 32-126, one byte per column (bit 0 = top row)
static const uint8_t FONT5[] PROGMEM = {
  0x00,0x00,0x00,0x00,0x00, 0x00,0x00,0x5F,0x00,0x00, 0x00,0x07,0x00,0x07,0x00, 0x14,0x7F,0x14,0x7F,0x14,
  0x24,0x2A,0x7F,0x2A,0x12, 0x23,0x13,0x08,0x64,0x62, 0x36,0x49,0x55,0x22,0x50, 0x00,0x05,0x03,0x00,0x00,
  0x00,0x1C,0x22,0x41,0x00, 0x00,0x41,0x22,0x1C,0x00, 0x08,0x2A,0x1C,0x2A,0x08, 0x08,0x08,0x3E,0x08,0x08,
  0x00,0x50,0x30,0x00,0x00, 0x08,0x08,0x08,0x08,0x08, 0x00,0x60,0x60,0x00,0x00, 0x20,0x10,0x08,0x04,0x02,
  0x3E,0x51,0x49,0x45,0x3E, 0x00,0x42,0x7F,0x40,0x00, 0x42,0x61,0x51,0x49,0x46, 0x21,0x41,0x45,0x4B,0x31,
  0x18,0x14,0x12,0x7F,0x10, 0x27,0x45,0x45,0x45,0x39, 0x3C,0x4A,0x49,0x49,0x30, 0x01,0x71,0x09,0x05,0x03,
  0x36,0x49,0x49,0x49,0x36, 0x06,0x49,0x49,0x29,0x1E, 0x00,0x36,0x36,0x00,0x00, 0x00,0x56,0x36,0x00,0x00,
  0x08,0x14,0x22,0x41,0x00, 0x14,0x14,0x14,0x14,0x14, 0x00,0x41,0x22,0x14,0x08, 0x02,0x01,0x51,0x09,0x06,
  0x32,0x49,0x79,0x41,0x3E, 0x7E,0x11,0x11,0x11,0x7E, 0x7F,0x49,0x49,0x49,0x36, 0x3E,0x41,0x41,0x41,0x22,
  0x7F,0x41,0x41,0x22,0x1C, 0x7F,0x49,0x49,0x49,0x41, 0x7F,0x09,0x09,0x01,0x01, 0x3E,0x41,0x41,0x51,0x32,
  0x7F,0x08,0x08,0x08,0x7F, 0x00,0x41,0x7F,0x41,0x00, 0x20,0x40,0x41,0x3F,0x01, 0x7F,0x08,0x14,0x22,0x41,
  0x7F,0x40,0x40,0x40,0x40, 0x7F,0x02,0x04,0x02,0x7F, 0x7F,0x04,0x08,0x10,0x7F, 0x3E,0x41,0x41,0x41,0x3E,
  0x7F,0x09,0x09,0x09,0x06, 0x3E,0x41,0x51,0x21,0x5E, 0x7F,0x09,0x19,0x29,0x46, 0x46,0x49,0x49,0x49,0x31,
  0x01,0x01,0x7F,0x01,0x01, 0x3F,0x40,0x40,0x40,0x3F, 0x1F,0x20,0x40,0x20,0x1F, 0x7F,0x20,0x18,0x20,0x7F,
  0x63,0x14,0x08,0x14,0x63, 0x03,0x04,0x78,0x04,0x03, 0x61,0x51,0x49,0x45,0x43, 0x00,0x7F,0x41,0x41,0x00,
  0x02,0x04,0x08,0x10,0x20, 0x00,0x41,0x41,0x7F,0x00, 0x04,0x02,0x01,0x02,0x04, 0x40,0x40,0x40,0x40,0x40,
  0x00,0x01,0x02,0x04,0x00, 0x20,0x54,0x54,0x54,0x78, 0x7F,0x48,0x44,0x44,0x38, 0x38,0x44,0x44,0x44,0x20,
  0x38,0x44,0x44,0x48,0x7F, 0x38,0x54,0x54,0x54,0x18, 0x08,0x7E,0x09,0x01,0x02, 0x08,0x54,0x54,0x54,0x3C,
  0x7F,0x08,0x04,0x04,0x78, 0x00,0x44,0x7D,0x40,0x00, 0x20,0x40,0x44,0x3D,0x00, 0x7F,0x10,0x28,0x44,0x00,
  0x00,0x41,0x7F,0x40,0x00, 0x7C,0x04,0x18,0x04,0x78, 0x7C,0x08,0x04,0x04,0x78, 0x38,0x44,0x44,0x44,0x38,
  0x7C,0x14,0x14,0x14,0x08, 0x08,0x14,0x14,0x18,0x7C, 0x7C,0x08,0x04,0x04,0x08, 0x48,0x54,0x54,0x54,0x20,
  0x04,0x3F,0x44,0x40,0x20, 0x3C,0x40,0x40,0x20,0x7C, 0x1C,0x20,0x40,0x20,0x1C, 0x3C,0x40,0x30,0x40,0x3C,
  0x44,0x28,0x10,0x28,0x44, 0x0C,0x50,0x50,0x50,0x3C, 0x44,0x64,0x54,0x4C,0x44, 0x00,0x08,0x36,0x41,0x00,
  0x00,0x00,0x7F,0x00,0x00, 0x00,0x41,0x36,0x08,0x00, 0x02,0x01,0x02,0x04,0x02,
};

enum { D_NONE, D_SSD1306, D_SH1106, D_ST7789 };
static uint8_t dType = D_NONE, dAddr = 0x3C;
static int dW = 0, dH = 0, dCs = -1, dDc = -1, dXo = 0, dYo = 0, conY = 0;
static uint8_t* fb = nullptr;   // OLED frame buffer, 1 bit per pixel, pages of 8 rows

bool dispReady() { return dType != D_NONE; }
bool dispColor() { return dType == D_ST7789; }
int dispWidth() { return dW; }
int dispHeight() { return dH; }
uint32_t dispRgb(int r, int g, int b) {
  if (!dispColor()) return (r | g | b) ? 1 : 0;
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
bool dispParseColor(const String& s, uint32_t& c) {
  static const char names[] PROGMEM = "black white red green blue yellow cyan magenta orange gray ";
  static const uint32_t rgb[] PROGMEM = {0, 0xFFFFFF, 0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0x00FFFF, 0xFF00FF, 0xFF8000, 0x808080};
  uint32_t v;
  if (s.startsWith("#") && s.length() == 7) v = strtoul(s.c_str() + 1, nullptr, 16);
  else if (s.length() && isdigit((uint8_t)s[0])) { c = strtoul(s.c_str(), nullptr, 0); if (!dispColor()) c = c ? 1 : 0; return true; }
  else {
    String n = s + ' ';
    int i = String(FPSTR(names)).indexOf(n), k = 0;
    if (i < 0 || (i && names[i - 1] != ' ')) return false;
    for (int j = 0; j < i; j++) if (pgm_read_byte(&names[j]) == ' ') k++;
    v = pgm_read_dword(&rgb[k]);
  }
  c = dispRgb(v >> 16, (v >> 8) & 255, v & 255);
  return true;
}

// ---- OLED over I2C
static bool oledCmds(const uint8_t* c, int n) {
#ifdef HOST_MOCK
  (void)c; (void)n;
  return true;
#else
  uint8_t b[17];
  b[0] = 0x00;   // control byte: commands follow
  while (n > 0) {
    int k = n > 16 ? 16 : n;
    memcpy(b + 1, c, k);
    if (!hwI2cWrite(dAddr, b, k + 1)) return false;
    c += k; n -= k;
  }
  return true;
#endif
}
static void oledData(const uint8_t* d, int n) {
#ifdef HOST_MOCK
  (void)d; (void)n;
#else
  uint8_t b[17];
  b[0] = 0x40;   // control byte: display data
  while (n > 0) {
    int k = n > 16 ? 16 : n;
    memcpy(b + 1, d, k);
    hwI2cWrite(dAddr, b, k + 1);
    d += k; n -= k;
  }
#endif
}

// ---- ST7789 over SPI (DC low = command)
#if LC_WITH_SPI && !defined(HOST_MOCK)
static void lcdBegin() {
  SPI.beginTransaction(SPISettings(40000000, MSBFIRST, SPI_MODE3));
  if (dCs >= 0) digitalWrite(dCs, LOW);
}
static void lcdEnd() {
  if (dCs >= 0) digitalWrite(dCs, HIGH);
  SPI.endTransaction();
}
static void lcdCmd(uint8_t c, const uint8_t* d = nullptr, int n = 0) {
  lcdBegin();
  digitalWrite(dDc, LOW);
  SPI.transfer(c);
  digitalWrite(dDc, HIGH);
  for (int i = 0; i < n; i++) SPI.transfer(d[i]);
  lcdEnd();
}
static void lcdWindow(int x, int y, int w, int h) {
  uint16_t x0 = x + dXo, x1 = x + w - 1 + dXo, y0 = y + dYo, y1 = y + h - 1 + dYo;
  uint8_t a[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  uint8_t b[4] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
  lcdCmd(0x2A, a, 4);
  lcdCmd(0x2B, b, 4);
}
static void spiOut(const uint8_t* b, size_t n) {
#if defined(LC_RP2040)
  SPI.transfer(b, nullptr, n);
#else
  SPI.writeBytes(b, n);
#endif
}

// fill a window with one colour, or with pixels from buf (RGB565, big endian)
static void lcdPush(int x, int y, int w, int h, uint16_t c, const uint8_t* buf = nullptr) {
  lcdWindow(x, y, w, h);
  lcdBegin();
  digitalWrite(dDc, LOW);
  SPI.transfer(0x2C);
  digitalWrite(dDc, HIGH);
  uint32_t n = (uint32_t)w * h;
  if (buf) spiOut(buf, n * 2);
  else {
    uint8_t line[64];
    for (int i = 0; i < 64; i += 2) { line[i] = c >> 8; line[i + 1] = c; }
    while (n) {
      uint32_t k = n > 32 ? 32 : n;
      spiOut(line, k * 2);
      n -= k;
    }
  }
  lcdEnd();
}
#endif

bool dispInit(const String& type, int a, int b, int c, int w, int h, String& err) {
  free(fb);
  fb = nullptr;
  dType = D_NONE;
  conY = 0;
  if (type == F("ssd1306") || type == F("sh1106")) {
    dAddr = a > 0 ? a : 0x3C;
    dW = 128; dH = w == 32 || h == 32 || b == 32 ? 32 : 64;
    fb = (uint8_t*)calloc(dW * dH / 8, 1);
    if (!fb) { err = F("out of memory"); return false; }
    bool sh = type == F("sh1106");
    const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, (uint8_t)(dH - 1), 0xD3, 0x00, 0x40, 0x8D, 0x14, 0x20, 0x00,
                            0xA1, 0xC8, 0xDA, (uint8_t)(dH == 64 ? 0x12 : 0x02), 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40,
                            0xA4, 0xA6, 0xAF};
    if (!oledCmds(init, sizeof init)) { free(fb); fb = nullptr; err = F("no display answers at that I2C address (i2cdetect lists them)"); return false; }
    dType = sh ? D_SH1106 : D_SSD1306;
    dispShow();
    return true;
  }
  if (type == F("st7789")) {
#if LC_WITH_SPI && !defined(HOST_MOCK)
    if (a < 0 || b < 0) { err = F("st7789 needs CS DC [RST] [W H]"); return false; }
    dCs = a; dDc = b;
    dW = w > 0 ? w : 240; dH = h > 0 ? h : 240;
    dXo = dW == 135 ? 52 : dW == 172 ? 34 : 0;
    dYo = dW == 135 ? 40 : 0;
    pinMode(dCs, OUTPUT); digitalWrite(dCs, HIGH);
    pinMode(dDc, OUTPUT);
    SPI.begin();
    if (c >= 0) { pinMode(c, OUTPUT); digitalWrite(c, LOW); delay(20); digitalWrite(c, HIGH); delay(120); }
    lcdCmd(0x01); delay(150);                 // software reset
    lcdCmd(0x11); delay(120);                 // out of sleep
    uint8_t v = 0x55; lcdCmd(0x3A, &v, 1);    // 16 bits per pixel
    v = 0x00; lcdCmd(0x36, &v, 1);            // memory order
    lcdCmd(0x21);                             // inverted colours: what most ST7789 modules need
    lcdCmd(0x13);
    lcdCmd(0x29); delay(20);                  // display on
    dType = D_ST7789;
    dispFill(0);
    return true;
#else
    (void)c;
    err = F("the colour LCD needs SPI, which is not in this build");
    return false;
#endif
  }
  err = F("unknown display (ssd1306, sh1106 or st7789)");
  return false;
}

void dispPixel(int x, int y, uint32_t c) {
  if (x < 0 || y < 0 || x >= dW || y >= dH) return;
  if (fb) {
    uint8_t& b = fb[(y >> 3) * dW + x];
    if (c) b |= 1 << (y & 7); else b &= ~(1 << (y & 7));
  }
#if LC_WITH_SPI && !defined(HOST_MOCK)
  else if (dType == D_ST7789) lcdPush(x, y, 1, 1, c);
#endif
}
void dispRect(int x, int y, int w, int h, uint32_t c, bool fill) {
  if (!fill) {
    dispRect(x, y, w, 1, c, true); dispRect(x, y + h - 1, w, 1, c, true);
    dispRect(x, y, 1, h, c, true); dispRect(x + w - 1, y, 1, h, c, true);
    return;
  }
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > dW) w = dW - x;
  if (y + h > dH) h = dH - y;
  if (w <= 0 || h <= 0) return;
#if LC_WITH_SPI && !defined(HOST_MOCK)
  if (dType == D_ST7789) { lcdPush(x, y, w, h, c); return; }
#endif
  for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) dispPixel(i, j, c);
}
void dispFill(uint32_t c) {
  if (fb) memset(fb, c ? 0xFF : 0, dW * dH / 8);
  else dispRect(0, 0, dW, dH, c, true);
  conY = 0;
}
void dispLine(int x0, int y0, int x1, int y1, uint32_t c) {
  if (y0 == y1 && x1 >= x0) { dispRect(x0, y0, x1 - x0 + 1, 1, c, true); return; }
  if (x0 == x1 && y1 >= y0) { dispRect(x0, y0, 1, y1 - y0 + 1, c, true); return; }
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
  for (int guard = 0; guard < 4096; guard++) {
    dispPixel(x0, y0, c);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * e;
    if (e2 >= dy) { e += dy; x0 += sx; }
    if (e2 <= dx) { e += dx; y0 += sy; }
  }
}

// one character cell is 6x8 pixels (times size); characters outside ASCII show as '?'
void dispText(int x, int y, const String& s, int size, uint32_t fg, int32_t bg) {
  if (size < 1) size = 1;
  if (size > 8) size = 8;
  for (unsigned i = 0; i < s.length(); i++) {
    uint8_t ch = s[i];
    if (ch >= 0x80) { while (i + 1 < s.length() && (s[i + 1] & 0xC0) == 0x80) i++; ch = '?'; }
    if (ch < 32 || ch > 126) ch = '?';
    if (x >= dW) break;
#if LC_WITH_SPI && !defined(HOST_MOCK)
    if (dType == D_ST7789) {   // draw the whole cell in one window
      int cw = 6 * size, chh = 8 * size;
      uint8_t* buf = (uint8_t*)malloc(cw * chh * 2);
      if (buf) {
        uint16_t b = bg < 0 ? 0 : bg;
        for (int r = 0; r < chh; r++)
          for (int col = 0; col < cw; col++) {
            int fc = col / size, fr = r / size;
            bool on = fc < 5 && ((pgm_read_byte(&FONT5[(ch - 32) * 5 + fc]) >> fr) & 1);
            uint16_t v = on ? fg : b;
            buf[(r * cw + col) * 2] = v >> 8;
            buf[(r * cw + col) * 2 + 1] = v;
          }
        int w = cw, h = chh;
        if (x + w > dW) w = dW - x;
        if (y + h <= dH && w == cw && x >= 0 && y >= 0) lcdPush(x, y, w, h, 0, buf);
        free(buf);
      }
      x += 6 * size;
      continue;
    }
#endif
    for (int col = 0; col < 6; col++) {
      uint8_t bits = col < 5 ? pgm_read_byte(&FONT5[(ch - 32) * 5 + col]) : 0;
      for (int r = 0; r < 8; r++) {
        bool on = (bits >> r) & 1;
        if (!on && bg < 0) continue;
        uint32_t v = on ? fg : (uint32_t)bg;
        if (size == 1) dispPixel(x + col, y + r, v);
        else dispRect(x + col * size, y + r * size, size, size, v, true);
      }
    }
    x += 6 * size;
  }
}

// console: each call prints lines under the last one; at the bottom the screen starts over
void dispPrint(const String& s) {
  if (!dispReady()) return;
  uint32_t fg = dispColor() ? 0xFFFF : 1;
  int cols = dW / 6;
  String rest = s;
  do {
    int nl = rest.indexOf('\n');
    String line = nl < 0 ? rest : rest.substring(0, nl);
    rest = nl < 0 ? String() : rest.substring(nl + 1);
    do {
      if (conY + 8 > dH) { dispFill(0); conY = 0; }
      String part = line.substring(0, cols);
      line = line.length() > (unsigned)cols ? line.substring(cols) : String();
      dispRect(0, conY, dW, 8, 0, true);
      dispText(0, conY, part, 1, fg, 0);
      conY += 8;
    } while (line.length());
  } while (rest.length());
}

void dispShow() {
  if (!fb) return;
  if (dType == D_SSD1306) {
    uint8_t c[] = {0x21, 0, (uint8_t)(dW - 1), 0x22, 0, (uint8_t)(dH / 8 - 1)};
    oledCmds(c, sizeof c);
    oledData(fb, dW * dH / 8);
  } else if (dType == D_SH1106) {
    for (int p = 0; p < dH / 8; p++) {
      uint8_t c[] = {(uint8_t)(0xB0 + p), 0x02, 0x10};   // the SH1106 has 132 columns: start at 2
      oledCmds(c, sizeof c);
      oledData(fb + p * dW, dW);
    }
  }
}
void dispPower(bool on) {
  if (fb) { uint8_t c = on ? 0xAF : 0xAE; oledCmds(&c, 1); }
#if LC_WITH_SPI && !defined(HOST_MOCK)
  else if (dType == D_ST7789) lcdCmd(on ? 0x29 : 0x28);
#endif
}
// the frame buffer as text, two pixels per character each way (for the serial console and tests)
bool dispDump(Print& out) {
  if (!fb) return false;
  for (int y = 0; y < dH; y += 2) {
    for (int x = 0; x < dW; x += 2) {
      bool on = false;
      for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) { int yy = y + j; on |= (fb[(yy >> 3) * dW + x + i] >> (yy & 7)) & 1; }
      out.write(on ? '#' : '.');
    }
    out.println();
  }
  return true;
}
#endif  // LC_WITH_DISPLAY

// ================================================================ IR, stepper, encoder
#if LC_WITH_IO2
// ---- IR receive: the interrupt stores the time between edges, devPoll() decodes a frame
#define IR_EDGES 72
static volatile uint16_t irDur[IR_EDGES];
static volatile uint8_t irN = 0;
static volatile uint32_t irLast = 0;
static int irPin = -1;
static bool irHave = false, irRep = false;
static uint16_t irAddr = 0;
static uint8_t irCmd = 0;

static void IRAM_ATTR irIsr() {
  uint32_t now = micros(), d = now - irLast;
  irLast = now;
  if (d > 8000 && d < 10000) irN = 0;           // the 9 ms leader starts a frame
  if (irN < IR_EDGES) irDur[irN++] = d > 65535 ? 65535 : d;
}
bool irListen(int pin) {
  if (!hwPinOk(pin)) return false;
  if (irPin == pin) return true;
#ifndef HOST_MOCK
  if (irPin >= 0) detachInterrupt(digitalPinToInterrupt(irPin));
  pinMode(pin, INPUT);
  attachInterrupt(digitalPinToInterrupt(pin), irIsr, CHANGE);
#endif
  irPin = pin;
  irN = 0;
  return true;
}
static inline bool near(uint16_t v, uint16_t want) { return v > want * 6 / 10 && v < want * 14 / 10; }
static void irDecode() {
  if (irN < 3 || micros() - irLast < 12000) return;   // wait until the frame has ended
  noInterrupts();
  uint16_t d[IR_EDGES];
  uint8_t n = irN;
  for (int i = 0; i < n; i++) d[i] = irDur[i];
  irN = 0;
  interrupts();
  // d[0]: the gap before the leader; d[1] 9 ms mark... d[2] 4.5 ms space (or 2.25 ms: repeat)
  int i = 0;
  while (i < n && !near(d[i], 9000)) i++;
  if (i + 1 >= n) return;
  if (near(d[i + 1], 2250)) { if (irAddr || irCmd) { irHave = true; irRep = true; } return; }
  if (!near(d[i + 1], 4500)) return;
  uint32_t v = 0;
  int bits = 0;
  for (int k = i + 2; k + 1 < n && bits < 32; k += 2, bits++) {
    if (!near(d[k], 560)) return;
    uint16_t sp = d[k + 1];
    if (near(sp, 1690)) v |= 1UL << bits;
    else if (!near(sp, 560)) return;
  }
  if (bits < 32) return;
  uint8_t a = v, na = v >> 8, c = v >> 16, nc = v >> 24;
  if ((uint8_t)~c != nc) return;
  irAddr = (uint8_t)~a == na ? a : (uint16_t)(v & 0xFFFF);   // NEC or extended NEC
  irCmd = c;
  irHave = true;
  irRep = false;
}
bool irRead(uint16_t& addr, uint8_t& cmd, bool& repeat) {
#if !defined(LC_DUAL_CORE)
  irDecode();
#endif
  if (!irHave) return false;
  irHave = false;
  addr = irAddr; cmd = irCmd; repeat = irRep;
  return true;
}

// ---- IR send: 38 kHz bursts made in software (about 70 ms, interrupts stay on)
static void irMark(int pin, uint32_t us) {
#ifndef HOST_MOCK
  uint32_t t0 = micros();
  while (micros() - t0 < us) {
    portWrite(pin, 1); delayMicroseconds(8);
    portWrite(pin, 0); delayMicroseconds(17);
  }
#else
  (void)pin; (void)us;
#endif
}
bool irSend(int pin, uint16_t addr, uint8_t cmd) {
  if (!hwPinOk(pin)) return false;
  hwMode(pin, 'O');
  hwWrite(pin, 0);
  uint32_t v = addr > 0xFF ? addr : (addr | (uint32_t)(uint8_t)~addr << 8);
  v |= (uint32_t)cmd << 16 | (uint32_t)(uint8_t)~cmd << 24;
  irMark(pin, 9000);
  delayMicroseconds(4500);
  for (int b = 0; b < 32; b++) {
    irMark(pin, 560);
    delayMicroseconds((v >> b) & 1 ? 1690 : 560);
  }
  irMark(pin, 560);
  hwWrite(pin, 0);
  return true;
}

// ---- stepper motors
struct Stepper {
  int8_t pins[4] = {-1, -1, -1, -1};
  uint8_t n = 0, phase = 0;
  int32_t left = 0, pos = 0;
  uint32_t us = 5000, next = 0;
};
static Stepper steppers[2];
static const uint8_t HALF[8] PROGMEM = {0b0001, 0b0011, 0b0010, 0b0110, 0b0100, 0b1100, 0b1000, 0b1001};

bool stepInit(int m, const int* pins, int n) {
  if (m < 0 || m > 1 || (n != 2 && n != 4)) return false;
  for (int i = 0; i < n; i++) if (!hwPinOk(pins[i])) return false;
  Stepper& s = steppers[m];
  s = Stepper();
  s.n = n;
  for (int i = 0; i < n; i++) { s.pins[i] = pins[i]; hwMode(pins[i], 'O'); hwWrite(pins[i], 0); }
  return true;
}
bool stepMove(int m, int32_t steps, int speed) {
  if (m < 0 || m > 1 || !steppers[m].n) return false;
  Stepper& s = steppers[m];
  if (speed < 1) speed = 1;
  if (speed > 2000) speed = 2000;
  s.us = 1000000UL / speed;
  s.left = steps;
  s.next = micros();
  return true;
}
int32_t stepLeft(int m) { return m >= 0 && m < 2 ? steppers[m].left : 0; }
int32_t stepPos(int m) { return m >= 0 && m < 2 ? steppers[m].pos : 0; }
void stepStop(int m, bool release) {
  if (m < 0 || m > 1) return;
  Stepper& s = steppers[m];
  s.left = 0;
  if (release && s.n == 4) for (int i = 0; i < 4; i++) hwWrite(s.pins[i], 0);
}
static void stepPoll() {
  for (auto& s : steppers) {
    if (!s.left || (int32_t)(micros() - s.next) < 0) continue;
    s.next += s.us;
    if ((int32_t)(micros() - s.next) > (int32_t)(s.us * 4)) s.next = micros();   // fell behind: no burst
    int dir = s.left > 0 ? 1 : -1;
    if (s.n == 4) {
      s.phase = (s.phase + (dir > 0 ? 1 : 7)) & 7;
      uint8_t b = pgm_read_byte(&HALF[s.phase]);
      for (int i = 0; i < 4; i++) portWrite(s.pins[i], (b >> i) & 1);
    } else {
      portWrite(s.pins[1], dir > 0);
      portWrite(s.pins[0], 1);
      delayMicroseconds(3);
      portWrite(s.pins[0], 0);
    }
    s.left -= dir;
    s.pos += dir;
  }
}

// ---- rotary encoders: quadrature decoding in the pin interrupts
struct Encoder { int8_t a = -1, b = -1; volatile uint8_t st = 0; volatile int32_t count = 0; };
static Encoder encs[2];
// in RAM: read inside the interrupt
static const int8_t QDEC[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
static void IRAM_ATTR encIsr(void* arg) {
  Encoder& e = encs[(intptr_t)arg];
  uint8_t s = (portIn(e.a) ? 2 : 0) | (portIn(e.b) ? 1 : 0);
  e.count += QDEC[(e.st << 2) | s];
  e.st = s;
}
bool encInit(int e, int a, int b) {
  if (e < 0 || e > 1 || !portEdgeOk(a) || !portEdgeOk(b)) return false;
  Encoder& x = encs[e];
  x.a = a; x.b = b; x.count = 0;
  hwMode(a, 'U'); hwMode(b, 'U');
  x.st = (portIn(a) ? 2 : 0) | (portIn(b) ? 1 : 0);
#ifndef HOST_MOCK
#ifdef LC_RP2040
  attachInterruptParam(a, encIsr, CHANGE, (void*)(intptr_t)e);
  attachInterruptParam(b, encIsr, CHANGE, (void*)(intptr_t)e);
#else
  attachInterruptArg(digitalPinToInterrupt(a), encIsr, (void*)(intptr_t)e, CHANGE);
  attachInterruptArg(digitalPinToInterrupt(b), encIsr, (void*)(intptr_t)e, CHANGE);
#endif
#endif
  return true;
}
int32_t encRead(int e) { return e >= 0 && e < 2 ? encs[e].count / 4 : 0; }   // 4 edges per detent
void encReset(int e) { if (e >= 0 && e < 2) encs[e].count = 0; }
int encFind(int a) { for (int i = 0; i < 2; i++) if (encs[i].a == a) return i; return -1; }
#endif  // LC_WITH_IO2

// ================================================================ ESP32 touch and BLE
int touchValue(int pin) {
#if defined(LC_ESP32) && defined(SOC_TOUCH_SENSOR_SUPPORTED)
  if (digitalPinToTouchChannel(pin) < 0) return -1;
  return touchRead(pin);
#else
  (void)pin;
  return -1;
#endif
}

#if LC_WITH_BLE
#include <BLEDevice.h>
#include <BLEScan.h>
bool bleScan(int sec, Print& out, String& err) {
  static bool up = false;
  if (!up) { BLEDevice::init(""); up = true; }
  BLEScan* s = BLEDevice::getScan();
  s->setActiveScan(true);
  s->setInterval(100);
  s->setWindow(99);
  BLEScanResults* r = s->start(sec, false);
  if (!r) { err = F("scan failed"); return false; }
  out.println(F("ADDRESS            RSSI  NAME"));
  for (int i = 0; i < r->getCount(); i++) {
    BLEAdvertisedDevice d = r->getDevice(i);
    out.printf("%-17s  %4d  %s\n", d.getAddress().toString().c_str(), d.getRSSI(), d.haveName() ? d.getName().c_str() : "");
  }
  out.printf("%d devices\n", r->getCount());
  s->clearResults();
  return true;
}
#else
bool bleScan(int, Print&, String& err) { err = F("Bluetooth is not in this build (ESP32, ESP32-S3 and ESP32-C3 only)"); return false; }
#endif

// ================================================================ background work
#if LC_WITH_IO2 && defined(LC_DUAL_CORE)
// on the dual-core ESP32 and ESP32-S3 the drivers run on core 0, next to WiFi, so a busy script
// on core 1 cannot make a stepper stutter or miss an IR frame
static void devTask(void*) {
  for (;;) {
    stepPoll();
    irDecode();
    bool busy = steppers[0].left || steppers[1].left;
    if (busy) delayMicroseconds(200); else vTaskDelay(2);
    if (busy) vTaskDelay(0);
  }
}
#endif
void devPoll() {
#if LC_WITH_IO2
#if defined(LC_DUAL_CORE)
  static bool started = false;
  if (!started) { started = true; xTaskCreatePinnedToCore(devTask, "lcdev", 2048, nullptr, 1, nullptr, 0); }
#else
  stepPoll();
#endif
#endif
}
const char* devCores() {
#if LC_WITH_IO2 && defined(LC_DUAL_CORE)
  return "core 0 (scripts and the shell run on core 1)";
#else
  return "the main loop";
#endif
}
