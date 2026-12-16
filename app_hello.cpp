// app_hello.cpp : example C++ program for liftcate.
// Every app_*.cpp file next to liftcate.ino becomes a command after you
// compile and flash. Try: hello, hello Nick, hello | rev, hello > /tmp/x
#include "lc_app.h"

LC_APP(hello, "print a greeting (example C++ app)") {
  String who = argc > 1 ? argv[1] : s.user;
  out.println("Hello, " + who + "! This is a C++ program running on " LC_NAME " " LC_VERSION ".");
  out.printf_P(PSTR("free heap: %u bytes, uptime: %s\n"), ESP.getFreeHeap(), uptimeString().c_str());
  return 0;
}
