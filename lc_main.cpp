// lc_main.cpp : boot sequence (setup) and main loop
#include <Arduino.h>
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_net.h"
#include "lc_shell.h"
#include "lc_job.h"
#include "lc_cmds.h"
#include "lc_dev.h"
#if defined(LC_ESP32)
SET_LOOP_TASK_STACK_SIZE(16 * 1024);   // the SSH key exchange (mbedTLS) needs more than the default 8 KB
#endif

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();
  Serial.println();
  klog(F(LC_NAME " version " LC_VERSION " (" LC_CODENAME ")"));
  klog(String(F("cpu: " LC_CHIP " chip ")) + String(ESP.getChipId(), HEX) + F(" @ ") + ESP.getCpuFreqMHz() + F(" MHz"));
  klog(String(F("mem: ")) + ESP.getFreeHeap() + F(" bytes heap free"));
  klog(String(F("flash: ")) + (ESP.getFlashChipRealSize() / 1024) + F("K, reset reason: ") + ESP.getResetReason());
  procAlloc(P_INIT, F("init"), F("root"), 0);  // pid 1
  if (!fsInit()) klog(F("init: running without a root filesystem!"));
  cpuApplyConf();
  wdogBoot();
  if (ESP.getCpuFreqMHz() != 160) klog(String(F("cpu: clock set to ")) + ESP.getCpuFreqMHz() + F(" MHz by /etc/cpu.conf"));
  netInit();
  klog(F("init: entering runlevel 3"));
  shellInit();
  // /etc/rc.local runs as a background job owned by init; its output goes to the serial console
  String rc = fsReadFile(F("/etc/rc.local"));
  if (rc.length()) {
    ShellCtx root;
    if (jobSpawn(rc, F("/etc/rc.local"), nullptr, root, 1, -2, false)) klog(F("init: started /etc/rc.local"));
  }
}

void loop() {
  lcHeapTune();
  netLoop();
  int32_t h = heapBegin();
  shellLoop();
  heapEnd(h, &shellMem);
  schedTick();
  devPoll();
  // sleep 1 ms only when no job is waiting for the CPU; busy scripts get it back at once
  wdogTick();
  if (!procRunnable()) delay(1);
  else yield();
}
