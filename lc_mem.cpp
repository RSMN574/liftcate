// lc_mem.cpp : raw memory and register access (devmem, memdump, Python machine.mem8/16/32)
//
// The ESP8266 has no MMU, so reading a wrong address is a CPU exception (board reset).
// Only these regions are allowed:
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

const __FlashStringHelper* memCheck(uint32_t a, int w, bool write) {
  if (w != 8 && w != 16 && w != 32) return F("width must be 8, 16 or 32");
  if (a % (w / 8)) return F("address is not aligned to the width");
  bool rw = inR(a, w, 0x3FF00000, 0x3FF00FFF) || inR(a, w, 0x60000000, 0x60001FFF) || inR(a, w, 0x3FFE8000, 0x3FFFFFFF);
  bool ro = inR(a, w, 0x40100000, 0x40107FFF) || inR(a, w, 0x40200000, 0x402FFFFF);
  if (rw) return nullptr;
  if (ro) return write ? F("instruction RAM and flash are read-only here") : nullptr;
  return F("address outside RAM, registers, IRAM and mapped flash");
}

static bool wordOnly(uint32_t a) { return a >= 0x40100000; }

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

static bool parseNum(const String& s, uint32_t& v) {
  if (!s.length()) return false;
  char* e;
  v = strtoul(s.c_str(), &e, 0);  // 0x.. hex, plain decimal
  return *e == 0;
}

// devmem ADDRESS [WIDTH [VALUE]] : read or write one register / memory word (like busybox devmem)
int cmd_devmem(ARGS) {
  (void)in;
  uint32_t a, w = 32, v;
  if (argc < 2 || argc > 4 || !parseNum(argv[1], a) || (argc > 2 && !parseNum(argv[2], w))) {
    out.println(F("usage: devmem ADDRESS [8|16|32 [VALUE]]   e.g. devmem 0x60000318  (GPIO_IN)"));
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
    out.println(F("usage: memdump ADDRESS [LENGTH]   e.g. memdump 0x40200000 64"));
    return 2;
  }
  if (!needRoot(s, out, "memdump")) return 1;
  if (n > 4096) n = 4096;
  if (!n) return 0;
  const __FlashStringHelper* why = memCheck(a & ~3u, 32, false);
  if (!why) why = memCheck((a + n - 1) & ~3u, 32, false);
  if (why) { out.print(F("memdump: ")); out.println(why); return 1; }
  char asc[17];
  for (uint32_t off = 0; off < n; off += 16) {
    out.printf_P(PSTR("%08X  "), (unsigned)(a + off));
    int k = 0;
    for (int i = 0; i < 16; i++) {
      if (off + i < n) {
        uint8_t b = memRead(a + off + i, 8);
        out.printf_P(PSTR("%02x "), b);
        asc[k++] = b >= 32 && b < 127 ? (char)b : '.';
      } else out.print(F("   "));
      if (i == 7) out.print(' ');
    }
    asc[k] = 0;
    out.print(' ');
    out.println(asc);
    if (lcKilled()) break;
  }
  return 0;
}
