// lc_basic.cpp : a small BASIC interpreter (classic line-numbered style).
//
//   10 PRINT "HELLO"            statements: PRINT (?) INPUT LET IF/THEN/ELSE GOTO GOSUB RETURN
//   20 FOR I = 1 TO 10 STEP 2   FOR/NEXT WHILE/WEND DIM DATA/READ/RESTORE END STOP REM (')
//   30 NEXT I                   CLS SLEEP s  RANDOMIZE  PINMODE p,m  DWRITE p,v  LED v
//
// Variables: A, NAME, A$ (string), arrays DIM A(10), B$(5), M(3,3). Numbers are floats.
// Operators: + - * / ^ MOD \ (integer divide) = <> < > <= >= AND OR NOT (true is -1).
// Functions: ABS INT SGN SQR SIN COS TAN ATN EXP LOG RND LEN VAL ASC CHR$ STR$ LEFT$ RIGHT$ MID$
//            INSTR UCASE$ LCASE$ STRING$ TIMER TIME$ DREAD AREAD, and TAB()/SPC() in PRINT.
// Several statements per line with ':'. A program without line numbers is numbered 10, 20, ...
// Interactive mode: type numbered lines to edit, RUN, LIST [a-b], NEW, SAVE "f", LOAD "f", FILES, BYE.
// The program text is interpreted directly from the stored lines (no compile step), which keeps RAM small.
#include "lc_basic.h"
#include <vector>
#include <math.h>
#include <time.h>
#include <LittleFS.h>
#include "lc_fs.h"
#include "lc_job.h"
#include "lc_perm.h"

struct BVal { bool s = false; float n = 0; String str; };
struct BLine { uint16_t num; String t; };
struct BFor { String var; float lim, step; int li; uint16_t pos; };
struct BPos { int li; uint16_t pos; };
struct BArr { String name; uint16_t d1 = 0, d2 = 0; std::vector<float> n; std::vector<String> s; };

struct BasicVM {
  std::vector<BLine> prog;
  std::vector<String> nk; std::vector<float> nv;   // numeric variables
  std::vector<String> sk; std::vector<String> sv;  // string variables
  std::vector<BArr> arrs;
  std::vector<BFor> fors;
  std::vector<BPos> gosubs, whiles;
  std::vector<BVal> data;
  size_t dataIx = 0;
  int li = -1;                 // current line (-1: the immediate line)
  String imm;                  // interactive mode: the line being executed
  const char* base = nullptr;  // text of the current line
  const char* p = nullptr;     // parse position
  bool running = false, repl = false, err = false, ended = false, quit = false;
  String emsg;
  uint8_t col = 0;             // print column
  // INPUT
  bool wantLine = false;
  std::vector<String> inVars;
  String file;
  uint32_t sleepMs = 0;
  Print* out = nullptr;
  ShellCtx* ctx = nullptr;
};

// ------------------------------------------------------------ helpers
static void berr(BasicVM& v, const String& m) {
  if (v.err) return;
  v.err = true;
  v.emsg = m;
}
static void skipSp(BasicVM& v) { while (*v.p == ' ' || *v.p == '\t') v.p++; }
static bool isIdStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool isIdChar(char c) { return isalnum((unsigned char)c) || c == '_'; }
// keyword at p (case-insensitive, not followed by a name character); consumes it
static bool kwP(BasicVM& v, PGM_P w) {
  skipSp(v);
  size_t n = strlen_P(w);
  if (strncasecmp_P(v.p, w, n)) return false;
  char c = v.p[n];
  if (isIdChar(c) && isalpha((unsigned char)pgm_read_byte(w + n - 1))) return false;
  v.p += n;
  return true;
}
#define kw(v, s) kwP(v, PSTR(s))
static bool sym(BasicVM& v, char c) {
  skipSp(v);
  if (*v.p != c) return false;
  v.p++;
  return true;
}
static bool expect(BasicVM& v, char c) {
  if (sym(v, c)) return true;
  berr(v, String(F("expected '")) + c + "'");
  return false;
}
static String ident(BasicVM& v) {
  skipSp(v);
  String s;
  while (isIdChar(*v.p)) s += (char)toupper(*v.p++);
  if (s.length() && *v.p == '$') { s += '$'; v.p++; }
  return s;
}
static String fmtNum(float n) {
  if (n == (int32_t)n && fabsf(n) < 1e9f) return String((int32_t)n);
  char b[24];
  snprintf(b, sizeof b, "%.7g", n);
  return String(b);
}
static float* numVar(BasicVM& v, const String& k) {
  for (size_t i = 0; i < v.nk.size(); i++) if (v.nk[i] == k) return &v.nv[i];
  if (v.nk.size() >= 200) { berr(v, F("too many variables")); static float dummy; return &dummy; }
  v.nk.push_back(k);
  v.nv.push_back(0);
  return &v.nv.back();
}
static String* strVar(BasicVM& v, const String& k) {
  for (size_t i = 0; i < v.sk.size(); i++) if (v.sk[i] == k) return &v.sv[i];
  if (v.sk.size() >= 100) { berr(v, F("too many variables")); static String dummy; return &dummy; }
  v.sk.push_back(k);
  v.sv.push_back(String());
  return &v.sv.back();
}
static BArr* findArr(BasicVM& v, const String& k) {
  for (auto& a : v.arrs) if (a.name == k) return &a;
  return nullptr;
}
static BArr* makeArr(BasicVM& v, const String& k, int d1, int d2) {
  if (findArr(v, k)) { berr(v, String(F("array already dimensioned: ")) + k); return nullptr; }
  uint32_t n = (uint32_t)(d1 + 1) * (d2 + 1);
  if (d1 < 0 || d2 < 0 || n > 4000) { berr(v, F("array too big (4000 elements max)")); return nullptr; }
  BArr a;
  a.name = k;
  a.d1 = d1;
  a.d2 = d2;
  if (k.endsWith("$")) a.s.resize(n); else a.n.assign(n, 0);
  v.arrs.push_back(std::move(a));
  return &v.arrs.back();
}
static int lineIndex(BasicVM& v, int num) {
  int lo = 0, hi = (int)v.prog.size() - 1;
  while (lo <= hi) {
    int m = (lo + hi) / 2;
    if (v.prog[m].num == num) return m;
    if (v.prog[m].num < num) lo = m + 1; else hi = m - 1;
  }
  return -1;
}
static void setLine(BasicVM& v, int li, uint16_t pos = 0) {
  v.li = li;
  v.base = li < 0 ? v.imm.c_str() : v.prog[li].t.c_str();
  v.p = v.base + pos;
}
static uint16_t posNow(BasicVM& v) { return v.p - v.base; }
static void toEol(BasicVM& v) { v.p += strlen(v.p); }

