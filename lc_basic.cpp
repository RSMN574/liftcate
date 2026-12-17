// lc_basic.cpp : a small BASIC (classic line-numbered style), compiled to liftcate bytecode.
//
//   10 PRINT "HELLO"            statements: PRINT (?) INPUT LET IF/THEN/ELSE GOTO GOSUB RETURN
//   20 FOR I = 1 TO 10 STEP 2   FOR/NEXT WHILE/WEND DIM DATA/READ/RESTORE END STOP REM (')
//   30 NEXT I                   CLS SLEEP s  PAUSE ms  RANDOMIZE  PINMODE p,m  DWRITE p,v  LED v  SHELL "cmd"
//                               PWM p,duty[,Hz]  TONE p,Hz[,ms]  SERVO p,angle
//
// Variables: A, NAME, A$ (string), arrays DIM A(10), B$(5), M(3,3).
// Operators: + - * / ^ MOD \ (integer divide) = <> < > <= >= AND OR NOT (true is -1).
// Functions: ABS INT FIX SGN SQR SIN COS TAN ATN EXP LOG RND MIN MAX LEN VAL ASC CHR$ STR$ LEFT$
//            RIGHT$ MID$ INSTR UCASE$ LCASE$ STRING$ SPACE$ TIMER TIME$ DATE$ DREAD AREAD, TAB()/SPC().
// Several statements per line with ':'. A program without line numbers is numbered 10, 20, ...
// Interactive mode: type numbered lines to edit, RUN, LIST [a-b], NEW, SAVE "f", LOAD "f", FILES, BYE.
//
// How it runs: RUN translates the program into the source language of the lpy VM (lc_lpy.cpp), one
// output line per BASIC line, using three hidden statements (__label N, __goto N, __jf N cond) and
// the native module _b for PRINT formatting, string functions, DATA and GOSUB. lpy compiles that
// to the same bytecode as Python programs, so BASIC and Python share one VM and one scheduler.
// FOR/NEXT and WHILE/WEND are matched in program order.
#include "lc_basic.h"
#include <vector>
#include <LittleFS.h>
#include "lc_fs.h"
#include "lc_job.h"
#include "lc_perm.h"
#include "lc_lpy.h"

struct BLine { uint16_t num; String t; };

struct BasicVM {
  std::vector<BLine> prog;
  String file;
  bool repl = false, quit = false, wantLine = false, greeted = false;
  LpyVM* run = nullptr;
  Print* out = nullptr;
  ShellCtx* ctx = nullptr;
};

// labels after the program: 999999 (GOSUB return dispatcher) and 999998 (END)

// Builds text from a flash template: each '#' takes the next argument (keeps the translator small).
static String Jv(PGM_P t, const String* const* a) {
  String o;
  o.reserve(strlen_P(t) + 16);
  for (char c; (c = pgm_read_byte(t)); t++)
    if (c == '#') o += *(*a++);
    else o += c;
  return o;
}
static String J(PGM_P t, const String& a) { const String* v[] = {&a}; return Jv(t, v); }
static String J(PGM_P t, const String& a, const String& b) { const String* v[] = {&a, &b}; return Jv(t, v); }
static String J(PGM_P t, const String& a, const String& b, const String& c) { const String* v[] = {&a, &b, &c}; return Jv(t, v); }
static String J(PGM_P t, const String& a, const String& b, const String& c, const String& d) { const String* v[] = {&a, &b, &c, &d}; return Jv(t, v); }
static String J(PGM_P t, const String& a, const String& b, const String& c, const String& d, const String& e) {
  const String* v[] = {&a, &b, &c, &d, &e};
  return Jv(t, v);
}
static String J(PGM_P t, const String& a, const String& b, const String& c, const String& d, const String& e, const String& f) {
  const String* v[] = {&a, &b, &c, &d, &e, &f};
  return Jv(t, v);
}

// ------------------------------------------------------------ translator
struct Tr {
  const char* p = nullptr;
  String err;
  uint16_t line = 0;
  int32_t lab = 1000000;  // internal labels (BASIC lines are < 65536)
  std::vector<String> nvars, svars;
  struct Arr { String id; uint8_t dims; bool str, dimmed; };
  std::vector<Arr> arrs;
  struct Open { char kind; String var; int32_t top, end; uint16_t line; };
  std::vector<Open> open;
  std::vector<int32_t> rets;
  String data;  // python list items
  int ndata = 0;

