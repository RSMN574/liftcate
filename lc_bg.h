// lc_bg.h : work that has to block (Bluetooth, sound) in a FreeRTOS task of its own, shown to the
// shell as a job step. The task keeps its state alive, so Ctrl-C can leave at once.
#pragma once
#include <Arduino.h>
#include <functional>
#include <memory>
#include "lc_job.h"

struct BgState {
  volatile bool stop = false, done = false;
  volatile int rc = 1;
  BgState() { mx = xSemaphoreCreateMutex(); }
  ~BgState() { vSemaphoreDelete(mx); }
  void print(const String& s) { xSemaphoreTake(mx, portMAX_DELAY); if (buf.length() < 16384) buf += s; xSemaphoreGive(mx); }
  // for programs: waits while the reader is behind instead of dropping text
  void write(const char* d, size_t n) {
    while (!stop) {
      xSemaphoreTake(mx, portMAX_DELAY);
      bool room = buf.length() < 8192;
      if (room) buf.concat(d, n);
      xSemaphoreGive(mx);
      if (room) return;
      delay(5);
    }
  }
  String take() { String s; xSemaphoreTake(mx, portMAX_DELAY); s = std::move(buf); buf = String(); xSemaphoreGive(mx); return s; }
 private:
  SemaphoreHandle_t mx;
  String buf;
};
typedef std::shared_ptr<BgState> BgPtr;
typedef std::function<int(BgState&)> BgFn;

struct BgStart { BgPtr st; BgFn fn; };
static void bgMain(void* p) {
  {
    std::unique_ptr<BgStart> b((BgStart*)p);
    b->st->rc = b->fn(*b->st);
    b->fn = nullptr;          // what it holds (files, buffers) is closed before the end is announced
    b->st->done = true;
  }
  vTaskDelete(nullptr);
}
// starts fn on core 0; nullptr when there is no memory for the task
static inline BgPtr bgStart(const char* name, uint32_t stack, BgFn fn) {
  BgStart* b = new BgStart{std::make_shared<BgState>(), std::move(fn)};
  BgPtr st = b->st;
  if (xTaskCreatePinnedToCore(bgMain, name, stack, b, 2, nullptr, 0) != pdPASS) { delete b; return nullptr; }
  return st;
}
class BgTask : public StepCmd {
 public:
  explicit BgTask(const BgPtr& s) : st(s) {}
  ~BgTask() { st->stop = true; }
  int step(Print& out, uint32_t& waitMs) override {
    bool done = st->done;     // read before the text, so that nothing printed at the end is lost
    String t = st->take();
    if (t.length()) { out.print(t); out.flush(); }
    if (done) return st->rc;
    waitMs = 20;
    return -1;
  }
 private:
  BgPtr st;
};