static void outStr(BasicVM& v, const String& s) {
  v.out->print(s);
  for (size_t i = 0; i < s.length(); i++) v.col = s[i] == '\n' ? 0 : v.col + 1;
}

// ------------------------------------------------------------ expressions
static BVal expr(BasicVM& v);
static float num(BasicVM& v) {
  BVal x = expr(v);
  if (x.s) berr(v, F("type mismatch (number expected)"));
  return x.n;
}
static String str(BasicVM& v) {
  BVal x = expr(v);
  if (!x.s) berr(v, F("type mismatch (string expected)"));
  return x.str;
}
static BVal mkN(float n) { BVal r; r.n = n; return r; }
static BVal mkS(const String& s) { BVal r; r.s = true; r.str = s; return r; }

// array element reference after NAME( was read
static bool arrIndex(BasicVM& v, const String& k, BArr*& a, uint32_t& ix) {
  int i1 = (int)num(v), i2 = 0;
  if (sym(v, ',')) i2 = (int)num(v);
  if (!expect(v, ')')) return false;
  a = findArr(v, k);
  if (!a) a = makeArr(v, k, 10, i2 ? 10 : 0);  // classic: arrays up to 10 need no DIM
  if (!a || v.err) return false;
  if (i1 < 0 || i1 > a->d1 || i2 < 0 || i2 > a->d2) { berr(v, String(F("subscript out of range: ")) + k); return false; }
  ix = (uint32_t)i1 * (a->d2 + 1) + i2;
  return true;
}

#define FEQ(s) (strcmp_P(f.c_str(), PSTR(s)) == 0)
static BVal callFn(BasicVM& v, const String& f) {
  // every function takes its arguments in parentheses (TIMER and TIME$ take none)
  if (FEQ("TIMER")) return mkN(millis() / 1000.0f);
  if (FEQ("TIME$") || FEQ("DATE$")) {
    time_t t = time(nullptr);
    struct tm lt;
    localtime_r(&t, &lt);
    char b[16];
    if (FEQ("TIME$")) strftime(b, sizeof b, "%H:%M:%S", &lt); else strftime(b, sizeof b, "%Y-%m-%d", &lt);
    return mkS(b);
  }
  if (FEQ("RND") && !(skipSp(v), *v.p == '(')) return mkN(random(0x7FFFFFFF) / 2147483648.0f);
  if (!expect(v, '(')) return BVal();
  std::vector<BVal> a;
  if (!sym(v, ')')) {
    do a.push_back(expr(v)); while (!v.err && sym(v, ','));
    if (!expect(v, ')')) return BVal();
  }
  if (v.err) return BVal();
  auto N = [&](size_t i) -> float { if (i >= a.size() || a[i].s) { berr(v, String(F("bad argument to ")) + f); return 0; } return a[i].n; };
  auto S = [&](size_t i) -> String { if (i >= a.size() || !a[i].s) { berr(v, String(F("bad argument to ")) + f); return String(); } return a[i].str; };
  if (FEQ("ABS")) return mkN(fabsf(N(0)));
  if (FEQ("INT")) return mkN(floorf(N(0)));
  if (FEQ("FIX")) return mkN(truncf(N(0)));
  if (FEQ("SGN")) { float x = N(0); return mkN(x > 0 ? 1 : x < 0 ? -1 : 0); }
  if (FEQ("SQR")) { float x = N(0); if (x < 0) { berr(v, F("illegal function call (SQR of a negative)")); return BVal(); } return mkN(sqrtf(x)); }
  if (FEQ("SIN")) return mkN(sinf(N(0)));
  if (FEQ("COS")) return mkN(cosf(N(0)));
  if (FEQ("TAN")) return mkN(tanf(N(0)));
  if (FEQ("ATN")) return mkN(atanf(N(0)));
  if (FEQ("EXP")) return mkN(expf(N(0)));
  if (FEQ("LOG")) { float x = N(0); if (x <= 0) { berr(v, F("illegal function call (LOG)")); return BVal(); } return mkN(logf(x)); }
  if (FEQ("RND")) {
    float x = a.empty() ? 1 : N(0);
    if (x > 1) return mkN(1 + random((int32_t)x));  // RND(6) -> 1..6
    return mkN(random(0x7FFFFFFF) / 2147483648.0f);
  }
  if (FEQ("MIN")) return mkN(fminf(N(0), N(1)));
  if (FEQ("MAX")) return mkN(fmaxf(N(0), N(1)));
  if (FEQ("LEN")) return mkN(S(0).length());
  if (FEQ("VAL")) return mkN(S(0).toFloat());
  if (FEQ("ASC")) { String s = S(0); return mkN(s.length() ? (uint8_t)s[0] : 0); }
  if (FEQ("CHR$")) return mkS(String((char)(int)N(0)));
  if (FEQ("STR$")) return mkS(fmtNum(N(0)));
  if (FEQ("LEFT$")) { String s = S(0); int n = N(1); return mkS(s.substring(0, n < 0 ? 0 : n)); }
  if (FEQ("RIGHT$")) { String s = S(0); int n = N(1); return mkS(n >= (int)s.length() ? s : s.substring(s.length() - (n < 0 ? 0 : n))); }
  if (FEQ("MID$")) {
    String s = S(0);
    int st = (int)N(1) - 1, n = a.size() > 2 ? (int)N(2) : (int)s.length();
    if (st < 0) st = 0;
    return mkS(s.substring(st, st + (n < 0 ? 0 : n)));
  }
  if (FEQ("INSTR")) {
    if (a.size() == 3) { int st = (int)N(0) - 1; return mkN(S(1).indexOf(S(2), st < 0 ? 0 : st) + 1); }
    return mkN(S(0).indexOf(S(1)) + 1);
  }
  if (FEQ("UCASE$") || FEQ("UPPER$")) { String s = S(0); s.toUpperCase(); return mkS(s); }
  if (FEQ("LCASE$") || FEQ("LOWER$")) { String s = S(0); s.toLowerCase(); return mkS(s); }
  if (FEQ("STRING$")) {
    int n = N(0);
    char c = a.size() > 1 && a[1].s ? (a[1].str.length() ? a[1].str[0] : ' ') : (char)(a.size() > 1 ? (int)a[1].n : ' ');
    String s;
    for (int i = 0; i < n && i < 1000; i++) s += c;
    return mkS(s);
  }
  if (FEQ("SPACE$")) { String s; for (int i = 0; i < (int)N(0) && i < 1000; i++) s += ' '; return mkS(s); }
  if (FEQ("DREAD")) return mkN(digitalRead((int)N(0)));
  if (FEQ("AREAD")) return mkN(analogRead(A0));
  berr(v, String(F("unknown function ")) + f);
  return BVal();
}

