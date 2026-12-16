// lc_lpy.cpp : lpy - a small Python subset for liftcate.
//
// The source is compiled once into compact bytecode (no syntax tree is kept),
// then a stack VM runs it in time slices. That keeps RAM use low (the source
// text can be freed after compiling) and lets a Python program share the CPU
// with the shell, servers and other jobs.
//
// Supported: int/float/str/list/tuple/dict/None/bool, + - * / // % ** & | ^ ~ << >>,
// comparisons, and/or/not, in, x if c else y, f-strings, "%" and str.format,
// if/elif/else, while, for, break/continue, def (defaults, keyword args),
// global, return, try/except/raise, assert, with, del, import/from,
// list comprehensions, slices, tuple unpacking.
// Not supported: classes, lambda, generators, closures, *args/**kwargs, sets.
#include "lc_lpy.h"
#include <vector>
#include <algorithm>
#include <math.h>
#include <time.h>
#include <LittleFS.h>
#include "lc_fs.h"
#include "lc_job.h"

// ============================================================ values
enum VT : uint8_t { T_UNDEF, T_NONE, T_BOOL, T_INT, T_FLOAT, T_FUNC, T_BUILTIN, T_MODULE,
                    T_STR, T_LIST, T_DICT, T_RANGE, T_ITER, T_FILE };
static inline bool isObjT(uint8_t t) { return t >= T_STR; }

struct LObj { int16_t rc = 0; virtual ~LObj() {} };

struct Value {
  uint8_t t;
  union U { int32_t i; float f; LObj* o; } u;
  Value() : t(T_NONE) { u.o = nullptr; u.i = 0; }
  Value(const Value& v) : t(v.t), u(v.u) { if (isObjT(t)) u.o->rc++; }
  Value(Value&& v) noexcept : t(v.t), u(v.u) { v.t = T_NONE; }
  ~Value() { release(); }
  Value& operator=(const Value& v) {
    if (isObjT(v.t)) v.u.o->rc++;
    release();
    t = v.t; u = v.u;
    return *this;
  }
  Value& operator=(Value&& v) noexcept {
    if (this != &v) { release(); t = v.t; u = v.u; v.t = T_NONE; }
    return *this;
  }
  void release() { if (isObjT(t) && --u.o->rc <= 0) delete u.o; t = T_NONE; }
};

struct StrObj : LObj { String s; };
struct ListObj : LObj { std::vector<Value> v; bool tuple = false; };
struct DictObj : LObj { std::vector<Value> k, v; };
struct RangeObj : LObj { int32_t a = 0, b = 0, s = 1; };
struct IterObj : LObj { Value src; int32_t i = 0; };
struct FileObj : LObj { String path; char mode = 'r'; };

#define SSTR(v) (((StrObj*)(v).u.o)->s)
#define LST(v) ((ListObj*)(v).u.o)
#define DCT(v) ((DictObj*)(v).u.o)

static Value mkObj(uint8_t t, LObj* o) { Value v; v.t = t; v.u.o = o; o->rc = 1; return v; }
static Value mkInt(int32_t i) { Value v; v.t = T_INT; v.u.i = i; return v; }
static Value mkFloat(float f) { Value v; v.t = T_FLOAT; v.u.f = f; return v; }
static Value mkBool(bool b) { Value v; v.t = T_BOOL; v.u.i = b; return v; }
static Value mkTag(uint8_t t, int32_t i) { Value v; v.t = t; v.u.i = i; return v; }
static Value mkStr(const String& s) { StrObj* o = new StrObj(); o->s = s; return mkObj(T_STR, o); }
static ListObj* newList(Value& out, bool tuple = false) {
  ListObj* l = new ListObj(); l->tuple = tuple; out = mkObj(T_LIST, l); return l;
}
static DictObj* newDict(Value& out) { DictObj* d = new DictObj(); out = mkObj(T_DICT, d); return d; }

// ============================================================ name tables (in flash)
#define LPY_FUNCS(X) \
  X(F_print, "print") X(F_len, "len") X(F_str, "str") X(F_int, "int") X(F_float, "float") \
  X(F_bool, "bool") X(F_range, "range") X(F_abs, "abs") X(F_min, "min") X(F_max, "max") \
  X(F_sum, "sum") X(F_input, "input") X(F_type, "type") X(F_list, "list") X(F_tuple, "tuple") \
  X(F_dict, "dict") X(F_ord, "ord") X(F_chr, "chr") X(F_round, "round") X(F_sorted, "sorted") \
  X(F_reversed, "reversed") X(F_enumerate, "enumerate") X(F_zip, "zip") X(F_repr, "repr") \
  X(F_hex, "hex") X(F_bin, "bin") X(F_any, "any") X(F_all, "all") X(F_divmod, "divmod") \
  X(F_pow, "pow") X(F_open, "open") X(F_exit, "exit") X(F_sleep, "sleep") X(F_sleep_ms, "sleep_ms") \
  X(F_ticks_ms, "ticks_ms") \
  X(F_tsleep, "time.sleep") X(F_tsleep_ms, "time.sleep_ms") X(F_ttime, "time.time") \
  X(F_tticks, "time.ticks_ms") X(F_tdiff, "time.ticks_diff") X(F_tmono, "time.monotonic") \
  X(F_tlocal, "time.localtime") \
  X(F_sqrt, "math.sqrt") X(F_sin, "math.sin") X(F_cos, "math.cos") X(F_tan, "math.tan") \
  X(F_atan2, "math.atan2") X(F_floor, "math.floor") X(F_ceil, "math.ceil") X(F_log, "math.log") \
  X(F_exp, "math.exp") X(F_fabs, "math.fabs") X(F_mpow, "math.pow") \
  X(F_randint, "random.randint") X(F_random, "random.random") X(F_choice, "random.choice") \
  X(F_uniform, "random.uniform") \
  X(F_system, "os.system") X(F_popen, "os.popen") X(F_listdir, "os.listdir") X(F_getenv, "os.getenv") \
  X(F_remove, "os.remove") X(F_mkdir, "os.mkdir") X(F_getcwd, "os.getcwd") X(F_rename, "os.rename") \
  X(F_exists, "os.exists") X(F_sexit, "sys.exit") \
  X(F_gmode, "gpio.mode") X(F_gwrite, "gpio.write") X(F_gread, "gpio.read") X(F_gadc, "gpio.adc") \
  X(F_gpwm, "gpio.pwm") X(F_gled, "gpio.led")

#define LPY_CONSTS(X) \
  X(C_pi, "math.pi") X(C_e, "math.e") X(C_argv, "sys.argv") X(C_platform, "sys.platform") \
  X(C_osname, "os.name") X(C_out, "gpio.OUT") X(C_in, "gpio.IN") X(C_pullup, "gpio.PULLUP") \
  X(C_high, "gpio.HIGH") X(C_low, "gpio.LOW") X(C_led, "gpio.LED")

#define LPY_MODULES(X) X(MD_time, "time") X(MD_math, "math") X(MD_random, "random") \
  X(MD_os, "os") X(MD_sys, "sys") X(MD_gpio, "gpio")

#define LPY_METHODS(X) \
  X(M_append, "append") X(M_pop, "pop") X(M_insert, "insert") X(M_remove, "remove") \
  X(M_index, "index") X(M_count, "count") X(M_sort, "sort") X(M_reverse, "reverse") \
  X(M_extend, "extend") X(M_clear, "clear") X(M_copy, "copy") X(M_keys, "keys") \
  X(M_values, "values") X(M_items, "items") X(M_get, "get") X(M_update, "update") \
  X(M_upper, "upper") X(M_lower, "lower") X(M_strip, "strip") X(M_lstrip, "lstrip") \
  X(M_rstrip, "rstrip") X(M_split, "split") X(M_join, "join") X(M_replace, "replace") \
  X(M_startswith, "startswith") X(M_endswith, "endswith") X(M_find, "find") X(M_format, "format") \
  X(M_isdigit, "isdigit") X(M_isalpha, "isalpha") X(M_read, "read") X(M_write, "write") \
  X(M_readlines, "readlines") X(M_close, "close") X(M_splitlines, "splitlines")

#define X_ENUM(id, s) id,
#define X_STR(id, s) s "|"
enum FuncId { LPY_FUNCS(X_ENUM) F_COUNT };
enum ConstId { LPY_CONSTS(X_ENUM) C_COUNT };
enum ModId { LPY_MODULES(X_ENUM) MD_COUNT };
enum MethId { LPY_METHODS(X_ENUM) M_COUNT };
static const char T_FUNCS[] PROGMEM = LPY_FUNCS(X_STR);
static const char T_CONSTS[] PROGMEM = LPY_CONSTS(X_STR);
static const char T_MODS[] PROGMEM = LPY_MODULES(X_STR);
static const char T_METHS[] PROGMEM = LPY_METHODS(X_STR);

static int tblFind(PGM_P tbl, const char* name) {
  size_t n = strlen(name);
  int idx = 0;
  PGM_P p = tbl;
  for (;;) {
    if (!pgm_read_byte(p)) return -1;
    size_t i = 0;
    while (i < n && (char)pgm_read_byte(p + i) == name[i]) i++;
    char e = pgm_read_byte(p + i);
    if (i == n && e == '|') return idx;
    char c;
    while ((c = pgm_read_byte(p)) && c != '|') p++;
    if (!c) return -1;
    p++;
    idx++;
  }
}

static String tblName(PGM_P tbl, int idx) {
  PGM_P p = tbl;
  while (idx > 0) {
    char c;
    while ((c = pgm_read_byte(p)) && c != '|') p++;
    if (!c) return String();
    p++;
    idx--;
  }
  String s;
  char c;
  while ((c = pgm_read_byte(p)) && c != '|') { s += c; p++; }
  return s;
}

// ============================================================ VM state
enum Op : uint8_t {
  O_END, O_LINE, O_CONST, O_LOAD, O_STOREL, O_STOREG, O_POP, O_DUP2, O_BIN, O_NOT, O_NEG, O_INV,
  O_INDEX, O_STOREIDX, O_DELIDX, O_SLICE, O_LIST, O_DICT, O_LISTAPPEND, O_JMP, O_JF, O_JFK, O_JTK,
  O_ITER, O_FORITER, O_UNPACK, O_CALL, O_CALLM, O_ATTR, O_RET, O_MAKEFUNC, O_SETUPEXC, O_POPEXC,
  O_EXCMATCH, O_RAISE, O_RERAISE, O_TOSTR, O_FMT
};
enum BinOp : uint8_t {
  A_ADD, A_SUB, A_MUL, A_DIV, A_FDIV, A_MOD, A_POW, A_LSH, A_RSH, A_AND, A_OR, A_XOR,
  A_EQ, A_NE, A_LT, A_LE, A_GT, A_GE, A_IN, A_NOTIN
};

struct FuncInfo {
  uint16_t name = 0;
  uint32_t addr = 0;
  std::vector<uint16_t> params;
  std::vector<int16_t> defs;  // constant index of default value, -1 = required
};
struct Frame {
  uint32_t ret = 0;
  uint16_t base = 0;
  std::vector<uint16_t> ln;   // local names
  std::vector<Value> lv;      // local values
};
struct Handler { uint32_t pc; uint16_t frames; uint16_t sp; };

struct LpyVM {
  std::vector<uint8_t> code;
  std::vector<Value> consts;
  std::vector<String> names;
  std::vector<int8_t> mcache;
  std::vector<FuncInfo> funcs;
  std::vector<Value> globals;
  std::vector<Value> stack;
  std::vector<Frame> frames;
  std::vector<Handler> handlers;
  uint32_t pc = 0;
  uint16_t line = 0;
  bool signal = false;          // one of the flags below is set
  bool err = false, exitReq = false, yieldReq = false, inputPending = false, waiting = false;
  uint32_t sleepMs = 0;
  int exitCode = 0;
  String etype, emsg;
  ShellCtx* ctx = nullptr;
  Print* out = nullptr;
  String* args = nullptr;
  int nargs = 0;
  bool sync = false;
};

static void lfail(LpyVM& vm, const __FlashStringHelper* type, const String& msg) {
  if (vm.err) return;
  vm.err = true;
  vm.signal = true;
  vm.etype = type;
  vm.emsg = msg;
}
#define TYPEERR(m) lfail(vm, F("TypeError"), m)
#define VALERR(m) lfail(vm, F("ValueError"), m)

// ============================================================ helpers
static const __FlashStringHelper* typeName(const Value& v) {
  switch (v.t) {
    case T_NONE: return F("NoneType");
    case T_BOOL: return F("bool");
    case T_INT: return F("int");
    case T_FLOAT: return F("float");
    case T_STR: return F("str");
    case T_LIST: return LST(v)->tuple ? F("tuple") : F("list");
    case T_DICT: return F("dict");
    case T_RANGE: return F("range");
    case T_FUNC: return F("function");
    case T_BUILTIN: return F("builtin_function");
    case T_MODULE: return F("module");
    case T_FILE: return F("file");
    case T_ITER: return F("iterator");
  }
  return F("undefined");
}
static inline bool isNum(const Value& v) { return v.t == T_INT || v.t == T_FLOAT || v.t == T_BOOL; }
static inline bool isIntish(const Value& v) { return v.t == T_INT || v.t == T_BOOL; }
static inline float asF(const Value& v) { return v.t == T_FLOAT ? v.u.f : (float)v.u.i; }
static inline int32_t asI(const Value& v) { return v.t == T_FLOAT ? (int32_t)v.u.f : v.u.i; }

static bool truthy(const Value& v) {
  switch (v.t) {
    case T_NONE: case T_UNDEF: return false;
    case T_BOOL: case T_INT: return v.u.i != 0;
    case T_FLOAT: return v.u.f != 0;
    case T_STR: return SSTR(v).length() > 0;
    case T_LIST: return !LST(v)->v.empty();
    case T_DICT: return !DCT(v)->k.empty();
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      return r->s > 0 ? r->a < r->b : r->a > r->b;
    }
  }
  return true;
}

// UTF-8 aware string length / offsets, so len("你好") == 2
static int u8len(const String& s) {
  int n = 0;
  for (unsigned i = 0; i < s.length(); i++) if ((s[i] & 0xC0) != 0x80) n++;
  return n;
}
static int u8off(const String& s, int idx) {
  int n = 0;
  for (unsigned i = 0; i < s.length(); i++) {
    if ((s[i] & 0xC0) != 0x80) {
      if (n == idx) return i;
      n++;
    }
  }
  return s.length();
}

