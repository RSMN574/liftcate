// lc_cmds_dev.cpp : secret (encrypted /secret), display, ir, stepper, encoder, ble, touch
#include "lc_cmds.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_perm.h"
#include "lc_hw.h"
#include "lc_dev.h"
#include "lc_job.h"

// ---------------------------------------------------------------- secret
#if LC_WITH_SECRET
int cmd_secret(ARGS) {
  String sub = argc > 1 ? argv[1] : String("status");
  if (sub == F("status")) {
    SecretState st = secretState();
    out.println(st == SECRET_NONE ? F("/secret: not set up (secret init [passphrase])")
                : st == SECRET_LOCKED ? F("/secret: locked (secret unlock <passphrase>)")
                                      : F("/secret: unlocked"));
    if (st != SECRET_NONE) out.println(secretNeedsPass() ? F("key: passphrase + this chip") : F("key: this chip only (unlocks at boot)"));
    return st == SECRET_OPEN ? 0 : 1;
  }
  if (!needRoot(s, out, "secret")) return 1;
  String err;
  bool ok = true;
  if (sub == F("init")) {
    if (secretState() != SECRET_NONE && !(argc > 2 && argv[argc - 1] == F("-f"))) {
      out.println(F("secret: already set up (secret passwd <old> <new> changes the passphrase)"));
      return 1;
    }
    ok = secretInit(argc > 2 && argv[2] != F("-f") ? argv[2] : String(), err);
    if (ok) {
      permSet(F("/secret"), 0700, F("root"), F("root"));
      out.println(F("/secret is ready: files you put there are encrypted on flash"));
    }
  } else if (sub == F("unlock")) {
    ok = secretUnlock(argc > 2 ? argv[2] : String(), err);
  } else if (sub == F("lock")) {
    secretLock();
  } else if (sub == F("passwd")) {
    if (argc < 3) { out.println(F("usage: secret passwd <old|\"\"> [new]")); return 1; }
    ok = secretPasswd(argv[2], argc > 3 ? argv[3] : String(), err);
    if (ok) out.println(F("passphrase changed, files re-encrypted"));
  } else {
    out.println(F("usage: secret [status | init [passphrase] | unlock [passphrase] | lock | passwd <old> [new]]"));
    return 1;
  }
  if (!ok) { out.println(String(F("secret: ")) + err); return 1; }
  return 0;
}
#endif

static int num(const String& s) { return (int)strtol(s.c_str(), nullptr, 0); }

// ---------------------------------------------------------------- display
#if LC_WITH_DISPLAY
// the display set up last time (display init writes /etc/display.conf), so it works after a reboot
bool dispAuto() {
  if (dispReady()) return true;
  String c = fsReadFile(F("/etc/display.conf"));
  c.trim();
  if (!c.length()) return false;
  String w[6];
  int n = 0;
  while (c.length() && n < 6) { int sp = c.indexOf(' '); w[n++] = sp < 0 ? c : c.substring(0, sp); c = sp < 0 ? String() : c.substring(sp + 1); c.trim(); }
  String err;
  return dispInit(w[0], n > 1 ? num(w[1]) : -1, n > 2 ? num(w[2]) : -1, n > 3 ? num(w[3]) : -1,
                  n > 4 ? num(w[4]) : 0, n > 5 ? num(w[5]) : 0, err);
}

