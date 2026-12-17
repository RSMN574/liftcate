// lc_cmds_text.cpp : text tools and shell helpers (head, grep, sort, test, printf ...)
#include "lc_cmds.h"
#include "lc_job.h"
#include "lc_app.h"
#include <MD5Builder.h>
#include <Hash.h>
#include <base64.h>
#include <time.h>
#include <vector>

// split text into lines (without the newline)
static void lines(const String& t, std::vector<String>& v) {
  int i = 0;
  while (i < (int)t.length()) {
    int j = t.indexOf('\n', i);
    if (j < 0) j = t.length();
    String l = t.substring(i, j);
    if (l.endsWith("\r")) l.remove(l.length() - 1);
    v.push_back(l);
    i = j + 1;
  }
}

// last non-option argument (file), and -n N style numbers
static String fileArg(int argc, String* argv, int from = 1) {
  String f;
  for (int i = from; i < argc; i++) {
    if (argv[i].startsWith("-") && argv[i].length() > 1) {
      if ((argv[i] == "-n" || argv[i] == "-d" || argv[i] == "-f" || argv[i] == "-c") && i + 1 < argc) i++;
      continue;
    }
    f = argv[i];
  }
  return f;
}

static int headTail(ShellCtx& s, Print& out, int argc, String* argv, const String* in, bool tail) {
  int n = 10;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-n" && i + 1 < argc) n = argv[++i].toInt();
    else if (argv[i].startsWith("-") && argv[i].length() > 1 && isdigit(argv[i][1])) n = argv[i].substring(1).toInt();
  }
  String text;
  if (!getInput(s, out, tail ? "tail" : "head", fileArg(argc, argv), in, text)) return 1;
  std::vector<String> v;
  lines(text, v);
  int from = tail ? max(0, (int)v.size() - n) : 0;
  int to = tail ? v.size() : min((int)v.size(), n);
  for (int i = from; i < to; i++) out.println(v[i]);
  return 0;
}
int cmd_head(ARGS) { return headTail(s, out, argc, argv, in, false); }
int cmd_tail(ARGS) { return headTail(s, out, argc, argv, in, true); }

int cmd_wc(ARGS) {
  bool l = hasFlag(argc, argv, "-l"), w = hasFlag(argc, argv, "-w"), c = hasFlag(argc, argv, "-c");
  String file = fileArg(argc, argv);
  String text;
  if (!getInput(s, out, "wc", file, in, text)) return 1;
  int nl = 0, nw = 0;
  bool inWord = false;
  for (unsigned i = 0; i < text.length(); i++) {
    char ch = text[i];
    if (ch == '\n') nl++;
    if (isspace(ch)) inWord = false;
    else if (!inWord) { inWord = true; nw++; }
  }
  if (l || w || c) {
    if (l) out.print(nl); if (w) { if (l) out.print(' '); out.print(nw); }
    if (c) { if (l || w) out.print(' '); out.print(text.length()); }
    out.println();
  } else {
    out.printf_P(PSTR("%7d %7d %7u %s\n"), nl, nw, text.length(), file.c_str());
  }
  return 0;
}

int cmd_grep(ARGS) {
  bool ic = false, inv = false, num = false, cnt = false, quiet = false;
  String pat, file;
  for (int i = 1; i < argc; i++) {
    if (argv[i].startsWith("-") && argv[i].length() > 1 && !pat.length()) {
      if (argv[i].indexOf('i') >= 0) ic = true;
      if (argv[i].indexOf('v') >= 0) inv = true;
      if (argv[i].indexOf('n') >= 0) num = true;
      if (argv[i].indexOf('c') >= 0) cnt = true;
      if (argv[i].indexOf('q') >= 0) quiet = true;
    } else if (!pat.length()) pat = argv[i];
    else file = argv[i];
  }
  if (!pat.length()) { out.println(F("usage: grep [-i -v -n -c -q] <pattern> [file]")); return 2; }
  String text;
  if (!getInput(s, out, "grep", file, in, text)) return 2;
  // ^ and $ anchors
  bool a0 = pat.startsWith("^"), a1 = pat.endsWith("$") && pat.length() > 1;
  if (a0) pat = pat.substring(1);
  if (a1) pat.remove(pat.length() - 1);
  if (ic) pat.toLowerCase();
  std::vector<String> v;
  lines(text, v);
  int hits = 0;
  for (size_t k = 0; k < v.size(); k++) {
    String cmp = v[k];
    if (ic) cmp.toLowerCase();
    bool m;
    if (a0 && a1) m = cmp == pat;
    else if (a0) m = cmp.startsWith(pat);
    else if (a1) m = cmp.endsWith(pat);
    else m = cmp.indexOf(pat) >= 0;
    if (m != inv) {
      hits++;
      if (quiet || cnt) continue;
      if (num) out.print(String(k + 1) + ":");
      out.println(v[k]);
    }
  }
  if (cnt) out.println(hits);
  return hits ? 0 : 1;
}