  bool fail(const __FlashStringHelper* m) { if (!err.length()) err = m; return false; }
  void sp() { while (*p == ' ' || *p == '\t') p++; }
  static bool idStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
  static bool idChar(char c) { return isalnum((unsigned char)c) || c == '_'; }
  bool kwP(PGM_P w) {
    sp();
    size_t n = strlen_P(w);
    if (strncasecmp_P(p, w, n)) return false;
    if (idChar(p[n]) && isalpha((unsigned char)pgm_read_byte(w + n - 1))) return false;
    p += n;
    return true;
  }
  bool sym(char c) { sp(); if (*p != c) return false; p++; return true; }
  bool expect(char c) {
    if (sym(c)) return true;
    if (!err.length()) { err = F("' ' expected"); err[1] = c; }
    return false;
  }
  bool isElse() { return !strncasecmp_P(p, PSTR("ELSE"), 4) && !idChar(p[4]); }
  bool atEnd() { sp(); return !*p || *p == ':' || isElse(); }
  String ident() {
    sp();
    String s;
    while (idChar(*p)) s += (char)toupper(*p++);
    if (s.length() && *p == '$') { s += '$'; p++; }
    return s;
  }
  int32_t num() {
    sp();
    if (!isdigit((unsigned char)*p)) { fail(F("line number expected")); return 0; }
    return strtol(p, (char**)&p, 10);
  }
  int32_t newLab() { return lab++; }

  // variables: A -> A, A$ -> A_S, A() -> A_A (+ A_AD, the row size of 2-D arrays), A$() -> A_SA
  static bool isStr(const String& n) { return n.endsWith("$"); }
  String var(const String& n) {
    String id = isStr(n) ? n.substring(0, n.length() - 1) + F("_S") : n;
    auto& v = isStr(n) ? svars : nvars;
    for (auto& x : v) if (x == id) return id;
    v.push_back(id);
    return id;
  }
  Arr* arr(const String& n, uint8_t dims, bool dim) {
    String id = isStr(n) ? n.substring(0, n.length() - 1) + F("_SA") : n + F("_A");
    for (auto& a : arrs)
      if (a.id == id) {
        if (a.dims != dims) { fail(F("wrong number of subscripts")); return nullptr; }
        if (dim) a.dimmed = true;
        return &a;
      }
    arrs.push_back({id, dims, isStr(n), dim});
    return &arrs.back();
  }
  // NAME(i[, j]) after "NAME(": the python element expression
  String element(const String& n) {
    String a1 = expr(), a2;
    uint8_t dims = 1;
    if (sym(',')) { a2 = expr(); dims = 2; }
    if (!expect(')')) return String();
    Arr* a = arr(n, dims, false);
    if (!a) return String();
    if (dims == 1) return J(PSTR("#[_b.ix(#)]"), a->id, a1);
    return J(PSTR("#[_b.ix(#)*#D+_b.ix(#)]"), a->id, a1, a->id, a2);
  }

