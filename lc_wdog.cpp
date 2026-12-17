// lc_wdog.cpp : watchdog and crash log
//  - when the board crashes (exception, abort, soft watchdog), the crash handler keeps
//    the reason, the code addresses on the stack and the last failed allocation in RTC
//    memory, which survives the reset; the next boot writes them to /var/log/crash.log
//  - a hardware watchdog reset is noted too (the handler does not run for those)
//  - low-memory watchdog: if free heap stays below `lowmem=` bytes (/etc/watchdog.conf)
//    for 15 s, the board reboots cleanly instead of crashing somewhere in WiFi code
#include <Arduino.h>
#include "lc_config.h"
#ifdef LC_ESP8266
#include <user_interface.h>
#endif
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_cmds.h"

static const char* CRASH_LOG = "/var/log/crash.log";
static const uint32_t MAGIC = 0x4C43A5E1;
static const int MAXADDR = 20;
// RTC user memory survives a reset; eboot (OTA) uses the first words, so start at 96
struct CrashRec {
  uint32_t magic, reason, exccause, epc1, excvaddr, depc, failAddr, failSize, uptime, minHeap, sys, n;
  uint32_t addr[MAXADDR];
};
#if !defined(HOST_MOCK) && defined(LC_ESP8266)
#define LC_CRASHREC 1   // the ESP8266 core lets us run code when the board crashes
static volatile uint32_t* const RTC = (volatile uint32_t*)0x60001200 + 96;
#else
static uint32_t rtcMock[96];
static volatile uint32_t* const RTC = rtcMock;
#endif
static const int W_UPTIME = 30, W_MINHEAP = 31;  // updated while running (after the record)

static uint32_t minHeap = 0xffffffff, lowSince = 0, lastSec = 0;
static int lowmem = 2500;
static uint32_t crashesLogged = 0;

extern "C" {
extern void* umm_last_fail_alloc_addr;
extern int umm_last_fail_alloc_size;
}

static inline bool codeAddr(uint32_t v) {
  return (v >= 0x40100000 && v < 0x40110000) || (v >= 0x40201000 && v < 0x40300000);
}

#ifdef LC_CRASHREC
extern "C" void custom_crash_callback(struct rst_info* ri, uint32_t stack, uint32_t stack_end) {
  volatile uint32_t* r = RTC;
  r[1] = ri->reason; r[2] = ri->exccause; r[3] = ri->epc1; r[4] = ri->excvaddr; r[5] = ri->depc;
  r[6] = (uint32_t)umm_last_fail_alloc_addr; r[7] = (uint32_t)umm_last_fail_alloc_size;
  r[8] = r[W_UPTIME]; r[9] = r[W_MINHEAP];
  r[10] = !(stack > 0x3fffe000 && stack < 0x3ffffff0 && stack_end != 0x3fffffb0);  // rough: sys stack
  uint32_t n = 0;
  for (uint32_t p = stack; p + 4 <= stack_end && n < (uint32_t)MAXADDR; p += 4) {
    uint32_t v = *(uint32_t*)p;
    if (codeAddr(v)) r[12 + n++] = v;
  }
  r[11] = n;
  r[0] = MAGIC;
}
#endif

static const __FlashStringHelper* excName(uint32_t c) {
  switch (c) {
    case 0: return F("IllegalInstruction");
    case 2: return F("InstructionFetchError");
    case 3: return F("LoadStoreError");
    case 6: return F("IntegerDivideByZero");
    case 9: return F("LoadStoreAlignment");
    case 20: return F("InstFetchProhibited");
    case 28: return F("LoadProhibited");
    case 29: return F("StoreProhibited");
    default: return F("");
  }
}

static String reasonText(uint32_t reason, uint32_t exc) {
#ifndef LC_ESP8266
  (void)exc;
  return String(F("reset reason ")) + reason;
#else
  switch (reason) {
    case REASON_WDT_RST: return F("hardware watchdog (the CPU hung with interrupts off)");
    case REASON_EXCEPTION_RST: return String(F("Exception (")) + exc + ") " + excName(exc);
    case REASON_SOFT_WDT_RST: return F("software watchdog (something ran too long without yielding)");
    case 254: return F("abort / panic (often: out of memory)");
    default: return String(F("reset reason ")) + reason;
  }
#endif
}

static void appendLog(const String& rec) {
  String old = fsReadFile(CRASH_LOG);
  if (old.length() > 3000) {  // keep the newest records
    int cut = old.indexOf(F("--- "), old.length() - 2000);
    old = cut > 0 ? old.substring(cut) : String();
  }
  fsMkdirs("/var/log");
  fsWriteFile(CRASH_LOG, old + rec);
}