int cmd_display(ARGS) {
  (void)s; (void)in;
  String sub = argc > 1 ? argv[1] : String("info");
  auto color = [&](int i, uint32_t def) -> uint32_t {
    uint32_t c = def;
    if (i < argc && !dispParseColor(argv[i], c)) out.println(String(F("display: unknown colour ")) + argv[i]);
    return c;
  };
  if (sub == F("init")) {
    if (argc < 3) {
      out.println(F("usage: display init ssd1306 [addr] [32] | sh1106 [addr] | st7789 CS DC [RST] [W H]"));
      return 1;
    }
    String err;
    int a = -1, b = -1, c = -1, w = 0, h = 0;
    if (argv[2] == F("st7789")) {
      a = argc > 3 ? hwPin(argv[3]) : -1;
      b = argc > 4 ? hwPin(argv[4]) : -1;
      c = argc > 5 ? hwPin(argv[5]) : -1;
      w = argc > 6 ? num(argv[6]) : 0;
      h = argc > 7 ? num(argv[7]) : 0;
    } else {
      a = argc > 3 ? num(argv[3]) : -1;
      w = argc > 4 ? num(argv[4]) : 0;
    }
    if (!dispInit(argv[2], a, b, c, w, h, err)) { out.println(String(F("display: ")) + err); return 1; }
    String conf = argv[2];
    for (int i = 3; i < argc; i++) conf += ' ' + argv[i];
    fsWriteFile(F("/etc/display.conf"), conf + "\n");
    out.printf_P(PSTR("%s %dx%d ready\n"), argv[2].c_str(), dispWidth(), dispHeight());
    return 0;
  }
  if (!dispAuto()) { out.println(F("display: no display yet (display init ssd1306)")); return 1; }
  uint32_t white = dispColor() ? 0xFFFF : 1;
  if (sub == F("info")) {
    out.printf_P(PSTR("%s display, %dx%d\n"), dispColor() ? "colour" : "1-bit", dispWidth(), dispHeight());
    return 0;
  }
  if (sub == F("clear")) dispFill(color(2, 0));
  else if (sub == F("fill")) dispFill(color(2, white));
  else if (sub == F("text") && argc > 4) dispText(num(argv[2]), num(argv[3]), argv[4], argc > 5 ? num(argv[5]) : 1, color(6, white), argc > 7 ? (int32_t)color(7, 0) : -1);
  else if (sub == F("print")) {
    String t;
    for (int i = 2; i < argc; i++) { if (i > 2) t += ' '; t += argv[i]; }
    if (argc < 3 && in) t = *in;
    if (t.endsWith("\n")) t.remove(t.length() - 1);
    dispPrint(t);
  } else if (sub == F("pixel") && argc > 3) dispPixel(num(argv[2]), num(argv[3]), color(4, white));
  else if (sub == F("line") && argc > 5) dispLine(num(argv[2]), num(argv[3]), num(argv[4]), num(argv[5]), color(6, white));
  else if (sub == F("rect") && argc > 5) dispRect(num(argv[2]), num(argv[3]), num(argv[4]), num(argv[5]), color(6, white), argc > 7 && argv[7] == F("fill"));
  else if (sub == F("off") || sub == F("on")) { dispPower(sub == F("on")); return 0; }
  else if (sub == F("show")) {}
  else if (sub == F("dump")) { if (!dispDump(out)) { out.println(F("display: dump works on the OLEDs only")); return 1; } return 0; }
  else {
    out.println(F("usage: display init | info | clear [colour] | fill colour | text X Y \"text\" [size] [colour] [bg]\n"
                  "       print text | pixel X Y [c] | line X0 Y0 X1 Y1 [c] | rect X Y W H [c] [fill] | on | off | dump"));
    return 1;
  }
  dispShow();
  return 0;
}
#endif

// ---------------------------------------------------------------- ir, stepper, encoder
#if LC_WITH_IO2
// ir recv and stepper wait run in steps from their job (lc_job.h), so other jobs keep going
class IrRecvTask : public StepCmd {
 public:
  uint32_t end;
  explicit IrRecvTask(float sec) { end = millis() + (uint32_t)(sec * 1000); }
  int step(Print& out, uint32_t& waitMs) override {
    uint16_t a; uint8_t c; bool rep;
    if (irRead(a, c, rep) && !rep) { out.printf_P(PSTR("addr=0x%02x cmd=0x%02x\n"), a, c); return 0; }
    if ((int32_t)(millis() - end) >= 0) { out.println(F("ir: nothing received")); return 1; }
    waitMs = 20;
    return -1;
  }
};
class StepWaitTask : public StepCmd {
 public:
  int m;
  explicit StepWaitTask(int motor) : m(motor) {}
  ~StepWaitTask() { if (stepLeft(m)) stepStop(m, false); }  // Ctrl-C stops the motor too
  int step(Print&, uint32_t& waitMs) override {
    if (!stepLeft(m)) return 0;
    waitMs = 10;
    return -1;
  }
};

// nullptr unless this is `ir recv PIN [s]` or `stepper [-m N] wait` (and the pin is good)
StepCmd* devStepNew(int argc, String* argv) {
  if (argv[0] == F("ir") && argc > 2 && argv[1] == F("recv")) {
    int p = hwPin(argv[2]);
    if (p < 0 || !irListen(p)) return nullptr;
    return new IrRecvTask(argc > 3 ? argv[3].toFloat() : 10);
  }
  if (argv[0] == F("stepper")) {
    int m = 0, i = 1;
    if (argc > 2 && argv[1] == F("-m")) { m = num(argv[2]); i = 3; }
    if (argc == i + 1 && argv[i] == F("wait")) return new StepWaitTask(m);
  }
  return nullptr;
}