  // ---------------- expressions (python text)
  String strLit() {
    p++;  // opening quote
    String s = F("'");
    while (*p && *p != '"') {
      char c = *p++;
      if (c == '\\' || c == '\'') s += '\\';
      s += c;
    }
    if (*p == '"') p++;
    return s + '\'';
  }
  String args(int mn, int mx, String* list) {  // "(a, b)": fills list[0..2], returns "a, b"
    int n = 0;
    String j;
    if (!expect('(')) return String();
    if (!sym(')')) {
      do {
        String a = expr();
        if (n < 3) list[n] = a;
        if (n) j += F(", ");
        j += a;
        n++;
      } while (!err.length() && sym(','));
      if (!expect(')')) return String();
    }
    if (n < mn || n > mx) fail(F("wrong number of arguments"));
    return j;
  }
  struct FnMap { char b[8]; char py[14]; uint8_t mn, mx; };
  bool call(const String& f, String& out) {
    static const FnMap map[] PROGMEM = {
      {"ABS", "abs", 1, 1}, {"INT", "math.floor", 1, 1}, {"FIX", "int", 1, 1}, {"SGN", "_b.sgn", 1, 1},
      {"SQR", "math.sqrt", 1, 1}, {"SIN", "math.sin", 1, 1}, {"COS", "math.cos", 1, 1}, {"TAN", "math.tan", 1, 1},
      {"ATN", "math.atan", 1, 1}, {"EXP", "math.exp", 1, 1}, {"LOG", "math.log", 1, 1}, {"RND", "_b.rnd", 0, 1},
      {"MIN", "min", 2, 2}, {"MAX", "max", 2, 2}, {"LEN", "len", 1, 1}, {"VAL", "_b.val", 1, 1},
      {"ASC", "_b.asc", 1, 1}, {"CHR$", "_b.chr", 1, 1}, {"STR$", "_b.s", 1, 1}, {"LEFT$", "_b.left", 2, 2},
      {"RIGHT$", "_b.right", 2, 2}, {"MID$", "_b.mid", 2, 3}, {"INSTR", "_b.instr", 2, 3},
      {"STRING$", "_b.strs", 2, 2}, {"DREAD", "gpio.read", 1, 1}, {"AREAD", "gpio.adc", 0, 0},
      {"PULSE", "gpio.pulse_in", 2, 3}, {"COUNT", "gpio.count", 1, 2}, {"SHIFTIN", "gpio.shift_in", 2, 4},
      {"PEEK", "gpio.mem8", 1, 1}, {"RTCMEM", "gpio.rtc_mem", 1, 1}};
    String a[3];
    const char* s = f.c_str();
    // no parentheses
    if (!strcmp_P(s, PSTR("TIMER"))) { out = F("_b.timer()"); return true; }
    if (!strcmp_P(s, PSTR("TIME$"))) { out = F("_b.tm(0)"); return true; }
    if (!strcmp_P(s, PSTR("DATE$"))) { out = F("_b.tm(1)"); return true; }
    if ((!strcmp_P(s, PSTR("RND")) || !strcmp_P(s, PSTR("AREAD"))) && (sp(), *p != '(')) {
      out = s[0] == 'R' ? F("_b.rnd()") : F("gpio.adc()");
      return true;
    }
    for (auto& e : map) {
      FnMap m;
      memcpy_P(&m, &e, sizeof m);
      if (strcmp(s, m.b)) continue;
      if (m.py[0] == 'g' && (sp(), *p != '(')) return false;  // COUNT, PEEK... without ( stay variables
      String j = args(m.mn, m.mx, a);
      out = String(m.py) + '(' + j + ')';
      return true;
    }
    if (!strcmp_P(s, PSTR("UCASE$")) || !strcmp_P(s, PSTR("UPPER$")) || !strcmp_P(s, PSTR("LCASE$")) || !strcmp_P(s, PSTR("LOWER$"))) {
      args(1, 1, a);
      out = String('(') + a[0] + (s[0] == 'U' ? F(").upper()") : F(").lower()"));
      return true;
    }
    if (!strcmp_P(s, PSTR("SPACE$"))) { args(1, 1, a); out = J(PSTR("_b.strs(#, ' ')"), a[0]); return true; }
    return false;
  }
  String atom() {
    sp();
    char c = *p;
    if (c == '"') return strLit();
    if (isdigit((unsigned char)c) || c == '.') {
      char* e;
      float n = strtof(p, &e);
      if (e == p) { fail(F("syntax error")); return String(); }
      p = e;
      if (n == (int32_t)n && fabsf(n) < 1e9f) return String((int32_t)n);
      char b[24];
      snprintf(b, sizeof b, "%.9g", n);
      String r = b;
      if (r.indexOf('.') < 0 && r.indexOf('e') < 0) r += F(".0");
      return r;
    }
    if (c == '&' && (p[1] == 'H' || p[1] == 'h')) { long n = strtol(p + 2, (char**)&p, 16); return String(n); }
    if (c == '(') { p++; String x = expr(); expect(')'); return String('(') + x + ')'; }
    if (idStart(c)) {
      String n = ident(), out;
      if (call(n, out)) return out;
      if (sym('(')) return element(n);
      return var(n);
    }
    fail(F("syntax error"));
    return String();
  }
  String unary() {
    if (sym('-')) return J(PSTR("(-#)"), unary());
    if (sym('+')) return unary();
    String x = atom();
    if (sym('^')) x = J(PSTR("_b.pw(#, #)"), x, unary());
    return x;
  }
  String mul() {
    String x = unary();
    for (;;) {
      if (sym('*')) x = x + '*' + unary();
      else if (sym('/')) x = x + '/' + unary();
      else if (sym('\\')) x = J(PSTR("_b.idiv(#, #)"), x, unary());
      else if (kwP(PSTR("MOD"))) x = J(PSTR("_b.mod(#, #)"), x, unary());
      else return x;
    }
  }
  String add() {
    String x = mul();
    for (;;) {
      sp();
      char op = *p;
      if (op != '+' && op != '-') return x;
      p++;
      x = x + op + mul();
    }
  }
  String cmp() {
    String x = add();
    sp();
    const char* op = nullptr;
    if (p[0] == '<' && p[1] == '>') { op = "!="; p += 2; }
    else if (p[0] == '<' && p[1] == '=') { op = "<="; p += 2; }
    else if (p[0] == '>' && p[1] == '=') { op = ">="; p += 2; }
    else if (p[0] == '=') { op = "=="; p++; }
    else if (p[0] == '<') { op = "<"; p++; }
    else if (p[0] == '>') { op = ">"; p++; }
    if (!op) return x;
    String y = add();
    return J(PSTR("(-1 if # # # else 0)"), x, op, y);
  }
  String notx() {
    if (kwP(PSTR("NOT"))) return J(PSTR("(0 if # else -1)"), notx());
    return cmp();
  }
  String andx() {
    String x = notx();
    while (kwP(PSTR("AND"))) x = J(PSTR("(-1 if (#) and (#) else 0)"), x, notx());
    return x;
  }
  String expr() {
    String x = andx();
    while (kwP(PSTR("OR"))) x = J(PSTR("(-1 if (#) or (#) else 0)"), x, andx());
    return x;
  }