static String fmtFloat(float f) {
  if (isnan(f)) return F("nan");
  if (isinf(f)) return f < 0 ? F("-inf") : F("inf");
  float a = fabsf(f);
  if (a != 0 && (a >= 1e15f || a < 1e-4f)) {
    int e = (int)floorf(log10f(a));
    float m = f / powf(10, e);
    if (fabsf(m) >= 9.9999995f) { m /= 10; e++; }
    String s = String(m, 6);
    while (s.endsWith("0")) s.remove(s.length() - 1);
    if (s.endsWith(".")) s.remove(s.length() - 1);
    char buf[8];
    snprintf(buf, sizeof(buf), "e%c%02d", e < 0 ? '-' : '+', abs(e));
    return s + buf;
  }
  if (f == floorf(f) && a < 1e7f) return String((long)f) + F(".0");
  String s;
  for (int d = 1; d <= 8; d++) {
    s = String(f, d);
    if (strtof(s.c_str(), nullptr) == f) break;
  }
  while (s.endsWith("0") && s.indexOf('.') >= 0 && !s.endsWith(".0")) s.remove(s.length() - 1);
  return s;
}

static void reprTo(String& o, const Value& v, bool q);

static String quoteStr(const String& s) {
  char qc = (s.indexOf('\'') >= 0 && s.indexOf('"') < 0) ? '"' : '\'';
  String o;
  o.reserve(s.length() + 2);
  o += qc;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\n') o += F("\\n");
    else if (c == '\t') o += F("\\t");
    else if (c == '\r') o += F("\\r");
    else if (c == '\\') o += F("\\\\");
    else if (c == qc) { o += '\\'; o += c; }
    else o += c;
  }
  o += qc;
  return o;
}

static void reprTo(String& o, const Value& v, bool q) {
  switch (v.t) {
    case T_NONE: o += F("None"); return;
    case T_BOOL: o += v.u.i ? F("True") : F("False"); return;
    case T_INT: o += String(v.u.i); return;
    case T_FLOAT: o += fmtFloat(v.u.f); return;
    case T_STR: if (q) o += quoteStr(SSTR(v)); else o += SSTR(v); return;
    case T_LIST: {
      ListObj* l = LST(v);
      o += l->tuple ? '(' : '[';
      for (size_t i = 0; i < l->v.size(); i++) {
        if (i) o += F(", ");
        if (l->v[i].t == T_LIST && l->v[i].u.o == v.u.o) o += F("[...]");
        else reprTo(o, l->v[i], true);
      }
      if (l->tuple && l->v.size() == 1) o += ',';
      o += l->tuple ? ')' : ']';
      return;
    }
    case T_DICT: {
      DictObj* d = DCT(v);
      o += '{';
      for (size_t i = 0; i < d->k.size(); i++) {
        if (i) o += F(", ");
        reprTo(o, d->k[i], true);
        o += F(": ");
        reprTo(o, d->v[i], true);
      }
      o += '}';
      return;
    }
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      o += F("range(");
      o += String(r->a) + F(", ") + String(r->b);
      if (r->s != 1) o += String(F(", ")) + String(r->s);
      o += ')';
      return;
    }
    case T_BUILTIN: o += F("<built-in function "); o += tblName(T_FUNCS, v.u.i); o += '>'; return;
    case T_MODULE: o += F("<module '"); o += tblName(T_MODS, v.u.i); o += F("'>"); return;
    case T_FUNC: o += F("<function>"); return;
    case T_FILE: o += F("<file '"); o += ((FileObj*)v.u.o)->path; o += F("'>"); return;
    default: o += '<'; o += typeName(v); o += '>'; return;
  }
}
static String toStr(const Value& v) { String s; reprTo(s, v, false); return s; }
static String toRepr(const Value& v) { String s; reprTo(s, v, true); return s; }

static bool eqv(const Value& a, const Value& b) {
  if (isNum(a) && isNum(b)) {
    if (isIntish(a) && isIntish(b)) return a.u.i == b.u.i;
    return asF(a) == asF(b);
  }
  if (a.t != b.t) return false;
  switch (a.t) {
    case T_NONE: return true;
    case T_STR: return SSTR(a) == SSTR(b);
    case T_LIST: {
      ListObj *x = LST(a), *y = LST(b);
      if (x == y) return true;
      if (x->v.size() != y->v.size()) return false;
      for (size_t i = 0; i < x->v.size(); i++) if (!eqv(x->v[i], y->v[i])) return false;
      return true;
    }
    case T_DICT: {
      DictObj *x = DCT(a), *y = DCT(b);
      if (x->k.size() != y->k.size()) return false;
      for (size_t i = 0; i < x->k.size(); i++) {
        bool found = false;
        for (size_t j = 0; j < y->k.size(); j++)
          if (eqv(x->k[i], y->k[j])) { found = eqv(x->v[i], y->v[j]); break; }
        if (!found) return false;
      }
      return true;
    }
    case T_FUNC: case T_BUILTIN: case T_MODULE: return a.u.i == b.u.i;
    default: return a.u.o == b.u.o;
  }
}

// returns -1/0/1; sets an error for unorderable types
static int cmpv(LpyVM& vm, const Value& a, const Value& b) {
  if (isNum(a) && isNum(b)) {
    if (isIntish(a) && isIntish(b)) return a.u.i < b.u.i ? -1 : a.u.i > b.u.i;
    float x = asF(a), y = asF(b);
    return x < y ? -1 : x > y;
  }
  if (a.t == T_STR && b.t == T_STR) {
    int c = SSTR(a).compareTo(SSTR(b));
    return c < 0 ? -1 : c > 0;
  }
  if (a.t == T_LIST && b.t == T_LIST) {
    ListObj *x = LST(a), *y = LST(b);
    for (size_t i = 0; i < x->v.size() && i < y->v.size(); i++) {
      int c = cmpv(vm, x->v[i], y->v[i]);
      if (c) return c;
    }
    return x->v.size() < y->v.size() ? -1 : x->v.size() > y->v.size();
  }
  TYPEERR(String(F("'<' not supported between '")) + typeName(a) + F("' and '") + typeName(b) + "'");
  return 0;
}

static int dictFind(DictObj* d, const Value& k) {
  for (size_t i = 0; i < d->k.size(); i++) if (eqv(d->k[i], k)) return i;
  return -1;
}
static void dictSet(DictObj* d, const Value& k, const Value& v) {
  int i = dictFind(d, k);
  if (i >= 0) d->v[i] = v;
  else { d->k.push_back(k); d->v.push_back(v); }
}

static int32_t rangeLen(RangeObj* r) {
  if (r->s > 0) return r->b > r->a ? (r->b - r->a + r->s - 1) / r->s : 0;
  return r->a > r->b ? (r->a - r->b - r->s - 1) / (-r->s) : 0;
}

// every iterable as a plain vector
static bool toVec(LpyVM& vm, const Value& v, std::vector<Value>& out) {
  switch (v.t) {
    case T_LIST: out = LST(v)->v; return true;
    case T_DICT: out = DCT(v)->k; return true;
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      int32_t n = rangeLen(r);
      if (n > 2000) { lfail(vm, F("MemoryError"), F("range too large for a list")); return false; }
      out.reserve(n);
      for (int32_t i = 0; i < n; i++) out.push_back(mkInt(r->a + i * r->s));
      return true;
    }
    case T_STR: {
      const String& s = SSTR(v);
      unsigned i = 0;
      while (i < s.length()) {
        unsigned j = i + 1;
        while (j < s.length() && (s[j] & 0xC0) == 0x80) j++;
        out.push_back(mkStr(s.substring(i, j)));
        i = j;
      }
      return true;
    }
    case T_FILE: {
      String s = fsReadFile(((FileObj*)v.u.o)->path);
      int st = 0;
      while (st < (int)s.length()) {
        int nl = s.indexOf('\n', st);
        int e = nl < 0 ? s.length() : nl + 1;
        out.push_back(mkStr(s.substring(st, e)));
        st = e;
      }
      return true;
    }
  }
  TYPEERR(String("'") + typeName(v) + F("' object is not iterable"));
  return false;
}

static Value listFrom(std::vector<Value>&& items, bool tuple = false) {
  Value r;
  ListObj* l = newList(r, tuple);
  l->v = std::move(items);
  return r;
}