int cmd_hexdump(ARGS) {
  String text;
  if (!getInput(s, out, "hexdump", fileArg(argc, argv), in, text)) return 1;
  for (unsigned off = 0; off < text.length(); off += 16) {
    out.printf_P(PSTR("%08x  "), off);
    for (unsigned k = 0; k < 16; k++) {
      if (off + k < text.length()) out.printf_P(PSTR("%02x "), (uint8_t)text[off + k]);
      else out.print(F("   "));
      if (k == 7) out.print(' ');
    }
    out.print(F(" |"));
    for (unsigned k = 0; k < 16 && off + k < text.length(); k++) {
      char c = text[off + k];
      out.print(c >= 32 && c < 127 ? c : '.');
    }
    out.println('|');
    if (lcKilled()) break;
    yield();
  }
  return 0;
}

int cmd_sort(ARGS) {
  bool r = false, n = false, u = false;
  for (int i = 1; i < argc; i++)
    if (argv[i].startsWith("-")) { if (argv[i].indexOf('r') >= 0) r = true; if (argv[i].indexOf('n') >= 0) n = true; if (argv[i].indexOf('u') >= 0) u = true; }
  String text;
  if (!getInput(s, out, "sort", fileArg(argc, argv), in, text)) return 1;
  std::vector<String> v;
  lines(text, v);
  auto less = [&](const String& a, const String& b) { return n ? a.toFloat() < b.toFloat() : a < b; };
  for (size_t i = 1; i < v.size(); i++)  // insertion sort: small inputs, no extra RAM
    for (size_t j = i; j > 0 && less(v[j], v[j - 1]); j--) { String t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
  String prev;
  for (size_t k = 0; k < v.size(); k++) {
    const String& l = r ? v[v.size() - 1 - k] : v[k];
    if (u && k && l == prev) continue;
    out.println(l);
    prev = l;
  }
  return 0;
}

int cmd_uniq(ARGS) {
  bool c = hasFlag(argc, argv, "-c"), d = hasFlag(argc, argv, "-d");
  String text;
  if (!getInput(s, out, "uniq", fileArg(argc, argv), in, text)) return 1;
  std::vector<String> v;
  lines(text, v);
  for (size_t i = 0; i < v.size();) {
    size_t j = i;
    while (j < v.size() && v[j] == v[i]) j++;
    if (!d || j - i > 1) {
      if (c) out.printf_P(PSTR("%7u "), (unsigned)(j - i));
      out.println(v[i]);
    }
    i = j;
  }
  return 0;
}

int cmd_cut(ARGS) {
  String delim = "\t", fields, chars;
  for (int i = 1; i < argc; i++) {
    if (argv[i].startsWith("-d")) delim = argv[i].length() > 2 ? argv[i].substring(2) : (i + 1 < argc ? argv[++i] : String());
    else if (argv[i].startsWith("-f")) fields = argv[i].length() > 2 ? argv[i].substring(2) : (i + 1 < argc ? argv[++i] : String());
    else if (argv[i].startsWith("-c")) chars = argv[i].length() > 2 ? argv[i].substring(2) : (i + 1 < argc ? argv[++i] : String());
  }
  if (!fields.length() && !chars.length()) { out.println(F("usage: cut -d , -f 1,3  |  cut -c 1-5 [file]")); return 1; }
  String text;
  if (!getInput(s, out, "cut", fileArg(argc, argv), in, text)) return 1;
  // parse list "1,3-5"
  bool want[33] = {false};
  String list = fields.length() ? fields : chars;
  int lo = 0;
  String cur;
  list += ",";
  for (unsigned i = 0; i < list.length(); i++) {
    char ch = list[i];
    if (ch == ',') {
      int a = lo ? lo : cur.toInt(), b = cur.length() ? cur.toInt() : 32;
      if (!lo) b = a;
      for (int k = max(1, a); k <= min(32, b); k++) want[k] = true;
      lo = 0; cur = "";
    } else if (ch == '-') { lo = cur.length() ? cur.toInt() : 1; cur = ""; }
    else cur += ch;
  }
  std::vector<String> v;
  lines(text, v);
  for (auto& l : v) {
    String o;
    if (chars.length()) {
      for (unsigned k = 0; k < l.length() && k < 32; k++) if (want[k + 1]) o += l[k];
    } else {
      int f = 1, st = 0;
      bool first = true;
      while (st <= (int)l.length()) {
        int e = l.indexOf(delim, st);
        if (e < 0) e = l.length();
        if (f <= 32 && want[f]) { if (!first) o += delim; o += l.substring(st, e); first = false; }
        f++;
        st = e + delim.length();
      }
    }
    out.println(o);
  }
  return 0;
}

static String expandSet(const String& a) {  // a-z style ranges
  String o;
  for (unsigned i = 0; i < a.length(); i++) {
    if (i + 2 < a.length() && a[i + 1] == '-') { for (char c = a[i]; c <= a[i + 2]; c++) o += c; i += 2; }
    else o += a[i];
  }
  return o;
}

int cmd_tr(ARGS) {
  bool del = hasFlag(argc, argv, "-d");
  String a, b;
  for (int i = 1; i < argc; i++) { if (argv[i] == "-d") continue; if (!a.length()) a = argv[i]; else b = argv[i]; }
  if (!in) { out.println(F("usage: ... | tr [-d] SET1 [SET2]")); return 1; }
  a = expandSet(a);
  b = expandSet(b);
  String o;
  for (unsigned i = 0; i < in->length(); i++) {
    char c = (*in)[i];
    int k = a.indexOf(c);
    if (k < 0) o += c;
    else if (!del && b.length()) o += b[min(k, (int)b.length() - 1)];
  }
  out.print(o);
  return 0;
}

int cmd_rev(ARGS) {
  String text;
  if (!getInput(s, out, "rev", fileArg(argc, argv), in, text)) return 1;
  std::vector<String> v;
  lines(text, v);
  for (auto& l : v) { String r; for (int i = l.length() - 1; i >= 0; i--) r += l[i]; out.println(r); }
  return 0;
}

int cmd_tee(ARGS) {
  bool app = hasFlag(argc, argv, "-a");
  String data = in ? *in : String();
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-a") continue;
    String p = P(argv[i]);
    if (!chkWrite(s, out, "tee", p)) continue;
    bool isNew = !LittleFS.exists(p);
    fsWriteFile(p, data, app);
    if (isNew) permCreated(s.user, p);
  }
  out.print(data);
  return 0;
}