static const char FN_NAMES[] PROGMEM = "ABS INT FIX SGN SQR SIN COS TAN ATN EXP LOG RND MIN MAX LEN VAL ASC CHR$ STR$ "
  "LEFT$ RIGHT$ MID$ INSTR UCASE$ UPPER$ LCASE$ LOWER$ STRING$ SPACE$ DREAD AREAD TIMER TIME$ DATE$ ";
static bool isFnName(const String& n) {
  PGM_P p = FN_NAMES;
  for (;;) {
    size_t i = 0;
    char c;
    while ((c = pgm_read_byte(p + i)) != ' ' && c) i++;
    if (!c) return false;
    if (i == n.length() && !strncmp_P(n.c_str(), p, i)) return true;
    p += i + 1;
  }
}

static BVal atom(BasicVM& v) {
  skipSp(v);
  char c = *v.p;
  if (c == '"') {
    v.p++;
    const char* e = strchr(v.p, '"');
    String s;
    if (!e) { s = v.p; v.p += s.length(); return mkS(s); }
    s.concat(v.p, e - v.p);
    v.p = e + 1;
    return mkS(s);
  }
  if (isdigit((unsigned char)c) || c == '.') {
    char* e;
    float n = strtof(v.p, &e);
    if (e == v.p) { berr(v, F("syntax error")); return BVal(); }
    v.p = e;
    return mkN(n);
  }
  if (c == '&' && (v.p[1] == 'H' || v.p[1] == 'h')) {  // &HFF
    char* e;
    long n = strtol(v.p + 2, &e, 16);
    v.p = e;
    return mkN(n);
  }
  if (c == '(') {
    v.p++;
    BVal x = expr(v);
    expect(v, ')');
    return x;
  }
  if (isIdStart(c)) {
    String n = ident(v);
    if (isFnName(n)) return callFn(v, n);
    if (sym(v, '(')) {
      BArr* a;
      uint32_t ix;
      if (!arrIndex(v, n, a, ix)) return BVal();
      return n.endsWith("$") ? mkS(a->s[ix]) : mkN(a->n[ix]);
    }
    if (n.endsWith("$")) return mkS(*strVar(v, n));
    return mkN(*numVar(v, n));
  }
  berr(v, F("syntax error"));
  return BVal();
}
static BVal unary(BasicVM& v);
static BVal powr(BasicVM& v) {
  BVal x = atom(v);
  if (sym(v, '^')) {
    BVal y = unary(v);
    if (x.s || y.s) { berr(v, F("type mismatch")); return BVal(); }
    x.n = powf(x.n, y.n);
  }
  return x;
}
static BVal unary(BasicVM& v) {
  if (sym(v, '-')) { BVal x = unary(v); if (x.s) berr(v, F("type mismatch")); x.n = -x.n; return x; }
  if (sym(v, '+')) return unary(v);
  return powr(v);
}
static BVal mul(BasicVM& v) {
  BVal x = unary(v);
  for (;;) {
    char op;
    if (sym(v, '*')) op = '*';
    else if (sym(v, '/')) op = '/';
    else if (sym(v, '\\')) op = '\\';
    else if (kw(v, "MOD")) op = '%';
    else return x;
    BVal y = unary(v);
    if (x.s || y.s) { berr(v, F("type mismatch")); return x; }
    if ((op != '*') && y.n == 0) { berr(v, F("division by zero")); return x; }
    if (op == '*') x.n *= y.n;
    else if (op == '/') x.n /= y.n;
    else if (op == '\\') x.n = (int32_t)x.n / (int32_t)y.n;
    else x.n = fmodf(x.n, y.n);
  }
}
static BVal add(BasicVM& v) {
  BVal x = mul(v);
  for (;;) {
    skipSp(v);
    char op = *v.p;
    if (op != '+' && op != '-') return x;
    v.p++;
    BVal y = mul(v);
    if (x.s != y.s || (x.s && op == '-')) { berr(v, F("type mismatch")); return x; }
    if (x.s) x.str += y.str;
    else x.n = op == '+' ? x.n + y.n : x.n - y.n;
  }
}
static BVal cmp(BasicVM& v) {
  BVal x = add(v);
  skipSp(v);
  int op = 0;  // 1 = 2 <> 3 < 4 > 5 <= 6 >=
  if (v.p[0] == '<' && v.p[1] == '>') { op = 2; v.p += 2; }
  else if (v.p[0] == '<' && v.p[1] == '=') { op = 5; v.p += 2; }
  else if (v.p[0] == '>' && v.p[1] == '=') { op = 6; v.p += 2; }
  else if (v.p[0] == '=') { op = 1; v.p++; }
  else if (v.p[0] == '<') { op = 3; v.p++; }
  else if (v.p[0] == '>') { op = 4; v.p++; }
  if (!op) return x;
  BVal y = add(v);
  if (x.s != y.s) { berr(v, F("type mismatch")); return x; }
  int c = x.s ? x.str.compareTo(y.str) : (x.n < y.n ? -1 : x.n > y.n ? 1 : 0);
  bool r = op == 1 ? c == 0 : op == 2 ? c != 0 : op == 3 ? c < 0 : op == 4 ? c > 0 : op == 5 ? c <= 0 : c >= 0;
  return mkN(r ? -1 : 0);
}
static bool truth(const BVal& x) { return x.s ? x.str.length() > 0 : x.n != 0; }
static BVal notx(BasicVM& v) {
  if (kw(v, "NOT")) { BVal x = notx(v); return mkN(truth(x) ? 0 : -1); }
  return cmp(v);
}
static BVal andx(BasicVM& v) {
  BVal x = notx(v);
  while (kw(v, "AND")) { BVal y = notx(v); x = mkN(truth(x) && truth(y) ? -1 : 0); }
  return x;
}
static BVal expr(BasicVM& v) {
  BVal x = andx(v);
  while (kw(v, "OR")) { BVal y = andx(v); x = mkN(truth(x) || truth(y) ? -1 : 0); }
  return x;
}

