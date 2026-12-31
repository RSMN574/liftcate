// lc_shell.h : terminals (serial + telnet), login, line editing, lsh command execution
#pragma once
#include <Arduino.h>
#include "lc_wifi.h"
#include "lc_config.h"

#define LC_MAX_ARGS   24
#define LC_HISTORY    8
#define LC_PIPE_MAX   (LC_S3_16M ? 65536 : 6144)

// Buffers output (one TCP packet per line instead of per byte) and converts
// "\n" to "\r\n" so it looks right on serial and telnet terminals.
class TermOut : public Print {
 public:
  Stream* io = nullptr;
  size_t write(uint8_t c) override {
    if (!io) return 1;
    if (c == '\n') put('\r');
    put(c);
    if (c == '\n') flushOut();
    return 1;
  }
  size_t write(const uint8_t* buf, size_t n) override {
    for (size_t i = 0; i < n; i++) write(buf[i]);
    return n;
  }
  void flush() override { flushOut(); }
  void flushOut() {
    if (io && len_) io->write(buf_, len_);
    len_ = 0;
  }
  TermOut() {}
  TermOut(const TermOut& o) : io(o.io) {}
  TermOut& operator=(const TermOut& o) { io = o.io; len_ = 0; return *this; }

 private:
  void put(uint8_t c) {
    buf_[len_++] = c;
    if (len_ >= sizeof(buf_)) flushOut();
  }
  uint8_t buf_[128];
  size_t len_ = 0;
};

// Collects output in RAM (pipes "a | b" and $(command)).
class StringOut : public Print {
 public:
  String buf;
  bool overflow = false;
  size_t write(uint8_t c) override {
    if (buf.length() >= LC_PIPE_MAX) { overflow = true; return 1; }
    buf += (char)c;
    return 1;
  }
};

// Discards everything (/dev/null).
class NullOut : public Print {
 public:
  size_t write(uint8_t) override { return 1; }
  size_t write(const uint8_t*, size_t n) override { return n; }
};

// A terminal that lives in a web browser: the page posts keystrokes and polls for output.
class WebPipe : public Stream {
 public:
  String in, out;
  unsigned long lastPoll = 0;
  uint32_t token = 0;
  size_t write(uint8_t c) override {
    if (out.length() < 8192) out += (char)c;
    return 1;
  }
  size_t write(const uint8_t* b, size_t n) override { for (size_t i = 0; i < n; i++) write(b[i]); return n; }
  int available() override { return in.length(); }
  int read() override {
    if (!in.length()) return -1;
    int c = (uint8_t)in[0];
    in.remove(0, 1);
    return c;
  }
  int peek() override { return in.length() ? (uint8_t)in[0] : -1; }
};

// Per-shell state: who we are and where we are. A foreground job shares its
// terminal's context (so `cd` sticks); a background job gets its own copy.
struct ShellCtx {
  String user = "root";
  String cwd = "/root";
  String suUser, suCwd;      // set while inside `su` (exit returns here)
  bool exitRequested = false;
  int8_t sess = -1;          // terminal session index, -1 = none (background / daemon)
  uint16_t ulJobs = 0, ulMemKB = 0;  // ulimit -u / -m for this shell and its jobs (0 = none)
};

struct LcSession {
  enum State { OFF, LOGIN_USER, LOGIN_PASS, SHELL, EDIT, NANO };
  State state = OFF;
  bool telnet = false;
  bool web = false;          // a browser terminal (pipe below)
  WebPipe* pipe = nullptr;
  WiFiClient client;
  Stream* io = nullptr;
  TermOut term;
  int16_t pid = 0;           // the session's own process (login / -lsh)
  int16_t fgPid = 0;         // foreground job, 0 = shell is at the prompt
  int16_t pendingFg = 0;     // set by `fg`, adopted when the current fg job ends
  int8_t idx = 0;
  String tty;
  String pendingUser, line;
  ShellCtx ctx;
  String history[LC_HISTORY];
  int histCount = 0, histPos = 0;
  uint8_t esc = 0, iac = 0;
  bool lastCR = false;
  int failedLogins = 0;
  unsigned long loginAt = 0;
  String editPath, editBuf;  // editor
  struct NanoEd* nano = nullptr;  // nano editor state
};

// command signature: in = piped stdin (nullptr if none)
typedef int (*CmdFn)(ShellCtx& s, Print& out, int argc, String* argv, const String* in);

struct Command {
  const char* name;
  CmdFn fn;
};

// built-in commands live in flash: name inline, read with strcmp_P / pgm_read_ptr
struct BuiltinCmd {
  char name[12];
  CmdFn fn;
};
extern const BuiltinCmd commands[] PROGMEM;
extern const int commandCount;
extern LcSession sessions[];
extern const int sessionCount;

void shellInit();
CmdFn findCommand(const String& name);   // built-ins + C++ apps, nullptr if unknown
int  shellExecStatement(ShellCtx& s, const String& stmt, Print& out);  // && || | > (no ; or control flow)
int  tokenize(ShellCtx& s, const String& line, String* argv, String& outFile, bool& append, String& inFile);
String expandWord(ShellCtx& s, const String& w);
String shellHostname();
void shellSetHostname(const String& h);
String envGet(const String& k);
bool envAt(int i, String& k, String& v);  // i-th slot (k empty when free); false past the end
long shellArith(ShellCtx& s, const String& e);  // the inside of $(( ))
String aliasGet(const String& name);  // "" if none
void envSet(const String& k, const String& v);
void envUnset(const String& k);
void envPrint(Print& out);
void shellPrompt(LcSession& s);
void shellBeginEdit(LcSession& s, const String& path);
bool shellAttachTelnet(WiFiClient& c);
int  shellAttachWeb(const String& user, const char* tty = "pts/");  // logged-in pipe terminal (browser, ssh); session index or -1
WebPipe* shellWebPipe(int idx, uint32_t token);
String homeOf(const String& user);
Print& consoleOut();