int cmd_nl(ARGS) {
  String text;
  if (!getInput(s, out, "nl", fileArg(argc, argv), in, text)) return 1;
  std::vector<String> v;
  lines(text, v);
  int n = 0;
  for (auto& l : v) { if (l.length()) out.printf_P(PSTR("%6d\t%s\n"), ++n, l.c_str()); else out.println(); }
  return 0;
}

int cmd_diff(ARGS) {
  if (argc < 3) { out.println(F("usage: diff <file1> <file2>")); return 2; }
  String a, b;
  if (!readAny(P(argv[1]), a) || !readAny(P(argv[2]), b)) { out.println(F("diff: no such file")); return 2; }
  if (a == b) return 0;
  std::vector<String> x, y;
  lines(a, x);
  lines(b, y);
  // simple line-by-line diff with resync (good enough for config files)
  size_t i = 0, j = 0;
  while (i < x.size() || j < y.size()) {
    if (i < x.size() && j < y.size() && x[i] == y[j]) { i++; j++; continue; }
    size_t ni = i, nj = j;
    bool found = false;
    for (size_t d = 1; d < 20 && !found; d++) {
      if (i + d <= x.size() && j < y.size() && i + d < x.size() && x[i + d] == y[j]) { ni = i + d; nj = j; found = true; }
      else if (j + d < y.size() && i < x.size() && x[i] == y[j + d]) { ni = i; nj = j + d; found = true; }
    }
    if (!found) { ni = x.size(); nj = y.size(); }
    out.printf_P(PSTR("@@ line %u @@\n"), (unsigned)(i + 1));
    for (; i < ni; i++) out.println("- " + x[i]);
    for (; j < nj; j++) out.println("+ " + y[j]);
  }
  return 1;
}