// ---- formatting: format(value, spec) with [[fill]align][+][0][width][.prec][type]
static String fmtSpec(LpyVM& vm, const Value& v, const String& spec) {
  char fill = ' ', align = 0, type = 0;
  bool zero = false, plus = false;
  int width = 0, prec = -1;
  unsigned i = 0, n = spec.length();
  if (n >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^')) { fill = spec[0]; align = spec[1]; i = 2; }
  else if (n >= 1 && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^')) { align = spec[0]; i = 1; }
  if (i < n && spec[i] == '+') { plus = true; i++; }
  if (i < n && spec[i] == '0') { zero = true; i++; }
  while (i < n && isdigit(spec[i])) width = width * 10 + (spec[i++] - '0');
  if (i < n && spec[i] == ',') i++;
  if (i < n && spec[i] == '.') {
    i++;
    prec = 0;
    while (i < n && isdigit(spec[i])) prec = prec * 10 + (spec[i++] - '0');
  }
  if (i < n) type = spec[i];
  String body;
  bool num = isNum(v);
  switch (type) {
    case 'f': case 'F': case 'e': case 'g':
      if (!num) { VALERR(F("format code for a non-number")); return String(); }
      body = String(asF(v), prec < 0 ? 6 : prec);
      break;
    case '%':
      body = String(asF(v) * 100, prec < 0 ? 6 : prec) + '%';
      break;
    case 'd': case 'n': body = String(asI(v)); break;
    case 'x': body = String((uint32_t)asI(v), HEX); break;
    case 'X': body = String((uint32_t)asI(v), HEX); body.toUpperCase(); break;
    case 'b': body = String((uint32_t)asI(v), BIN); break;
    case 'o': body = String((uint32_t)asI(v), OCT); break;
    case 'c': body = String((char)asI(v)); break;
    default:
      if (v.t == T_FLOAT && prec >= 0) body = String(v.u.f, prec);
      else {
        body = toStr(v);
        if (prec >= 0 && v.t == T_STR && u8len(body) > prec) body = body.substring(0, u8off(body, prec));
      }
  }
  if (plus && num && asF(v) >= 0) body = "+" + body;
  int len = u8len(body);
  if (width > len) {
    int pad = width - len;
    if (zero && !align && num) {
      int at = (body.startsWith("-") || body.startsWith("+")) ? 1 : 0;
      String z;
      for (int k = 0; k < pad; k++) z += '0';
      body = body.substring(0, at) + z + body.substring(at);
    } else {
      if (!align) align = num ? '>' : '<';
      int left = align == '>' ? pad : align == '^' ? pad / 2 : 0;
      String a, b;
      for (int k = 0; k < left; k++) a += fill;
      for (int k = 0; k < pad - left; k++) b += fill;
      body = a + body + b;
    }
  }
  return body;
}

// "..." % args
static String fmtPercent(LpyVM& vm, const String& f, const Value& args) {
  std::vector<Value> av;
  if (args.t == T_LIST && LST(args)->tuple) av = LST(args)->v;
  else av.push_back(args);
  size_t ai = 0;
  String o;
  for (unsigned i = 0; i < f.length(); i++) {
    char c = f[i];
    if (c != '%') { o += c; continue; }
    if (++i >= f.length()) break;
    if (f[i] == '%') { o += '%'; continue; }
    String spec;
    while (i < f.length() && strchr("-+0 ", f[i])) {
      if (f[i] == '-') spec = "<" + spec;
      else if (f[i] == '+') spec += '+';
      else if (f[i] == '0') spec += '0';
      i++;
    }
    while (i < f.length() && (isdigit(f[i]) || f[i] == '.')) spec += f[i++];
    if (i >= f.length()) break;
    char t = f[i];
    if (ai >= av.size()) { TYPEERR(F("not enough arguments for format string")); return o; }
    const Value& a = av[ai++];
    if (t == 'r') o += toRepr(a);
    else {
      if (t == 'i' || t == 'u') t = 'd';
      if (t != 's') spec += t;
      o += fmtSpec(vm, a, spec);
    }
  }
  return o;
}

// ============================================================ lexer
enum TK : uint8_t { K_END, K_NL, K_INDENT, K_DEDENT, K_NAME, K_NUM, K_STR, K_FSTR, K_OP };
struct Tok {
  uint8_t k = K_END;
  String s;
  int32_t iv = 0;
  float fv = 0;
  bool isf = false;
  uint16_t line = 1;
};

struct Lexer {
  const char* p;
  const char* end;
  uint16_t line = 1;
  int depth = 0;
  bool bol = true, sub = false;
  int16_t ind[16];
  int nind = 1, pend = 0;
  String err;
  Lexer(const char* s, size_t n, bool subMode = false) : p(s), end(s + n), sub(subMode) {
    ind[0] = 0;
    if (sub) bol = false;
  }
  void str(Tok& t, bool raw);
  void num(Tok& t);
  void next(Tok& t);
};

void Lexer::str(Tok& t, bool raw) {
  char q = *p;
  bool triple = (p + 2 < end && p[1] == q && p[2] == q);
  p += triple ? 3 : 1;
  String s;
  for (;;) {
    if (p >= end) { err = F("unterminated string"); break; }
    char c = *p;
    if (triple) {
      if (c == q && p + 2 < end && p[1] == q && p[2] == q) { p += 3; break; }
    } else {
      if (c == q) { p++; break; }
      if (c == '\n') { err = F("unterminated string"); break; }
    }
    if (c == '\n') line++;
    if (c == '\\' && !raw && p + 1 < end) {
      char e = p[1];
      p += 2;
      switch (e) {
        case 'n': s += '\n'; break;
        case 't': s += '\t'; break;
        case 'r': s += '\r'; break;
        case 'a': s += '\a'; break;
        case 'b': s += '\b'; break;
        case '0': break;
        case '\n': line++; break;
        case '\\': case '\'': case '"': s += e; break;
        case 'x':
          if (p + 1 < end) {
            char h[3] = {p[0], p[1], 0};
            s += (char)strtol(h, nullptr, 16);
            p += 2;
          }
          break;
        default: s += '\\'; s += e;
      }
      continue;
    }
    s += c;
    p++;
  }
  t.s = s;
}

void Lexer::num(Tok& t) {
  char buf[40];
  int n = 0;
  t.isf = false;
  if (*p == '0' && p + 1 < end && strchr("xXbBoO", p[1])) {
    int base = (p[1] == 'x' || p[1] == 'X') ? 16 : (p[1] == 'b' || p[1] == 'B') ? 2 : 8;
    p += 2;
    while (p < end && (isalnum(*p) || *p == '_') && n < 38) { if (*p != '_') buf[n++] = *p; p++; }
    buf[n] = 0;
    t.iv = (int32_t)strtoul(buf, nullptr, base);
    return;
  }
  while (p < end && n < 38) {
    char c = *p;
    if (isdigit(c) || c == '_') { if (c != '_') buf[n++] = c; p++; }
    else if (c == '.' && !t.isf) { t.isf = true; buf[n++] = c; p++; }
    else if ((c == 'e' || c == 'E') && n > 0) {
      t.isf = true;
      buf[n++] = c;
      p++;
      if (p < end && (*p == '+' || *p == '-')) buf[n++] = *p++;
    } else break;
  }
  buf[n] = 0;
  if (t.isf) { t.fv = strtof(buf, nullptr); return; }
  long long v = strtoll(buf, nullptr, 10);
  if (v > 2147483647LL) { t.isf = true; t.fv = (float)v; }
  else t.iv = (int32_t)v;
}

void Lexer::next(Tok& t) {
  t.s = String();
  if (pend) { pend--; t.k = K_DEDENT; t.line = line; return; }
  if (bol && depth == 0 && !sub) {
    for (;;) {
      int col = 0;
      const char* q = p;
      while (q < end && (*q == ' ' || *q == '\t')) { col = *q == '\t' ? (col / 8 + 1) * 8 : col + 1; q++; }
      if (q >= end) { p = q; break; }
      if (*q == '#' || *q == '\n' || *q == '\r') {
        while (q < end && *q != '\n') q++;
        if (q < end) { q++; line++; }
        p = q;
        continue;
      }
      p = q;
      bol = false;
      t.line = line;
      if (col > ind[nind - 1]) {
        if (nind >= 16) { err = F("too deeply nested"); t.k = K_END; return; }
        ind[nind++] = col;
        t.k = K_INDENT;
        return;
      }
      if (col < ind[nind - 1]) {
        while (nind > 1 && col < ind[nind - 1]) { nind--; pend++; }
        if (col != ind[nind - 1]) err = F("unindent does not match any outer indentation level");
        pend--;
        t.k = K_DEDENT;
        return;
      }
      break;
    }
  }
  for (;;) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
    if (p < end && *p == '#') while (p < end && *p != '\n') p++;
    if (p + 1 < end && *p == '\\' && (p[1] == '\n' || p[1] == '\r')) {
      p++;
      if (*p == '\r') p++;
      if (p < end && *p == '\n') { p++; line++; }
      continue;
    }
    if (p < end && *p == '\n' && (depth > 0 || sub)) { p++; line++; continue; }
    break;
  }
  t.line = line;
  if (p >= end) {
    if (!bol && !sub) { bol = true; t.k = K_NL; return; }
    if (nind > 1) { nind--; t.k = K_DEDENT; return; }
    t.k = K_END;
    return;
  }
  char c = *p;
  if (c == '\n') { p++; line++; bol = true; t.k = K_NL; return; }
  if (isalpha((unsigned char)c) || c == '_' || (c & 0x80)) {
    const char* s = p;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_' || (*p & 0x80))) p++;
    if (p < end && (*p == '\'' || *p == '"') && p - s <= 2) {  // string prefix f r b
      bool f = false, r = false, ok = true;
      for (const char* x = s; x < p; x++) {
        char l = tolower(*x);
        if (l == 'f') f = true; else if (l == 'r') r = true; else if (l != 'b' && l != 'u') ok = false;
      }
      if (ok) { str(t, r); t.k = f ? K_FSTR : K_STR; return; }
    }
    t.k = K_NAME;
    t.s = String();
    t.s.concat(s, p - s);
    return;
  }
  if (isdigit((unsigned char)c) || (c == '.' && p + 1 < end && isdigit((unsigned char)p[1]))) {
    num(t);
    t.k = K_NUM;
    return;
  }
  if (c == '\'' || c == '"') { str(t, false); t.k = K_STR; return; }
  static const char* const OP3[] = {"**=", "//=", ">>=", "<<="};
  static const char* const OP2[] = {"==", "!=", "<=", ">=", "**", "//", "+=", "-=", "*=", "/=", "%=",
                                    "<<", ">>", "&=", "|=", "^=", "->"};
  t.k = K_OP;
  if (p + 2 < end)
    for (auto o : OP3) if (p[0] == o[0] && p[1] == o[1] && p[2] == o[2]) { t.s = o; p += 3; return; }
  if (p + 1 < end)
    for (auto o : OP2) if (p[0] == o[0] && p[1] == o[1]) { t.s = o; p += 2; return; }
  if (strchr("([{", c)) depth++;
  if (strchr(")]}", c) && depth > 0) depth--;
  if (!strchr("+-*/%<>=()[]{},:.;&|^~@", c)) { err = String(F("invalid character '")) + c + "'"; }
  t.s = String(c);
  p++;
}

// ============================================================ compiler
#define KW(x) (tok.k == K_NAME && tok.s.equals(F(x)))

struct Comp {
  LpyVM& vm;
  Lexer* lx;
  Tok tok, ahead;
  bool hasAhead = false, bad = false;
  String err;
  uint16_t errLine = 0;
  int fn = -1;
  std::vector<uint16_t> gdecl;
  struct Loop { bool isFor; uint32_t top; uint8_t tries; std::vector<uint32_t> brk; };
  std::vector<Loop> loops;
  uint8_t tries = 0;
  struct LV { uint8_t kind = 0; uint16_t name = 0; uint32_t pos = 0; } lv;  // 1 name 2 index 3 attr
  std::vector<uint8_t>& code;

  Comp(LpyVM& v, Lexer* l) : vm(v), lx(l), code(v.code) {}

  void fail(const String& m) {
    if (!bad) { err = m; errLine = tok.line; }
    bad = true;
  }
  void advance() {
    if (bad) { tok.k = K_END; return; }
    if (hasAhead) { tok = ahead; hasAhead = false; }
    else lx->next(tok);
    if (lx->err.length()) { fail(lx->err); tok.k = K_END; }
  }
  Tok& peek() {
    if (!hasAhead) { lx->next(ahead); hasAhead = true; }
    return ahead;
  }
  bool isOp(const char* o) { return tok.k == K_OP && tok.s == o; }
  bool accept(const char* o) { if (isOp(o)) { advance(); return true; } return false; }
  void expect(const char* o) { if (!accept(o)) fail(String(F("expected '")) + o + "'"); }

  void e8(uint8_t b) { code.push_back(b); }
  void e16(uint16_t v) { code.push_back(v & 0xFF); code.push_back(v >> 8); }
  uint32_t ej(uint8_t op) { e8(op); e16(0); return code.size() - 2; }
  void patch(uint32_t at) {
    int32_t off = (int32_t)code.size() - (int32_t)(at + 2);
    code[at] = off & 0xFF;
    code[at + 1] = (off >> 8) & 0xFF;
  }
  void jumpTo(uint8_t op, uint32_t target) {
    e8(op);
    int32_t off = (int32_t)target - (int32_t)(code.size() + 2);
    e16((uint16_t)(int16_t)off);
  }
  void bin(uint8_t op) { e8(O_BIN); e8(op); lv.kind = 0; }

  uint16_t nameId(const String& s) {
    for (size_t i = 0; i < vm.names.size(); i++) if (vm.names[i] == s) return i;
    vm.names.push_back(s);
    return vm.names.size() - 1;
  }
  uint16_t addConst(const Value& v) {
    for (size_t i = 0; i < vm.consts.size(); i++) {
      const Value& c = vm.consts[i];
      if (c.t == v.t && ((v.t == T_STR && SSTR(c) == SSTR(v)) || ((v.t == T_INT || v.t == T_BOOL || v.t == T_NONE) && c.u.i == v.u.i)))
        return i;
    }
    vm.consts.push_back(v);
    return vm.consts.size() - 1;
  }
  void econst(const Value& v) { e8(O_CONST); e16(addConst(v)); }
  void storeName(uint16_t id) {
    bool global = fn < 0;
    for (auto g : gdecl) if (g == id) global = true;
    e8(global ? O_STOREG : O_STOREL);
    e16(id);
  }
  bool endStmt() {
    return tok.k == K_NL || tok.k == K_END || tok.k == K_DEDENT || isOp(";");
  }
  bool endExpr() {
    if (endStmt()) return true;
    if (tok.k != K_OP) return tok.k == K_NAME && (KW("in") || KW("for"));
    if (tok.s.length() >= 2 && tok.s.endsWith("=") && tok.s != "==" && tok.s != "!=" && tok.s != "<=" && tok.s != ">=")
      return true;
    return tok.s == "=" || tok.s == ")" || tok.s == "]" || tok.s == "}" || tok.s == ":";
  }

  // ---------------- expressions
  int testlist(std::vector<LV>* tg) {
    int n = 0;
    bool trailing = false;
    for (;;) {
      test();
      n++;
      if (tg) tg->push_back(lv);
      if (!isOp(",")) break;
      advance();
      if (endExpr()) { trailing = true; break; }
    }
    if (n > 1 || trailing) { e8(O_LIST); e16(0x8000 | n); lv.kind = 0; }
    return n;
  }

  void test() {
    uint32_t p0 = code.size();
    orTest();
    if (KW("if")) {
      std::vector<uint8_t> a(code.begin() + p0, code.end());
      code.resize(p0);
      advance();
      orTest();
      uint32_t jf = ej(O_JF);
      code.insert(code.end(), a.begin(), a.end());
      uint32_t je = ej(O_JMP);
      patch(jf);
      if (!KW("else")) { fail(F("expected 'else'")); return; }
      advance();
      test();
      patch(je);
      lv.kind = 0;
    } else if (KW("lambda")) fail(F("lambda is not supported"));
  }
  void orTest() {
    andTest();
    while (KW("or")) {
      advance();
      uint32_t j = ej(O_JTK);
      andTest();
      patch(j);
      lv.kind = 0;
    }
  }
  void andTest() {
    notTest();
    while (KW("and")) {
      advance();
      uint32_t j = ej(O_JFK);
      notTest();
      patch(j);
      lv.kind = 0;
    }
  }
  void notTest() {
    if (KW("not")) { advance(); notTest(); e8(O_NOT); lv.kind = 0; return; }
    comparison();
  }
  void comparison() {
    bitOr();
    for (;;) {
      uint8_t op;
      if (isOp("==")) op = A_EQ;
      else if (isOp("!=")) op = A_NE;
      else if (isOp("<")) op = A_LT;
      else if (isOp("<=")) op = A_LE;
      else if (isOp(">")) op = A_GT;
      else if (isOp(">=")) op = A_GE;
      else if (KW("in")) op = A_IN;
      else if (KW("is")) {
        advance();
        if (KW("not")) { advance(); bitOr(); bin(A_NE); } else { bitOr(); bin(A_EQ); }
        continue;
      } else if (KW("not")) {
        if (peek().k != K_NAME || !ahead.s.equals(F("in"))) return;
        advance();
        op = A_NOTIN;
      } else return;
      advance();
      bitOr();
      bin(op);
    }
  }
  void bitOr() { bitXor(); while (isOp("|")) { advance(); bitXor(); bin(A_OR); } }
  void bitXor() { bitAnd(); while (isOp("^")) { advance(); bitAnd(); bin(A_XOR); } }
  void bitAnd() { shiftExpr(); while (isOp("&")) { advance(); shiftExpr(); bin(A_AND); } }
  void shiftExpr() {
    arith();
    for (;;) {
      if (isOp("<<")) { advance(); arith(); bin(A_LSH); }
      else if (isOp(">>")) { advance(); arith(); bin(A_RSH); }
      else return;
    }
  }
  void arith() {
    term();
    for (;;) {
      if (isOp("+")) { advance(); term(); bin(A_ADD); }
      else if (isOp("-")) { advance(); term(); bin(A_SUB); }
      else return;
    }
  }
  void term() {
    factor();
    for (;;) {
      uint8_t op;
      if (isOp("*")) op = A_MUL;
      else if (isOp("/")) op = A_DIV;
      else if (isOp("//")) op = A_FDIV;
      else if (isOp("%")) op = A_MOD;
      else return;
      advance();
      factor();
      bin(op);
    }
  }
  void factor() {
    if (isOp("-")) {
      advance();
      if (tok.k == K_NUM) {  // fold negative literals (but -2**2 == -(2**2))
        Value lit = tok.isf ? mkFloat(tok.fv) : mkInt(tok.iv);
        advance();
        if (isOp("**")) { econst(lit); advance(); factor(); bin(A_POW); e8(O_NEG); }
        else econst(lit.t == T_FLOAT ? mkFloat(-lit.u.f) : mkInt(-lit.u.i));
        lv.kind = 0;
        return;
      }
      factor();
      e8(O_NEG);
      lv.kind = 0;
      return;
    }
    if (isOp("+")) { advance(); factor(); return; }
    if (isOp("~")) { advance(); factor(); e8(O_INV); lv.kind = 0; return; }
    power();
  }
  void power() {
    postfix();
    if (isOp("**")) { advance(); factor(); bin(A_POW); }
  }
  void postfix() {
    atom();
    for (;;) {
      if (isOp("(")) {
        advance();
        callArgs(O_CALL, 0);
        lv.kind = 0;
      } else if (isOp("[")) {
        advance();
        subscript();
      } else if (isOp(".")) {
        advance();
        if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
        uint16_t n = nameId(tok.s);
        advance();
        if (isOp("(")) { advance(); callArgs(O_CALLM, n); lv.kind = 0; }
        else { e8(O_ATTR); e16(n); lv.kind = 3; }
      } else return;
    }
  }
  void callArgs(uint8_t op, uint16_t name) {
    uint8_t np = 0;
    std::vector<uint16_t> kws;
    while (!isOp(")") && !bad) {
      if (isOp("*")) { fail(F("*args is not supported")); return; }
      if (tok.k == K_NAME && peek().k == K_OP && ahead.s == "=") {
        kws.push_back(nameId(tok.s));
        advance();
        advance();
        test();
      } else {
        if (!kws.empty()) { fail(F("positional argument follows keyword argument")); return; }
        test();
        if (KW("for")) { fail(F("generator expressions are not supported, use [...]")); return; }
        np++;
      }
      if (!accept(",")) break;
    }
    expect(")");
    e8(op);
    if (op == O_CALLM) e16(name);
    e8(np);
    e8(kws.size());
    for (auto k : kws) e16(k);
  }
  void subscript() {
    uint8_t fl = 0;
    if (!isOp(":")) { test(); fl |= 1; }
    if (accept(":")) {
      fl |= 4;
      if (!isOp("]")) {
        if (isOp(":")) { fail(F("slice step is not supported")); return; }
        test();
        fl |= 2;
      }
      if (isOp(":")) { fail(F("slice step is not supported")); return; }
    }
    expect("]");
    if (fl & 4) { e8(O_SLICE); e8(fl); lv.kind = 0; }
    else { lv.kind = 2; lv.pos = code.size(); e8(O_INDEX); }
  }
  void subExpr(const String& expr) {
    Lexer sub(expr.c_str(), expr.length(), true);
    sub.line = tok.line;
    Lexer* sl = lx;
    Tok st = tok, sa = ahead;
    bool sh = hasAhead;
    lx = &sub;
    hasAhead = false;
    advance();
    test();
    if (tok.k != K_END) fail(F("f-string: invalid expression"));
    lx = sl;
    tok = st;
    ahead = sa;
    hasAhead = sh;
  }
  void fstring(const String& s) {
    int parts = 0;
    String lit;
    unsigned i = 0, n = s.length();
    auto flushLit = [&]() {
      if (!lit.length()) return;
      econst(mkStr(lit));
      lit = String();
      if (++parts > 1) bin(A_ADD);
    };
    while (i < n && !bad) {
      char c = s[i];
      if (c == '{') {
        if (i + 1 < n && s[i + 1] == '{') { lit += '{'; i += 2; continue; }
        unsigned j = i + 1;
        int d = 0, colon = -1;
        char q = 0;
        for (; j < n; j++) {
          char ch = s[j];
          if (q) { if (ch == q) q = 0; continue; }
          if (ch == '\'' || ch == '"') q = ch;
          else if (ch == '(' || ch == '[' || ch == '{') d++;
          else if (ch == ')' || ch == ']' || (ch == '}' && d > 0)) d--;
          else if (ch == '}') break;
          else if (ch == ':' && d == 0 && colon < 0) colon = j;
        }
        if (j >= n) { fail(F("f-string: expecting '}'")); return; }
        flushLit();
        String expr = s.substring(i + 1, colon >= 0 ? colon : j);
        int el = expr.length();
        if (el >= 2 && expr[el - 2] == '!') expr.remove(el - 2);
        String spec = colon >= 0 ? s.substring(colon + 1, j) : String();
        subExpr(expr);
        if (spec.length()) { econst(mkStr(spec)); e8(O_FMT); } else e8(O_TOSTR);
        if (++parts > 1) bin(A_ADD);
        i = j + 1;
        continue;
      }
      if (c == '}' && i + 1 < n && s[i + 1] == '}') { lit += '}'; i += 2; continue; }
      lit += c;
      i++;
    }
    flushLit();
    if (!parts) econst(mkStr(String()));
    lv.kind = 0;
  }
  void targets(std::vector<uint16_t>& tg) {
    bool paren = accept("(");
    for (;;) {
      if (tok.k != K_NAME) { fail(F("invalid loop variable")); return; }
      tg.push_back(nameId(tok.s));
      advance();
      if (!accept(",")) break;
      if (KW("in") || isOp(")")) break;
    }
    if (paren) expect(")");
  }
  void storeTargets(const std::vector<uint16_t>& tg) {
    if (tg.size() > 1) { e8(O_UNPACK); e8(tg.size()); }
    for (auto t : tg) storeName(t);
  }
  void atom() {
    lv.kind = 0;
    switch (tok.k) {
      case K_NUM:
        econst(tok.isf ? mkFloat(tok.fv) : mkInt(tok.iv));
        advance();
        return;
      case K_STR: {
        String s = tok.s;
        advance();
        while (tok.k == K_STR) { s += tok.s; advance(); }
        econst(mkStr(s));
        return;
      }
      case K_FSTR: {
        String s = tok.s;
        fstring(s);
        advance();
        while (tok.k == K_STR || tok.k == K_FSTR) {
          String s2 = tok.s;
          if (tok.k == K_STR) econst(mkStr(s2)); else fstring(s2);
          bin(A_ADD);
          advance();
        }
        return;
      }
      case K_NAME: {
        if (KW("True")) { econst(mkBool(true)); advance(); return; }
        if (KW("False")) { econst(mkBool(false)); advance(); return; }
        if (KW("None")) { econst(Value()); advance(); return; }
        static const char* const RES[] = {"if", "else", "elif", "for", "while", "def", "return", "in",
                                          "and", "or", "import", "pass", "break", "continue"};
        for (auto r : RES) if (tok.s == r) { fail(F("invalid syntax")); return; }
        uint16_t id = nameId(tok.s);
        e8(O_LOAD);
        e16(id);
        lv.kind = 1;
        lv.name = id;
        advance();
        return;
      }
      case K_OP:
        if (isOp("(")) {
          advance();
          if (accept(")")) { e8(O_LIST); e16(0x8000); return; }
          test();
          if (isOp(",")) {
            int n = 1;
            while (accept(",")) { if (isOp(")")) break; test(); n++; }
            e8(O_LIST);
            e16(0x8000 | n);
            lv.kind = 0;
          }
          expect(")");
          return;
        }
        if (isOp("[")) {
          advance();
          if (accept("]")) { e8(O_LIST); e16(0); return; }
          uint32_t p0 = code.size();
          test();
          if (KW("for")) { comprehension(p0); expect("]"); lv.kind = 0; return; }
          int n = 1;
          while (accept(",")) { if (isOp("]")) break; test(); n++; }
          expect("]");
          e8(O_LIST);
          e16(n);
          lv.kind = 0;
          return;
        }
        if (isOp("{")) {
          advance();
          int n = 0;
          while (!isOp("}") && !bad) {
            test();
            if (!accept(":")) { fail(F("sets are not supported")); return; }
            test();
            n++;
            if (!accept(",")) break;
          }
          expect("}");
          e8(O_DICT);
          e16(n);
          lv.kind = 0;
          return;
        }
        break;
      default: break;
    }
    if (tok.k == K_INDENT) fail(F("unexpected indent"));
    else fail(F("invalid syntax"));
  }
  void comprehension(uint32_t p0) {
    std::vector<uint8_t> ex(code.begin() + p0, code.end());
    code.resize(p0);
    e8(O_LIST);
    e16(0);
    advance();  // for
    std::vector<uint16_t> tg;
    targets(tg);
    if (!KW("in")) { fail(F("expected 'in'")); return; }
    advance();
    orTest();
    e8(O_ITER);
    uint32_t top = code.size();
    uint32_t ex1 = ej(O_FORITER);
    storeTargets(tg);
    while (KW("if")) { advance(); orTest(); jumpTo(O_JF, top); }
    if (KW("for")) { fail(F("nested comprehensions are not supported")); return; }
    code.insert(code.end(), ex.begin(), ex.end());
    e8(O_LISTAPPEND);
    jumpTo(O_JMP, top);
    patch(ex1);
  }

  // ---------------- statements
  void block() {
    expect(":");
    if (tok.k == K_NL) {
      advance();
      if (tok.k != K_INDENT) { fail(F("expected an indented block")); return; }
      advance();
      while (tok.k != K_DEDENT && tok.k != K_END && !bad) stmt();
      if (tok.k == K_DEDENT) advance();
    } else simpleStmts();
  }
  void stmt() {
    if (tok.k == K_NL) { advance(); return; }
    if (tok.k == K_INDENT) { fail(F("unexpected indent")); return; }
    e8(O_LINE);
    e16(tok.line);
    if (tok.k == K_NAME) {
      if (KW("if")) return ifStmt();
      if (KW("while")) return whileStmt();
      if (KW("for")) return forStmt();
      if (KW("def")) return defStmt();
      if (KW("try")) return tryStmt();
      if (KW("with")) return withStmt();
      if (KW("class")) return fail(F("class is not supported"));
    }
    simpleStmts();
  }
  void simpleStmts() {
    for (;;) {
      smallStmt();
      if (bad || !accept(";")) break;
      if (tok.k == K_NL || tok.k == K_END) break;
    }
    if (tok.k == K_NL) advance();
    else if (tok.k != K_END && tok.k != K_DEDENT) fail(F("invalid syntax"));
  }
  void smallStmt() {
    if (KW("pass")) { advance(); return; }
    if (KW("break") || KW("continue")) {
      bool br = KW("break");
      advance();
      if (loops.empty()) { fail(br ? F("'break' outside loop") : F("'continue' not properly in loop")); return; }
      Loop& L = loops.back();
      for (int i = L.tries; i < tries; i++) e8(O_POPEXC);
      if (br) {
        if (L.isFor) e8(O_POP);
        L.brk.push_back(ej(O_JMP));
      } else jumpTo(O_JMP, L.top);
      return;
    }
    if (KW("return")) {
      advance();
      if (fn < 0) { fail(F("'return' outside function")); return; }
      if (endStmt()) econst(Value()); else testlist(nullptr);
      e8(O_RET);
      return;
    }
    if (KW("global") || KW("nonlocal")) {
      advance();
      while (tok.k == K_NAME) {
        gdecl.push_back(nameId(tok.s));
        advance();
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("import")) {
      advance();
      for (;;) {
        if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
        uint16_t m = nameId(tok.s);
        advance();
        while (accept(".")) advance();
        if (KW("as")) {
          advance();
          e8(O_LOAD); e16(m);
          storeName(nameId(tok.s));
          advance();
        }
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("from")) {
      advance();
      uint16_t m = nameId(tok.s);
      advance();
      while (accept(".")) advance();
      if (!KW("import")) { fail(F("expected 'import'")); return; }
      advance();
      if (accept("*")) return;
      bool paren = accept("(");
      while (tok.k == K_NAME) {
        uint16_t a = nameId(tok.s);
        advance();
        uint16_t as = a;
        if (KW("as")) { advance(); as = nameId(tok.s); advance(); }
        e8(O_LOAD); e16(m);
        e8(O_ATTR); e16(a);
        storeName(as);
        if (!accept(",")) break;
      }
      if (paren) expect(")");
      return;
    }
    if (KW("del")) {
      advance();
      for (;;) {
        uint32_t p0 = code.size();
        postfix();
        if (lv.kind == 2) { code.resize(lv.pos); e8(O_DELIDX); }
        else if (lv.kind == 1) { code.resize(p0); econst(Value()); storeName(lv.name); }
        else { fail(F("cannot delete expression")); return; }
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("assert")) {
      advance();
      test();
      e8(O_NOT);
      uint32_t jf = ej(O_JF);
      econst(mkStr(F("AssertionError")));
      if (accept(",")) test(); else econst(mkStr(String()));
      e8(O_RAISE);
      patch(jf);
      return;
    }
    if (KW("raise")) {
      advance();
      if (endStmt()) { e8(O_RERAISE); return; }
      if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
      econst(mkStr(tok.s));
      advance();
      if (accept("(")) {
        if (isOp(")")) econst(mkStr(String())); else test();
        expect(")");
      } else econst(mkStr(String()));
      e8(O_RAISE);
      return;
    }
    exprStmt();
  }
  void rhs() {
    testlist(nullptr);
    if (isOp("=")) fail(F("chained assignment is not supported"));
  }
  void exprStmt() {
    uint32_t p0 = code.size();
    std::vector<LV> tg;
    int n = testlist(&tg);
    if (isOp("=")) {
      advance();
      if (n == 1 && tg[0].kind == 2) { code.resize(tg[0].pos); rhs(); e8(O_STOREIDX); return; }
      for (auto& t : tg) if (t.kind != 1) { fail(F("cannot assign to expression")); return; }
      code.resize(p0);
      rhs();
      if (n > 1) { e8(O_UNPACK); e8(n); }
      for (auto& t : tg) storeName(t.name);
      return;
    }
    if (tok.k == K_OP && tok.s.length() >= 2 && tok.s.endsWith("=") && tok.s != "==" && tok.s != "!=" &&
        tok.s != "<=" && tok.s != ">=") {
      String o = tok.s.substring(0, tok.s.length() - 1);
      uint8_t op;
      if (o == "+") op = A_ADD; else if (o == "-") op = A_SUB; else if (o == "*") op = A_MUL;
      else if (o == "/") op = A_DIV; else if (o == "//") op = A_FDIV; else if (o == "%") op = A_MOD;
      else if (o == "**") op = A_POW; else if (o == "&") op = A_AND; else if (o == "|") op = A_OR;
      else if (o == "^") op = A_XOR; else if (o == ">>") op = A_RSH; else if (o == "<<") op = A_LSH;
      else { fail(F("invalid syntax")); return; }
      advance();
      if (n != 1) { fail(F("illegal expression for augmented assignment")); return; }
      if (tg[0].kind == 1) { test(); bin(op); storeName(tg[0].name); }
      else if (tg[0].kind == 2) {
        code.resize(tg[0].pos);
        e8(O_DUP2);
        e8(O_INDEX);
        test();
        bin(op);
        e8(O_STOREIDX);
      } else fail(F("illegal expression for augmented assignment"));
      return;
    }
    e8(O_POP);
  }
  void ifStmt() {
    advance();
    test();
    uint32_t jf = ej(O_JF);
    block();
    std::vector<uint32_t> ends;
    bool done = false;
    while (!bad) {
      if (KW("elif")) {
        ends.push_back(ej(O_JMP));
        patch(jf);
        advance();
        test();
        jf = ej(O_JF);
        block();
      } else if (KW("else")) {
        ends.push_back(ej(O_JMP));
        patch(jf);
        done = true;
        advance();
        block();
        break;
      } else break;
    }
    if (!done) patch(jf);
    for (auto e : ends) patch(e);
  }
  void endLoop() {
    for (auto b : loops.back().brk) patch(b);
    loops.pop_back();
    if (KW("else")) fail(F("loop 'else' is not supported"));
  }
  void whileStmt() {
    advance();
    uint32_t top = code.size();
    test();
    uint32_t jf = ej(O_JF);
    loops.push_back({false, top, tries, {}});
    block();
    jumpTo(O_JMP, top);
    patch(jf);
    endLoop();
  }
  void forStmt() {
    advance();
    std::vector<uint16_t> tg;
    targets(tg);
    if (!KW("in")) { fail(F("expected 'in'")); return; }
    advance();
    testlist(nullptr);
    e8(O_ITER);
    uint32_t top = code.size();
    uint32_t ex = ej(O_FORITER);
    storeTargets(tg);
    loops.push_back({true, top, tries, {}});
    block();
    jumpTo(O_JMP, top);
    patch(ex);
    endLoop();
  }
  int16_t constLiteral() {
    bool neg = accept("-");
    Value v;
    if (tok.k == K_NUM) v = tok.isf ? mkFloat(neg ? -tok.fv : tok.fv) : mkInt(neg ? -tok.iv : tok.iv);
    else if (tok.k == K_STR) v = mkStr(tok.s);
    else if (KW("True")) v = mkBool(true);
    else if (KW("False")) v = mkBool(false);
    else if (KW("None")) v = Value();
    else if (isOp("[")) { advance(); if (!isOp("]")) { fail(F("default value must be a constant")); return -1; } newList(v); }
    else if (isOp("{")) { advance(); if (!isOp("}")) { fail(F("default value must be a constant")); return -1; } newDict(v); }
    else if (isOp("(")) { advance(); if (!isOp(")")) { fail(F("default value must be a constant")); return -1; } newList(v, true); }
    else { fail(F("default value must be a constant")); return -1; }
    advance();
    vm.consts.push_back(v);
    return vm.consts.size() - 1;
  }
  void defStmt() {
    advance();
    if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
    uint16_t nm = nameId(tok.s);
    advance();
    expect("(");
    FuncInfo f;
    f.name = nm;
    while (!isOp(")") && !bad) {
      if (tok.k != K_NAME) { fail(F("only simple parameters are supported")); return; }
      f.params.push_back(nameId(tok.s));
      advance();
      if (accept(":")) { uint32_t p0 = code.size(); test(); code.resize(p0); }  // annotation
      if (accept("=")) f.defs.push_back(constLiteral());
      else {
        if (!f.defs.empty() && f.defs.back() >= 0) { fail(F("non-default argument follows default argument")); return; }
        f.defs.push_back(-1);
      }
      if (!accept(",")) break;
    }
    expect(")");
    if (accept("->")) { uint32_t p0 = code.size(); test(); code.resize(p0); }
    uint32_t skip = ej(O_JMP);
    f.addr = code.size();
    int idx = vm.funcs.size();
    vm.funcs.push_back(f);
    int sfn = fn;
    std::vector<uint16_t> sg = gdecl;
    std::vector<Loop> sl = loops;
    uint8_t st = tries;
    fn = idx;
    gdecl.clear();
    loops.clear();
    tries = 0;
    block();
    econst(Value());
    e8(O_RET);
    fn = sfn;
    gdecl = sg;
    loops = sl;
    tries = st;
    patch(skip);
    e8(O_MAKEFUNC);
    e16(idx);
    storeName(nm);
  }
  void tryStmt() {
    advance();
    uint32_t h = ej(O_SETUPEXC);
    tries++;
    block();
    tries--;
    e8(O_POPEXC);
    uint32_t je = ej(O_JMP);
    patch(h);
    std::vector<uint32_t> ends;
    bool any = false;
    while (KW("except") && !bad) {
      advance();
      any = true;
      uint32_t jn = 0xFFFFFFFF;
      if (tok.k == K_NAME && !KW("as")) {
        e8(O_EXCMATCH);
        e16(nameId(tok.s));
        advance();
        jn = ej(O_JF);
      } else if (isOp("(")) {
        advance();
        int c = 0;
        while (tok.k == K_NAME) {
          e8(O_EXCMATCH);
          e16(nameId(tok.s));
          advance();
          if (c++) bin(A_OR);
          if (!accept(",")) break;
        }
        expect(")");
        jn = ej(O_JF);
      }
      if (KW("as")) {
        advance();
        storeName(nameId(tok.s));
        advance();
      } else e8(O_POP);
      block();
      ends.push_back(ej(O_JMP));
      if (jn != 0xFFFFFFFF) patch(jn);
    }
    if (!any) { fail(KW("finally") ? F("finally is not supported") : F("expected 'except'")); return; }
    e8(O_RERAISE);
    patch(je);
    for (auto e : ends) patch(e);
    if (KW("else") || KW("finally")) fail(F("try-else / finally is not supported"));
  }
  void withStmt() {
    advance();
    test();
    if (KW("as")) {
      advance();
      storeName(nameId(tok.s));
      advance();
    } else e8(O_POP);
    block();
  }
};

static bool compileProg(LpyVM& vm, const String& src, String& err) {
  Lexer L(src.c_str(), src.length());
  Comp c(vm, &L);
  c.advance();
  while (c.tok.k != K_END && !c.bad) {
    if (c.tok.k == K_DEDENT) { c.advance(); continue; }
    c.stmt();
  }
  c.e8(O_END);
  if (c.bad) {
    err = String(F("SyntaxError: ")) + c.err + F(" (line ") + String(c.errLine) + ")";
    return false;
  }
  if (vm.code.size() > 60000) { err = F("program too large"); return false; }
  Value undef;
  undef.t = T_UNDEF;
  vm.globals.assign(vm.names.size(), undef);
  vm.mcache.assign(vm.names.size(), -2);
  vm.code.shrink_to_fit();
  vm.consts.shrink_to_fit();
  return true;
}

// ============================================================ runtime
static inline uint16_t rd16(LpyVM& vm) {
  uint16_t v = vm.code[vm.pc] | (vm.code[vm.pc + 1] << 8);
  vm.pc += 2;
  return v;
}

static void push(LpyVM& vm, const Value& v) {
  if (vm.stack.size() >= 400) { lfail(vm, F("MemoryError"), F("stack overflow")); return; }
  vm.stack.push_back(v);
}
static void pushm(LpyVM& vm, Value&& v) {
  if (vm.stack.size() >= 400) { lfail(vm, F("MemoryError"), F("stack overflow")); return; }
  vm.stack.push_back(std::move(v));
}
static Value pop(LpyVM& vm) {
  Value v = std::move(vm.stack.back());
  vm.stack.pop_back();
  return v;
}

static String resolvePath(LpyVM& vm, const Value& p) {
  return fsResolve(vm.ctx->cwd, homeOf(vm.ctx->user), toStr(p));
}

static bool arith(LpyVM& vm, uint8_t op, const Value& a, const Value& b, Value& r) {
  switch (op) {
    case A_EQ: r = mkBool(eqv(a, b)); return true;
    case A_NE: r = mkBool(!eqv(a, b)); return true;
    case A_LT: r = mkBool(cmpv(vm, a, b) < 0); return true;
    case A_LE: r = mkBool(cmpv(vm, a, b) <= 0); return true;
    case A_GT: r = mkBool(cmpv(vm, a, b) > 0); return true;
    case A_GE: r = mkBool(cmpv(vm, a, b) >= 0); return true;
    case A_IN: case A_NOTIN: {
      bool f = false;
      if (b.t == T_STR) {
        if (a.t != T_STR) { TYPEERR(F("'in <string>' requires string as left operand")); return false; }
        f = SSTR(b).indexOf(SSTR(a)) >= 0;
      } else if (b.t == T_LIST) {
        for (auto& x : LST(b)->v) if (eqv(x, a)) { f = true; break; }
      } else if (b.t == T_DICT) {
        f = dictFind(DCT(b), a) >= 0;
      } else if (b.t == T_RANGE && isNum(a)) {
        RangeObj* rg = (RangeObj*)b.u.o;
        int32_t v = asI(a);
        f = (rg->s > 0 ? (v >= rg->a && v < rg->b) : (v <= rg->a && v > rg->b)) && ((v - rg->a) % rg->s == 0);
      } else { TYPEERR(String(F("argument of type '")) + typeName(b) + F("' is not iterable")); return false; }
      r = mkBool(op == A_IN ? f : !f);
      return true;
    }
  }
  if (isIntish(a) && isIntish(b)) {
    int64_t x = a.u.i, y = b.u.i, z;
    switch (op) {
      case A_ADD: z = x + y; break;
      case A_SUB: z = x - y; break;
      case A_MUL: z = x * y; break;
      case A_DIV:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("division by zero")); return false; }
        r = mkFloat((float)x / (float)y);
        return true;
      case A_FDIV:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("integer division by zero")); return false; }
        z = x / y;
        if ((x % y != 0) && ((x < 0) != (y < 0))) z--;
        break;
      case A_MOD:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("integer modulo by zero")); return false; }
        z = x % y;
        if (z != 0 && ((z < 0) != (y < 0))) z += y;
        break;
      case A_POW:
        if (y < 0) { r = mkFloat(powf(x, y)); return true; }
        z = 1;
        while (y-- > 0) {
          z *= x;
          if (z > 2147483647LL || z < -2147483648LL) { r = mkFloat(powf(a.u.i, b.u.i)); return true; }
        }
        break;
      case A_LSH: z = (int32_t)((uint32_t)x << (y & 31)); break;
      case A_RSH: z = x >> (y & 31); break;
      case A_AND: z = x & y; break;
      case A_OR: z = x | y; break;
      case A_XOR: z = x ^ y; break;
      default: z = 0;
    }
    if (z > 2147483647LL || z < -2147483648LL) r = mkFloat((float)z);
    else r = mkInt((int32_t)z);
    return true;
  }
  if (isNum(a) && isNum(b)) {
    float x = asF(a), y = asF(b);
    switch (op) {
      case A_ADD: r = mkFloat(x + y); return true;
      case A_SUB: r = mkFloat(x - y); return true;
      case A_MUL: r = mkFloat(x * y); return true;
      case A_DIV: case A_FDIV: case A_MOD:
        if (y == 0) { lfail(vm, F("ZeroDivisionError"), F("float division by zero")); return false; }
        if (op == A_DIV) r = mkFloat(x / y);
        else if (op == A_FDIV) r = mkFloat(floorf(x / y));
        else { float m = fmodf(x, y); if (m != 0 && ((m < 0) != (y < 0))) m += y; r = mkFloat(m); }
        return true;
      case A_POW: r = mkFloat(powf(x, y)); return true;
    }
  }
  if (op == A_ADD && a.t == T_STR && b.t == T_STR) { r = mkStr(SSTR(a) + SSTR(b)); return true; }
  if (op == A_ADD && a.t == T_LIST && b.t == T_LIST) {
    std::vector<Value> v = LST(a)->v;
    v.insert(v.end(), LST(b)->v.begin(), LST(b)->v.end());
    r = listFrom(std::move(v), LST(a)->tuple);
    return true;
  }
  if (op == A_MUL && (a.t == T_STR || a.t == T_LIST) && isIntish(b)) return arith(vm, op, b, a, r);
  if (op == A_MUL && isIntish(a) && b.t == T_STR) {
    String s;
    for (int i = 0; i < a.u.i && s.length() < 8192; i++) s += SSTR(b);
    r = mkStr(s);
    return true;
  }
  if (op == A_MUL && isIntish(a) && b.t == T_LIST) {
    std::vector<Value> v;
    for (int i = 0; i < a.u.i && v.size() < 2000; i++) v.insert(v.end(), LST(b)->v.begin(), LST(b)->v.end());
    r = listFrom(std::move(v), LST(b)->tuple);
    return true;
  }
  if (op == A_MOD && a.t == T_STR) { r = mkStr(fmtPercent(vm, SSTR(a), b)); return !vm.err; }
  static const char* const OPN[] = {"+", "-", "*", "/", "//", "%", "**", "<<", ">>", "&", "|", "^"};
  TYPEERR(String(F("unsupported operand type(s) for ")) + (op < 12 ? OPN[op] : "?") + F(": '") + typeName(a) +
          F("' and '") + typeName(b) + "'");
  return false;
}

