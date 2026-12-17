// lc_mem.cpp : raw memory and register access (devmem, memdump, Python machine.mem8/16/32)
//
// These chips have no MMU, so reading a wrong address is a CPU exception (board reset).
// Only the REGIONS below are allowed. On the ESP8266:
//   0x3FF00000-0x3FF00FFF  DPORT registers          read / write (root)
//   0x60000000-0x60001FFF  peripheral registers     read / write (root): GPIO, UART, timers...
//   0x3FFE8000-0x3FFFFFFF  data RAM                 read / write (root)
//   0x40100000-0x40107FFF  instruction RAM          read
//   0x40200000-0x402FFFFF  flash (first MB, cached) read
// IRAM and flash only allow 32-bit loads, so 8/16-bit reads there load the word and pick bytes.
#include "lc_mem.h"

#ifdef HOST_MOCK
static uint8_t fakeMem[0x10000];  // the emulator has no real registers
static volatile uint8_t* at(uint32_t a) { return fakeMem + (a & 0xFFFC) + (a & 3); }
#endif

static bool inR(uint32_t a, int w, uint32_t lo, uint32_t hi) { return a >= lo && a + (w / 8) - 1 <= hi; }

// the address regions each chip allows: read/write first, then read-only
struct MemRegion { uint32_t lo, hi; bool rw; };
static const MemRegion REGIONS[] PROGMEM = {
#if defined(LC_ESP8266)
  {0x3FF00000, 0x3FF00FFF, true},  {0x60000000, 0x60001FFF, true}, {0x3FFE8000, 0x3FFFFFFF, true},
  {0x40100000, 0x40107FFF, false}, {0x40200000, 0x402FFFFF, false},
#elif defined(CONFIG_IDF_TARGET_ESP32)
  {0x3FF40000, 0x3FF7FFFF, true},  {0x3FFAE000, 0x3FFFFFFF, true},
  {0x40080000, 0x4009FFFF, false}, {0x3F400000, 0x3F7FFFFF, false},
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
  {0x3F400000, 0x3F4FFFFF, true},  {0x3FFB0000, 0x3FFFFFFF, true}, {0x3F000000, 0x3F3FFFFF, false},
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  {0x60000000, 0x600FFFFF, true},  {0x3FC88000, 0x3FCFFFFF, true}, {0x3C000000, 0x3DFFFFFF, false},
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
  {0x60000000, 0x600FFFFF, true},  {0x3FC80000, 0x3FCDFFFF, true}, {0x3C000000, 0x3C7FFFFF, false},
#elif defined(LC_RP2040) && defined(PICO_RP2350)
  {0x20000000, 0x20081FFF, true},  {0xD0000000, 0xD00001FF, true}, {0x40000000, 0x400FFFFF, true},
  {0x10000000, 0x103FFFFF, false}, {0x00000000, 0x00007FFF, false},
#elif defined(LC_RP2040)
  {0x20000000, 0x20041FFF, true},  {0xD0000000, 0xD00001FF, true}, {0x40000000, 0x4007FFFF, true},
  {0x10000000, 0x101FFFFF, false}, {0x00000000, 0x00003FFF, false},
#endif
};

static_assert(sizeof(REGIONS) > 0, "no memory map for this chip");

const __FlashStringHelper* memCheck(uint32_t a, int w, bool write) {
  if (w != 8 && w != 16 && w != 32) return F("width must be 8, 16 or 32");
  if (a % (w / 8)) return F("address is not aligned to the width");
  for (size_t i = 0; i < sizeof(REGIONS) / sizeof(REGIONS[0]); i++) {
    MemRegion r;
    memcpy_P(&r, &REGIONS[i], sizeof r);
    if (!inR(a, w, r.lo, r.hi)) continue;
    if (!r.rw && write) return F("instruction RAM and flash are read-only here");
    return nullptr;
  }
  return F("address outside RAM, registers, IRAM and mapped flash");
}

// IRAM and cached flash on the ESP chips only allow 32-bit loads
static bool wordOnly(uint32_t a) {
#if defined(LC_ESP8266)
  return a >= 0x40100000;
#elif defined(LC_ESP32)
  for (size_t i = 0; i < sizeof(REGIONS) / sizeof(REGIONS[0]); i++) {
    MemRegion r;
    memcpy_P(&r, &REGIONS[i], sizeof r);
    if (a >= r.lo && a <= r.hi) return !r.rw;
  }
  return false;
#else
  (void)a;
  return false;
#endif
}

uint32_t memRead(uint32_t a, int w) {
#ifdef HOST_MOCK
  volatile uint8_t* p = at(a);
  if (w == 8) return *p;
  if (w == 16) return p[0] | (p[1] << 8);
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
#else
  if (w == 32) return *(volatile uint32_t*)a;
  if (wordOnly(a)) {
    uint32_t v = *(volatile uint32_t*)(a & ~3u);
    v >>= (a & 3) * 8;
    return w == 8 ? (v & 0xFF) : (v & 0xFFFF);
  }
  if (w == 16) return *(volatile uint16_t*)a;
  return *(volatile uint8_t*)a;
#endif
}