void wdogBoot() {
  String conf = fsReadFile(F("/etc/watchdog.conf"));
  int at = conf.indexOf(F("lowmem="));
  if (at >= 0) lowmem = conf.substring(at + 7).toInt();
#ifdef LC_CRASHREC
  rst_info* ri = ESP.getResetInfoPtr();
#endif
  String rec;
  if (RTC[0] == MAGIC) {
    rec = String(F("--- crash in ")) + F(LC_NAME " " LC_VERSION) + '\n';
    rec += String(F("reason:  ")) + reasonText(RTC[1], RTC[2]) + '\n';
    char b[96];
    snprintf_P(b, sizeof(b), PSTR("epc1=0x%08x excvaddr=0x%08x depc=0x%08x\n"), RTC[3], RTC[4], RTC[5]);
    rec += b;
    if (RTC[6]) { snprintf_P(b, sizeof(b), PSTR("last failed allocation: %d bytes, called from 0x%08x\n"), (int)RTC[7], RTC[6]); rec += b; }
    rec += String(F("up ")) + RTC[8] + F(" s, lowest free heap ") + RTC[9] + F(" bytes\n");
    rec += F("stack:  ");
    uint32_t n = RTC[11] > (uint32_t)MAXADDR ? MAXADDR : RTC[11];
    for (uint32_t i = 0; i < n; i++) { snprintf_P(b, sizeof(b), PSTR("%08x "), RTC[12 + i]); rec += b; }
    rec += '\n';
    klog(String(F("watchdog: the last boot crashed: ")) + reasonText(RTC[1], RTC[2]) + F(" (see crashlog)"));
  }
#ifdef LC_CRASHREC
  else if (ri && ri->reason == REASON_WDT_RST) {
    char b[64];
    snprintf_P(b, sizeof(b), PSTR("epc1=0x%08x\n"), ri->epc1);
    rec = String(F("--- crash in ")) + F(LC_NAME " " LC_VERSION) + '\n' + F("reason:  ") + reasonText(ri->reason, 0) + '\n' + b;
    rec += String(F("up ")) + RTC[W_UPTIME] + F(" s, lowest free heap ") + RTC[W_MINHEAP] + F(" bytes\n");
    klog(F("watchdog: the last boot ended in a hardware watchdog reset (see crashlog)"));
  }
#else
  else {
    // no crash hook here: the reset reason is all we know
    String why = ESP.getResetReason();
    if (why.indexOf(F("atchdog")) >= 0 || why.indexOf(F("xception")) >= 0 || why.indexOf(F("rownout")) >= 0) {
      rec = String(F("--- crash in ")) + F(LC_NAME " " LC_VERSION) + '\n' + F("reason:  ") + why + '\n';
      klog(String(F("watchdog: the last boot ended with: ")) + why + F(" (see crashlog)"));
    }
  }
#endif
  if (rec.length()) { appendLog(rec); crashesLogged++; }
  RTC[0] = 0;
  RTC[W_UPTIME] = 0;
  RTC[W_MINHEAP] = 0;
}

void wdogTick() {
  uint32_t now = millis();
  uint32_t f = ESP.getFreeHeap();
  if (f < minHeap) { minHeap = f; RTC[W_MINHEAP] = f; }
  if (now - lastSec < 1000) return;
  lastSec = now;
  RTC[W_UPTIME] = now / 1000;
  if (lowmem <= 0) return;
  if (f >= (uint32_t)lowmem) { lowSince = 0; return; }
  if (!lowSince) { lowSince = now ? now : 1; klog(String(F("watchdog: free memory is low (")) + f + F(" bytes)")); return; }
  if (now - lowSince > 15000) {
    String rec = String(F("--- reboot by watchdog in ")) + F(LC_NAME " " LC_VERSION) + '\n' + F("reason:  free heap stayed below ") +
                 lowmem + F(" bytes for 15 s (") + f + F(" free)\n");
    rec += String(F("up ")) + now / 1000 + F(" s\n");
    appendLog(rec);
    klog(F("watchdog: rebooting, memory ran out"));
    delay(200);
    ESP.restart();
  }
}

uint32_t wdogMinHeap() { return minHeap; }

// crashlog [-c]
int cmd_crashlog(ARGS) {
  if (argc > 1 && argv[1] == "-c") {
    if (s.user != "root") { out.println(F("crashlog: only root can clear the log")); return 1; }
    fsRemove(CRASH_LOG);
    out.println(F("crashlog: cleared"));
    return 0;
  }
  String t = fsReadFile(CRASH_LOG);
  if (!t.length()) { out.println(F("no crashes recorded")); return 0; }
  out.print(t);
  out.println(F("(the stack addresses can be decoded with the matching firmware .elf; crashlog -c clears)"));
  return 0;
}

// watchdog [lowmem <bytes>]
int cmd_watchdog(ARGS) {
  if (argc >= 3 && (strcmp_P(argv[1].c_str(), PSTR("lowmem")) == 0)) {
    if (s.user != "root") { out.println(F("watchdog: only root can change this")); return 1; }
    lowmem = argv[2].toInt();
    fsWriteFile(F("/etc/watchdog.conf"), String(F("lowmem=")) + lowmem + '\n');
    out.println(lowmem > 0 ? String(F("watchdog: reboot when free heap stays below ")) + lowmem + F(" bytes")
                           : String(F("watchdog: low-memory reboot off")));
    return 0;
  }
  if (argc > 1) { out.println(F("usage: watchdog [lowmem <bytes>|lowmem 0]")); return 2; }
  out.printf_P(PSTR("last reset:      %s\n"), ESP.getResetReason().c_str());
  out.printf_P(PSTR("lowest free heap since boot: %u bytes\n"), minHeap);
  if (lowmem > 0) out.printf_P(PSTR("low-memory reboot: below %d bytes for 15 s\n"), lowmem);
  else out.println(F("low-memory reboot: off"));
  int n = 0;
  String t = fsReadFile(CRASH_LOG);
  for (int i = t.indexOf(F("--- ")); i >= 0; i = t.indexOf(F("--- "), i + 4)) n++;
  out.printf_P(PSTR("crashes in the log: %d (crashlog shows them)\n"), n);
  out.println(F("crash handler:   on (saves the reason and stack to /var/log/crash.log)"));
  return 0;
}