static bool normIndex(LpyVM& vm, const Value& idx, int32_t len, int32_t& i, const __FlashStringHelper* what) {
  if (!isIntish(idx)) { TYPEERR(String(what) + F(" indices must be integers")); return false; }
  i = idx.u.i;
  if (i < 0) i += len;
  if (i < 0 || i >= len) { lfail(vm, F("IndexError"), String(what) + F(" index out of range")); return false; }
  return true;
}

static void getIndex(LpyVM& vm, const Value& o, const Value& idx, Value& r) {
  int32_t i;
  switch (o.t) {
    case T_LIST:
      if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) r = LST(o)->v[i];
      return;
    case T_STR: {
      const String& s = SSTR(o);
      if (normIndex(vm, idx, u8len(s), i, F("string"))) r = mkStr(s.substring(u8off(s, i), u8off(s, i + 1)));
      return;
    }
    case T_DICT: {
      int k = dictFind(DCT(o), idx);
      if (k < 0) lfail(vm, F("KeyError"), toRepr(idx));
      else r = DCT(o)->v[k];
      return;
    }
    case T_RANGE: {
      RangeObj* rg = (RangeObj*)o.u.o;
      if (normIndex(vm, idx, rangeLen(rg), i, F("range"))) r = mkInt(rg->a + i * rg->s);
      return;
    }
  }
  TYPEERR(String("'") + typeName(o) + F("' object is not subscriptable"));
}