// ------------------------------------------------------------ statements
static void gotoLine(BasicVM& v, int num) {
  int i = lineIndex(v, num);
  if (i < 0) { berr(v, String(F("undefined line ")) + num); return; }
  setLine(v, i);
  v.running = true;
}
static void endRun(BasicVM& v) {
  v.ended = true;
  v.running = false;
}
// next statement: skip ':' or move to the next line
static void nextStmt(BasicVM& v) {
  skipSp(v);
  if (*v.p == ':') { v.p++; return; }
  if (*v.p == 0) {
    if (v.li < 0 || v.li + 1 >= (int)v.prog.size()) { endRun(v); return; }
    setLine(v, v.li + 1);
    return;
  }
  if (kw(v, "ELSE")) { toEol(v); return; }  // end of a THEN part
  berr(v, F("syntax error"));
}

// skips forward past the matching close keyword (WEND / NEXT), counting nested open ones
static bool skipBlock(BasicVM& v, PGM_P open, PGM_P close) {
  int depth = 1;
  for (;;) {
    while (*v.p) {
      char c = *v.p;
      if (c == '"') { const char* e = strchr(v.p + 1, '"'); v.p = e ? e + 1 : v.p + strlen(v.p); continue; }
      if (isIdStart(c) && (v.p == v.base || !isIdChar(v.p[-1]))) {
        if (kw(v, "REM")) { toEol(v); break; }
        if (kwP(v, open)) { depth++; continue; }
        if (kwP(v, close)) {
          if (--depth == 0) {
            skipSp(v);
            if (isIdStart(*v.p) && pgm_read_byte(close) == 'N') ident(v);  // NEXT I
            return true;
          }
          continue;
        }
        while (isIdChar(*v.p)) v.p++;
        continue;
      }
      v.p++;
    }
    if (v.li < 0 || v.li + 1 >= (int)v.prog.size()) { berr(v, String(open) + F(" without ") + close); return false; }
    setLine(v, v.li + 1);
  }
}

static void collectData(BasicVM& v) {
  v.data.clear();
  for (auto& l : v.prog) {
    const char* s = l.t.c_str();
    bool inq = false;
    for (const char* q = s; *q; q++) {
      if (*q == '"') inq = !inq;
      if (inq || strncasecmp(q, "DATA", 4) || (q > s && isIdChar(q[-1]))) continue;
      const char* d = q + 4;
      for (;;) {
        while (*d == ' ') d++;
        String item;
        bool quoted = *d == '"';
        if (quoted) {
          const char* e = strchr(d + 1, '"');
          item.concat(d + 1, e ? e - d - 1 : strlen(d + 1));
          d = e ? e + 1 : d + strlen(d);
          while (*d && *d != ',' && *d != ':') d++;
        } else {
          while (*d && *d != ',' && *d != ':') item += *d++;
          item.trim();
        }
        BVal x;
        x.s = true;
        x.str = item;
        if (!quoted && item.length()) { char* e; float n = strtof(item.c_str(), &e); if (!*e) { x.s = false; x.n = n; } }
        v.data.push_back(x);
        if (v.data.size() > 2000) return;
        if (*d != ',') break;
        d++;
      }
      break;
    }
  }
}