  // assignment target: NAME or NAME(i[, j])
  bool lvalue(String& target, bool& str) {
    sp();
    if (!idStart(*p)) return fail(F("variable expected"));
    String n = ident();
    str = isStr(n);
    target = sym('(') ? element(n) : var(n);
    return !err.length();
  }

  // ---------------- statements: python simple statements, each followed by "; "
  String print() {
    String o, pend;
    bool nl = true;
    auto flush = [&]() { if (pend.length()) { o += J(PSTR("_b.p(#); "), pend); pend = String(); } };
    for (;;) {
      if (atEnd()) break;
      if (sym(';')) { nl = false; continue; }
      if (sym(',')) { flush(); o += F("_b.zone(); "); nl = false; continue; }
      bool tab = kwP(PSTR("TAB"));
      if (tab || kwP(PSTR("SPC"))) {
        String a[3];
        args(1, 1, a);
        flush();
        o += J(tab ? PSTR("_b.tab(#); ") : PSTR("_b.spc(#); "), a[0]);
        nl = true;
        continue;
      }
      String x = expr();
      if (err.length()) return String();
      if (pend.length()) pend += F(", ");
      pend += x;
      nl = true;
    }
    flush();
    if (nl) o += F("_b.nl(); ");
    return o;
  }
  String input() {
    sp();
    String prompt = F("'? '");
    if (*p == '"') {
      String s = strLit();
      if (sym(';')) prompt = s.substring(0, s.length() - 1) + F("? '");
      else if (sym(',')) prompt = s;
      else { fail(F("syntax error in INPUT")); return String(); }
    }
    std::vector<String> t;
    String st;
    do {
      String target;
      bool s;
      if (!lvalue(target, s)) return String();
      t.push_back(target);
      st += s ? 's' : 'n';
    } while (sym(','));
    String o = J(PSTR("__t = _b.split(input(#), #); "), prompt, String(t.size()));
    for (size_t i = 0; i < t.size(); i++) o += J(st[i] == 's' ? PSTR("# = __t[#]; ") : PSTR("# = _b.val(__t[#]); "), t[i], String(i));
    return o;
  }
  void dataItems() {
    for (;;) {
      sp();
      String item;
      if (*p == '"') {
        item = strLit();
        while (*p && *p != ',' && *p != ':') p++;
      } else {
        String raw;
        while (*p && *p != ',' && *p != ':') raw += *p++;
        raw.trim();
        char* e;
        float n = strtof(raw.c_str(), &e);
        if (raw.length() && !*e) item = n == (int32_t)n ? String((int32_t)n) : String(n, 6);
        else {
          item = F("'");
          for (size_t i = 0; i < raw.length(); i++) { if (raw[i] == '\\' || raw[i] == '\'') item += '\\'; item += raw[i]; }
          item += '\'';
        }
      }
      if (ndata++) data += F(", ");
      data += item;
      if (*p != ',') break;
      p++;
    }
  }
  String gotoNum() { return J(PSTR("__goto #; "), String(num())); }
  // IF cond THEN ... [ELSE ...]
  String ifStmt() {
    String c = expr();
    if (err.length()) return String();
    String thenPart;
    if (kwP(PSTR("THEN"))) { sp(); thenPart = isdigit((unsigned char)*p) ? gotoNum() : stmts(true); }
    else if (kwP(PSTR("GOTO"))) thenPart = gotoNum();
    else { fail(F("THEN expected")); return String(); }
    int32_t lEnd = newLab();
    if (kwP(PSTR("ELSE"))) {
      int32_t lElse = newLab();
      sp();
      String elsePart = isdigit((unsigned char)*p) ? gotoNum() : stmts(true);
      String e(lElse), n(lEnd);
      return J(PSTR("__jf # #; #__goto #; __label #; "), e, c, thenPart, n, e) + elsePart + J(PSTR("__label #; "), n);
    }
    String n(lEnd);
    return J(PSTR("__jf # #; #__label #; "), n, c, thenPart, n);
  }
  String forCond(const String& v, const String& k) {
    return J(PSTR("((-1 if # <= __L# else 0) if __S# >= 0 else (-1 if # >= __L# else 0))"), v, k, k, v, k);
  }
  // PWM 5, 512 -> gpio.pwm(int(5), int(512)); 
  String hw(PGM_P fn, int mn, int mx) {
    String o = F("gpio.");
    o += FPSTR(fn);
    o += '(';
    int n = 0;
    do {
      if (n) o += F(", ");
      o += J(PSTR("int(#)"), expr());
      n++;
    } while (!err.length() && sym(','));
    if (n < mn || n > mx) fail(F("wrong number of arguments"));
    return o + F("); ");
  }
  String stmt() {
    sp();
    if (!*p) return String();
    if (*p == '\'' || kwP(PSTR("REM"))) { p += strlen(p); return String(); }
    if (*p == '?') { p++; return print(); }
    if (kwP(PSTR("PRINT"))) return print();
    if (kwP(PSTR("IF"))) return ifStmt();
    if (kwP(PSTR("GOTO"))) return gotoNum();
    if (kwP(PSTR("GOSUB"))) {
      int32_t r = newLab();
      rets.push_back(r);
      int32_t n = num();
      String rs(r);
      return J(PSTR("__gs.append(#); __goto #; __label #; "), rs, String(n), rs);
    }
    if (kwP(PSTR("RETURN"))) return F("__r = _b.pop(__gs); __goto 999999; ");
    if (kwP(PSTR("END")) || kwP(PSTR("STOP"))) return F("__goto 999998; ");
    if (kwP(PSTR("FOR"))) {
      String n = ident();
      if (!n.length() || isStr(n)) { fail(F("numeric variable expected")); return String(); }
      String v = var(n);
      if (!expect('=')) return String();
      String a = expr();
      if (!kwP(PSTR("TO"))) { fail(F("TO expected")); return String(); }
      String b = expr(), s = F("1");
      if (kwP(PSTR("STEP"))) s = expr();
      Open o{'F', v, newLab(), newLab(), line};
      open.push_back(o);
      String k = String(o.top);
      return J(PSTR("# = #; __L# = #; __S# = #; "), v, a, k, b, k, s) + J(PSTR("__jf # #; __label #; "), String(o.end), forCond(v, k), k);
    }
    if (kwP(PSTR("NEXT"))) {
      String o;
      do {
        sp();
        String v = idStart(*p) ? var(ident()) : String();
        if (open.empty() || open.back().kind != 'F' || (v.length() && open.back().var != v)) { fail(F("NEXT without FOR")); return String(); }
        Open f = open.back();
        open.pop_back();
        String k = String(f.top);
        String e(f.end);
        o += J(PSTR("# = # + __S#; __jf # #; "), f.var, f.var, k, e, forCond(f.var, k)) + J(PSTR("__goto #; __label #; "), k, e);
      } while (sym(','));
      return o;
    }
    if (kwP(PSTR("WHILE"))) {
      Open o{'W', String(), newLab(), newLab(), line};
      String c = expr();
      open.push_back(o);
      return J(PSTR("__label #; __jf # #; "), String(o.top), String(o.end), c);
    }
    if (kwP(PSTR("WEND"))) {
      if (open.empty() || open.back().kind != 'W') { fail(F("WEND without WHILE")); return String(); }
      Open o = open.back();
      open.pop_back();
      return J(PSTR("__goto #; __label #; "), String(o.top), String(o.end));
    }
    if (kwP(PSTR("DIM"))) {
      String o;
      do {
        String n = ident();
        if (!n.length() || !expect('(')) return String();
        String a1 = expr(), a2;
        uint8_t dims = 1;
        if (sym(',')) { a2 = expr(); dims = 2; }
        if (!expect(')')) return String();
        Arr* a = arr(n, dims, true);
        if (!a) return String();
        String fill = a->str ? F("['']") : F("[0]");
        if (dims == 1) o += J(PSTR("# = # * (int(#) + 1); "), a->id, fill, a1);
        else o += J(PSTR("#D = int(#) + 1; # = # * ((int(#) + 1) * #D); "), a->id, a2, a->id, fill, a1, a->id);
      } while (sym(','));
      return o;
    }
    if (kwP(PSTR("DATA"))) { dataItems(); return String(); }
    if (kwP(PSTR("READ"))) {
      String o;
      do {
        String t;
        bool s;
        if (!lvalue(t, s)) return String();
        o += t + (s ? F(" = _b.s(_b.rd(__data)); ") : F(" = _b.val(_b.rd(__data)); "));
      } while (sym(','));
      return o;
    }
    if (kwP(PSTR("RESTORE"))) { sp(); if (isdigit((unsigned char)*p)) num(); return F("_b.restore(); "); }
    if (kwP(PSTR("INPUT"))) return input();
    if (kwP(PSTR("CLS"))) return F("_b.cls(); ");
    if (kwP(PSTR("RANDOMIZE"))) { String a = atEnd() ? String() : expr(); return J(PSTR("_b.seed(#); "), a); }
    if (kwP(PSTR("SLEEP"))) return J(PSTR("time.sleep(#); "), expr());
    if (kwP(PSTR("PAUSE"))) return J(PSTR("time.sleep_ms(#); "), expr());
    if (kwP(PSTR("PINMODE"))) return hw(PSTR("mode"), 2, 2);
    if (kwP(PSTR("DWRITE"))) return hw(PSTR("write"), 2, 2);
    if (kwP(PSTR("PWM"))) return hw(PSTR("pwm"), 2, 3);
    if (kwP(PSTR("TONE"))) return hw(PSTR("tone"), 2, 3);
    if (kwP(PSTR("SERVO"))) return hw(PSTR("servo"), 2, 2);
    if (kwP(PSTR("SHIFTOUT"))) return hw(PSTR("shift_out"), 3, 5);
    if (kwP(PSTR("POKE"))) return hw(PSTR("mem8"), 2, 2);
    if (kwP(PSTR("RTCMEM"))) return hw(PSTR("rtc_mem"), 2, 2);
    if (kwP(PSTR("DEEPSLEEP"))) return hw(PSTR("deepsleep"), 1, 1);
    if (kwP(PSTR("EDGE"))) {  // EDGE pin, 0 none | 1 rising | 2 falling | 3 both
      String a = expr();
      if (!sym(',')) { fail(F("EDGE pin, 0-3")); return String(); }
      return J(PSTR("gpio.edge(int(#), ('none', 'rising', 'falling', 'both')[int(#) & 3]); "), a, expr());
    }
    if (kwP(PSTR("NEOPIXEL"))) {  // NEOPIXEL pin, r, g, b [, count]
      String a[5];
      int n = 0;
      do a[n++] = expr(); while (n < 5 && !err.length() && sym(','));
      if (n < 4) { fail(F("NEOPIXEL pin, r, g, b [, count]")); return String(); }
      String t = J(PSTR("(int(#), int(#), int(#))"), a[1], a[2], a[3]);
      return J(PSTR("gpio.neopixel(int(#), [#] * #); "), a[0], t, n > 4 ? J(PSTR("int(#)"), a[4]) : String('1'));
    }
    if (kwP(PSTR("LED"))) return J(PSTR("gpio.led(#); "), expr());
    const char* st = p;
    if (kwP(PSTR("SYSTEM")) && atEnd()) return F("_b.bye(); ");
    p = st;
    if (kwP(PSTR("SHELL")) || kwP(PSTR("SYSTEM"))) return J(PSTR("os.system(#); _b.cls(0); "), expr());
    kwP(PSTR("LET"));
    String t;
    bool s;
    if (!lvalue(t, s)) return String();
    if (!sym('=')) { fail(F("syntax error")); return String(); }
    return J(PSTR("# = #; "), t, expr());
  }
  // statements separated by ':' up to the end of the line (or an ELSE inside an IF)
  String stmts(bool inIf) {
    String o;
    for (;;) {
      o += stmt();
      if (err.length()) return String();
      sp();
      if (*p == ':') { p++; continue; }
      if (!*p) break;
      if (isElse()) {
        if (inIf) break;
        p += strlen(p);  // ELSE after IF ... THEN <line>: handled by ifStmt, nothing left here
        break;
      }
      fail(F("syntax error"));
      return String();
    }
    return o;
  }
};