static void setIndex(LpyVM& vm, const Value& o, const Value& idx, const Value& v) {
  int32_t i;
  if (o.t == T_LIST && !LST(o)->tuple) {
    if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) LST(o)->v[i] = v;
    return;
  }
  if (o.t == T_DICT) { dictSet(DCT(o), idx, v); return; }
  TYPEERR(String("'") + typeName(o) + F("' object does not support item assignment"));
}

static void delIndex(LpyVM& vm, const Value& o, const Value& idx) {
  int32_t i;
  if (o.t == T_LIST && !LST(o)->tuple) {
    if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) LST(o)->v.erase(LST(o)->v.begin() + i);
    return;
  }
  if (o.t == T_DICT) {
    int k = dictFind(DCT(o), idx);
    if (k < 0) { lfail(vm, F("KeyError"), toRepr(idx)); return; }
    DCT(o)->k.erase(DCT(o)->k.begin() + k);
    DCT(o)->v.erase(DCT(o)->v.begin() + k);
    return;
  }
  TYPEERR(String("'") + typeName(o) + F("' object does not support item deletion"));
}

static void sliceOf(LpyVM& vm, const Value& o, const Value& lo, const Value& hi, Value& r) {
  int32_t n;
  if (o.t == T_LIST) n = LST(o)->v.size();
  else if (o.t == T_STR) n = u8len(SSTR(o));
  else { TYPEERR(String("'") + typeName(o) + F("' object is not subscriptable")); return; }
  int32_t a = lo.t == T_NONE ? 0 : asI(lo), b = hi.t == T_NONE ? n : asI(hi);
  if (a < 0) a += n;
  if (b < 0) b += n;
  a = constrain(a, 0, n);
  b = constrain(b, 0, n);
  if (b < a) b = a;
  if (o.t == T_STR) {
    const String& s = SSTR(o);
    r = mkStr(s.substring(u8off(s, a), u8off(s, b)));
  } else {
    std::vector<Value> v(LST(o)->v.begin() + a, LST(o)->v.begin() + b);
    r = listFrom(std::move(v), LST(o)->tuple);
  }
}

// keyword arguments of the current call
struct KwArgs {
  LpyVM& vm;
  uint32_t at;
  uint8_t n;
  Value* vals;
  const Value* get(const char* name) const {
    for (int i = 0; i < n; i++) {
      uint16_t id = vm.code[at + 2 * i] | (vm.code[at + 2 * i + 1] << 8);
      if (vm.names[id] == name) return &vals[i];
    }
    return nullptr;
  }
};

static void insertionSort(LpyVM& vm, std::vector<Value>& v, bool rev) {
  for (size_t i = 1; i < v.size() && !vm.err; i++) {
    Value x = v[i];
    size_t j = i;
    while (j > 0) {
      int c = cmpv(vm, v[j - 1], x);
      if (vm.err) return;
      if (rev ? c >= 0 : c <= 0) break;
      v[j] = v[j - 1];
      j--;
    }
    v[j] = x;
  }
}

