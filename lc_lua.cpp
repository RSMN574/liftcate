// lc_lua.cpp : Lua 5.3 subset for liftcate. `lua file.lua` translates the program to
// Python source for the lpy VM (the same bytecode Python, BASIC and shell scripts run on),
// with the runtime in /lib/_lua.py: tables are dicts, several return values are a list.
// Not supported: goto (except `goto continue` style), coroutines, most metamethods
// (only __index and __tostring), integer/float distinctions beyond what Python does.
#include "lc_config.h"
#if LC_WITH_LUA
#include "lc_lua.h"
#include <vector>

namespace {

enum Tk : uint8_t { T_EOF, T_NAME, T_NUM, T_STR, T_OP };
// expression kinds: plain value, boolean (comparison: usable as a Python condition),
// call (may return several values), ... (varargs)
enum Ek : uint8_t { E_VAL, E_BOOL, E_CALL, E_VA };
struct Ex { String c; Ek k = E_VAL; };

struct Scope { String lua, py; };
struct Fn {
  std::vector<Scope> vars;          // Lua locals visible here (innermost last)
  std::vector<size_t> blocks;       // vars.size() at each block start
  std::vector<String> used;         // Python names taken in this function
  std::vector<String> globals, nonlocals;
  bool top = false;                 // the main chunk (its locals are Python globals)
};

static const char* const PYKW[] = {"False", "None", "True", "as", "assert", "async", "await", "class",
  "continue", "def", "del", "except", "finally", "from", "global", "import", "is", "lambda",
  "nonlocal", "pass", "raise", "try", "with", "yield", "print", "type", "next", "exit"};
static const char* const LUAKW[] = {"and", "break", "do", "else", "elseif", "end", "false", "for",
  "function", "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true",
  "until", "while"};

struct Tr {
  const String& s;
  int pos = 0, line = 1;
  Tk k = T_EOF;
  String v;            // token text (string tokens: decoded value)
  int tline = 1;
  int sline = 1;       // Lua line of the statement being translated
  bool called = false; // the last suffixed expression ended in a call
  String err;
  std::vector<Fn> fns;
  String pre;          // hoisted defs for the current statement
  int ind = 0;
  int tmp = 0;
  int loopDepth = 0;

  explicit Tr(const String& src) : s(src) {}

  bool fail(const String& m) { if (!err.length()) err = String(F("line ")) + tline + F(": ") + m; return false; }