// The python-like program. lineMap: output line (1-based) -> BASIC line number.
static bool translate(const std::vector<BLine>& prog, String& py, std::vector<uint16_t>& lineMap, String& err, uint16_t& errLine) {
  Tr t;
  String body;
  std::vector<uint16_t> lines;
  for (auto& l : prog) {
    t.p = l.t.c_str();
    t.line = l.num;
    String s = t.stmts(false);
    if (t.err.length()) { err = t.err; errLine = l.num; return false; }
    body += J(PSTR("__label #; #pass\n"), String(l.num), s);
    lines.push_back(l.num);
  }
  if (!t.open.empty()) {
    err = t.open.back().kind == 'F' ? F("FOR without NEXT") : F("WHILE without WEND");
    errLine = t.open.back().line;
    return false;
  }
  py = F("import _b, math, gpio, time, os\n");
  py += J(PSTR("__gs = []; __r = 0; __t = 0; __data = [#]; _b.restore(); "), t.data);
  for (auto& v : t.nvars) py += v + F(" = 0; ");
  for (auto& v : t.svars) py += v + F(" = ''; ");
  for (auto& a : t.arrs) {
    String fill = a.str ? F("['']") : F("[0]");
    if (a.dimmed) py += a.id + F(" = []; ") + (a.dims == 2 ? a.id + F("D = 0; ") : String());
    else if (a.dims == 1) py += a.id + F(" = ") + fill + F(" * 11; ");  // used without DIM: 0..10
    else py += a.id + F("D = 11; ") + a.id + F(" = ") + fill + F(" * 121; ");
  }
  py += F("pass\n");
  py += body;
  py += F("__goto 999998; __label 999999; ");
  for (auto r : t.rets) { String rs(r); py += J(PSTR("__jf # __r != #; "), rs, rs); }
  py += F("__label 999998; pass\n");
  lineMap.assign(3, 0);
  for (auto n : lines) lineMap.push_back(n);
  lineMap.push_back(0);
  return true;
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
  while (st <= (int)src.length()) {  // numbered if the first real line starts with a digit
    int e = src.indexOf('\n', st);
    if (e < 0) e = src.length();
    String l = src.substring(st, e);
    l.trim();
    if (l.length() && !l.startsWith(F("#!"))) { numbered = isdigit((unsigned char)l[0]); break; }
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
    if (!t.length() || t.startsWith(F("#!"))) continue;
    if (numbered) {
      uint16_t n;
      String text;
      if (!parseProgLine(l, n, text)) { err = J(PSTR("line #: missing line number"), String(ln)); return false; }
      storeLine(v, n, text);
    } else {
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

// compiles prog (or one immediate line) into v.run; prints the error
static bool startRun(BasicVM& v, const std::vector<BLine>& prog) {
  String py, err;
  std::vector<uint16_t> map;
  uint16_t eline = 0;
  if (!translate(prog, py, map, err, eline)) {
    v.out->print('?');
    v.out->print(err);
    if (eline) { v.out->print(F(" in line ")); v.out->print(eline); }
    v.out->println();
    return false;
  }
  v.run = lpyCreateBasic(py, map, err);
  if (!v.run) { v.out->print('?'); v.out->println(err); return false; }
  return true;
}

// ------------------------------------------------------------ interactive commands
static void prompt(BasicVM& v) { v.out->print(F("> ")); v.wantLine = true; }

static String fileArg(BasicVM& v, const char* rest) {
  String f = rest;
  f.trim();
  if (f.startsWith("\"")) { f.remove(0, 1); int q = f.indexOf('"'); if (q >= 0) f = f.substring(0, q); }
  if (!f.length()) f = v.file;
  if (f.length() && f.indexOf('.') < 0) f += F(".bas");
  return f;
}

static void replLine(BasicVM& v, String line) {
  v.wantLine = false;
  line.trim();
  if (!line.length()) { prompt(v); return; }
  uint16_t n;
  String text;
  if (parseProgLine(line, n, text)) { storeLine(v, n, text); prompt(v); return; }
  int sp = line.indexOf(' ');
  String cmd = (sp < 0 ? line : line.substring(0, sp));
  cmd.toUpperCase();
  const char* rest = sp < 0 ? "" : line.c_str() + sp + 1;
  const char* c = cmd.c_str();
  if (!strcmp_P(c, PSTR("RUN"))) { if (v.prog.empty() || !startRun(v, v.prog)) prompt(v); return; }
  if (!strcmp_P(c, PSTR("LIST"))) {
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
  if (!strcmp_P(c, PSTR("NEW"))) { v.prog.clear(); v.out->println(F("Ready")); prompt(v); return; }
  if (!strcmp_P(c, PSTR("BYE")) || !strcmp_P(c, PSTR("EXIT")) || !strcmp_P(c, PSTR("QUIT")) || !strcmp_P(c, PSTR("SYSTEM"))) { v.quit = true; return; }
  if (!strcmp_P(c, PSTR("SAVE")) || !strcmp_P(c, PSTR("LOAD"))) {
    bool save = c[0] == 'S';
    String f = fileArg(v, rest);
    if (!f.length()) { v.out->println(F("usage: SAVE \"name\" / LOAD \"name\"")); prompt(v); return; }
    String path = fsResolve(v.ctx->cwd, homeOf(v.ctx->user), f);
    if (save) {
      if (!permCanWrite(v.ctx->user, path)) v.out->println(F("Permission denied"));
      else {
        bool isNew = !LittleFS.exists(path);
        if (fsWriteFile(path, progText(v))) { if (isNew) permCreated(v.ctx->user, path); v.file = f; v.out->print(F("Saved ")); v.out->println(path); }
        else v.out->println(F("Cannot write (disk full?)"));
      }
    } else {
      if (!LittleFS.exists(path) || fsIsDir(path)) { v.out->print(F("File not found: ")); v.out->println(path); }
      else if (!permCanRead(v.ctx->user, path)) v.out->println(F("Permission denied"));
      else {
        String err;
        if (!loadText(v, fsReadFile(path), err)) v.out->println(err);
        else { v.file = f; v.out->print(F("Loaded ")); v.out->print(v.prog.size()); v.out->println(F(" lines")); }
      }
    }
    prompt(v);
    return;
  }
  if (!strcmp_P(c, PSTR("FILES"))) {
    Dir d = LittleFS.openDir(v.ctx->cwd);
    while (d.next()) if (d.fileName().endsWith(F(".bas"))) v.out->println(d.fileName());
    prompt(v);
    return;
  }
  if (!strcmp_P(c, PSTR("HELP"))) {
    v.out->println(F("Type numbered lines to write a program (10 PRINT \"HI\"), a number alone deletes a line.\n"
                     "RUN  LIST [a-b]  NEW  SAVE \"name\"  LOAD \"name\"  FILES  BYE\n"
                     "Other lines run right away: PRINT 2+2"));
    prompt(v);
    return;
  }
  // an immediate statement: a one-line program
  std::vector<BLine> one;
  one.push_back(BLine{0, line});
  if (!startRun(v, one)) prompt(v);
}

// ------------------------------------------------------------ API
BasicVM* basicCreate(const String& prog, const String& file, String& err) {
  BasicVM* v = new BasicVM();
  v->file = file;
  if (!prog.length()) { v->repl = true; return v; }
  if (!loadText(*v, prog, err)) { delete v; return nullptr; }
  return v;
}
void basicDestroy(BasicVM* vm) {
  if (vm->run) lpyDestroy(vm->run);
  delete vm;
}

int basicStep(BasicVM* vm, ShellCtx& ctx, Print& out, Proc* p, uint32_t sliceMs) {
  BasicVM& v = *vm;
  v.out = &out;
  v.ctx = &ctx;
  bool sync = !p;
  if (!v.repl && !v.run) {  // a program file: compile it on the first step
    if (v.prog.empty()) return 0;
    if (!startRun(v, v.prog)) return 1;
  }
  if (v.repl && !v.greeted) {
    v.greeted = true;
    out.println(F("liftcate BASIC - type HELP, BYE to leave"));
    prompt(v);
  }
  for (;;) {
    if (v.quit) return 0;
    if (v.run) {
      int rc = lpyRunBasic(v.run, ctx, out, p, sliceMs);
      if (rc == -1) return -1;
      bool bye = lpyBasicQuit(v.run);
      if (lpyBasicCol(v.run) && v.repl) out.println();
      lpyDestroy(v.run);
      v.run = nullptr;
      if (bye) return 0;
      if (!v.repl) return rc;
      if (rc == 130 || (p && p->killed)) return 130;
      prompt(v);
      continue;
    }
    if (!v.repl) return 0;
    if (v.wantLine) {
      String line;
      if (!sync && curJob && curJob->readVar == "__basin" && !curJob->readWait) {
        line = envGet(F("__basin"));  // a line arrived
        envUnset(F("__basin"));
        curJob->readVar = String();
      } else if (sync) {
        return 0;
      } else {
        if (!curJob) return 1;
        out.flush();
        curJob->readVar = F("__basin");
        curJob->readWait = true;
        p->state = 'S';
        p->wakeAt = 0;
        return -1;
      }
      replLine(v, line);
      continue;
    }
    prompt(v);
  }
}

int basicRunSync(const String& prog, ShellCtx& ctx, Print& out) {
  String err;
  BasicVM* v = basicCreate(prog, String(), err);
  if (!v) { out.print(F("basic: ")); out.println(err); return 2; }
  if (v->repl) { basicDestroy(v); out.println(F("basic: no program")); return 2; }
  int rc = basicStep(v, ctx, out, nullptr, 0);
  basicDestroy(v);
  return rc;
}