static void doPrint(BasicVM& v) {
  bool nl = true;
  for (;;) {
    skipSp(v);
    char c = *v.p;
    if (!c || c == ':' || (isIdStart(c) && !strncasecmp(v.p, "ELSE", 4) && !isIdChar(v.p[4]))) break;
    nl = true;
    if (c == ';') { v.p++; nl = false; continue; }
    if (c == ',') { v.p++; do outStr(v, " "); while (v.col % 14); nl = false; continue; }
    if (kw(v, "TAB")) { expect(v, '('); int n = num(v); expect(v, ')'); while (v.col < n && v.col < 200) outStr(v, " "); continue; }
    if (kw(v, "SPC")) { expect(v, '('); int n = num(v); expect(v, ')'); for (int i = 0; i < n && i < 200; i++) outStr(v, " "); continue; }
    BVal x = expr(v);
    if (v.err) return;
    outStr(v, x.s ? x.str : fmtNum(x.n));
  }
  if (nl) outStr(v, "\n");
}

static void assign(BasicVM& v, const String& n, const BVal& x, BArr* a, uint32_t ix) {
  bool isS = n.endsWith("$");
  if (isS != x.s) { berr(v, F("type mismatch")); return; }
  if (a) { if (isS) a->s[ix] = x.str; else a->n[ix] = x.n; return; }
  if (isS) *strVar(v, n) = x.str; else *numVar(v, n) = x.n;
}
// a variable or array element on the left of '=' (or in INPUT / READ)
static bool lvalue(BasicVM& v, String& n, BArr*& a, uint32_t& ix) {
  n = ident(v);
  if (!n.length()) { berr(v, F("syntax error")); return false; }
  a = nullptr;
  ix = 0;
  if (sym(v, '(')) return arrIndex(v, n, a, ix);
  return true;
}


