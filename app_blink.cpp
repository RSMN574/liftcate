// app_blink.cpp : example long-running C++ program.
//   blink            blink the on-board LED 10 times
//   blink 50 200 &   blink 50 times every 200 ms in the background
// lcSleep() lets the shell and other jobs run while we wait, and returns
// false when the user presses Ctrl-C or runs kill.
#include "lc_app.h"

LC_APP(blink, "blink the on-board LED: blink [times] [ms]") {
  int times = argc > 1 ? argv[1].toInt() : 10;
  int ms = argc > 2 ? argv[2].toInt() : 300;
  if (ms < 10) ms = 10;
  pinMode(LED_BUILTIN, OUTPUT);
  for (int i = 0; i < times; i++) {
    digitalWrite(LED_BUILTIN, LOW);   // on (the LED is active-low)
    if (!lcSleep(ms)) break;
    digitalWrite(LED_BUILTIN, HIGH);  // off
    if (!lcSleep(ms)) break;
  }
  digitalWrite(LED_BUILTIN, HIGH);
  return lcKilled() ? 130 : 0;
}