static String strFormat(LpyVM& vm, const String& f, Value* a, int n, const KwArgs& kw) {
  String o;
  int auto_i = 0;
  for (unsigned i = 0; i < f.length(); i++) {
    char c = f[i];
    if (c == '{' && i + 1 < f.length() && f[i + 1] == '{') { o += '{'; i++; continue; }
    if (c == '}' && i + 1 < f.length() && f[i + 1] == '}') { o += '}'; i++; continue; }
    if (c != '{') { o += c; continue; }
    int e = f.indexOf('}', i);
    if (e < 0) { VALERR(F("single '{' encountered in format string")); return o; }
    String field = f.substring(i + 1, e), spec;
    int colon = field.indexOf(':');
    if (colon >= 0) { spec = field.substring(colon + 1); field.remove(colon); }
    const Value* v = nullptr;
    if (field.length() == 0) { if (auto_i < n) v = &a[auto_i++]; }
    else if (isdigit(field[0])) { int k = field.toInt(); if (k < n) v = &a[k]; }
    else v = kw.get(field.c_str());
    if (!v) { lfail(vm, F("IndexError"), F("format argument missing")); return o; }
    o += fmtSpec(vm, *v, spec);
    i = e;
  }
  return o;
}

static String stripChars(const String& s, const Value* chars, bool left, bool right) {
  const char* set = (chars && chars->t == T_STR) ? SSTR(*chars).c_str() : " \t\r\n\f\v";
  int a = 0, b = s.length();
  if (left) while (a < b && strchr(set, s[a])) a++;
  if (right) while (b > a && strchr(set, s[b - 1])) b--;
  return s.substring(a, b);
}

static int32_t utf8Decode(const String& s) {
  if (!s.length()) return 0;
  uint8_t c = s[0];
  if (c < 0x80) return c;
  int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
  int32_t cp = c & (0x3F >> n);
  for (int i = 1; i <= n && i < (int)s.length(); i++) cp = (cp << 6) | (s[i] & 0x3F);
  return cp;
}
static String utf8Encode(int32_t cp) {
  String s;
  if (cp < 0x80) s += (char)cp;
  else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) {
    s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
  } else {
    s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F));
    s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
  }
  return s;
}

static void doSleep(LpyVM& vm, float ms) {
  if (ms < 0) ms = 0;
  vm.sleepMs = (uint32_t)ms;
  vm.yieldReq = true;
  vm.signal = true;
}

#define NEED(k) do { if (n < (k)) { TYPEERR(String(F("missing argument (")) + tblName(T_FUNCS, id) + ")"); return; } } while (0)

static void callBuiltin(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  switch (id) {
    case F_print: {
      const Value* sep = kw.get("sep");
      const Value* end = kw.get("end");
      String sp = (sep && sep->t == T_STR) ? SSTR(*sep) : String(' ');
      String s;
      for (int i = 0; i < n; i++) {
        if (i) s += sp;
        reprTo(s, a[i], false);
      }
      if (end && end->t == T_STR) s += SSTR(*end); else s += '\n';
      vm.out->print(s);
      return;
    }
    case F_len:
      NEED(1);
      if (a[0].t == T_STR) r = mkInt(u8len(SSTR(a[0])));
      else if (a[0].t == T_LIST) r = mkInt(LST(a[0])->v.size());
      else if (a[0].t == T_DICT) r = mkInt(DCT(a[0])->k.size());
      else if (a[0].t == T_RANGE) r = mkInt(rangeLen((RangeObj*)a[0].u.o));
      else TYPEERR(String(F("object of type '")) + typeName(a[0]) + F("' has no len()"));
      return;
    case F_str: r = mkStr(n ? toStr(a[0]) : String()); return;
    case F_repr: NEED(1); r = mkStr(toRepr(a[0])); return;
    case F_int:
      if (!n) { r = mkInt(0); return; }
      if (a[0].t == T_STR) {
        String s = SSTR(a[0]);
        s.trim();
        int base = n > 1 ? asI(a[1]) : 10;
        char* e;
        long v = strtol(s.c_str(), &e, base);
        if (!s.length() || *e) { VALERR(String(F("invalid literal for int(): ")) + quoteStr(SSTR(a[0]))); return; }
        r = mkInt(v);
      } else if (isNum(a[0])) r = mkInt(asI(a[0]));
      else TYPEERR(String(F("int() can't convert ")) + typeName(a[0]));
      return;
    case F_float:
      if (!n) { r = mkFloat(0); return; }
      if (a[0].t == T_STR) {
        String s = SSTR(a[0]);
        s.trim();
        char* e;
        float v = strtof(s.c_str(), &e);
        if (!s.length() || *e) { VALERR(String(F("could not convert string to float: ")) + quoteStr(SSTR(a[0]))); return; }
        r = mkFloat(v);
      } else if (isNum(a[0])) r = mkFloat(asF(a[0]));
      else TYPEERR(String(F("float() can't convert ")) + typeName(a[0]));
      return;
    case F_bool: r = mkBool(n && truthy(a[0])); return;
    case F_range: {
      NEED(1);
      for (int i = 0; i < n; i++) if (!isIntish(a[i])) { TYPEERR(F("range() arguments must be integers")); return; }
      RangeObj* rg = new RangeObj();
      if (n == 1) { rg->a = 0; rg->b = a[0].u.i; }
      else { rg->a = a[0].u.i; rg->b = a[1].u.i; if (n > 2) rg->s = a[2].u.i; }
      r = mkObj(T_RANGE, rg);
      if (!rg->s) VALERR(F("range() arg 3 must not be zero"));
      return;
    }
    case F_abs:
      NEED(1);
      if (isIntish(a[0])) r = mkInt(abs(a[0].u.i));
      else if (a[0].t == T_FLOAT) r = mkFloat(fabsf(a[0].u.f));
      else TYPEERR(F("bad operand type for abs()"));
      return;
    case F_min: case F_max: {
      NEED(1);
      std::vector<Value> v;
      if (n == 1) { if (!toVec(vm, a[0], v)) return; }
      else v.assign(a, a + n);
      if (v.empty()) { VALERR(F("min()/max() arg is an empty sequence")); return; }
      size_t best = 0;
      for (size_t i = 1; i < v.size(); i++) {
        int c = cmpv(vm, v[i], v[best]);
        if (vm.err) return;
        if (id == F_min ? c < 0 : c > 0) best = i;
      }
      r = v[best];
      return;
    }
    case F_sum: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      Value acc = n > 1 ? a[1] : mkInt(0);
      for (auto& x : v) { Value t; if (!arith(vm, A_ADD, acc, x, t)) return; acc = t; }
      r = acc;
      return;
    }
    case F_input:
      if (n) vm.out->print(toStr(a[0]));
      r = mkStr(String());
      vm.inputPending = true;
      vm.signal = true;
      return;
    case F_type: NEED(1); r = mkStr(String(F("<class '")) + typeName(a[0]) + F("'>")); return;
    case F_list: case F_tuple: {
      std::vector<Value> v;
      if (n && !toVec(vm, a[0], v)) return;
      r = listFrom(std::move(v), id == F_tuple);
      return;
    }
    case F_dict: {
      DictObj* d = newDict(r);
      if (n && a[0].t == T_DICT) { d->k = DCT(a[0])->k; d->v = DCT(a[0])->v; }
      else if (n && a[0].t == T_LIST) {
        for (auto& p : LST(a[0])->v)
          if (p.t == T_LIST && LST(p)->v.size() == 2) dictSet(d, LST(p)->v[0], LST(p)->v[1]);
      }
      for (int i = 0; i < kw.n; i++) {
        uint16_t nid = vm.code[kw.at + 2 * i] | (vm.code[kw.at + 2 * i + 1] << 8);
        dictSet(d, mkStr(vm.names[nid]), kw.vals[i]);
      }
      return;
    }
    case F_ord: NEED(1); if (a[0].t != T_STR) { TYPEERR(F("ord() expected a character")); return; } r = mkInt(utf8Decode(SSTR(a[0]))); return;
    case F_chr: NEED(1); r = mkStr(utf8Encode(asI(a[0]))); return;
    case F_round:
      NEED(1);
      if (n > 1 && a[1].t != T_NONE) {
        float m = powf(10, asI(a[1]));
        r = mkFloat(rintf(asF(a[0]) * m) / m);
      } else r = mkInt((int32_t)rintf(asF(a[0])));
      return;
    case F_sorted: case F_reversed: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      if (id == F_sorted) {
        const Value* rev = kw.get("reverse");
        insertionSort(vm, v, rev && truthy(*rev));
      } else std::reverse(v.begin(), v.end());
      r = listFrom(std::move(v));
      return;
    }
    case F_enumerate: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      const Value* st = kw.get("start");
      int32_t s = n > 1 ? asI(a[1]) : st ? asI(*st) : 0;
      std::vector<Value> out;
      out.reserve(v.size());
      for (size_t i = 0; i < v.size(); i++) {
        std::vector<Value> pr;
        pr.push_back(mkInt(s + i));
        pr.push_back(v[i]);
        out.push_back(listFrom(std::move(pr), true));
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_zip: {
      std::vector<std::vector<Value>> cols(n);
      size_t m = n ? 0xFFFF : 0;
      for (int i = 0; i < n; i++) {
        if (!toVec(vm, a[i], cols[i])) return;
        if (cols[i].size() < m) m = cols[i].size();
      }
      std::vector<Value> out;
      for (size_t k = 0; k < m; k++) {
        std::vector<Value> row;
        for (int i = 0; i < n; i++) row.push_back(cols[i][k]);
        out.push_back(listFrom(std::move(row), true));
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_hex: NEED(1); r = mkStr((asI(a[0]) < 0 ? String(F("-0x")) : String(F("0x"))) + String((uint32_t)abs(asI(a[0])), HEX)); return;
    case F_bin: NEED(1); r = mkStr((asI(a[0]) < 0 ? String(F("-0b")) : String(F("0b"))) + String((uint32_t)abs(asI(a[0])), BIN)); return;
    case F_any: case F_all: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      bool res = id == F_all;
      for (auto& x : v) if (truthy(x) != (id == F_all)) { res = !res; break; }
      r = mkBool(res);
      return;
    }
    case F_divmod: {
      NEED(2);
      Value q, m;
      if (!arith(vm, A_FDIV, a[0], a[1], q) || !arith(vm, A_MOD, a[0], a[1], m)) return;
      std::vector<Value> v;
      v.push_back(q);
      v.push_back(m);
      r = listFrom(std::move(v), true);
      return;
    }
    case F_pow: case F_mpow:
      NEED(2);
      if (id == F_mpow) r = mkFloat(powf(asF(a[0]), asF(a[1]))); else arith(vm, A_POW, a[0], a[1], r);
      return;
    case F_open: {
      NEED(1);
      FileObj* f = new FileObj();
      Value fv = mkObj(T_FILE, f);
      f->path = resolvePath(vm, a[0]);
      String m = n > 1 ? toStr(a[1]) : String('r');
      f->mode = m.indexOf('w') >= 0 ? 'w' : m.indexOf('a') >= 0 ? 'a' : 'r';
      if (f->mode == 'r' && (!LittleFS.exists(f->path) || fsIsDir(f->path))) {
        lfail(vm, F("FileNotFoundError"), String(F("No such file: ")) + quoteStr(toStr(a[0])));
        return;
      }
      if (f->mode == 'w' && !fsWriteFile(f->path, String())) {
        lfail(vm, F("OSError"), String(F("cannot write ")) + f->path);
        return;
      }
      r = fv;
      return;
    }
    case F_exit: case F_sexit:
      vm.exitReq = true;
      vm.signal = true;
      if (n && a[0].t == T_STR) { vm.out->println(SSTR(a[0])); vm.exitCode = 1; }
      else vm.exitCode = n && isNum(a[0]) ? asI(a[0]) : 0;
      return;
    case F_sleep: case F_tsleep: NEED(1); doSleep(vm, asF(a[0]) * 1000); return;
    case F_sleep_ms: case F_tsleep_ms: NEED(1); doSleep(vm, asF(a[0])); return;
    case F_ticks_ms: case F_tticks: r = mkInt((int32_t)(millis() & 0x3FFFFFFF)); return;
    case F_tdiff: NEED(2); r = mkInt(asI(a[0]) - asI(a[1])); return;
    case F_ttime: r = mkInt((int32_t)time(nullptr)); return;
    case F_tmono: r = mkFloat(millis() / 1000.0f); return;
    case F_tlocal: {
      time_t t = n ? (time_t)asI(a[0]) : time(nullptr);
      struct tm tmv;
      localtime_r(&t, &tmv);
      int32_t f[8] = {tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                      (tmv.tm_wday + 6) % 7, tmv.tm_yday + 1};
      std::vector<Value> v;
      for (auto x : f) v.push_back(mkInt(x));
      r = listFrom(std::move(v), true);
      return;
    }
    case F_sqrt: NEED(1); if (asF(a[0]) < 0) { VALERR(F("math domain error")); return; } r = mkFloat(sqrtf(asF(a[0]))); return;
    case F_sin: NEED(1); r = mkFloat(sinf(asF(a[0]))); return;
    case F_cos: NEED(1); r = mkFloat(cosf(asF(a[0]))); return;
    case F_tan: NEED(1); r = mkFloat(tanf(asF(a[0]))); return;
    case F_atan2: NEED(2); r = mkFloat(atan2f(asF(a[0]), asF(a[1]))); return;
    case F_floor: NEED(1); r = mkInt((int32_t)floorf(asF(a[0]))); return;
    case F_ceil: NEED(1); r = mkInt((int32_t)ceilf(asF(a[0]))); return;
    case F_log:
      NEED(1);
      if (asF(a[0]) <= 0) { VALERR(F("math domain error")); return; }
      r = mkFloat(n > 1 ? logf(asF(a[0])) / logf(asF(a[1])) : logf(asF(a[0])));
      return;
    case F_exp: NEED(1); r = mkFloat(expf(asF(a[0]))); return;
    case F_fabs: NEED(1); r = mkFloat(fabsf(asF(a[0]))); return;
    case F_randint: NEED(2); r = mkInt(random(asI(a[0]), asI(a[1]) + 1)); return;
    case F_random: r = mkFloat(random(0x7FFFFFFF) / 2147483648.0f); return;
    case F_uniform: NEED(2); r = mkFloat(asF(a[0]) + (asF(a[1]) - asF(a[0])) * (random(0x7FFFFFFF) / 2147483648.0f)); return;
    case F_choice: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      if (v.empty()) { lfail(vm, F("IndexError"), F("cannot choose from an empty sequence")); return; }
      r = v[random(v.size())];
      return;
    }
    case F_system: NEED(1); r = mkInt(jobRunSync(toStr(a[0]), *vm.ctx, *vm.out)); return;
    case F_popen: {
      NEED(1);
      StringOut so;
      jobRunSync(toStr(a[0]), *vm.ctx, so);
      r = mkStr(so.buf);
      return;
    }
    case F_listdir: {
      String p = n ? resolvePath(vm, a[0]) : vm.ctx->cwd;
      if (!fsIsDir(p)) { lfail(vm, F("FileNotFoundError"), String(F("No such directory: ")) + p); return; }
      std::vector<Value> v;
      Dir d = LittleFS.openDir(p);
      while (d.next()) v.push_back(mkStr(d.fileName()));
      r = listFrom(std::move(v));
      return;
    }
    case F_getenv: {
      NEED(1);
      String k = toStr(a[0]), v = envGet(k);
      if (!v.length()) {
        if (k == "HOME") v = homeOf(vm.ctx->user);
        else if (k == "USER" || k == "LOGNAME") v = vm.ctx->user;
        else if (k == "PWD") v = vm.ctx->cwd;
      }
      if (v.length()) r = mkStr(v); else if (n > 1) r = a[1];
      return;
    }
    case F_remove: NEED(1); if (!fsRemove(resolvePath(vm, a[0]))) lfail(vm, F("OSError"), F("cannot remove")); return;
    case F_mkdir: NEED(1); if (!fsMkdirs(resolvePath(vm, a[0]))) lfail(vm, F("OSError"), F("cannot create directory")); return;
    case F_getcwd: r = mkStr(vm.ctx->cwd); return;
    case F_rename: NEED(2); if (!LittleFS.rename(resolvePath(vm, a[0]), resolvePath(vm, a[1]))) lfail(vm, F("OSError"), F("rename failed")); return;
    case F_exists: NEED(1); { String p = resolvePath(vm, a[0]); r = mkBool(LittleFS.exists(p) || fsIsDir(p)); } return;
    case F_gmode: {
      NEED(2);
      String m = toStr(a[1]);
      int md = isNum(a[1]) ? (asI(a[1]) == 1 ? OUTPUT : asI(a[1]) == 2 ? INPUT_PULLUP : INPUT)
                           : (m == "out" ? OUTPUT : m == "pullup" ? INPUT_PULLUP : INPUT);
      pinMode(asI(a[0]), md);
      return;
    }
    case F_gwrite: NEED(2); digitalWrite(asI(a[0]), truthy(a[1]) ? HIGH : LOW); return;
    case F_gread: NEED(1); r = mkInt(digitalRead(asI(a[0]))); return;
    case F_gadc: r = mkInt(analogRead(A0)); return;
    case F_gpwm: NEED(2); analogWrite(asI(a[0]), asI(a[1])); return;
    case F_gled: NEED(1); pinMode(LED_BUILTIN, OUTPUT); digitalWrite(LED_BUILTIN, truthy(a[0]) ? LOW : HIGH); return;
  }
  TYPEERR(F("not callable"));
}