// one statement; returns after moving to the next statement
static void stmt(BasicVM& v) {
  skipSp(v);
  if (!*v.p || *v.p == ':') { nextStmt(v); return; }
  if (*v.p == '\'') { toEol(v); nextStmt(v); return; }
  if (*v.p == '?') { v.p++; doPrint(v); nextStmt(v); return; }
  const char* st = v.p;
  if (kw(v, "REM")) { toEol(v); nextStmt(v); return; }
  if (kw(v, "PRINT")) { doPrint(v); nextStmt(v); return; }
  if (kw(v, "LET")) st = v.p;
  else if (kw(v, "IF")) {
    BVal c = expr(v);
    if (v.err) return;
    bool t = truth(c);
    bool gotoForm = false;
    if (kw(v, "THEN")) { skipSp(v); gotoForm = isdigit((unsigned char)*v.p); }
    else if (kw(v, "GOTO")) gotoForm = true;
    else { berr(v, F("IF without THEN")); return; }
    if (t) {
      if (gotoForm) { gotoLine(v, (int)num(v)); return; }
      return;  // the statements after THEN run next; ELSE ends them
    }
    // false: find ELSE on this line (outside strings), else the next line
    int depth = 0;
    while (*v.p) {
      if (*v.p == '"') { const char* e = strchr(v.p + 1, '"'); v.p = e ? e + 1 : v.p + strlen(v.p); continue; }
      if (isIdStart(*v.p) && !isIdChar(v.p[-1])) {
        if (kw(v, "IF")) { depth++; continue; }
        if (kw(v, "ELSE")) {
          if (depth-- > 0) continue;
          skipSp(v);
          if (isdigit((unsigned char)*v.p)) { gotoLine(v, (int)num(v)); return; }
          return;
        }
        while (isIdChar(*v.p)) v.p++;
        continue;
      }
      v.p++;
    }
    nextStmt(v);
    return;
  }
  else if (kw(v, "ELSE")) { toEol(v); nextStmt(v); return; }
  else if (kw(v, "GOTO")) { gotoLine(v, (int)num(v)); return; }
  else if (kw(v, "GOSUB")) {
    int n = num(v);
    if (v.err) return;
    if (v.gosubs.size() >= 64) { berr(v, F("GOSUB nested too deeply")); return; }
    skipSp(v);
    v.gosubs.push_back({v.li, posNow(v)});
    gotoLine(v, n);
    return;
  }
  else if (kw(v, "RETURN")) {
    if (v.gosubs.empty()) { berr(v, F("RETURN without GOSUB")); return; }
    BPos r = v.gosubs.back();
    v.gosubs.pop_back();
    if (r.li < 0 && v.li >= 0) { endRun(v); return; }
    setLine(v, r.li, r.pos);
    nextStmt(v);
    return;
  }
  else if (kw(v, "FOR")) {
    String n = ident(v);
    if (!n.length() || n.endsWith("$")) { berr(v, F("FOR needs a numeric variable")); return; }
    if (!expect(v, '=')) return;
    float a = num(v);
    if (!kw(v, "TO")) { berr(v, F("FOR without TO")); return; }
    float lim = num(v), step = 1;
    if (kw(v, "STEP")) step = num(v);
    if (v.err) return;
    *numVar(v, n) = a;
    for (size_t i = 0; i < v.fors.size(); i++) if (v.fors[i].var == n) { v.fors.resize(i); break; }
    if (step >= 0 ? a > lim : a < lim) { if (skipBlock(v, PSTR("FOR"), PSTR("NEXT"))) nextStmt(v); return; }
    if (v.fors.size() >= 32) { berr(v, F("FOR nested too deeply")); return; }
    v.fors.push_back({n, lim, step, v.li, posNow(v)});
    nextStmt(v);
    return;
  }
  else if (kw(v, "NEXT")) {
    String n = ident(v);
    if (n.length()) while (!v.fors.empty() && v.fors.back().var != n) v.fors.pop_back();
    if (v.fors.empty()) { berr(v, F("NEXT without FOR")); return; }
    BFor& f = v.fors.back();
    float* x = numVar(v, f.var);
    *x += f.step;
    if (f.step >= 0 ? *x <= f.lim : *x >= f.lim) { setLine(v, f.li, f.pos); nextStmt(v); return; }
    v.fors.pop_back();
    nextStmt(v);
    return;
  }
  else if (kw(v, "WHILE")) {
    uint16_t at = st - v.base;
    BVal c = expr(v);
    if (v.err) return;
    if (truth(c)) {
      if (v.whiles.size() >= 32) { berr(v, F("WHILE nested too deeply")); return; }
      v.whiles.push_back({v.li, at});
      nextStmt(v);
    } else if (skipBlock(v, PSTR("WHILE"), PSTR("WEND"))) nextStmt(v);
    return;
  }
  else if (kw(v, "WEND")) {
    if (v.whiles.empty()) { berr(v, F("WEND without WHILE")); return; }
    BPos w = v.whiles.back();
    v.whiles.pop_back();
    setLine(v, w.li, w.pos);
    return;
  }
  else if (kw(v, "END") || kw(v, "STOP")) { endRun(v); return; }
  else if (kw(v, "CLS")) { outStr(v, "\x1b[2J\x1b[H"); v.col = 0; nextStmt(v); return; }
  else if (kw(v, "DIM")) {
    do {
      String n = ident(v);
      if (!n.length() || !expect(v, '(')) { berr(v, F("syntax error in DIM")); return; }
      int d1 = num(v), d2 = 0;
      if (sym(v, ',')) d2 = num(v);
      if (!expect(v, ')') || v.err) return;
      makeArr(v, n, d1, d2);
    } while (!v.err && sym(v, ','));
    nextStmt(v);
    return;
  }
  else if (kw(v, "DATA")) {
    while (*v.p && *v.p != ':') {
      if (*v.p == '"') { const char* e = strchr(v.p + 1, '"'); v.p = e ? e + 1 : v.p + strlen(v.p); } else v.p++;
    }
    nextStmt(v);
    return;
  }
  else if (kw(v, "READ")) {
    do {
      String n;
      BArr* a;
      uint32_t ix;
      if (!lvalue(v, n, a, ix)) return;
      if (v.dataIx >= v.data.size()) { berr(v, F("out of DATA")); return; }
      BVal x = v.data[v.dataIx++];
      if (n.endsWith("$") && !x.s) { x.s = true; x.str = fmtNum(x.n); }
      assign(v, n, x, a, ix);
    } while (!v.err && sym(v, ','));
    nextStmt(v);
    return;
  }
  else if (kw(v, "RESTORE")) { v.dataIx = 0; skipSp(v); if (isdigit((unsigned char)*v.p)) num(v); nextStmt(v); return; }
  else if (kw(v, "RANDOMIZE")) { skipSp(v); randomSeed(*v.p && *v.p != ':' ? (uint32_t)num(v) : micros()); nextStmt(v); return; }
  else if (kw(v, "SLEEP") || kw(v, "PAUSE")) {
    bool ms = !strncasecmp(st, "PAUSE", 5);
    float t = num(v);
    if (v.err) return;
    v.sleepMs = t <= 0 ? 0 : (uint32_t)(ms ? t : t * 1000);
    nextStmt(v);
    return;
  }
  else if (kw(v, "INPUT")) {
    skipSp(v);
    String prompt = "? ";
    if (*v.p == '"') {
      BVal pv = atom(v);
      prompt = pv.str;
      if (sym(v, ';')) prompt += "? ";
      else if (!sym(v, ',')) { berr(v, F("syntax error in INPUT")); return; }
    }
    v.inVars.clear();
    const char* save = v.p;
    do {
      String n;
      BArr* a;
      uint32_t ix;
      if (!lvalue(v, n, a, ix)) return;
    } while (sym(v, ','));
    // remember where the variable list starts; the line is assigned when it arrives
    v.inVars.push_back(String((int)(save - v.base)));
    v.p = save;
    outStr(v, prompt);
    v.wantLine = true;
    return;
  }
  else if (kw(v, "PINMODE")) {
    int pin = num(v);
    if (!expect(v, ',')) return;
    int m = num(v);
    if (v.err) return;
    pinMode(pin, m == 1 ? OUTPUT : m == 2 ? INPUT_PULLUP : INPUT);
    nextStmt(v);
    return;
  }
  else if (kw(v, "DWRITE")) {
    int pin = num(v);
    if (!expect(v, ',')) return;
    int val = num(v);
    if (v.err) return;
    digitalWrite(pin, val ? HIGH : LOW);
    nextStmt(v);
    return;
  }
  else if (kw(v, "LED")) {
    int val = num(v);
    if (v.err) return;
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, val ? LOW : HIGH);  // the on-board LED is active low
    nextStmt(v);
    return;
  }
  else if (kw(v, "SHELL") || kw(v, "SYSTEM")) {
    if (!strncasecmp(st, "SYSTEM", 6)) { skipSp(v); if (!*v.p || *v.p == ':') { v.quit = true; endRun(v); return; } }
    String cmd = str(v);
    if (v.err) return;
    v.out->flush();
    shellExecStatement(*v.ctx, cmd, *v.out);
    v.col = 0;
    nextStmt(v);
    return;
  }
  // assignment
  v.p = st;
  String n;
  BArr* a;
  uint32_t ix;
  if (!isIdStart(*v.p)) { berr(v, F("syntax error")); return; }
  if (!lvalue(v, n, a, ix)) return;
  if (!sym(v, '=')) { berr(v, String(F("syntax error (unknown statement ")) + n + ")"); return; }
  BVal x = expr(v);
  if (v.err) return;
  assign(v, n, x, a, ix);
  nextStmt(v);
}

// a line typed for INPUT
static void inputLine(BasicVM& v, const String& line) {
  v.wantLine = false;
  v.p = v.base + v.inVars[0].toInt();
  int from = 0;
  do {
    String n;
    BArr* a;
    uint32_t ix;
    if (!lvalue(v, n, a, ix)) return;
    skipSp(v);
    bool last = *v.p != ',';  // the last variable takes the rest of the line
    int c = last ? -1 : line.indexOf(',', from);
    String item = c < 0 ? line.substring(from) : line.substring(from, c);
    from = c < 0 ? line.length() : c + 1;
    item.trim();
    BVal x;
    if (n.endsWith("$")) { x.s = true; x.str = item; } else x.n = item.toFloat();
    assign(v, n, x, a, ix);
  } while (!v.err && sym(v, ','));
  v.col = 0;
  nextStmt(v);
}