  // ---------- lexer ----------
  void skipSpace() {
    for (;;) {
      while (pos < (int)s.length() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
        if (s[pos] == '\n') line++;
        pos++;
      }
      if (pos + 1 < (int)s.length() && s[pos] == '-' && s[pos + 1] == '-') {
        pos += 2;
        int lv;
        if (longBracket(lv)) { String dummy; readLong(lv, dummy); continue; }
        while (pos < (int)s.length() && s[pos] != '\n') pos++;
        continue;
      }
      if (pos == 0 && s.startsWith("#!")) { while (pos < (int)s.length() && s[pos] != '\n') pos++; continue; }
      return;
    }
  }
  bool longBracket(int& lv) {  // at [ or [==[
    if (pos >= (int)s.length() || s[pos] != '[') return false;
    int p = pos + 1;
    lv = 0;
    while (p < (int)s.length() && s[p] == '=') { lv++; p++; }
    if (p >= (int)s.length() || s[p] != '[') return false;
    pos = p + 1;
    if (pos < (int)s.length() && s[pos] == '\r') pos++;
    if (pos < (int)s.length() && s[pos] == '\n') { pos++; line++; }
    return true;
  }
  void readLong(int lv, String& out) {
    while (pos < (int)s.length()) {
      if (s[pos] == ']') {
        int p = pos + 1, n = 0;
        while (p < (int)s.length() && s[p] == '=') { n++; p++; }
        if (n == lv && p < (int)s.length() && s[p] == ']') { pos = p + 1; return; }
      }
      if (s[pos] == '\n') line++;
      out += s[pos++];
    }
    fail(F("unfinished long string or comment"));
  }
  static int hexv(char c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
  void next() {
    skipSpace();
    tline = line;
    v = String();
    if (pos >= (int)s.length()) { k = T_EOF; return; }
    char c = s[pos];
    if (isalpha((unsigned char)c) || c == '_') {
      int st = pos;
      while (pos < (int)s.length() && (isalnum((unsigned char)s[pos]) || s[pos] == '_')) pos++;
      v = s.substring(st, pos);
      k = T_NAME;
      return;
    }
    if (isdigit((unsigned char)c) || (c == '.' && pos + 1 < (int)s.length() && isdigit((unsigned char)s[pos + 1]))) {
      int st = pos;
      if (c == '0' && pos + 1 < (int)s.length() && (s[pos + 1] | 32) == 'x') {
        pos += 2;
        while (pos < (int)s.length() && hexv(s[pos]) >= 0) pos++;
      } else {
        while (pos < (int)s.length() && (isdigit((unsigned char)s[pos]) || s[pos] == '.')) pos++;
        if (pos < (int)s.length() && (s[pos] | 32) == 'e') {
          pos++;
          if (pos < (int)s.length() && (s[pos] == '+' || s[pos] == '-')) pos++;
          while (pos < (int)s.length() && isdigit((unsigned char)s[pos])) pos++;
        }
      }
      v = s.substring(st, pos);
      if (v.startsWith(".")) v = "0" + v;
      if (v.endsWith(".")) v += "0";
      k = T_NUM;
      return;
    }
    if (c == '"' || c == '\'') {
      pos++;
      k = T_STR;
      while (pos < (int)s.length() && s[pos] != c) {
        char d = s[pos++];
        if (d == '\n') { fail(F("unfinished string")); return; }
        if (d != '\\') { v += d; continue; }
        if (pos >= (int)s.length()) break;
        d = s[pos++];
        switch (d) {
          case 'n': v += '\n'; break;
          case 't': v += '\t'; break;
          case 'r': v += '\r'; break;
          case 'a': v += '\a'; break;
          case 'b': v += '\b'; break;
          case 'f': v += '\f'; break;
          case 'v': v += '\v'; break;
          case '\n': v += '\n'; line++; break;
          case 'x': {
            int a = pos < (int)s.length() ? hexv(s[pos]) : -1, b = pos + 1 < (int)s.length() ? hexv(s[pos + 1]) : -1;
            if (a < 0 || b < 0) { fail(F("bad \\x escape")); return; }
            v += (char)(a * 16 + b);
            pos += 2;
            break;
          }
          case 'z':
            while (pos < (int)s.length() && isspace((unsigned char)s[pos])) { if (s[pos] == '\n') line++; pos++; }
            break;
          case 'u': {
            if (pos >= (int)s.length() || s[pos] != '{') { fail(F("bad \\u escape")); return; }
            pos++;
            uint32_t cp = 0;
            while (pos < (int)s.length() && hexv(s[pos]) >= 0) cp = cp * 16 + hexv(s[pos++]);
            pos++;  // }
            if (cp < 0x80) v += (char)cp;
            else if (cp < 0x800) { v += (char)(0xC0 | (cp >> 6)); v += (char)(0x80 | (cp & 63)); }
            else { v += (char)(0xE0 | (cp >> 12)); v += (char)(0x80 | ((cp >> 6) & 63)); v += (char)(0x80 | (cp & 63)); }
            break;
          }
          default:
            if (isdigit((unsigned char)d)) {
              int n = d - '0';
              for (int i = 0; i < 2 && pos < (int)s.length() && isdigit((unsigned char)s[pos]); i++) n = n * 10 + (s[pos++] - '0');
              v += (char)n;
            } else v += d;  // \\ \" \'
        }
      }
      pos++;
      return;
    }
    int lv;
    if (c == '[' && longBracket(lv)) { k = T_STR; readLong(lv, v); return; }
    static const char* const OPS[] = {"...", "..", "==", "~=", "<=", ">=", "//", "::", "<<", ">>"};
    for (const char* o : OPS) {
      int n = strlen(o);
      if (s.substring(pos, pos + n) == o) { v = o; pos += n; k = T_OP; return; }
    }
    v = String(c);
    pos++;
    k = T_OP;
  }
  bool is(const char* o) const { return (k == T_OP || k == T_NAME) && v == o; }
  bool accept(const char* o) { if (is(o)) { next(); return true; } return false; }
  bool expect(const char* o) { if (accept(o)) return true; return fail(String('\'') + o + F("' expected near '") + tokText() + "'"); }
  String tokText() { return k == T_EOF ? String(F("<eof>")) : v; }
  bool isKw(const String& n) const { for (const char* w : LUAKW) if (n == w) return true; return false; }
  bool isName() const { return k == T_NAME && !isKw(v); }

  // ---------- output ----------
  String ln(const String& code) {  // one output line, tagged with its Lua line for error messages
    String r = "\x01";
    r += sline;
    r += '\x02';
    for (int i = 0; i < ind; i++) r += "    ";
    r += code;
    r += '\n';
    return r;
  }
  static String pyName(const String& n) {
    for (const char* w : PYKW) if (n == w) return n + "_";
    if (n.startsWith("_")) return "L" + n;
    return n;
  }
  String newTmp() { return String(F("_w")) + (++tmp); }
  static String quote(const String& x) {
    String r = "\"";
    for (unsigned i = 0; i < x.length(); i++) {
      uint8_t c = x[i];
      if (c == '"' || c == '\\') { r += '\\'; r += (char)c; }
      else if (c == '\n') r += F("\\n");
      else if (c == '\r') r += F("\\r");
      else if (c == '\t') r += F("\\t");
      else if (c < 32 || c == 127) { char b[6]; snprintf(b, sizeof(b), "\\x%02x", c); r += b; }
      else r += (char)c;
    }
    return r + "\"";
  }

  // ---------- scopes ----------
  Fn& cur() { return fns.back(); }
  String declare(const String& lua) {
    Fn& f = cur();
    String base = pyName(lua), py = base;
    for (int n = 2;; n++) {
      bool taken = false;
      for (auto& u : f.used) if (u == py) { taken = true; break; }
      if (!taken) break;
      py = base + "_" + n;
    }
    f.used.push_back(py);
    f.vars.push_back({lua, py});
    return py;
  }
  static void addOnce(std::vector<String>& v, const String& n) { for (auto& x : v) if (x == n) return; v.push_back(n); }
  // a Lua name as Python; assign: the name is being written to
  String resolve(const String& lua, bool assign) {
    for (int f = fns.size() - 1; f >= 0; f--) {
      auto& vars = fns[f].vars;
      for (int i = vars.size() - 1; i >= 0; i--) {
        if (vars[i].lua != lua) continue;
        if (assign && f != (int)fns.size() - 1 && !cur().top) {
          if (fns[f].top) addOnce(cur().globals, vars[i].py);
          else addOnce(cur().nonlocals, vars[i].py);
        }
        return vars[i].py;
      }
    }
    String py = pyName(lua);
    if (assign && !cur().top) addOnce(cur().globals, py);
    return py;
  }
  void openBlock() { cur().blocks.push_back(cur().vars.size()); }
  void closeBlock() { cur().vars.resize(cur().blocks.back()); cur().blocks.pop_back(); }

  // ---------- expressions ----------
  static String single(const Ex& e) {
    if (e.k == E_CALL) return "_1(" + e.c + ")";
    if (e.k == E_VA) return F("(_va[0] if _va else None)");
    return e.c;
  }
  static String cond(const Ex& e) { return e.k == E_BOOL ? e.c : "_t(" + single(e) + ")"; }
  // explist as Python call arguments: the last call or ... passes all its values on
  String args(std::vector<Ex>& a) {
    String r;
    for (size_t i = 0; i < a.size(); i++) {
      if (i) r += ", ";
      if (i + 1 == a.size() && a[i].k == E_CALL) r += "*_sp(" + a[i].c + ")";
      else if (i + 1 == a.size() && a[i].k == E_VA) r += F("*_va");
      else r += single(a[i]);
    }
    return r;
  }
  bool explist(std::vector<Ex>& out) {
    do { Ex e; if (!expr(e)) return false; out.push_back(e); } while (accept(","));
    return true;
  }
  bool funcArgs(std::vector<Ex>& a) {
    if (k == T_STR) { Ex e; e.c = quote(v); next(); a.push_back(e); return true; }
    if (is("{")) { Ex e; if (!table(e)) return false; a.push_back(e); return true; }
    if (!expect("(")) return false;
    if (!is(")") && !explist(a)) return false;
    return expect(")");
  }
  // known functions that return one value: no _1() around their calls
  static bool singleRet(const String& callee) {
    static const char* const ONE[] = {"print_", "tostring", "tonumber", "type_", "setmetatable", "getmetatable",
      "rawget", "rawlen", "rawequal", "rawset", "pairs", "ipairs", "require", "sleep", "_g(math, ", "_g(table, \"insert\")",
      "_g(table, \"concat\")", "_g(string, \"format\")", "_g(string, \"rep\")", "_g(string, \"sub\")",
      "_g(string, \"upper\")", "_g(string, \"lower\")", "_g(string, \"len\")", "_g(string, \"char\")",
      "_g(os, \"time\")", "_g(os, \"clock\")", "_g(os, \"date\")", "_g(io, \"write\")"};
    for (const char* o : ONE) if (callee == o || (o[strlen(o) - 1] == ' ' && callee.startsWith(o))) return true;
    return false;
  }
  bool primary(Ex& e) {
    if (isName()) { e.c = resolve(v, false); next(); return true; }
    if (accept("(")) {
      Ex in;
      if (!expr(in)) return false;
      if (!expect(")")) return false;
      e.c = "(" + single(in) + ")";
      e.k = in.k == E_BOOL ? E_BOOL : E_VAL;
      return true;
    }
    return fail(String(F("unexpected symbol near '")) + tokText() + "'");
  }
  // suffixed expression; lvalue info for assignments
  String lastObj, lastKey;   // set when the expression ends in an index
  bool suffixed(Ex& e) {
    if (!primary(e)) return false;
    lastObj = String();
    called = false;
    for (;;) {
      if (accept(".")) {
        if (k != T_NAME) return fail(F("name expected"));
        lastObj = single(e); lastKey = quote(v); next();
        e.c = "_g(" + lastObj + ", " + lastKey + ")"; e.k = E_VAL; called = false;
      } else if (accept("[")) {
        Ex key;
        if (!expr(key)) return false;
        if (!expect("]")) return false;
        lastObj = single(e); lastKey = single(key);
        e.c = "_g(" + lastObj + ", " + lastKey + ")"; e.k = E_VAL; called = false;
      } else if (accept(":")) {
        if (k != T_NAME) return fail(F("name expected"));
        String m = quote(v);
        next();
        std::vector<Ex> a;
        if (!funcArgs(a)) return false;
        String as = args(a);
        e.c = "_m(" + single(e) + ", " + m + (as.length() ? ", " + as : String()) + ")";
        e.k = E_CALL; lastObj = String(); called = true;
      } else if (k == T_STR || is("(") || is("{")) {
        called = false;
        std::vector<Ex> a;
        String callee = single(e);
        if (!funcArgs(a)) return false;
        e.c = callee + "(" + args(a) + ")";
        e.k = singleRet(callee) ? E_VAL : E_CALL;
        lastObj = String(); called = true;
      } else { if (!called) {} return true; }
    }
  }
  bool table(Ex& e) {
    expect("{");
    String keyed;
    std::vector<Ex> items;
    while (!is("}")) {
      if (is("[")) {
        next();
        Ex kx, vx;
        if (!expr(kx) || !expect("]") || !expect("=") || !expr(vx)) return false;
        keyed += single(kx) + ": " + single(vx) + ", ";
      } else if (isName() && peekAssign()) {
        String key = quote(v);
        next();
        expect("=");
        Ex vx;
        if (!expr(vx)) return false;
        keyed += key + ": " + single(vx) + ", ";
      } else {
        Ex vx;
        if (!expr(vx)) return false;
        items.push_back(vx);
      }
      if (!accept(",") && !accept(";")) break;
    }
    if (!expect("}")) return false;
    bool spread = items.size() && (items.back().k == E_CALL || items.back().k == E_VA);
    if (!spread) {
      String d = "{";
      for (size_t i = 0; i < items.size(); i++) d += String(i + 1) + ": " + single(items[i]) + ", ";
      d += keyed;
      if (d.endsWith(", ")) d.remove(d.length() - 2);
      e.c = d + "}";
    } else {
      if (keyed.endsWith(", ")) keyed.remove(keyed.length() - 2);
      e.c = "_tl([" + args(items) + "], {" + keyed + "})";
    }
    e.k = E_VAL;
    return true;
  }
  bool peekAssign() {  // after a name inside a table: is the next token a single '='?
    int p = pos;
    while (p < (int)s.length() && isspace((unsigned char)s[p])) p++;
    return p < (int)s.length() && s[p] == '=' && (p + 1 >= (int)s.length() || s[p + 1] != '=');
  }
  bool simple(Ex& e) {
    if (k == T_NUM) { e.c = v; e.k = E_VAL; next(); return true; }
    if (k == T_STR) { e.c = quote(v); next(); return true; }
    if (is("nil")) { e.c = F("None"); next(); return true; }
    if (is("true")) { e.c = F("True"); e.k = E_BOOL; next(); return true; }
    if (is("false")) { e.c = F("False"); e.k = E_BOOL; next(); return true; }
    if (is("...")) { e.c = F("_va"); e.k = E_VA; next(); return true; }
    if (is("{")) return table(e);
    if (is("function")) { next(); String name = String(F("_f")) + (++tmp); return funcBody(name, false, e); }
    return suffixed(e);
  }
  static int binPrio(const String& o, int& right) {  // left priority; right gets the right one
    struct P { const char* o; uint8_t l, r; };
    static const P T[] = {{"or", 1, 1}, {"and", 2, 2}, {"<", 3, 3}, {">", 3, 3}, {"<=", 3, 3}, {">=", 3, 3},
      {"~=", 3, 3}, {"==", 3, 3}, {"|", 4, 4}, {"~", 5, 5}, {"&", 6, 6}, {"<<", 7, 7}, {">>", 7, 7},
      {"..", 9, 8}, {"+", 10, 10}, {"-", 10, 10}, {"*", 11, 11}, {"/", 11, 11}, {"//", 11, 11},
      {"%", 11, 11}, {"^", 14, 13}};
    for (const P& p : T) if (o == p.o) { right = p.r; return p.l; }
    return -1;
  }
  bool expr(Ex& e, int limit = 0) {
    if (is("not") || is("-") || is("#") || is("~")) {
      String op = v;
      next();
      Ex a;
      if (!expr(a, 12)) return false;
      if (op == "not") { e.c = "(not " + cond(a) + ")"; e.k = E_BOOL; }
      else if (op == "#") { e.c = "_n(" + single(a) + ")"; e.k = E_VAL; }
      else { e.c = "(" + op + single(a) + ")"; e.k = E_VAL; }
    } else if (!simple(e)) return false;
    for (;;) {
      if (!(k == T_OP || is("and") || is("or"))) return true;
      int right;
      int l = binPrio(v, right);
      if (l < 0 || l <= limit) return true;
      String op = v;
      next();
      Ex b;
      if (!expr(b, right)) return false;
      String a = single(e), bb = single(b);
      if (op == "and" || op == "or") {
        if (e.k == E_BOOL && b.k == E_BOOL) { e.c = "(" + a + " " + op + " " + bb + ")"; continue; }
        String w = newTmp();
        if (op == "and") e.c = "(" + bb + " if _t(" + w + " := " + a + ") else " + w + ")";
        else e.c = "(" + w + " if _t(" + w + " := " + a + ") else " + bb + ")";
        e.k = E_VAL;
      } else if (op == "==" || op == "~=" || op == "<" || op == ">" || op == "<=" || op == ">=") {
        e.c = "(" + a + " " + (op == "~=" ? String("!=") : op) + " " + bb + ")";
        e.k = E_BOOL;
      } else if (op == "..") { e.c = "_c(" + a + ", " + bb + ")"; e.k = E_VAL; }
      else if (op == "^") { e.c = "(float(" + a + ") ** " + bb + ")"; e.k = E_VAL; }
      else { e.c = "(" + a + " " + (op == "~" ? String("^") : op) + " " + bb + ")"; e.k = E_VAL; }
    }
  }

  // ---------- functions ----------
  // name: Python name to define; method: first parameter self. e gets the name.
  bool funcBody(const String& name, bool method, Ex& e) {
    int defLine = sline, saveSline = sline;
    fns.push_back(Fn());
    String params;
    if (method) { declare("self"); params = "self"; }
    if (!expect("(")) return false;
    bool va = false;
    while (!is(")")) {
      if (accept("...")) { va = true; break; }
      if (!isName()) return fail(F("<name> expected"));
      String py = declare(v);
      if (params.length()) params += ", ";
      params += py + "=None";
      next();
      if (!accept(",")) break;
    }
    if (!expect(")")) return false;
    (void)va;
    if (params.length()) params += ", ";
    params += "*_va";
    int saveInd = ind, saveLoop = loopDepth;
    String savePre = pre;
    pre = String();
    ind = 1;
    loopDepth = 0;
    String body;
    if (!block(body)) return false;
    int endLine = tline;
    if (!expect("end")) return false;
    Fn f = fns.back();
    fns.pop_back();
    ind = saveInd;
    loopDepth = saveLoop;
    pre = savePre;
    String head, decl;
    sline = defLine;
    head = ln("def " + name + "(" + params + "):");
    ind++;
    if (f.globals.size()) { String g = "global "; for (size_t i = 0; i < f.globals.size(); i++) g += (i ? ", " : "") + f.globals[i]; decl += ln(g); }
    if (f.nonlocals.size()) { String g = "nonlocal "; for (size_t i = 0; i < f.nonlocals.size(); i++) g += (i ? ", " : "") + f.nonlocals[i]; decl += ln(g); }
    // re-indent the body to this depth
    String ib;
    if (ind > 1) {
      String padn;
      for (int i = 1; i < ind; i++) padn += "    ";
      int st = 0;
      while (st < (int)body.length()) {
        int nl = body.indexOf('\n', st);
        if (nl < 0) nl = body.length();
        String l = body.substring(st, nl);
        int mk = l.indexOf('\x02');
        ib += l.substring(0, mk + 1) + padn + l.substring(mk + 1) + "\n";
        st = nl + 1;
      }
    } else ib = body;
    sline = endLine;
    if (!ib.length()) ib = ln(F("pass"));
    ind--;
    sline = saveSline;
    pre += head + decl + ib;
    e.c = name;
    e.k = E_VAL;
    return true;
  }

  // ---------- statements ----------
  bool block(String& out) {
    openBlock();
    while (k != T_EOF && !is("end") && !is("else") && !is("elseif") && !is("until")) {
      if (is("return")) {
        if (!retStat(out)) return false;
        break;
      }
      if (!statement(out)) return false;
    }
    closeBlock();
    return true;
  }
  bool retStat(String& out) {
    next();
    std::vector<Ex> ex;
    if (!(k == T_EOF || is("end") || is("else") || is("elseif") || is("until") || is(";")))
      if (!explist(ex)) return false;
    accept(";");
    String r;
    if (cur().top) r = ex.size() ? "exit(0)" : "exit(0)";  // `return` in the main chunk ends the program
    else if (!ex.size()) r = F("return None");
    else if (ex.size() == 1 && ex[0].k == E_VA) r = F("return list(_va)");
    else if (ex.size() == 1) r = "return " + ex[0].c;
    else r = "return [" + args(ex) + "]";
    out += pre; pre = String();
    out += ln(r);
    return true;
  }
  bool sub(String& out, const String& head) {  // head line, then an indented block
    out += pre; pre = String();
    out += ln(head);
    ind++;
    String b;
    if (!block(b)) return false;
    if (!b.length()) b = ln(F("pass"));
    out += b;
    ind--;
    return true;
  }
  bool ifRest(String& out) {  // after the block of an if / elseif: elseif, else, end
    if (is("elseif")) {
      sline = tline;
      next();
      Ex c;
      ind++;  // hoisted code for the condition goes inside an else: block
      bool ok = expr(c) && expect("then");
      ind--;
      if (!ok) return false;
      if (!pre.length()) { if (!sub(out, "elif " + cond(c) + ":")) return false; return ifRest(out); }
      out += ln(F("else:"));
      ind++;
      ok = sub(out, "if " + cond(c) + ":") && ifRest(out);
      ind--;
      return ok;
    }
    if (is("else")) { sline = tline; next(); if (!sub(out, F("else:"))) return false; }
    return expect("end");
  }
  bool assignTo(String& out, std::vector<String>& targets, std::vector<Ex>& vals) {
    String rhs;
    if (targets.size() == 1 && vals.size() == 1) rhs = single(vals[0]);
    else if (vals.size() == 1 && vals[0].k == E_CALL) rhs = "_ex(" + vals[0].c + ", " + targets.size() + ")";
    else if (vals.size() == targets.size() && vals.back().k != E_CALL && vals.back().k != E_VA) {
      for (size_t i = 0; i < vals.size(); i++) rhs += (i ? ", " : "") + single(vals[i]);
    } else rhs = "_ex([" + args(vals) + "], " + targets.size() + ")";
    String lhs;
    for (size_t i = 0; i < targets.size(); i++) lhs += (i ? ", " : "") + targets[i];
    out += pre; pre = String();
    out += ln(lhs + " = " + rhs);
    return true;
  }
  bool statement(String& out) {
    if (accept(";")) return true;
    sline = tline;
    if (is("local")) {
      next();
      if (accept("function")) {
        if (!isName()) return fail(F("<name> expected"));
        String py = declare(v);
        next();
        Ex e;
        if (!funcBody(py, false, e)) return false;
        out += pre; pre = String();
        return true;
      }
      std::vector<String> names;
      do {
        if (!isName()) return fail(F("<name> expected"));
        names.push_back(v);
        next();
        if (accept("<")) { next(); expect(">"); }  // <const> / <close>
      } while (accept(","));
      std::vector<Ex> vals;
      if (accept("=") && !explist(vals)) return false;
      if (!vals.size()) { Ex n; n.c = F("None"); for (size_t i = 0; i < names.size(); i++) vals.push_back(n); }
      std::vector<String> py;
      for (auto& n : names) py.push_back(String());
      // the values are computed before the new names exist (local x = x + 1)
      String rhsPre = pre;
      std::vector<Ex> v2 = vals;
      for (size_t i = 0; i < names.size(); i++) py[i] = declare(names[i]);
      pre = rhsPre;
      return assignTo(out, py, v2);
    }
    if (is("function")) {
      next();
      if (!isName()) return fail(F("<name> expected"));
      String luaName = v;
      next();
      String target;
      bool method = false;
      std::vector<String> path;
      while (is(".") || is(":")) {
        method = is(":");
        next();
        if (k != T_NAME) return fail(F("<name> expected"));
        path.push_back(v);
        next();
        if (method) break;
      }
      Ex e;
      if (!path.size()) {
        String py = resolve(luaName, true);
        if (!funcBody(py, false, e)) return false;
        out += pre; pre = String();
        return true;
      }
      String fname = String(F("_f")) + (++tmp);
      if (!funcBody(fname, method, e)) return false;
      String obj = resolve(luaName, false);
      for (size_t i = 0; i + 1 < path.size(); i++) obj = "_g(" + obj + ", " + quote(path[i]) + ")";
      out += pre; pre = String();
      out += ln("_s(" + obj + ", " + quote(path.back()) + ", " + fname + ")");
      return true;
    }
    if (is("if")) {
      next();
      Ex c;
      if (!expr(c) || !expect("then")) return false;
      if (!sub(out, "if " + cond(c) + ":")) return false;
      return ifRest(out);
    }
    if (is("while")) {
      next();
      Ex c;
      if (!expr(c) || !expect("do")) return false;
      loopDepth++;
      bool ok = sub(out, "while " + cond(c) + ":");
      loopDepth--;
      return ok && expect("end");
    }
    if (is("repeat")) {
      next();
      out += ln(F("while True:"));
      ind++;
      loopDepth++;
      String b;
      openBlock();
      while (k != T_EOF && !is("until")) {
        if (is("return")) { if (!retStat(b)) return false; break; }
        if (!statement(b)) return false;
      }
      if (!expect("until")) return false;
      Ex c;
      if (!expr(c)) return false;
      closeBlock();
      out += b;
      out += pre; pre = String();
      out += ln("if " + cond(c) + ":");
      ind++;
      out += ln(F("break"));
      ind -= 2;
      loopDepth--;
      return true;
    }
    if (is("for")) {
      next();
      if (!isName()) return fail(F("<name> expected"));
      std::vector<String> names;
      names.push_back(v);
      next();
      if (accept("=")) {
        Ex a, b, c;
        if (!expr(a) || !expect(",") || !expr(b)) return false;
        String rng = "_fr(" + single(a) + ", " + single(b);
        if (accept(",")) { if (!expr(c)) return false; rng += ", " + single(c); }
        rng += ")";
        if (!expect("do")) return false;
        openBlock();
        String py = declare(names[0]);
        loopDepth++;
        bool ok = sub(out, "for " + py + " in " + rng + ":");
        loopDepth--;
        closeBlock();
        return ok && expect("end");
      }
      while (accept(",")) { if (!isName()) return fail(F("<name> expected")); names.push_back(v); next(); }
      if (!expect("in")) return false;
      std::vector<Ex> it;
      if (!explist(it) || !expect("do")) return false;
      openBlock();
      std::vector<String> py;
      for (auto& n : names) py.push_back(declare(n));
      loopDepth++;
      bool pairsLike = it.size() == 1 && (it[0].c.startsWith(F("pairs(")) || it[0].c.startsWith(F("ipairs(")));
      bool ok;
      if (pairsLike) {
        String vars = py[0] + ", " + (py.size() > 1 ? py[1] : newTmp());
        ok = sub(out, "for " + vars + " in " + it[0].c + ":");
      } else {
        String r = newTmp();
        String src = it.size() == 1 && it[0].k == E_CALL ? it[0].c : args(it);
        out += pre; pre = String();
        out += ln("for " + r + " in _it(" + src + "):");
        ind++;
        String lhs;
        for (size_t i = 0; i < py.size(); i++) lhs += (i ? ", " : "") + py[i];
        out += ln(py.size() == 1 ? py[0] + " = _1(" + r + ")" : lhs + " = _ex(" + r + ", " + py.size() + ")");
        String b;
        ok = block(b);
        out += b;
        ind--;
      }
      loopDepth--;
      closeBlock();
      return ok && expect("end");
    }
    if (is("do")) {
      next();
      String b;
      if (!block(b)) return false;
      out += b;
      return expect("end");
    }
    if (is("break")) { next(); out += ln(F("break")); return true; }
    if (is("goto")) {
      next();
      next();  // label: `goto continue` jumps to the end of the loop
      if (!loopDepth) return fail(F("goto is only supported as 'continue' inside a loop"));
      out += ln(F("continue"));
      return true;
    }
    if (is("::")) { next(); next(); return expect("::"); }  // a label: only used by goto continue
    // assignment or call
    Ex e;
    if (!suffixed(e)) return false;
    if (is("=") || is(",")) {
      std::vector<String> targets;
      auto addTarget = [&](Ex& x) -> bool {
        if (lastObj.length()) { targets.push_back(lastObj + "[" + lastKey + "]"); return true; }
        if (called || x.k != E_VAL || x.c.startsWith("(")) return fail(F("syntax error near '='"));
        targets.push_back(plainTarget(x.c));
        return true;
      };
      if (!addTarget(e)) return false;
      while (accept(",")) {
        Ex t;
        if (!suffixed(t) || !addTarget(t)) return false;
      }
      if (!expect("=")) return false;
      std::vector<Ex> vals;
      if (!explist(vals)) return false;
      if (targets.size() == 1 && vals.size() == 1 && vals[0].c == "None" && targets[0].endsWith("]")) {  // t.x = nil
        out += pre; pre = String();
        int b = targets[0].indexOf('[');
        out += ln(targets[0].substring(0, b) + ".pop(" + targets[0].substring(b + 1, targets[0].length() - 1) + ", None)");
        return true;
      }
      return assignTo(out, targets, vals);
    }
    if (!called) return fail(F("syntax error (a statement must be a call or an assignment)"));
    out += pre; pre = String();
    out += ln(e.c);
    return true;
  }
  // a plain name being assigned: global / nonlocal declarations as needed
  String plainTarget(const String& pyn) {
    Fn& f = cur();
    for (int i = f.vars.size() - 1; i >= 0; i--) if (f.vars[i].py == pyn) return pyn;
    for (int fi = fns.size() - 2; fi >= 0; fi--)
      for (auto& sv : fns[fi].vars) if (sv.py == pyn) {
        if (fns[fi].top) addOnce(cur().globals, pyn); else addOnce(cur().nonlocals, pyn);
        return pyn;
      }
    if (!f.top) addOnce(cur().globals, pyn);
    return pyn;
  }
};

static const char HEAD[] PROGMEM =
  "from _lua import _t, _1, _sp, _ex, _g, _s, _m, _n, _c, _fr, _it, _tl, _va, arg, LuaError, tostring, tonumber, "
  "print_, type_, error, assert_, pcall, select, unpack, setmetatable, getmetatable, rawget, rawset, rawequal, "
  "rawlen, next_, pairs, ipairs, table, string, math, os, io, require, sleep, gpio, display";

}  // namespace

bool luaToPy(const String& src, String& py, std::vector<uint16_t>& lineMap, String& err) {
  Tr t(src);
  t.fns.push_back(Fn());
  t.fns.back().top = true;
  t.next();
  String body;
  bool ok = t.block(body);
  if (ok && t.k != T_EOF) ok = t.fail(String(F("'<eof>' expected near '")) + t.tokText() + "'");
  if (!ok || t.err.length()) { err = t.err.length() ? t.err : String(F("syntax error")); return false; }
  body = t.pre + body;
  py = FPSTR(HEAD);
  py += '\n';
  lineMap.clear();
  lineMap.push_back(0);
  lineMap.push_back(1);
  // strip the \x01<lua line>\x02 tags into the line map
  int st = 0;
  while (st < (int)body.length()) {
    int nl = body.indexOf('\n', st);
    if (nl < 0) nl = body.length();
    int mk = body.indexOf('\x02', st);
    uint16_t lua = 0;
    if (body[st] == '\x01' && mk > st && mk < nl) {
      lua = body.substring(st + 1, mk).toInt();
      st = mk + 1;
    }
    py += body.substring(st, nl);
    py += '\n';
    lineMap.push_back(lua);
    st = nl + 1;
  }
  return true;
}
#endif