static Value moduleConst(LpyVM& vm, int c) {
  switch (c) {
    case C_pi: return mkFloat(3.14159265f);
    case C_e: return mkFloat(2.71828183f);
    case C_argv: {
      std::vector<Value> v;
      for (int i = 0; i < vm.nargs; i++) v.push_back(mkStr(vm.args[i]));
      return listFrom(std::move(v));
    }
    case C_platform: return mkStr(F("esp8266"));
    case C_osname: return mkStr(F(LC_NAME));
    case C_out: return mkStr(F("out"));
    case C_in: return mkStr(F("in"));
    case C_pullup: return mkStr(F("pullup"));
    case C_high: return mkInt(1);
    case C_low: return mkInt(0);
    case C_led: return mkInt(LED_BUILTIN);
  }
  return Value();
}

// module attribute: returns builtin function or constant
static bool moduleAttr(LpyVM& vm, int mod, uint16_t nm, Value& r) {
  String key = tblName(T_MODS, mod) + '.' + vm.names[nm];
  int f = tblFind(T_FUNCS, key.c_str());
  if (f >= 0) { r = mkTag(T_BUILTIN, f); return true; }
  int c = tblFind(T_CONSTS, key.c_str());
  if (c >= 0) { r = moduleConst(vm, c); return true; }
  lfail(vm, F("AttributeError"), String(F("module '")) + tblName(T_MODS, mod) + F("' has no attribute '") + vm.names[nm] + "'");
  return false;
}

static void callMethod(LpyVM& vm, Value& o, uint16_t nm, Value* a, int n, const KwArgs& kw, Value& r) {
  int8_t& mc = vm.mcache[nm];
  if (mc == -2) mc = tblFind(T_METHS, vm.names[nm].c_str());
  int m = mc;
  if (o.t == T_LIST) {
    std::vector<Value>& v = LST(o)->v;
    switch (m) {
      case M_append: if (n != 1) break; v.push_back(a[0]); return;
      case M_extend: { if (n != 1) break; std::vector<Value> e; if (!toVec(vm, a[0], e)) return; v.insert(v.end(), e.begin(), e.end()); return; }
      case M_insert: {
        if (n != 2) break;
        int32_t i = asI(a[0]), len = v.size();
        if (i < 0) i += len;
        i = constrain(i, 0, len);
        v.insert(v.begin() + i, a[1]);
        return;
      }
      case M_pop: {
        if (v.empty()) { lfail(vm, F("IndexError"), F("pop from empty list")); return; }
        int32_t i;
        if (!normIndex(vm, n ? a[0] : mkInt(-1), v.size(), i, F("pop"))) return;
        r = v[i];
        v.erase(v.begin() + i);
        return;
      }
      case M_remove: case M_index: {
        if (n < 1) break;
        for (size_t i = 0; i < v.size(); i++)
          if (eqv(v[i], a[0])) {
            if (m == M_remove) v.erase(v.begin() + i); else r = mkInt(i);
            return;
          }
        VALERR(F("value is not in list"));
        return;
      }
      case M_count: { if (n < 1) break; int c = 0; for (auto& x : v) if (eqv(x, a[0])) c++; r = mkInt(c); return; }
      case M_sort: { const Value* rev = kw.get("reverse"); insertionSort(vm, v, rev && truthy(*rev)); return; }
      case M_reverse: std::reverse(v.begin(), v.end()); return;
      case M_clear: v.clear(); return;
      case M_copy: { std::vector<Value> c = v; r = listFrom(std::move(c)); return; }
    }
  } else if (o.t == T_DICT) {
    DictObj* d = DCT(o);
    switch (m) {
      case M_keys: { std::vector<Value> c = d->k; r = listFrom(std::move(c)); return; }
      case M_values: { std::vector<Value> c = d->v; r = listFrom(std::move(c)); return; }
      case M_items: {
        std::vector<Value> out;
        for (size_t i = 0; i < d->k.size(); i++) {
          std::vector<Value> p;
          p.push_back(d->k[i]);
          p.push_back(d->v[i]);
          out.push_back(listFrom(std::move(p), true));
        }
        r = listFrom(std::move(out));
        return;
      }
      case M_get: case M_pop: {
        if (n < 1) break;
        int i = dictFind(d, a[0]);
        if (i < 0) {
          if (n > 1) r = a[1];
          else if (m == M_pop) lfail(vm, F("KeyError"), toRepr(a[0]));
          return;
        }
        r = d->v[i];
        if (m == M_pop) { d->k.erase(d->k.begin() + i); d->v.erase(d->v.begin() + i); }
        return;
      }
      case M_update:
        if (n && a[0].t == T_DICT) for (size_t i = 0; i < DCT(a[0])->k.size(); i++) dictSet(d, DCT(a[0])->k[i], DCT(a[0])->v[i]);
        return;
      case M_clear: d->k.clear(); d->v.clear(); return;
      case M_copy: { DictObj* c = newDict(r); c->k = d->k; c->v = d->v; return; }
    }
  } else if (o.t == T_STR) {
    const String& s = SSTR(o);
    switch (m) {
      case M_upper: { String t = s; t.toUpperCase(); r = mkStr(t); return; }
      case M_lower: { String t = s; t.toLowerCase(); r = mkStr(t); return; }
      case M_strip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, true, true)); return;
      case M_lstrip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, true, false)); return;
      case M_rstrip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, false, true)); return;
      case M_split: case M_splitlines: {
        std::vector<Value> out;
        int maxs = n > 1 ? asI(a[1]) : -1;
        if (m == M_splitlines || !n || a[0].t == T_NONE) {
          const char* ws = m == M_splitlines ? "\n" : " \t\r\n";
          unsigned i = 0;
          while (i < s.length()) {
            if (m != M_splitlines) while (i < s.length() && strchr(ws, s[i])) i++;
            if (i >= s.length()) break;
            unsigned j = i;
            if (maxs >= 0 && (int)out.size() == maxs) j = s.length();
            else while (j < s.length() && !strchr(ws, s[j])) j++;
            String part = s.substring(i, j);
            if (m == M_splitlines && part.endsWith("\r")) part.remove(part.length() - 1);
            out.push_back(mkStr(part));
            i = j + (m == M_splitlines ? 1 : 0);
          }
        } else {
          String sep = toStr(a[0]);
          if (!sep.length()) { VALERR(F("empty separator")); return; }
          int st = 0;
          for (;;) {
            int k = (maxs >= 0 && (int)out.size() == maxs) ? -1 : s.indexOf(sep, st);
            if (k < 0) { out.push_back(mkStr(s.substring(st))); break; }
            out.push_back(mkStr(s.substring(st, k)));
            st = k + sep.length();
          }
        }
        r = listFrom(std::move(out));
        return;
      }
      case M_join: {
        if (n != 1) break;
        std::vector<Value> v;
        if (!toVec(vm, a[0], v)) return;
        String t;
        for (size_t i = 0; i < v.size(); i++) {
          if (v[i].t != T_STR) { TYPEERR(String(F("sequence item: expected str, got ")) + typeName(v[i])); return; }
          if (i) t += s;
          t += SSTR(v[i]);
        }
        r = mkStr(t);
        return;
      }
      case M_replace: { if (n < 2) break; String t = s; t.replace(toStr(a[0]), toStr(a[1])); r = mkStr(t); return; }
      case M_startswith: if (n < 1) break; r = mkBool(s.startsWith(toStr(a[0]))); return;
      case M_endswith: if (n < 1) break; r = mkBool(s.endsWith(toStr(a[0]))); return;
      case M_find: case M_index: {
        if (n < 1) break;
        int k = s.indexOf(toStr(a[0]));
        if (k < 0 && m == M_index) { VALERR(F("substring not found")); return; }
        if (k > 0) { String pre = s.substring(0, k); k = u8len(pre); }
        r = mkInt(k);
        return;
      }
      case M_count: {
        if (n < 1) break;
        String sub = toStr(a[0]);
        int c = 0, st = 0;
        if (sub.length()) while ((st = s.indexOf(sub, st)) >= 0) { c++; st += sub.length(); }
        r = mkInt(c);
        return;
      }
      case M_format: r = mkStr(strFormat(vm, s, a, n, kw)); return;
      case M_isdigit: case M_isalpha: {
        bool ok = s.length() > 0;
        for (unsigned i = 0; i < s.length() && ok; i++) ok = m == M_isdigit ? isdigit(s[i]) : isalpha(s[i]);
        r = mkBool(ok);
        return;
      }
      case M_read: r = o; return;  // so os.popen(cmd).read() works
    }
  } else if (o.t == T_FILE) {
    FileObj* f = (FileObj*)o.u.o;
    switch (m) {
      case M_read: r = mkStr(fsReadFile(f->path)); return;
      case M_readlines: { std::vector<Value> v; toVec(vm, o, v); r = listFrom(std::move(v)); return; }
      case M_write: {
        if (n < 1) break;
        if (f->mode == 'r') { lfail(vm, F("OSError"), F("file not open for writing")); return; }
        String s = toStr(a[0]);
        if (!fsWriteFile(f->path, s, true)) { lfail(vm, F("OSError"), F("write failed (disk full?)")); return; }
        r = mkInt(u8len(s));
        return;
      }
      case M_close: return;
    }
  }
  lfail(vm, F("AttributeError"), String("'") + typeName(o) + F("' object has no attribute '") + vm.names[nm] + "'");
}

static void callUser(LpyVM& vm, int idx, size_t base, int np, int nk, uint32_t kwAt) {
  FuncInfo& f = vm.funcs[idx];
  if (vm.frames.size() >= 32) { lfail(vm, F("RecursionError"), F("maximum recursion depth exceeded")); return; }
  size_t npar = f.params.size();
  if ((size_t)np > npar) {
    TYPEERR(vm.names[f.name] + F("() takes ") + String(npar) + F(" arguments but ") + String(np) + F(" were given"));
    return;
  }
  Frame fr;
  fr.ret = vm.pc;
  fr.base = base;
  fr.ln = f.params;
  Value undef;
  undef.t = T_UNDEF;
  fr.lv.assign(npar, undef);
  for (int i = 0; i < np; i++) fr.lv[i] = vm.stack[base + 1 + i];
  for (int k = 0; k < nk; k++) {
    uint16_t id = vm.code[kwAt + 2 * k] | (vm.code[kwAt + 2 * k + 1] << 8);
    size_t i = 0;
    while (i < npar && f.params[i] != id) i++;
    if (i == npar) { TYPEERR(vm.names[f.name] + F("() got an unexpected keyword argument '") + vm.names[id] + "'"); return; }
    fr.lv[i] = vm.stack[base + 1 + np + k];
  }
  for (size_t i = 0; i < npar; i++) {
    if (fr.lv[i].t != T_UNDEF) continue;
    if (f.defs[i] < 0) {
      TYPEERR(vm.names[f.name] + F("() missing argument '") + vm.names[f.params[i]] + "'");
      return;
    }
    fr.lv[i] = vm.consts[f.defs[i]];
  }
  vm.frames.push_back(std::move(fr));
  vm.pc = f.addr;
}

static void loadName(LpyVM& vm, uint16_t id) {
  if (!vm.frames.empty()) {
    Frame& f = vm.frames.back();
    for (size_t i = 0; i < f.ln.size(); i++)
      if (f.ln[i] == id && f.lv[i].t != T_UNDEF) { push(vm, f.lv[i]); return; }
  }
  Value& g = vm.globals[id];
  if (g.t != T_UNDEF) { push(vm, g); return; }
  const char* nm = vm.names[id].c_str();
  int b = tblFind(T_FUNCS, nm);
  if (b >= 0) { g = mkTag(T_BUILTIN, b); push(vm, g); return; }
  int m = tblFind(T_MODS, nm);
  if (m >= 0) { g = mkTag(T_MODULE, m); push(vm, g); return; }
  if (!strcmp(nm, "machine")) { g = mkTag(T_MODULE, MD_gpio); push(vm, g); return; }
  lfail(vm, F("NameError"), String(F("name '")) + vm.names[id] + F("' is not defined"));
}