// ------------------------------------------------------------ program text
static bool parseProgLine(const String& raw, uint16_t& num, String& text) {
  const char* s = raw.c_str();
  while (*s == ' ') s++;
  if (!isdigit((unsigned char)*s)) return false;
  long n = strtol(s, (char**)&s, 10);
  if (n < 0 || n > 65000) return false;
  if (*s == ' ') s++;
  num = n;
  text = s;
  return true;
}
static void storeLine(BasicVM& v, uint16_t num, const String& text) {
  int lo = 0, hi = v.prog.size();
  while (lo < hi) { int m = (lo + hi) / 2; if (v.prog[m].num < num) lo = m + 1; else hi = m; }
  bool empty = text.length() == 0;
  if (lo < (int)v.prog.size() && v.prog[lo].num == num) {
    if (empty) v.prog.erase(v.prog.begin() + lo);
    else v.prog[lo].t = text;
  } else if (!empty) {
    v.prog.insert(v.prog.begin() + lo, BLine{num, text});
  }
}
static bool loadText(BasicVM& v, const String& src, String& err) {
  v.prog.clear();
  bool numbered = false;
  int st = 0;
  while (st <= (int)src.length()) {  // numbered if any non-blank line starts with a digit
    int e = src.indexOf('\n', st);
    if (e < 0) e = src.length();
    String l = src.substring(st, e);
    l.trim();
    if (l.length()) { numbered = isdigit((unsigned char)l[0]); break; }
    st = e + 1;
  }
  st = 0;
  uint16_t auto10 = 0;
  int ln = 0;
  while (st < (int)src.length()) {
    int e = src.indexOf('\n', st);
    if (e < 0) e = src.length();
    String l = src.substring(st, e);
    st = e + 1;
    ln++;
    l.replace("\r", "");
    String t = l;
    t.trim();
    if (!t.length()) continue;
    if (numbered) {
      uint16_t n;
      String text;
      if (!parseProgLine(l, n, text)) { err = String(F("line ")) + ln + F(": missing line number"); return false; }
      storeLine(v, n, text);
    } else {
      if (t.startsWith(F("#!"))) continue;
      auto10 += 10;
      storeLine(v, auto10, t);
    }
    if (v.prog.size() > 2000) { err = F("program too long"); return false; }
  }
  return true;
}
static String progText(BasicVM& v) {
  String s;
  for (auto& l : v.prog) s += String(l.num) + " " + l.t + "\n";
  return s;
}

static void resetRun(BasicVM& v) {
  v.nk.clear(); v.nv.clear(); v.sk.clear(); v.sv.clear();
  v.arrs.clear(); v.fors.clear(); v.gosubs.clear(); v.whiles.clear();
  v.dataIx = 0;
  collectData(v);
  v.err = v.ended = false;
  v.col = 0;
}
static void startRun(BasicVM& v) {
  resetRun(v);
  if (v.prog.empty()) { v.ended = true; return; }
  setLine(v, 0);
  v.running = true;
}

// ------------------------------------------------------------ interactive commands
static void prompt(BasicVM& v) { v.out->print(F("> ")); v.col = 0; v.wantLine = true; }

static String fileArg(BasicVM& v, const char* rest) {
  String f = rest;
  f.trim();
  if (f.startsWith("\"")) { f.remove(0, 1); int q = f.indexOf('"'); if (q >= 0) f = f.substring(0, q); }
  if (!f.length()) f = v.file;
  if (f.length() && f.indexOf('.') < 0) f += ".bas";
  return f;
}