void memWrite(uint32_t a, int w, uint32_t v) {
#ifdef HOST_MOCK
  volatile uint8_t* p = at(a);
  for (int i = 0; i < w / 8; i++) p[i] = (v >> (8 * i)) & 0xFF;
#else
  if (w == 32) *(volatile uint32_t*)a = v;
  else if (w == 16) *(volatile uint16_t*)a = (uint16_t)v;
  else *(volatile uint8_t*)a = (uint8_t)v;
#endif
}

// ---------------- commands ----------------
#include "lc_cmds.h"

// named registers: devmem GPIO_IN works like devmem 0x60000318; `regs` lists them all
struct RegName { char name[18]; uint32_t addr; };
static const RegName REGS[] PROGMEM = {
#if defined(LC_ESP8266)
#define R(n, off) {n, 0x60000000u + off}
  R("GPIO_OUT", 0x300), R("GPIO_OUT_W1TS", 0x304), R("GPIO_OUT_W1TC", 0x308),
  R("GPIO_ENABLE", 0x30C), R("GPIO_ENABLE_W1TS", 0x310), R("GPIO_ENABLE_W1TC", 0x314),
  R("GPIO_IN", 0x318), R("GPIO_STATUS", 0x31C), R("GPIO_STATUS_W1TC", 0x324),
  R("GP16_OUT", 0x768), R("GP16_ENABLE", 0x774), R("GP16_IN", 0x78C),
  R("IOMUX_GPIO0", 0x834), R("IOMUX_GPIO1", 0x818), R("IOMUX_GPIO2", 0x838), R("IOMUX_GPIO3", 0x814),
  R("IOMUX_GPIO4", 0x83C), R("IOMUX_GPIO5", 0x840), R("IOMUX_GPIO12", 0x804), R("IOMUX_GPIO13", 0x808),
  R("IOMUX_GPIO14", 0x80C), R("IOMUX_GPIO15", 0x810),
  R("TIMER1_LOAD", 0x600), R("TIMER1_COUNT", 0x604), R("TIMER1_CTRL", 0x608),
  R("TIMER2_LOAD", 0x620), R("TIMER2_COUNT", 0x624), R("TIMER2_CTRL", 0x628),
  R("UART0_CLKDIV", 0x014), R("UART0_STATUS", 0x01C), R("UART0_CONF0", 0x020),
  R("UART1_CLKDIV", 0xF14), R("UART1_STATUS", 0xF1C), R("UART1_CONF0", 0xF20),
  R("RTC_USER_MEM", 0x1200),
#elif defined(LC_ESP32)
#if defined(CONFIG_IDF_TARGET_ESP32)
#define R(n, off) {n, 0x3FF44000u + off}   // GPIO block
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
#define R(n, off) {n, 0x3F404000u + off}
#else
#define R(n, off) {n, 0x60004000u + off}
#endif
  R("GPIO_OUT", 0x04), R("GPIO_OUT_W1TS", 0x08), R("GPIO_OUT_W1TC", 0x0C),
  R("GPIO_ENABLE", 0x20), R("GPIO_ENABLE_W1TS", 0x24), R("GPIO_ENABLE_W1TC", 0x28),
  R("GPIO_IN", 0x3C), R("GPIO_STATUS", 0x44),
#elif defined(LC_RP2040)
#define R(n, off) {n, 0xD0000000u + off}   // SIO
  R("CPUID", 0x000), R("GPIO_IN", 0x004), R("GPIO_OUT", 0x010), R("GPIO_OUT_SET", 0x014),
  R("GPIO_OUT_CLR", 0x018), R("GPIO_OUT_XOR", 0x01C), R("GPIO_OE", 0x020), R("GPIO_OE_SET", 0x024),
  R("GPIO_OE_CLR", 0x028),
#endif
};
#undef R
static const int NREGS = sizeof(REGS) / sizeof(REGS[0]);

static bool parseNum(const String& s, uint32_t& v) {
  if (!s.length()) return false;
  String u = s;
  u.toUpperCase();
  for (int i = 0; i < NREGS; i++)
    if (!strcmp_P(u.c_str(), REGS[i].name)) { v = pgm_read_dword(&REGS[i].addr); return true; }
  char* e;
  v = strtoul(s.c_str(), &e, 0);  // 0x.. hex, plain decimal
  return *e == 0;
}

