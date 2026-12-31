// lc_engine.cpp : JavaScript (MicroQuickJS) and WebAssembly (wasm3). A program runs in a task on
// core 0 with its stack in PSRAM: it cannot hold up the shell, and Ctrl-C always stops it.
// The engines are in src/ (tools/vendor-s3.sh).
#include "lc_engine.h"
#if LC_WITH_ENGINES
#include "lc_cmds.h"
#include "lc_limits.h"
#include "lc_hw.h"
#include <freertos/idf_additions.h>
#include <esp_random.h>
#include <sys/time.h>
#include "src/js/js_glue_host.h"
#include "src/wasm/wasm3.h"

// ---------------------------------------------------------------- questions to the main loop
bool EngState::ask(char kind, const String& a, const String& b, String& ans) {
  if (stop) { ans = F("stopped"); return false; }
  qa = a; qb = b;
  want = kind;
  while (want) {
    if (stop) { ans = F("stopped"); return false; }
    delay(2);
  }
  ans = std::move(qr);
  qr = String();
  return ok;
}
void EngState::serve() {
  char k = want;
  if (!k) return;
  ShellCtx& s = *ctx;
  qr = String();
  ok = true;
  if (k == 's') {
    StringOut o;
    jobRunSync(qa, s, o);
    qr = std::move(o.buf);
  } else {
    String p = P(qa);
    if (k == 'r') {
      if (!permCanRead(s.user, p)) { ok = false; qr = F("permission denied"); }
      else if (!readAny(p, qr)) { ok = false; qr = F("no such file"); }
    } else if (!permCanWrite(s.user, p)) { ok = false; qr = limitsQuotaHit() ? F("disk quota exceeded") : F("permission denied"); }
    else {
      bool fresh = !LittleFS.exists(p);
      ok = fsWriteFile(p, qb, k == 'a');
      if (!ok) qr = F("cannot write");
      else if (fresh) permCreated(s.user, p);
    }
  }
  want = 0;
}