int cmd_xargs(ARGS) {
  if (!in) { out.println(F("usage: ... | xargs <command>")); return 1; }
  String base;
  for (int i = 1; i < argc; i++) { base += argv[i]; base += ' '; }
  if (!base.length()) base = "echo ";
  String words = *in;
  words.replace('\n', ' ');
  return jobRunSync(base + words, s, out);
}

int cmd_yes(ARGS) {
  String w = argc > 1 ? argv[1] : String("y");
  for (int i = 0; i < 2000 && !lcKilled(); i++) { out.println(w); if (i % 50 == 0) lcIdle(); }
  return 0;
}

int cmd_watch(ARGS) {
  float n = 2;
  int i = 1;
  if (argc > 2 && argv[1] == "-n") { n = argv[2].toFloat(); i = 3; }
  String c;
  for (; i < argc; i++) { c += argv[i]; c += ' '; }
  if (!c.length()) { out.println(F("usage: watch [-n sec] <command>   (Ctrl-C to stop)")); return 1; }
  while (!lcKilled()) {
    out.print(F("\x1b[2J\x1b[H"));
    out.printf_P(PSTR("Every %.1fs: %s\n\n"), n, c.c_str());
    jobRunSync(c, s, out);
    out.flush();
    if (!lcSleep((uint32_t)(n * 1000))) break;
  }
  return 0;
}

int cmd_base64(ARGS) {
  String text;
  bool dec = hasFlag(argc, argv, "-d");
  if (!getInput(s, out, "base64", fileArg(argc, argv), in, text)) return 1;
  if (!dec) { out.println(base64::encode(text, false)); return 0; }
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  uint32_t acc = 0;
  int bits = 0;
  String o;
  for (unsigned i = 0; i < text.length(); i++) {
    const char* p = strchr(T, text[i]);
    if (!p || !text[i]) continue;
    acc = (acc << 6) | (p - T);
    bits += 6;
    if (bits >= 8) { bits -= 8; o += (char)((acc >> bits) & 0xff); }
  }
  out.print(o);
  return 0;
}

int cmd_md5sum(ARGS) {
  String text;
  String f = fileArg(argc, argv);
  if (!getInput(s, out, "md5sum", f, in, text)) return 1;
  MD5Builder m;
  m.begin();
  m.add(text);
  m.calculate();
  out.println(m.toString() + "  " + (f.length() ? f : String("-")));
  return 0;
}

int cmd_sha1sum(ARGS) {
  String text;
  String f = fileArg(argc, argv);
  if (!getInput(s, out, "sha1sum", f, in, text)) return 1;
  out.println(sha1(text) + "  " + (f.length() ? f : String("-")));
  return 0;
}

int cmd_basename(ARGS) {
  if (argc < 2) return 1;
  String b = argv[1];
  while (b.length() > 1 && b.endsWith("/")) b.remove(b.length() - 1);
  b = fsBasename(b);
  if (argc > 2 && b.endsWith(argv[2])) b.remove(b.length() - argv[2].length());
  out.println(b);
  return 0;
}