static void replLine(BasicVM& v, String line) {
  v.wantLine = false;
  line.trim();
  if (!line.length()) { prompt(v); return; }
  uint16_t n;
  String text;
  if (parseProgLine(line, n, text)) { storeLine(v, n, text); prompt(v); return; }
  String w = line;
  int sp = w.indexOf(' ');
  String cmd = (sp < 0 ? w : w.substring(0, sp));
  cmd.toUpperCase();
  const char* rest = sp < 0 ? "" : line.c_str() + sp + 1;
  if ((strcmp_P(cmd.c_str(), PSTR("RUN")) == 0)) { startRun(v); if (v.ended) prompt(v); return; }
  if ((strcmp_P(cmd.c_str(), PSTR("LIST")) == 0)) {
    int a = 0, b = 65535;
    String r = rest;
    r.trim();
    if (r.length()) {
      int d = r.indexOf('-');
      if (d < 0) a = b = r.toInt();
      else { a = r.substring(0, d).toInt(); String rb = r.substring(d + 1); if (rb.length()) b = rb.toInt(); }
    }
    for (auto& l : v.prog) if (l.num >= a && l.num <= b) v.out->println(String(l.num) + " " + l.t);
    prompt(v);
    return;
  }
  if ((strcmp_P(cmd.c_str(), PSTR("NEW")) == 0)) { v.prog.clear(); resetRun(v); v.out->println(F("Ready")); prompt(v); return; }
  if ((strcmp_P(cmd.c_str(), PSTR("BYE")) == 0) || (strcmp_P(cmd.c_str(), PSTR("EXIT")) == 0) || (strcmp_P(cmd.c_str(), PSTR("QUIT")) == 0) || (strcmp_P(cmd.c_str(), PSTR("SYSTEM")) == 0)) { v.quit = true; return; }
  if ((strcmp_P(cmd.c_str(), PSTR("SAVE")) == 0) || (strcmp_P(cmd.c_str(), PSTR("LOAD")) == 0)) {
    String f = fileArg(v, rest);
    if (!f.length()) { v.out->println(F("usage: SAVE \"name\" / LOAD \"name\"")); prompt(v); return; }
    String path = fsResolve(v.ctx->cwd, homeOf(v.ctx->user), f);
    if ((strcmp_P(cmd.c_str(), PSTR("SAVE")) == 0)) {
      if (!permCanWrite(v.ctx->user, path)) v.out->println(F("Permission denied"));
      else {
        bool isNew = !LittleFS.exists(path);
        if (fsWriteFile(path, progText(v))) { if (isNew) permCreated(v.ctx->user, path); v.file = f; v.out->println(String(F("Saved ")) + path); }
        else v.out->println(F("Cannot write (disk full?)"));
      }
    } else {
      if (!LittleFS.exists(path) || fsIsDir(path)) v.out->println(String(F("File not found: ")) + path);
      else if (!permCanRead(v.ctx->user, path)) v.out->println(F("Permission denied"));
      else {
        String err;
        if (!loadText(v, fsReadFile(path), err)) v.out->println(err);
        else { v.file = f; v.out->println(String(F("Loaded ")) + v.prog.size() + F(" lines")); }
      }
    }
    prompt(v);
    return;
  }
  if ((strcmp_P(cmd.c_str(), PSTR("FILES")) == 0)) {
    Dir d = LittleFS.openDir(v.ctx->cwd);
    while (d.next()) if (d.fileName().endsWith(F(".bas"))) v.out->println(d.fileName());
    prompt(v);
    return;
  }
  if ((strcmp_P(cmd.c_str(), PSTR("HELP")) == 0)) {
    v.out->println(F("Type numbered lines to write a program (10 PRINT \"HI\"), a number alone deletes a line.\n"
                     "RUN  LIST [a-b]  NEW  SAVE \"name\"  LOAD \"name\"  FILES  BYE\n"
                     "Other lines run right away: PRINT 2+2"));
    prompt(v);
    return;
  }
  // immediate statement(s)
  v.imm = line;
  if (v.data.empty()) collectData(v);
  setLine(v, -1);
  v.running = true;
  v.ended = false;
  v.err = false;
}

// ------------------------------------------------------------ API
BasicVM* basicCreate(const String& prog, const String& file, String& err) {
  BasicVM* v = new BasicVM();
  v->file = file;
  if (!prog.length()) { v->repl = true; return v; }
  if (!loadText(*v, prog, err)) { delete v; return nullptr; }
  startRun(*v);
  return v;
}
void basicDestroy(BasicVM* vm) { delete vm; }

static void reportError(BasicVM& v) {
  if (v.col) v.out->println();
  v.out->print(F("?"));
  v.out->print(v.emsg);
  if (v.li >= 0 && v.li < (int)v.prog.size()) { v.out->print(F(" in line ")); v.out->print(v.prog[v.li].num); }
  v.out->println();
  v.col = 0;
}

int basicStep(BasicVM* vm, ShellCtx& ctx, Print& out, Proc* p, uint32_t sliceMs) {
  BasicVM& v = *vm;
  v.out = &out;
  v.ctx = &ctx;
  bool sync = !p;
  uint32_t t0 = millis();
  int n = 0;
  if (v.repl && !v.running && !v.wantLine && !v.quit) {
    out.println(F("liftcate BASIC - type HELP, BYE to leave"));
    prompt(v);
  }
  for (;;) {
    if (v.quit) return 0;
    if (v.wantLine) {
      String line;
      if (!sync && curJob && curJob->readVar == "__basin" && !curJob->readWait) {
        // a line arrived
        line = envGet(F("__basin"));
        envUnset(F("__basin"));
        curJob->readVar = String();
      } else if (sync) {
        line = String();
      } else {
        if (!curJob) return 1;
        out.flush();
        curJob->readVar = F("__basin");
        curJob->readWait = true;
        p->state = 'S';
        p->wakeAt = 0;
        return -1;
      }
      if (v.running) inputLine(v, line);
      else if (v.repl) replLine(v, line);
      else return 0;
      if (v.quit) return 0;
      continue;
    }
    if (!v.running) {
      if (v.repl) { if (v.err) { reportError(v); v.err = false; } prompt(v); continue; }
      return v.err ? 1 : 0;
    }
    stmt(v);
    if (v.err) {
      reportError(v);
      v.running = false;
      if (!v.repl) return 1;
      v.err = false;
      prompt(v);
      continue;
    }
    if (v.ended) {
      v.ended = false;
      v.running = false;
      if (v.repl) { if (v.col) out.println(); prompt(v); continue; }
      return 0;
    }
    if (v.sleepMs) {
      uint32_t ms = v.sleepMs;
      v.sleepMs = 0;
      if (sync) { if (!lcSleep(ms)) return 130; continue; }
      p->wakeAt = millis() + ms;
      if (!p->wakeAt) p->wakeAt = 1;
      p->state = 'S';
      return -1;
    }
    if (++n >= 64) {
      n = 0;
      if (sync) {
        if (millis() - t0 > 25) { lcIdle(); t0 = millis(); }
        if (lcKilled()) return 130;
      } else {
        if (p->killed) return 130;
        if (millis() - t0 >= sliceMs) return -1;
      }
    }
  }
}

int basicRunSync(const String& prog, ShellCtx& ctx, Print& out) {
  String err;
  BasicVM* v = basicCreate(prog, String(), err);
  if (!v) { out.println(String(F("basic: ")) + err); return 2; }
  if (v->repl) { delete v; out.println(F("basic: no program")); return 2; }
  int rc = basicStep(v, ctx, out, nullptr, 0);
  delete v;
  return rc;
}