int cmd_ir(ARGS) {
  (void)s; (void)in;
  String sub = argc > 1 ? argv[1] : String();
  if (sub == F("send") && argc > 4) {
    int p = hwPin(argv[2]);
    if (p < 0 || !irSend(p, num(argv[3]), num(argv[4]))) { out.println(F("ir: bad pin")); return 1; }
    return 0;
  }
  if ((sub == F("recv") || sub == F("listen")) && argc > 2) {
    int p = hwPin(argv[2]);
    if (p < 0 || !irListen(p)) { out.println(F("ir: bad pin")); return 1; }
    if (sub == F("listen")) return 0;
    return stepCmdRun(new IrRecvTask(argc > 3 ? argv[3].toFloat() : 10), out);
  }
  if (sub == F("read")) {
    uint16_t a; uint8_t c; bool rep;
    if (!irRead(a, c, rep)) return 1;
    out.printf_P(PSTR("addr=0x%02x cmd=0x%02x%s\n"), a, c, rep ? " repeat" : "");
    return 0;
  }
  out.println(F("usage: ir recv PIN [seconds] | ir listen PIN; ir read | ir send PIN ADDR CMD   (NEC remotes)"));
  return 1;
}

// stepper [-m 0|1] init IN1 IN2 IN3 IN4 | init STEP DIR | move STEPS [steps/s] | wait | stop | off | status
int cmd_stepper(ARGS) {
  (void)s; (void)in;
  int m = 0, i = 1;
  if (argc > 2 && argv[1] == F("-m")) { m = num(argv[2]); i = 3; }
  String sub = argc > i ? argv[i] : String("status");
  if (sub == F("init") && (argc - i - 1 == 4 || argc - i - 1 == 2)) {
    int pins[4], n = argc - i - 1;
    for (int k = 0; k < n; k++) if ((pins[k] = hwPin(argv[i + 1 + k])) < 0) { out.println(F("stepper: bad pin")); return 1; }
    if (!stepInit(m, pins, n)) { out.println(F("stepper: motor 0 or 1, 4 coil pins or STEP DIR")); return 1; }
    return 0;
  }
  if (sub == F("move") && argc > i + 1) {
    if (!stepMove(m, argv[i + 1].toInt(), argc > i + 2 ? num(argv[i + 2]) : 300)) { out.println(F("stepper: init it first")); return 1; }
    return 0;
  }
  if (sub == F("wait")) return stepCmdRun(new StepWaitTask(m), out);
  if (sub == F("stop") || sub == F("off")) { stepStop(m, sub == F("off")); return 0; }
  if (sub == F("status")) { out.printf_P(PSTR("motor %d: position %ld, %ld steps to go\n"), m, (long)stepPos(m), (long)stepLeft(m)); return 0; }
  out.println(F("usage: stepper [-m 0|1] init IN1 IN2 IN3 IN4 | init STEP DIR | move STEPS [steps/s] | wait | stop | off | status"));
  return 1;
}

// encoder [-e 0|1] init A B | read | reset
int cmd_encoder(ARGS) {
  (void)s; (void)in;
  int e = 0, i = 1;
  if (argc > 2 && argv[1] == F("-e")) { e = num(argv[2]); i = 3; }
  String sub = argc > i ? argv[i] : String("read");
  if (sub == F("init") && argc > i + 2) {
    if (!encInit(e, hwPin(argv[i + 1]), hwPin(argv[i + 2]))) { out.println(F("encoder: bad pins (they need interrupts)")); return 1; }
    return 0;
  }
  if (sub == F("read")) { out.println(encRead(e)); return 0; }
  if (sub == F("reset")) { encReset(e); return 0; }
  out.println(F("usage: encoder [-e 0|1] init A B | read | reset"));
  return 1;
}
#endif

// touchread PIN (ESP32 / S2 / S3)
int cmd_touchread(ARGS) {
  (void)s; (void)in;
  int p = argc > 1 ? hwPin(argv[1]) : -1;
  int v = p >= 0 ? touchValue(p) : -1;
  if (v < 0) { out.println(F("touchread: not a touch pin on this chip (ESP32: T0-T9, S2/S3: GPIO1-14)")); return 1; }
  out.println(v);
  return 0;
}

int cmd_ble(ARGS) {
  (void)s; (void)in;
  if (argc < 2 || argv[1] != F("scan")) { out.println(F("usage: ble scan [seconds]")); return 1; }
  String err;
  if (!bleScan(argc > 2 ? constrain(argv[2].toInt(), 1, 30) : 5, out, err)) { out.println(String(F("ble: ")) + err); return 1; }
  return 0;
}