int cmd_dirname(ARGS) {
  if (argc < 2) return 1;
  int i = argv[1].lastIndexOf('/');
  out.println(i < 0 ? String(".") : i == 0 ? String("/") : argv[1].substring(0, i));
  return 0;
}

int cmd_seq(ARGS) {
  long a = 1, st = 1, b = 1;
  if (argc == 2) b = argv[1].toInt();
  else if (argc == 3) { a = argv[1].toInt(); b = argv[2].toInt(); }
  else if (argc >= 4) { a = argv[1].toInt(); st = argv[2].toInt(); b = argv[3].toInt(); }
  if (!st) return 1;
  int n = 0;
  for (long x = a; st > 0 ? x <= b : x >= b; x += st) {
    out.println(x);
    if (++n % 100 == 0) { if (lcKilled()) break; yield(); }
  }
  return 0;
}

int cmd_printf(ARGS) {
  if (argc < 2) return 1;
  String f = argv[1];
  int ai = 2;
  String o;
  for (unsigned i = 0; i < f.length(); i++) {
    char c = f[i];
    if (c != '%' || i + 1 >= f.length()) { o += c; continue; }
    // collect a conversion like %5.2f / %-8s / %d / %x
    String spec = "%";
    i++;
    while (i < f.length() && strchr("-+ 0#.123456789", f[i])) spec += f[i++];
    char conv = f[i];
    if (conv == '%') { o += '%'; continue; }
    String arg = ai < argc ? argv[ai++] : String();
    char buf[64];
    spec += conv;
    if (conv == 'd' || conv == 'i') { spec.replace(String(conv), "ld"); snprintf(buf, sizeof(buf), spec.c_str(), arg.toInt()); }
    else if (conv == 'x' || conv == 'X' || conv == 'o' || conv == 'u' || conv == 'c') {
      if (conv == 'c') { o += arg.length() ? arg[0] : ' '; continue; }
      spec.replace(String(conv), String("l") + conv);
      snprintf(buf, sizeof(buf), spec.c_str(), (unsigned long)arg.toInt());
    }
    else if (conv == 'f' || conv == 'e' || conv == 'g') snprintf(buf, sizeof(buf), spec.c_str(), arg.toFloat());
    else snprintf(buf, sizeof(buf), spec.c_str(), arg.c_str());
    o += buf;
  }
  out.print(o);
  return 0;
}

int cmd_expr(ARGS) {
  if (argc == 4) {
    String op = argv[2];
    long a = argv[1].toInt(), b = argv[3].toInt();
    long r = 0;
    bool num = true;
    if (op == "+") r = a + b; else if (op == "-") r = a - b; else if (op == "*") r = a * b;
    else if (op == "/") { if (!b) { out.println(F("expr: division by zero")); return 2; } r = a / b; }
    else if (op == "%") r = b ? a % b : 0;
    else if (op == "<") r = a < b; else if (op == ">") r = a > b; else if (op == "<=") r = a <= b;
    else if (op == ">=") r = a >= b; else if (op == "=" || op == "==") { r = argv[1] == argv[3]; }
    else if (op == "!=") r = argv[1] != argv[3];
    else num = false;
    if (num) { out.println(r); return r == 0 ? 1 : 0; }
  }
  if (argc == 3 && argv[1] == "length") { out.println(argv[2].length()); return 0; }
  out.println(F("usage: expr A OP B   (OP: + - * / % < > <= >= = !=)  |  expr length STR"));
  return 2;
}

static bool isNum(const String& x) { if (!x.length()) return false; for (unsigned i = 0; i < x.length(); i++) if (!isdigit(x[i]) && !(i == 0 && x[i] == '-')) return false; return true; }