// regs [NAME...] : the named peripheral registers and their values
int cmd_regs(ARGS) {
  (void)in;
  if (!needRoot(s, out, "regs")) return 1;
  for (int i = 0; i < NREGS; i++) {
    char nm[18];
    strncpy_P(nm, REGS[i].name, sizeof nm);
    if (argc > 1) {
      bool want = false;
      for (int k = 1; k < argc; k++) { String u = argv[k]; u.toUpperCase(); want |= strstr(nm, u.c_str()) != nullptr; }
      if (!want) continue;
    }
    uint32_t a = pgm_read_dword(&REGS[i].addr);
    // the write-1-to-set/clear registers read back nothing useful
    if (strstr(nm, "_W1T") || strstr(nm, "_SET") || strstr(nm, "_CLR") || strstr(nm, "_XOR")) out.printf_P(PSTR("%-17s 0x%08X  (write only)\n"), nm, (unsigned)a);
    else out.printf_P(PSTR("%-17s 0x%08X  0x%08X\n"), nm, (unsigned)a, (unsigned)memRead(a, 32));
  }
  return 0;
}

static void dumpLine(Print& out, uint32_t addr, const uint8_t* b, int k) {
  out.printf_P(PSTR("%08X  "), (unsigned)addr);
  char asc[17];
  for (int i = 0; i < 16; i++) {
    if (i < k) { out.printf_P(PSTR("%02x "), b[i]); asc[i] = b[i] >= 32 && b[i] < 127 ? (char)b[i] : '.'; }
    else out.print(F("   "));
    if (i == 7) out.print(' ');
  }
  asc[k] = 0;
  out.print(' ');
  out.println(asc);
}

// devmem ADDRESS [WIDTH [VALUE]] : read or write one register / memory word (like busybox devmem)
int cmd_devmem(ARGS) {
  (void)in;
  uint32_t a, w = 32, v;
  if (argc < 2 || argc > 4 || !parseNum(argv[1], a) || (argc > 2 && !parseNum(argv[2], w))) {
    out.println(F("usage: devmem ADDRESS [8|16|32 [VALUE]]   e.g. devmem GPIO_IN  (see regs)"));
    return 2;
  }
  bool write = argc == 4;
  if (write && !parseNum(argv[3], v)) { out.println(F("devmem: bad value")); return 2; }
  if (!needRoot(s, out, "devmem")) return 1;
  const __FlashStringHelper* why = memCheck(a, w, write);
  if (why) { out.print(F("devmem: ")); out.println(why); return 1; }
  if (write) { memWrite(a, w, v); return 0; }
  out.printf_P(w == 8 ? PSTR("0x%02X\n") : w == 16 ? PSTR("0x%04X\n") : PSTR("0x%08X\n"), (unsigned)memRead(a, w));
  return 0;
}

// memdump ADDRESS [LENGTH] : hex + ASCII dump (LENGTH up to 4096, default 256)
int cmd_memdump(ARGS) {
  (void)in;
  uint32_t a, n = 256;
  if (argc < 2 || !parseNum(argv[1], a) || (argc > 2 && !parseNum(argv[2], n))) {
    out.println(F("usage: memdump ADDRESS [LENGTH]   e.g. memdump 0x3FFE8000 64 (ESP8266 RAM)"));
    return 2;
  }
  if (!needRoot(s, out, "memdump")) return 1;
  if (n > 4096) n = 4096;
  if (!n) return 0;
  const __FlashStringHelper* why = memCheck(a & ~3u, 32, false);
  if (!why) why = memCheck((a + n - 1) & ~3u, 32, false);
  if (why) { out.print(F("memdump: ")); out.println(why); return 1; }
  for (uint32_t off = 0; off < n; off += 16) {
    uint8_t b[16];
    int k = n - off < 16 ? n - off : 16;
    for (int i = 0; i < k; i++) b[i] = memRead(a + off + i, 8);
    dumpLine(out, a + off, b, k);
    if (lcKilled()) break;
  }
  return 0;
}

// flashread ADDRESS [LENGTH] : dump any part of the flash chip (offsets from 0, not the mapped 0x40200000)
#include "lc_hw.h"
int cmd_flashread(ARGS) {
  (void)in;
  uint32_t a, n = 256;
  if (argc < 2 || !parseNum(argv[1], a) || (argc > 2 && !parseNum(argv[2], n))) {
    out.printf_P(PSTR("usage: flashread OFFSET [LENGTH]   flash is %u bytes, e.g. flashread 0 64 (boot header)\n"),
                 (unsigned)ESP.getFlashChipRealSize());
    return 2;
  }
  if (!needRoot(s, out, "flashread")) return 1;
  if (n > 4096) n = 4096;
  if (a >= ESP.getFlashChipRealSize()) { out.println(F("flashread: offset past the end of the flash")); return 1; }
  if (a + n > ESP.getFlashChipRealSize()) n = ESP.getFlashChipRealSize() - a;
  for (uint32_t off = 0; off < n; off += 16) {
    uint8_t b[16];
    int k = n - off < 16 ? n - off : 16;
    if (!hwFlashRead(a + off, b, k)) { out.println(F("flashread: read failed")); return 1; }
    dumpLine(out, a + off, b, k);
    if (lcKilled()) break;
  }
  return 0;
}