typedef std::function<int(EngState&)> EngFn;
struct EngStart { EngPtr st; EngFn fn; };
static void engMain(void* p) {
  {
    std::unique_ptr<EngStart> b((EngStart*)p);
    b->st->rc = b->fn(*b->st);
    b->fn = nullptr;
    b->st->done = true;
  }
  vTaskDeleteWithCaps(nullptr);
}
class EngTask : public BgTask {
 public:
  explicit EngTask(const EngPtr& s) : BgTask(s), es(s) {}
  int step(Print& out, uint32_t& waitMs) override {
    es->serve();
    int r = BgTask::step(out, waitMs);
    waitMs = 5;
    return r;
  }
 private:
  EngPtr es;
};
struct EngFail : StepCmd {       // the message of a command that did not start
  String m;
  explicit EngFail(const String& t) : m(t) {}
  int step(Print& out, uint32_t&) override { out.println(m); return 1; }
};
static bool engFailed;
static StepCmd* engStart(ShellCtx& s, const char* name, uint32_t stack, EngFn fn) {
  EngStart* b = new EngStart{std::make_shared<EngState>(), std::move(fn)};
  EngPtr st = b->st;
  st->ctx = &s;
  if (xTaskCreatePinnedToCoreWithCaps(engMain, name, stack, b, 2, nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    delete b;
    engFailed = true;
    return new EngFail(String(name) + F(": no memory (this command needs PSRAM)"));
  }
  return new EngTask(st);
}
// true: the program has to end. Lets the other tasks of core 0 run now and then
struct Pace {
  uint32_t last = 0, end = 0;
  bool check(BgState& st) {
    uint32_t t = millis();
    if (t - last > 50) { delay(1); last = millis(); }
    return st.stop || (end && (int32_t)(t - end) >= 0);
  }
};
struct PsMem {                   // a block in PSRAM that is freed with its owner
  uint8_t* p;
  size_t n;
  explicit PsMem(size_t k) : p((uint8_t*)heap_caps_malloc(k, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), n(k) {}
  ~PsMem() { heap_caps_free(p); }
};
static bool numArg(int& i, int argc, String* argv, long& v) {
  if (i + 1 >= argc || !isDigit(argv[i + 1][0])) return false;
  v = argv[++i].toInt();
  return true;
}

// ---------------------------------------------------------------- JavaScript
struct JsHost { EngState* st; Pace pace; };
void lcjs_out(void* h, const void* s, size_t n) { ((JsHost*)h)->st->write((const char*)s, n); }
int lcjs_stop(void* h) { return ((JsHost*)h)->pace.check(*((JsHost*)h)->st); }
void lcjs_sleep(void* h, int ms) {
  uint32_t t = millis();
  while (!((JsHost*)h)->st->stop && (int32_t)(millis() - t) < ms) delay(min(20, max(1, ms - (int)(millis() - t))));
}
char* lcjs_ask(void* h, int kind, const char* a, size_t na, const char* b, size_t nb, size_t* nr, int* rc) {
  String qa, qb, r;
  qa.concat(a, na);
  if (b) qb.concat(b, nb);
  *rc = ((JsHost*)h)->st->ask(kind, qa, qb, r) ? 0 : -1;
  *nr = r.length();
  char* c = (char*)malloc(r.length() + 1);
  if (c) memcpy(c, r.c_str(), r.length() + 1);
  return c;
}
int lcjs_gpio(int op, const char* pin, const char* mode, int v) {
  int p = hwPin(pin);
  if (p < 0) return -1000;
  if (op == 0) return digitalRead(p);
  if (op == 1) hwWrite(p, v);
  if (op == 2) hwMode(p, !strcmp(mode, "out") ? 'O' : !strcmp(mode, "up") ? 'U' : !strcmp(mode, "od") ? 'D' : 'I');
  return op == 3 ? analogRead(p) : 0;
}
int64_t lcjs_millis(void) { return esp_timer_get_time() / 1000; }
uint32_t lcjs_seed(void) { return esp_random(); }

static StepCmd* jsNew(ShellCtx& s, int argc, String* argv, const String* in) {
  long kb = 1024;
  String code, name;
  bool show = false, have = false;
  int i = 1;
  for (; i < argc && argv[i][0] == '-' && argv[i].length() == 2; i++) {
    if (argv[i] == "-m" && numArg(i, argc, argv, kb)) continue;
    if (argv[i] == "-e" && i + 1 < argc) { code = argv[++i]; name = "-e"; have = show = true; continue; }
    return new EngFail(F("usage: js [-m KB] FILE [args]     run a JavaScript file (default 1024 KB of memory)\n"
                         "       js -e 'CODE' [args]        run CODE and show its value\n"
                         "print(), args, sh('cmd'), readFile/writeFile/appendFile, sleep(ms), setTimeout, gpio.read/write/mode/adc, exit(n)"));
  }
  if (!have && i < argc) {
    name = P(argv[i++]);
    if (!permCanRead(s.user, name)) return new EngFail("js: " + name + F(": Permission denied"));
    if (!readAny(name, code)) return new EngFail("js: " + name + F(": No such file"));
  } else if (!have) {
    if (!in) return new EngFail(F("usage: js [-m KB] FILE [args]  |  js -e 'CODE'  |  ... | js"));
    code = *in;
    name = "stdin";
  }
  std::vector<String> args(argv + i, argv + argc);
  kb = constrain(kb, 16L, 6144L);
  return engStart(s, "js", 48 * 1024, [=](EngState& st) {
    PsMem m(kb * 1024);
    if (!m.p) { st.print(F("js: no memory\n")); return 1; }
    JsHost h{&st, {}};
    std::vector<const char*> a;
    for (auto& x : args) a.push_back(x.c_str());
    return lcjs_run(&h, code.c_str(), code.length(), name.c_str(), m.p, m.n, a.size(), a.data(), show);
  });
}

// ---------------------------------------------------------------- WebAssembly
// One program at a time: wasm3 asks a global function whether to go on.
struct Wasm {
  EngState* st;
  Pace pace;
  std::vector<String> args;
  String input;                  // stdin
  size_t inPos = 0;
  bool gpio = false, shell = false;
  int exitCode = 0;
};
static Wasm* wasmNow;
static volatile bool wasmBusy;
extern "C" char* lc_wasm_stack_end;
char* lc_wasm_stack_end;
static const char WASM_EXIT[] = "exit", WASM_STOP[] = "stopped", WASM_TIME[] = "time limit reached";
extern "C" M3Result m3_Yield(void) {
  static uint8_t n;
  if (++n & 63) return m3Err_none;
  if (!wasmNow || !wasmNow->pace.check(*wasmNow->st)) return m3Err_none;
  return wasmNow->st->stop ? WASM_STOP : WASM_TIME;
}
#define WASI_BADF 8
#define WASI_NOSYS 52
#define STR(p, n) ([&] { String _s; _s.concat((const char*)(p), n); return _s; }())

m3ApiRawFunction(wNosys) { m3ApiReturnType(uint32_t) m3ApiReturn(WASI_NOSYS) }
m3ApiRawFunction(wBadf) { m3ApiReturnType(uint32_t) m3ApiReturn(WASI_BADF) }
m3ApiRawFunction(wOk) { m3ApiReturnType(uint32_t) m3ApiReturn(0) }
m3ApiRawFunction(wExit) { m3ApiGetArg(uint32_t, c) wasmNow->exitCode = c; m3ApiTrap(WASM_EXIT); }
m3ApiRawFunction(wArgSizes) {
  m3ApiReturnType(uint32_t) m3ApiGetArgMem(uint32_t*, n) m3ApiGetArgMem(uint32_t*, size)
  m3ApiCheckMem(n, 4); m3ApiCheckMem(size, 4);
  uint32_t t = 0;
  for (auto& a : wasmNow->args) t += a.length() + 1;
  m3ApiWriteMem32(n, wasmNow->args.size()); m3ApiWriteMem32(size, t);
  m3ApiReturn(0)
}
m3ApiRawFunction(wArgs) {
  m3ApiReturnType(uint32_t) m3ApiGetArgMem(uint32_t*, v) m3ApiGetArgMem(char*, buf)
  for (auto& a : wasmNow->args) {
    m3ApiCheckMem(v, 4); m3ApiCheckMem(buf, a.length() + 1);
    m3ApiWriteMem32(v, m3ApiPtrToOffset(buf));
    memcpy(buf, a.c_str(), a.length() + 1);
    v++;
    buf += a.length() + 1;
  }
  m3ApiReturn(0)
}
m3ApiRawFunction(wEnvSizes) {
  m3ApiReturnType(uint32_t) m3ApiGetArgMem(uint32_t*, n) m3ApiGetArgMem(uint32_t*, size)
  m3ApiCheckMem(n, 4); m3ApiCheckMem(size, 4);
  m3ApiWriteMem32(n, 0); m3ApiWriteMem32(size, 0);
  m3ApiReturn(0)
}
m3ApiRawFunction(wClock) {
  m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, id) m3ApiGetArg(uint64_t, prec) m3ApiGetArgMem(uint64_t*, t)
  m3ApiCheckMem(t, 8);
  uint64_t v = esp_timer_get_time() * 1000ull;
  if (id == 0) { struct timeval tv; gettimeofday(&tv, nullptr); v = tv.tv_sec * 1000000000ull + tv.tv_usec * 1000ull; }
  memcpy(t, &v, 8);
  m3ApiReturn(0)
}
m3ApiRawFunction(wClockRes) {
  m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, id) m3ApiGetArgMem(uint64_t*, t)
  m3ApiCheckMem(t, 8);
  uint64_t v = 1000;
  memcpy(t, &v, 8);
  m3ApiReturn(0)
}
m3ApiRawFunction(wRandom) {
  m3ApiReturnType(uint32_t) m3ApiGetArgMem(uint8_t*, p) m3ApiGetArg(uint32_t, n)
  m3ApiCheckMem(p, n);
  esp_fill_random(p, n);
  m3ApiReturn(0)
}
m3ApiRawFunction(wWrite) {
  m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, fd) m3ApiGetArgMem(uint32_t*, iov) m3ApiGetArg(uint32_t, n) m3ApiGetArgMem(uint32_t*, done)
  if (fd != 1 && fd != 2) m3ApiReturn(WASI_BADF)
  m3ApiCheckMem(iov, (uint64_t)n * 8); m3ApiCheckMem(done, 4);
  uint32_t t = 0;
  for (uint32_t i = 0; i < n; i++) {
    const char* p = (const char*)m3ApiOffsetToPtr(m3ApiReadMem32(iov + i * 2));
    uint32_t k = m3ApiReadMem32(iov + i * 2 + 1);
    m3ApiCheckMem(p, k);
    for (uint32_t j = 0; j < k; j += 1024) wasmNow->st->write(p + j, min<uint32_t>(1024, k - j));
    t += k;
  }
  m3ApiWriteMem32(done, t);
  if (wasmNow->st->stop) m3ApiTrap(WASM_STOP);
  m3ApiReturn(0)
}
m3ApiRawFunction(wRead) {
  m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, fd) m3ApiGetArgMem(uint32_t*, iov) m3ApiGetArg(uint32_t, n) m3ApiGetArgMem(uint32_t*, done)
  if (fd != 0) m3ApiReturn(WASI_BADF)
  m3ApiCheckMem(iov, (uint64_t)n * 8); m3ApiCheckMem(done, 4);
  Wasm& w = *wasmNow;
  uint32_t t = 0;
  for (uint32_t i = 0; i < n; i++) {
    char* p = (char*)m3ApiOffsetToPtr(m3ApiReadMem32(iov + i * 2));
    uint32_t k = m3ApiReadMem32(iov + i * 2 + 1);
    m3ApiCheckMem(p, k);
    k = min<uint32_t>(k, w.input.length() - w.inPos);
    memcpy(p, w.input.c_str() + w.inPos, k);
    w.inPos += k;
    t += k;
  }
  m3ApiWriteMem32(done, t);
  m3ApiReturn(0)
}
m3ApiRawFunction(wFdstat) {      // a character device that can be read or written
  m3ApiReturnType(uint32_t) m3ApiGetArg(uint32_t, fd) m3ApiGetArgMem(uint8_t*, p)
  if (fd > 2) m3ApiReturn(WASI_BADF)
  m3ApiCheckMem(p, 24);
  memset(p, 0, 24);
  p[0] = 2;
  uint64_t rights = fd ? 64 : 2;
  memcpy(p + 8, &rights, 8);
  m3ApiReturn(0)
}
static M3Result wasmDelay(int64_t us) {
  int64_t end = esp_timer_get_time() + us;
  for (int64_t d; (d = end - esp_timer_get_time()) > 0;) {
    if (wasmNow->pace.check(*wasmNow->st)) return wasmNow->st->stop ? WASM_STOP : WASM_TIME;
    if (d >= 1000) delay(min<int64_t>(20, d / 1000)); else delayMicroseconds(d);
  }
  return m3Err_none;
}
m3ApiRawFunction(wPoll) {        // sleeping: waits for the shortest clock of the list
  m3ApiReturnType(uint32_t) m3ApiGetArgMem(uint8_t*, in) m3ApiGetArgMem(uint8_t*, ev) m3ApiGetArg(uint32_t, n) m3ApiGetArgMem(uint32_t*, done)
  m3ApiCheckMem(in, (uint64_t)n * 48); m3ApiCheckMem(ev, (uint64_t)n * 32); m3ApiCheckMem(done, 4);
  int best = -1;
  int64_t us = INT64_MAX;
  for (uint32_t i = 0; i < n; i++) {
    uint8_t* s = in + i * 48;
    if (s[8]) continue;          // only clocks
    uint64_t t;
    memcpy(&t, s + 24, 8);
    int64_t d = t / 1000;
    if (s[40] & 1) {             // an absolute time
      struct timeval tv;
      gettimeofday(&tv, nullptr);
      d -= s[16] == 0 ? tv.tv_sec * 1000000ll + tv.tv_usec : esp_timer_get_time();
    }
    if (d < us) { us = d; best = i; }
  }
  if (best < 0) m3ApiReturn(WASI_NOSYS)
  if (M3Result r = wasmDelay(us)) m3ApiTrap(r);
  uint8_t ud[8];
  memcpy(ud, in + best * 48, 8);
  memset(ev, 0, 32);
  memcpy(ev, ud, 8);
  m3ApiWriteMem32(done, 1);
  m3ApiReturn(0)
}
// the module "liftcate"
static const char NO_GPIO[] = "gpio is off: start with -g", NO_SHELL[] = "the shell is off: start with -s", BAD_PIN[] = "bad pin";
#define GPIO_PIN(p) { if (!wasmNow->gpio) m3ApiTrap(NO_GPIO); if (!hwPinOk(p)) m3ApiTrap(BAD_PIN); }
m3ApiRawFunction(lMode) {        // 0 input, 1 output, 2 input with pull-up, 3 open drain
  m3ApiGetArg(int32_t, pin) m3ApiGetArg(int32_t, m)
  GPIO_PIN(pin)
  hwMode(pin, m == 1 ? 'O' : m == 2 ? 'U' : m == 3 ? 'D' : 'I');
  m3ApiSuccess()
}
m3ApiRawFunction(lWrite) { m3ApiGetArg(int32_t, pin) m3ApiGetArg(int32_t, v) GPIO_PIN(pin) hwWrite(pin, v != 0); m3ApiSuccess() }
m3ApiRawFunction(lRead) { m3ApiReturnType(int32_t) m3ApiGetArg(int32_t, pin) GPIO_PIN(pin) m3ApiReturn(digitalRead(pin)) }
m3ApiRawFunction(lAdc) { m3ApiReturnType(int32_t) m3ApiGetArg(int32_t, pin) GPIO_PIN(pin) m3ApiReturn(analogRead(pin)) }
m3ApiRawFunction(lDelay) { m3ApiGetArg(uint32_t, ms) return wasmDelay(ms * 1000ll); }
m3ApiRawFunction(lMillis) { m3ApiReturnType(uint32_t) m3ApiReturn(millis()) }
m3ApiRawFunction(lPrint) {
  m3ApiGetArgMem(const char*, p) m3ApiGetArg(uint32_t, n)
  m3ApiCheckMem(p, n);
  for (uint32_t j = 0; j < n; j += 1024) wasmNow->st->write(p + j, min<uint32_t>(1024, n - j));
  m3ApiSuccess()
}
m3ApiRawFunction(lSh) {          // sh(command, length, buffer, size) -> length of the whole answer
  m3ApiReturnType(int32_t) m3ApiGetArgMem(const char*, p) m3ApiGetArg(uint32_t, n) m3ApiGetArgMem(char*, o) m3ApiGetArg(uint32_t, cap)
  if (!wasmNow->shell) m3ApiTrap(NO_SHELL);
  m3ApiCheckMem(p, n); m3ApiCheckMem(o, cap);
  String ans;
  if (!wasmNow->st->ask('s', STR(p, n), String(), ans)) m3ApiTrap(WASM_STOP);
  memcpy(o, ans.c_str(), min<uint32_t>(cap, ans.length()));
  m3ApiReturn(ans.length())
}
struct HostFn { const char *name, *sig; M3RawCall fn; };
static const HostFn WASI_FN[] = {
  {"proc_exit", "v(i)", wExit}, {"args_sizes_get", "i(**)", wArgSizes}, {"args_get", "i(**)", wArgs},
  {"environ_sizes_get", "i(**)", wEnvSizes}, {"environ_get", "i(**)", wOk}, {"clock_time_get", "i(iI*)", wClock},
  {"clock_res_get", "i(i*)", wClockRes}, {"random_get", "i(*i)", wRandom}, {"fd_write", "i(i*i*)", wWrite},
  {"fd_read", "i(i*i*)", wRead}, {"fd_fdstat_get", "i(i*)", wFdstat}, {"poll_oneoff", "i(**i*)", wPoll}, {"sched_yield", "i()", wOk},
  {"fd_close", "i(i)", wOk}, {"fd_seek", "i(iIi*)", wBadf}, {"fd_tell", "i(i*)", wBadf}, {"fd_prestat_get", "i(i*)", wBadf},
  {"fd_prestat_dir_name", "i(i*i)", wBadf}, {"fd_fdstat_set_flags", "i(ii)", wOk}, {"fd_filestat_get", "i(i*)", wBadf},
  {"fd_filestat_set_size", "i(iI)", wBadf}, {"fd_sync", "i(i)", wOk}, {"fd_datasync", "i(i)", wOk}, {"fd_advise", "i(iIIi)", wBadf},
  {"fd_allocate", "i(iII)", wBadf}, {"fd_pread", "i(i*iI*)", wBadf}, {"fd_pwrite", "i(i*iI*)", wBadf}, {"fd_readdir", "i(i*iI*)", wBadf},
  {"fd_renumber", "i(ii)", wBadf}, {"path_open", "i(ii*iiIIi*)", wNosys}, {"path_filestat_get", "i(ii*i*)", wNosys},
  {"path_create_directory", "i(i*i)", wNosys}, {"path_remove_directory", "i(i*i)", wNosys}, {"path_unlink_file", "i(i*i)", wNosys},
  {"path_rename", "i(i*ii*i)", wNosys}, {"path_readlink", "i(i*i*i*)", wNosys},
};
static const HostFn LC_FN[] = {
  {"gpio_mode", "v(ii)", lMode}, {"gpio_write", "v(ii)", lWrite}, {"gpio_read", "i(i)", lRead}, {"adc_read", "i(i)", lAdc},
  {"delay", "v(i)", lDelay}, {"millis", "i()", lMillis}, {"print", "v(*i)", lPrint}, {"sh", "i(*i*i)", lSh},
};
static M3Result linkAll(IM3Module m) {
  for (const char* mod : {"wasi_snapshot_preview1", "wasi_unstable", "liftcate"}) {
    bool own = mod[0] == 'l';
    const HostFn* t = own ? LC_FN : WASI_FN;
    for (int i = own ? sizeof LC_FN / sizeof LC_FN[0] : sizeof WASI_FN / sizeof WASI_FN[0]; i--;) {
      M3Result r = m3_LinkRawFunction(m, mod, t[i].name, t[i].sig, t[i].fn);
      if (r && r != m3Err_functionLookupFailed) return r;
    }
  }
  return m3Err_none;
}
static String wasmValue(M3ValueType t, const void* p) {
  if (t == c_m3Type_i32) return String(*(const int32_t*)p);
  if (t == c_m3Type_i64) return String((long long)*(const int64_t*)p);
  if (t == c_m3Type_f32) return String(*(const float*)p, 6);
  if (t == c_m3Type_f64) return String(*(const double*)p, 6);
  return F("?");
}
static int wasmRun(Wasm& w, const uint8_t* d, size_t n, const String& func, uint32_t memKB, uint32_t stackKB) {
  IM3Environment env = m3_NewEnvironment();
  IM3Runtime rt = env ? m3_NewRuntime(env, stackKB * 1024, nullptr) : nullptr;
  IM3Module mod = nullptr;
  IM3Function f = nullptr;
  M3Result r = rt ? m3Err_none : m3Err_mallocFailed;
  String res;
  if (!r) r = m3_SetResourceLimit(rt, c_m3Limit_MemoryBytes, memKB * 1024ull);
  if (!r) r = m3_ParseModule(env, &mod, d, n);
  if (!r) r = m3_LoadModule(rt, mod);          // the runtime owns the module now, also after an error
  if (!r) r = linkAll(mod);
  if (!r) r = m3_FindFunction(&f, rt, func.length() ? func.c_str() : "_start");
  if (!r) {
    if (!func.length()) {
      if (m3_GetArgCount(f)) r = "_start takes no arguments";
      else r = m3_CallV(f);
    } else {
      std::vector<const char*> a;
      for (auto& x : w.args) a.push_back(x.c_str());
      if (a.size() != m3_GetArgCount(f)) { res = String(F("wasm: ")) + func + F(" takes ") + m3_GetArgCount(f) + F(" arguments\n"); r = WASM_EXIT; w.exitCode = 1; }
      else r = m3_CallArgv(f, a.size(), a.data());
    }
  }
  if (!r && func.length()) {
    int k = m3_GetRetCount(f);
    std::vector<uint64_t> v(k + 1);
    std::vector<const void*> p;
    for (auto& x : v) p.push_back(&x);
    if (k && !(r = m3_GetResults(f, k, p.data()))) for (int i = 0; i < k; i++) res += wasmValue(m3_GetRetType(f, i), &v[i]) + (i + 1 < k ? ' ' : '\n');
  }
  int rc = w.exitCode;
  if (r && r != WASM_EXIT) {
    rc = 1;
    if (r != WASM_STOP) {
      res += String(F("wasm: ")) + r;
      M3ErrorInfo e = {};
      if (rt) m3_GetErrorInfo(rt, &e);
      if (e.message && e.message[0]) res += String(F(" (")) + e.message + ')';
      res += '\n';
    }
  }
  if (res.length()) w.st->print(res);
  if (rt) m3_FreeRuntime(rt);
  if (env) m3_FreeEnvironment(env);
  return rc;
}
// imports, exports and memory, read from the file itself
static String wasmInfo(const uint8_t* d, size_t n) {
  String o;
  size_t p = 8;
  auto leb = [&]() { uint32_t v = 0; for (int s = 0; p < n && s < 35; s += 7) { uint8_t b = d[p++]; v |= (uint32_t)(b & 127) << s; if (!(b & 128)) break; } return v; };
  auto name = [&]() { uint32_t k = leb(); String s; if (p + k <= n && k < 200) s.concat((const char*)d + p, k); p += k; return s; };
  static const char* const KIND[] = {"func", "table", "memory", "global", "tag"};
  while (p < n) {
    uint8_t id = d[p++];
    uint32_t len = leb();
    size_t end = p + len;
    if (end > n) { o += F("(damaged)\n"); break; }
    if (id == 2 || id == 7) {
      for (uint32_t c = leb(); c-- && p < end;) {
        String a = name(), b = id == 2 ? name() : String();
        uint8_t k = p < end ? d[p++] : 0;
        o += String(id == 2 ? F("import ") : F("export ")) + (k < 5 ? KIND[k] : "?") + ' ' + a + (id == 2 ? "." + b : String()) + '\n';
        if (id == 7) leb();
        else if (k == 0) leb();
        else if (k == 3) p += 2;
        else { if (k == 1) p++; uint8_t f = d[p++]; leb(); if (f & 1) leb(); }
      }
    } else if (id == 5 && leb()) {
      uint8_t f = d[p++];
      uint32_t a = leb();
      o += String(F("memory ")) + a * 64 + F(" KB");
      if (f & 1) o += String(F(", at most ")) + leb() * 64 + F(" KB");
      o += '\n';
    }
    p = end;
  }
  return o;
}
static StepCmd* wasmNew(ShellCtx& s, int argc, String* argv, const String* in) {
  long mem = 2048, sec = 0;
  Wasm w0;
  int i = 2;
  String sub = argc > 1 ? argv[1] : String(), func;
  bool okOpt = sub == "run" || sub == "call" || sub == "info";
  for (; okOpt && i < argc && argv[i][0] == '-'; i++) {
    if (argv[i] == "-g") w0.gpio = true;
    else if (argv[i] == "-s") w0.shell = true;
    else if (argv[i] == "-m" && numArg(i, argc, argv, mem)) {}
    else if (argv[i] == "-t" && numArg(i, argc, argv, sec)) {}
    else okOpt = false;
  }
  if (!okOpt || i + (sub == "call") >= argc)
    return new EngFail(F("usage: wasm run [options] FILE [args]         run a WASI program (C, Rust, Zig, TinyGo...)\n"
                         "       wasm call [options] FILE FUNC [args]   call one exported function, show its result\n"
                         "       wasm info FILE                         imports, exports, memory\n"
                         "  -m KB  most memory (2048)   -t SEC  time limit   -g  may use GPIO   -s  may run shell commands\n"
                         "Without -g and -s the program can only compute, print and read its input."));
  String path = P(argv[i++]);
  if (!permCanRead(s.user, path)) return new EngFail("wasm: " + path + F(": Permission denied"));
  File f = LittleFS.open(path, "r");
  if (!f || f.isDirectory()) return new EngFail("wasm: " + path + F(": No such file"));
  size_t n = f.size();
  auto d = std::make_shared<PsMem>(n + 1);
  if (!d->p || f.read(d->p, n) != n) return new EngFail(F("wasm: the file does not fit in memory"));
  f.close();
  if (n < 8 || memcmp(d->p, "\0asm\1\0\0\0", 8)) return new EngFail("wasm: " + path + F(": not a WebAssembly file"));
  if (sub == "info") {
    struct Text : StepCmd { String t; int step(Print& o, uint32_t&) override { o.print(t); return 0; } };
    Text* t = new Text;
    t->t = wasmInfo(d->p, n);
    return t;
  }
  if (sub == "call") func = argv[i++]; else w0.args.push_back(fsBasename(path));
  for (; i < argc; i++) w0.args.push_back(argv[i]);
  if (in) w0.input = *in;
  if (wasmBusy) return new EngFail(F("wasm: another program is running"));
  wasmBusy = true;
  engFailed = false;
  mem = constrain(mem, 64L, 7168L);
  auto w = std::make_shared<Wasm>(std::move(w0));
  // The interpreter uses about 40 bytes of stack for each operation up to the next loop turn or
  // return, so it gets a lot of PSRAM; what is below lc_wasm_stack_end is kept for the functions of this file
  StepCmd* t = engStart(s, "wasm", 512 * 1024, [=](EngState& st) {
    char here;
    lc_wasm_stack_end = &here - 480 * 1024;
    w->st = &st;
    if (sec) w->pace.end = max<uint32_t>(1, millis() + sec * 1000);
    wasmNow = w.get();
    int rc = wasmRun(*w, d->p, n, func, mem, 64);
    wasmNow = nullptr;
    wasmBusy = false;
    return rc;
  });
  if (engFailed) wasmBusy = false;
  return t;
}

// ----------------------------------------------------------------
StepCmd* engineStepNew(ShellCtx& s, int argc, String* argv, const String* in) {
  if (argv[0] == "js") return jsNew(s, argc, argv, in);
  if (argv[0] == "wasm") return wasmNew(s, argc, argv, in);
  return sqlStepNew(s, argc, argv, in);
}
int cmd_engine(ARGS) { return stepCmdRun(engineStepNew(s, argc, argv, in), out); }
#endif