// test / [ : -e -f -d -s -z -n = != -eq -ne -lt -le -gt -ge !
int cmd_test(ARGS) {
  int n = argc;
  if (argv[0] == "[") { if (n < 2 || argv[n - 1] != "]") { out.println(F("[: missing ]")); return 2; } n--; }
  String* a = argv + 1;
  n--;
  bool neg = false;
  if (n > 0 && a[0] == "!") { neg = true; a++; n--; }
  bool r = false;
  if (n == 0) r = false;
  else if (n == 1) r = a[0].length() > 0;
  else if (n == 2) {
    String p = P(a[1]);
    if (a[0] == "-z") r = !a[1].length();
    else if (a[0] == "-n") r = a[1].length();
    else if (a[0] == "-e") r = LittleFS.exists(p) || fsIsDir(p);
    else if (a[0] == "-f") r = LittleFS.exists(p) && !fsIsDir(p);
    else if (a[0] == "-d") r = fsIsDir(p);
    else if (a[0] == "-s") { File f = LittleFS.open(p, "r"); r = f && f.size() > 0; if (f) f.close(); }
    else if (a[0] == "-x" || a[0] == "-r" || a[0] == "-w") r = LittleFS.exists(p);
  } else if (n >= 3) {
    String op = a[1];
    long x = a[0].toInt(), y = a[2].toInt();
    if (op == "=" || op == "==") r = a[0] == a[2];
    else if (op == "!=") r = a[0] != a[2];
    else if (op == "-eq") r = x == y; else if (op == "-ne") r = x != y;
    else if (op == "-lt") r = x < y; else if (op == "-le") r = x <= y;
    else if (op == "-gt") r = x > y; else if (op == "-ge") r = x >= y;
    else if (op == "<") r = isNum(a[0]) && isNum(a[2]) ? x < y : a[0] < a[2];
    else if (op == ">") r = isNum(a[0]) && isNum(a[2]) ? x > y : a[0] > a[2];
    else { out.println(String(F("test: unknown operator ")) + op); return 2; }
  }
  if (neg) r = !r;
  return r ? 0 : 1;
}

int cmd_which(ARGS) {
  int rc = 0;
  for (int i = 1; i < argc; i++) {
    String path;
    if (findCommand(argv[i])) {
      bool app = false;
      for (LcApp* a = lcApps; a; a = a->next) if (argv[i] == a->cmd.name) app = true;
      out.println(argv[i] + (app ? F(": C++ app (built in)") : F(": shell builtin")));
    } else if (isScriptPath(s, argv[i], path)) out.println(path);
    else { out.println(argv[i] + F(" not found")); rc = 1; }
  }
  return rc;
}

int cmd_cal(ARGS) {
  time_t now = time(nullptr);
  struct tm t = *localtime(&now);
  int month = t.tm_mon + 1, year = t.tm_year + 1900;
  if (argc == 3) { month = argv[1].toInt(); year = argv[2].toInt(); }
  else if (argc == 2) { out.println(F("usage: cal [month year]")); return 1; }
  if (year < 1971) { out.println(F("cal: clock not synced, try: cal 12 2026")); return 1; }
  static const char* const names[] = {"January", "February", "March", "April", "May", "June", "July",
                                      "August", "September", "October", "November", "December"};
  struct tm f = {};
  f.tm_year = year - 1900; f.tm_mon = month - 1; f.tm_mday = 1; f.tm_hour = 12;
  mktime(&f);
  int days = (month == 2) ? ((year % 4 == 0 && year % 100) || year % 400 == 0 ? 29 : 28)
                          : (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
  String title = String(names[month - 1]) + " " + year;
  for (int i = 0; i < (20 - (int)title.length()) / 2; i++) out.print(' ');
  out.println(title);
  out.println(F("Su Mo Tu We Th Fr Sa"));
  for (int i = 0; i < f.tm_wday; i++) out.print(F("   "));
  for (int d = 1; d <= days; d++) {
    bool today = d == t.tm_mday && month == t.tm_mon + 1 && year == t.tm_year + 1900;
    if (today) out.print(F("\x1b[7m"));
    out.printf_P(PSTR("%2d"), d);
    if (today) out.print(F("\x1b[0m"));
    out.print((f.tm_wday + d) % 7 == 0 ? '\n' : ' ');
  }
  out.println();
  return 0;
}