static void storeLocal(LpyVM& vm, uint16_t id, Value&& v) {
  Frame& f = vm.frames.back();
  for (size_t i = 0; i < f.ln.size(); i++)
    if (f.ln[i] == id) { f.lv[i] = std::move(v); return; }
  f.ln.push_back(id);
  f.lv.push_back(std::move(v));
}

// jump to the innermost except: handler, or report the error
static bool unwind(LpyVM& vm) {
  if (vm.handlers.empty()) return false;
  Handler h = vm.handlers.back();
  vm.handlers.pop_back();
  while (vm.frames.size() > h.frames) vm.frames.pop_back();
  vm.stack.resize(h.sp);
  vm.err = false;
  vm.pc = h.pc;
  pushm(vm, mkStr(vm.emsg));
  return true;
}

static int traceback(LpyVM& vm) {
  vm.out->print(F("Traceback (most recent call last):\n  line "));
  vm.out->print(vm.line);
  vm.out->print('\n');
  vm.out->print(vm.etype);
  if (vm.emsg.length()) { vm.out->print(F(": ")); vm.out->print(vm.emsg); }
  vm.out->print('\n');
  return 1;
}

// Executes bytecode. Returns -1 to yield, otherwise the exit code.
static int run(LpyVM& vm, Proc* p, uint32_t sliceMs) {
  if (vm.inputPending) {  // a line arrived for input()
    String v = envGet(F("__lpyin"));
    envUnset(F("__lpyin"));
    if (!vm.stack.empty()) vm.stack.back() = mkStr(v);
    vm.inputPending = false;
  }
  vm.signal = vm.err;
  uint32_t t0 = millis();
  uint16_t cnt = 0;
  std::vector<uint8_t>& code = vm.code;
  for (;;) {
    if (++cnt >= 128) {
      cnt = 0;
      if (vm.sync || !p) {
        if (millis() - t0 > 25) { lcIdle(); t0 = millis(); }
        if (lcKilled()) return 130;
      } else {
        if (p->killed) return 130;
        if (millis() - t0 >= sliceMs) return -1;
      }
    }
    uint8_t op = code[vm.pc++];
    switch (op) {
      case O_END: return 0;
      case O_LINE: vm.line = rd16(vm); break;
      case O_CONST: push(vm, vm.consts[rd16(vm)]); break;
      case O_LOAD: loadName(vm, rd16(vm)); break;
      case O_STOREL: { uint16_t id = rd16(vm); storeLocal(vm, id, pop(vm)); break; }
      case O_STOREG: { uint16_t id = rd16(vm); vm.globals[id] = pop(vm); break; }
      case O_POP: vm.stack.pop_back(); break;
      case O_DUP2: { size_t n = vm.stack.size(); push(vm, vm.stack[n - 2]); push(vm, vm.stack[n - 1]); break; }
      case O_BIN: {
        uint8_t bop = code[vm.pc++];
        Value b = pop(vm);
        Value r;
        if (arith(vm, bop, vm.stack.back(), b, r)) vm.stack.back() = std::move(r);
        break;
      }
      case O_NOT: vm.stack.back() = mkBool(!truthy(vm.stack.back())); break;
      case O_NEG: {
        Value& v = vm.stack.back();
        if (isIntish(v)) v = mkInt(-v.u.i);
        else if (v.t == T_FLOAT) v = mkFloat(-v.u.f);
        else TYPEERR(String(F("bad operand type for unary -: '")) + typeName(v) + "'");
        break;
      }
      case O_INV: {
        Value& v = vm.stack.back();
        if (isIntish(v)) v = mkInt(~v.u.i); else TYPEERR(F("bad operand type for unary ~"));
        break;
      }
      case O_INDEX: {
        Value i = pop(vm);
        Value r;
        getIndex(vm, vm.stack.back(), i, r);
        if (!vm.err) vm.stack.back() = std::move(r);
        break;
      }
      case O_STOREIDX: {
        Value v = pop(vm), i = pop(vm), o = pop(vm);
        setIndex(vm, o, i, v);
        break;
      }
      case O_DELIDX: {
        Value i = pop(vm), o = pop(vm);
        delIndex(vm, o, i);
        break;
      }
      case O_SLICE: {
        uint8_t fl = code[vm.pc++];
        Value hi, lo;
        if (fl & 2) hi = pop(vm);
        if (fl & 1) lo = pop(vm);
        Value r;
        sliceOf(vm, vm.stack.back(), lo, hi, r);
        if (!vm.err) vm.stack.back() = std::move(r);
        break;
      }
      case O_LIST: {
        uint16_t n = rd16(vm);
        bool tuple = n & 0x8000;
        n &= 0x7FFF;
        std::vector<Value> v;
        v.reserve(n);
        size_t base = vm.stack.size() - n;
        for (size_t i = base; i < vm.stack.size(); i++) v.push_back(std::move(vm.stack[i]));
        vm.stack.resize(base);
        pushm(vm, listFrom(std::move(v), tuple));
        break;
      }
      case O_DICT: {
        uint16_t n = rd16(vm);
        Value d;
        DictObj* o = newDict(d);
        size_t base = vm.stack.size() - 2 * n;
        for (size_t i = base; i < vm.stack.size(); i += 2) dictSet(o, vm.stack[i], vm.stack[i + 1]);
        vm.stack.resize(base);
        pushm(vm, std::move(d));
        break;
      }
      case O_LISTAPPEND: {
        Value v = pop(vm);
        LST(vm.stack[vm.stack.size() - 2])->v.push_back(std::move(v));
        break;
      }
      case O_JMP: { int16_t off = (int16_t)rd16(vm); vm.pc += off; break; }
      case O_JF: {
        int16_t off = (int16_t)rd16(vm);
        if (!truthy(vm.stack.back())) vm.pc += off;
        vm.stack.pop_back();
        break;
      }
      case O_JFK: case O_JTK: {
        int16_t off = (int16_t)rd16(vm);
        if (truthy(vm.stack.back()) == (op == O_JTK)) vm.pc += off;
        else vm.stack.pop_back();
        break;
      }
      case O_ITER: {
        Value& v = vm.stack.back();
        if (v.t == T_ITER) break;
        if (v.t == T_FILE) {
          std::vector<Value> lines;
          toVec(vm, v, lines);
          v = listFrom(std::move(lines));
        }
        if (v.t != T_LIST && v.t != T_STR && v.t != T_DICT && v.t != T_RANGE) {
          TYPEERR(String("'") + typeName(v) + F("' object is not iterable"));
          break;
        }
        IterObj* it = new IterObj();
        it->src = v;
        v = mkObj(T_ITER, it);
        break;
      }
      case O_FORITER: {
        int16_t off = (int16_t)rd16(vm);
        IterObj* it = (IterObj*)vm.stack.back().u.o;
        Value& s = it->src;
        Value next;
        bool ok = false;
        switch (s.t) {
          case T_LIST: if (it->i < (int32_t)LST(s)->v.size()) { next = LST(s)->v[it->i++]; ok = true; } break;
          case T_DICT: if (it->i < (int32_t)DCT(s)->k.size()) { next = DCT(s)->k[it->i++]; ok = true; } break;
          case T_STR: {
            const String& str = SSTR(s);
            if (it->i < (int32_t)str.length()) {
              int j = it->i + 1;
              while (j < (int)str.length() && (str[j] & 0xC0) == 0x80) j++;
              next = mkStr(str.substring(it->i, j));
              it->i = j;
              ok = true;
            }
            break;
          }
          case T_RANGE: {
            RangeObj* rg = (RangeObj*)s.u.o;
            int32_t v = rg->a + it->i * rg->s;
            if (rg->s > 0 ? v < rg->b : v > rg->b) { next = mkInt(v); it->i++; ok = true; }
            break;
          }
        }
        if (ok) pushm(vm, std::move(next));
        else { vm.stack.pop_back(); vm.pc += off; }
        break;
      }
      case O_UNPACK: {
        uint8_t n = code[vm.pc++];
        Value v = pop(vm);
        std::vector<Value> items;
        if (!toVec(vm, v, items)) break;
        if (items.size() != n) {
          VALERR(String(F("expected ")) + String(n) + F(" values to unpack, got ") + String(items.size()));
          break;
        }
        for (int i = n - 1; i >= 0; i--) pushm(vm, std::move(items[i]));
        break;
      }
      case O_CALL: case O_CALLM: {
        uint16_t nm = op == O_CALLM ? rd16(vm) : 0;
        uint8_t np = code[vm.pc++], nk = code[vm.pc++];
        uint32_t kwAt = vm.pc;
        vm.pc += 2 * nk;
        size_t base = vm.stack.size() - np - nk - 1;
        Value& f = vm.stack[base];
        Value* args = vm.stack.data() + base + 1;
        KwArgs kw{vm, kwAt, nk, args + np};
        Value r;
        if (op == O_CALLM) {
          if (f.t == T_MODULE) {
            Value fn;
            if (!moduleAttr(vm, f.u.i, nm, fn)) break;
            if (fn.t != T_BUILTIN) { TYPEERR(F("object is not callable")); break; }
            callBuiltin(vm, fn.u.i, args, np, kw, r);
          } else callMethod(vm, f, nm, args, np, kw, r);
        } else if (f.t == T_FUNC) {
          callUser(vm, f.u.i, base, np, nk, kwAt);
          break;
        } else if (f.t == T_BUILTIN) {
          callBuiltin(vm, f.u.i, args, np, kw, r);
        } else {
          TYPEERR(String("'") + typeName(f) + F("' object is not callable"));
          break;
        }
        vm.stack.resize(base);
        pushm(vm, std::move(r));
        break;
      }
      case O_ATTR: {
        uint16_t nm = rd16(vm);
        Value& o = vm.stack.back();
        if (o.t != T_MODULE) {
          lfail(vm, F("AttributeError"), String("'") + typeName(o) + F("' object has no attribute '") + vm.names[nm] + "'");
          break;
        }
        Value r;
        if (moduleAttr(vm, o.u.i, nm, r)) o = std::move(r);
        break;
      }
      case O_RET: {
        Value r = pop(vm);
        Frame& f = vm.frames.back();
        vm.pc = f.ret;
        vm.stack.resize(f.base);
        size_t depth = vm.frames.size();
        while (!vm.handlers.empty() && vm.handlers.back().frames >= depth) vm.handlers.pop_back();
        vm.frames.pop_back();
        pushm(vm, std::move(r));
        break;
      }
      case O_MAKEFUNC: pushm(vm, mkTag(T_FUNC, rd16(vm))); break;
      case O_SETUPEXC: {
        int16_t off = (int16_t)rd16(vm);
        if (vm.handlers.size() >= 16) { lfail(vm, F("RecursionError"), F("too many nested try blocks")); break; }
        vm.handlers.push_back({(uint32_t)(vm.pc + off), (uint16_t)vm.frames.size(), (uint16_t)vm.stack.size()});
        break;
      }
      case O_POPEXC: if (!vm.handlers.empty()) vm.handlers.pop_back(); break;
      case O_EXCMATCH: {
        const String& want = vm.names[rd16(vm)];
        bool m = want == vm.etype || want == "Exception" || want == "BaseException" ||
                 (want == "OSError" && vm.etype == "FileNotFoundError") ||
                 (want == "ArithmeticError" && vm.etype == "ZeroDivisionError") ||
                 (want == "LookupError" && (vm.etype == "IndexError" || vm.etype == "KeyError"));
        pushm(vm, mkBool(m));
        break;
      }
      case O_RAISE: {
        Value msg = pop(vm), type = pop(vm);
        vm.err = false;
        String t = toStr(type);
        if (t == "KeyboardInterrupt" || t == "SystemExit") {
          vm.exitReq = true;
          vm.exitCode = t == "SystemExit" ? 0 : 130;
          vm.signal = true;
          break;
        }
        vm.etype = t;
        vm.emsg = toStr(msg);
        vm.err = true;
        vm.signal = true;
        break;
      }
      case O_RERAISE:
        if (!vm.etype.length()) vm.etype = F("RuntimeError");
        vm.err = true;
        vm.signal = true;
        break;
      case O_TOSTR:
        if (vm.stack.back().t != T_STR) vm.stack.back() = mkStr(toStr(vm.stack.back()));
        break;
      case O_FMT: {
        Value spec = pop(vm);
        String s = fmtSpec(vm, vm.stack.back(), SSTR(spec));
        vm.stack.back() = mkStr(s);
        break;
      }
      default:
        lfail(vm, F("SystemError"), F("bad bytecode"));
    }
    if (!vm.signal) continue;
    // something special happened
    if (vm.err) {
      if (unwind(vm)) { vm.signal = false; continue; }
      return traceback(vm);
    }
    vm.signal = false;
    if (vm.exitReq) return vm.exitCode;
    if (vm.yieldReq) {
      vm.yieldReq = false;
      uint32_t ms = vm.sleepMs;
      vm.sleepMs = 0;
      if (vm.sync || !p) {
        if (ms && !lcSleep(ms)) return 130;
        if (!ms) lcIdle();
        continue;
      }
      if (ms) {
        p->wakeAt = millis() + ms;
        if (!p->wakeAt) p->wakeAt = 1;
        p->state = 'S';
      }
      return -1;
    }
    if (vm.inputPending) {
      if (vm.sync || !p || !curJob) { vm.inputPending = false; continue; }
      curJob->readVar = F("__lpyin");
      curJob->readWait = true;
      p->state = 'S';
      p->wakeAt = 0;
      return -1;
    }
  }
}

// ============================================================ API
LpyVM* lpyCreate(const String& prog, String& err) {
  LpyVM* vm = new LpyVM();
  if (!compileProg(*vm, prog, err)) { delete vm; return nullptr; }
  return vm;
}

void lpyDestroy(LpyVM* vm) { delete vm; }

int lpyStep(LpyVM* vm, ShellCtx& ctx, Print& out, String* args, int nargs, Proc& p, uint32_t sliceMs) {
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = args;
  vm->nargs = nargs;
  vm->sync = false;
  return run(*vm, &p, sliceMs);
}

int lpyRunSync(const String& prog, ShellCtx& ctx, Print& out, String* argv, int argc) {
  String err;
  LpyVM* vm = lpyCreate(prog, err);
  if (!vm) { out.println(err); return 1; }
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = argv;
  vm->nargs = argc;
  vm->sync = true;
  int rc = run(*vm, nullptr, 0);
  delete vm;
  return rc;
}
