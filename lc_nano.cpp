// lc_nano.cpp : `nano FILE`, a small full-screen editor in the style of GNU nano.
// The terminal sends raw keys; we keep the file as lines and redraw what changed.
#include "lc_config.h"
#if LC_WITH_NANO
#include "lc_nano.h"
#include "lc_fs.h"
#include "lc_perm.h"
#include <vector>

#if defined(LC_ESP8266)
static const size_t NANO_MAX = 16384;  // RAM is tight: whole file plus its line list
#else
static const size_t NANO_MAX = 65536;
#endif

struct NanoEd {
  String path;
  std::vector<String> ln;
  std::vector<String> cut;
  int cy = 0, cx = 0;        // cursor: line, byte in the line
  int want = -1;             // column to keep when moving up/down
  int top = 0, left = 0;     // first line and display column on screen
  int rows = 24, cols = 80;
  bool modified = false, lastCut = false, isNew = false;
  bool all = true, line = false;  // what to redraw
  char mode = 0;             // 0 edit, 'Q' save before exit?, 'W' search prompt, 'H' help, 'N' file name
  String prompt, msg, lastSearch;
  uint8_t esc = 0;           // 1 got ESC, 2 got ESC [ or ESC O
  String escArg;
  bool lastCR = false;
  bool need = true;          // something to redraw
};

// ---------------------------------------------------------------- text helpers
static int u8len(uint8_t c) { return c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4; }
static bool cont(uint8_t c) { return (c & 0xc0) == 0x80; }
static uint32_t cpAt(const String& s, int i) {
  uint8_t c = s[i];
  int n = u8len(c);
  if (n == 1) return c;
  uint32_t v = c & (0x3f >> (n - 1));
  for (int k = 1; k < n && i + k < (int)s.length(); k++) v = (v << 6) | (s[i + k] & 0x3f);
  return v;
}
static bool wide(uint32_t u) {
  return (u >= 0x1100 && u <= 0x115f) || (u >= 0x2e80 && u <= 0xa4cf) || (u >= 0xac00 && u <= 0xd7a3) ||
         (u >= 0xf900 && u <= 0xfaff) || (u >= 0xfe30 && u <= 0xfe4f) || (u >= 0xff00 && u <= 0xff60) ||
         (u >= 0xffe0 && u <= 0xffe6) || (u >= 0x1f300 && u <= 0x1faff) || (u >= 0x20000 && u <= 0x3fffd);
}
// display column of byte position `to` in s (tabs to the next multiple of 8)
static int colOf(const String& s, int to) {
  int c = 0;
  for (int i = 0; i < to && i < (int)s.length();) {
    uint8_t b = s[i];
    if (b == '\t') c = (c / 8 + 1) * 8;
    else if (b < 0x20) c += 2;  // shown as ^X
    else c += (b >= 0x80 && wide(cpAt(s, i))) ? 2 : 1;
    i += u8len(b);
  }
  return c;
}
// byte position closest to display column col
static int byteAt(const String& s, int col) {
  int i = 0;
  while (i < (int)s.length() && colOf(s, i + u8len(s[i])) <= col) i += u8len(s[i]);
  return i;
}

// ---------------------------------------------------------------- drawing
static int textRows(NanoEd& e) { return e.rows - 3 > 1 ? e.rows - 3 : 1; }

static void drawLine(LcSession& s, NanoEd& e, int row) {
  Print& o = s.term;
  o.printf_P(PSTR("\x1b[%d;1H\x1b[K"), row + 2);
  int n = e.top + row;
  if (n >= (int)e.ln.size()) return;
  const String& t = e.ln[n];
  int c = 0;
  String buf;
  for (int i = 0; i < (int)t.length();) {
    uint8_t b = t[i];
    int k = u8len(b);
    int w = b == '\t' ? (c / 8 + 1) * 8 - c : b < 0x20 ? 2 : (b >= 0x80 && wide(cpAt(t, i))) ? 2 : 1;
    if (c + w > e.left + e.cols - 1) { buf += '$'; break; }
    if (c >= e.left) {
      if (b == '\t') for (int x = 0; x < w; x++) buf += ' ';
      else if (b < 0x20) { buf += '^'; buf += (char)(b + 64); }
      else buf += t.substring(i, i + k);
    } else if (c + w > e.left) buf += ' ';
    c += w;
    i += k;
  }
  o.print(buf);
}

static void drawBars(LcSession& s, NanoEd& e) {
  Print& o = s.term;
  String name = e.path;
  String head = String(F("  liftcate nano  ")) + name;
  if (e.modified) head += F("  (modified)");
  o.print(F("\x1b[1;1H\x1b[7m"));
  o.print(head);
  for (int i = colOf(head, head.length()); i < e.cols; i++) o.print(' ');
  o.print(F("\x1b[0m"));
  // message / prompt line
  o.printf_P(PSTR("\x1b[%d;1H\x1b[K"), e.rows - 1);
  if (e.mode == 'Q') o.print(F("\x1b[7mSave modified buffer?  Y Yes  N No  ^C Cancel\x1b[0m"));
  else if (e.mode == 'W') o.print(String(F("\x1b[7mSearch")) + (e.lastSearch.length() ? String(F(" [")) + e.lastSearch + "]" : String()) + F(":\x1b[0m ") + e.prompt);
  else if (e.mode == 'N') o.print(String(F("\x1b[7mFile Name to Write:\x1b[0m ")) + e.prompt);
  else if (e.msg.length()) o.print(String(F("\x1b[7m[ ")) + e.msg + F(" ]\x1b[0m"));
  o.printf_P(PSTR("\x1b[%d;1H\x1b[K"), e.rows);
  if (e.cols >= 72)
    o.print(F("\x1b[7m^G\x1b[0m Help  \x1b[7m^S\x1b[0m Save  \x1b[7m^X\x1b[0m Exit  \x1b[7m^K\x1b[0m Cut  "
              "\x1b[7m^U\x1b[0m Paste  \x1b[7m^W\x1b[0m Search  \x1b[7m^C\x1b[0m Where"));
  else o.print(F("^G Help ^S Save ^X Exit ^K Cut ^U Paste"));
}

static void drawHelp(LcSession& s, NanoEd& e) {
  Print& o = s.term;
  o.print(F("\x1b[2J\x1b[H\x1b[7m  liftcate nano help \x1b[0m\r\n\r\n"));
  static const char h[] PROGMEM =
      "  Arrows        move           Home / ^A     start of line\r\n"
      "  PgUp / ^Y     page up        End / ^E      end of line\r\n"
      "  PgDn / ^V     page down      Del / ^D      delete at cursor\r\n"
      "  ^S / ^O       save           ^X            exit (asks to save)\r\n"
      "  ^K            cut line(s)    ^U            paste cut lines\r\n"
      "  ^W            search         ^C            show position\r\n"
      "  ^L            redraw         ^G            this help\r\n\r\n"
      "  Unicode (UTF-8) and Chinese text are fine. Lines wider than the\r\n"
      "  screen scroll sideways; a $ marks more text to the right.\r\n\r\n"
      "  Press any key to go back.";
  o.print(FPSTR(h));
}

static void scrollTo(NanoEd& e) {
  int tr = textRows(e);
  if (e.cy < e.top) { e.top = e.cy; e.all = true; }
  if (e.cy >= e.top + tr) { e.top = e.cy - tr + 1; e.all = true; }
  int c = colOf(e.ln[e.cy], e.cx);
  int l = e.left;
  if (c < l) l = c - c % 8;
  if (c >= l + e.cols - 1) l = c - e.cols + 9;
  if (l < 0) l = 0;
  if (l != e.left) { e.left = l; e.all = true; }
}

void nanoRender(LcSession& s) {
  NanoEd* e = s.nano;
  if (!e || !e->need) return;
  e->need = false;
  Print& o = s.term;
  if (e->mode == 'H') { if (e->all) { drawHelp(s, *e); e->all = false; } return; }
  scrollTo(*e);
  if (e->all) {
    o.print(F("\x1b[?25l\x1b[2J"));
    for (int r = 0; r < textRows(*e); r++) drawLine(s, *e, r);
  } else if (e->line) drawLine(s, *e, e->cy - e->top);
  drawBars(s, *e);
  if (e->mode == 'W' || e->mode == 'N') {
    o.print(F("\x1b[?25h"));
  } else {
    o.printf_P(PSTR("\x1b[%d;%dH\x1b[?25h"), e->cy - e->top + 2, colOf(e->ln[e->cy], e->cx) - e->left + 1);
  }
  e->all = e->line = false;
}

// ---------------------------------------------------------------- open / save / close
bool nanoBegin(LcSession& s, const String& path, String& err) {
  NanoEd* e = new NanoEd;
  e->path = path;
  e->isNew = !LittleFS.exists(path);
  if (!e->isNew) {
    File f = LittleFS.open(path, "r");
    if (!f) { delete e; err = F("cannot open"); return false; }
    if (f.size() > NANO_MAX) { f.close(); delete e; err = String(F("file too large for nano (max ")) + NANO_MAX / 1024 + F(" KB)"); return false; }
    String cur;
    while (f.available()) {
      int c = f.read();
      if (c == '\n') { e->ln.push_back(cur); cur = String(); }
      else if (c != '\r') cur += (char)c;
    }
    f.close();
    if (cur.length() || e->ln.empty()) e->ln.push_back(cur);
    e->msg = String(F("Read ")) + e->ln.size() + F(" lines");
  } else {
    e->ln.push_back(String());
    e->msg = F("New File");
  }
  s.nano = e;
  s.state = LcSession::NANO;
  s.term.print(F("\x1b[999;999H\x1b[6n"));  // ask the terminal how big it is (answer: ESC [ r ; c R)
  nanoRender(s);
  return true;
}

void nanoFree(LcSession& s) {
  delete s.nano;
  s.nano = nullptr;
}

static void nanoClose(LcSession& s) {
  s.term.print(F("\x1b[0m\x1b[2J\x1b[H\x1b[?25h"));
  nanoFree(s);
  s.state = LcSession::SHELL;
  shellPrompt(s);
}

static bool nanoSave(LcSession& s, NanoEd& e) {
  if (!permCanWrite(s.ctx.user, e.path)) { e.msg = F("Permission denied"); return false; }
  size_t n = 0;
  for (auto& l : e.ln) n += l.length() + 1;
  bool existed = LittleFS.exists(e.path);
  File f = LittleFS.open(e.path, "w");
  if (!f) { e.msg = F("Error writing file"); return false; }
  bool ok = true;
  for (size_t i = 0; i < e.ln.size() && ok; i++) {
    if (i + 1 == e.ln.size() && !e.ln[i].length()) break;  // the empty line after the last newline
    ok = f.print(e.ln[i]) == e.ln[i].length() && f.write('\n') == 1;
  }
  f.close();
  if (!ok) { e.msg = F("Error writing file (disk full?)"); return false; }
  if (!existed) permCreated(s.ctx.user, e.path);
  e.modified = false;
  e.msg = String(F("Wrote ")) + e.ln.size() + F(" lines");
  (void)n;
  return true;
}

// ---------------------------------------------------------------- editing
static void setDirty(NanoEd& e) {
  if (!e.modified) { e.modified = true; }
  e.line = true;
}

static void moveV(NanoEd& e, int d) {
  if (e.want < 0) e.want = colOf(e.ln[e.cy], e.cx);
  e.cy += d;
  if (e.cy < 0) e.cy = 0;
  if (e.cy >= (int)e.ln.size()) e.cy = e.ln.size() - 1;
  e.cx = byteAt(e.ln[e.cy], e.want);
}

static void insertText(NanoEd& e, const String& t) {
  size_t total = 0;
  for (auto& l : e.ln) total += l.length() + 1;
  if (total + t.length() > NANO_MAX) { e.msg = F("File too large"); return; }
  String& l = e.ln[e.cy];
  l = l.substring(0, e.cx) + t + l.substring(e.cx);
  e.cx += t.length();
  setDirty(e);
}

static void newline(NanoEd& e) {
  String& l = e.ln[e.cy];
  String rest = l.substring(e.cx);
  l.remove(e.cx);
  // keep the indent of the line above
  String ind;
  for (unsigned i = 0; i < l.length() && (l[i] == ' ' || l[i] == '\t'); i++) ind += l[i];
  e.ln.insert(e.ln.begin() + e.cy + 1, ind + rest);
  e.cy++;
  e.cx = ind.length();
  e.modified = true;
  e.all = true;
}

static void backspace(NanoEd& e) {
  if (e.cx > 0) {
    String& l = e.ln[e.cy];
    int p = e.cx - 1;
    while (p > 0 && cont(l[p])) p--;
    l.remove(p, e.cx - p);
    e.cx = p;
    setDirty(e);
  } else if (e.cy > 0) {
    e.cx = e.ln[e.cy - 1].length();
    e.ln[e.cy - 1] += e.ln[e.cy];
    e.ln.erase(e.ln.begin() + e.cy);
    e.cy--;
    e.modified = true;
    e.all = true;
  }
}

static void del(NanoEd& e) {
  String& l = e.ln[e.cy];
  if (e.cx < (int)l.length()) {
    l.remove(e.cx, u8len(l[e.cx]));
    setDirty(e);
  } else if (e.cy + 1 < (int)e.ln.size()) {
    l += e.ln[e.cy + 1];
    e.ln.erase(e.ln.begin() + e.cy + 1);
    e.modified = true;
    e.all = true;
  }
}

static void cutLine(NanoEd& e) {
  if (!e.lastCut) e.cut.clear();
  e.cut.push_back(e.ln[e.cy]);
  if (e.ln.size() > 1) e.ln.erase(e.ln.begin() + e.cy);
  else e.ln[0] = String();
  if (e.cy >= (int)e.ln.size()) e.cy = e.ln.size() - 1;
  e.cx = 0;
  e.modified = true;
  e.all = true;
}

static void paste(NanoEd& e) {
  if (e.cut.empty()) { e.msg = F("Cutbuffer is empty"); return; }
  e.ln.insert(e.ln.begin() + e.cy, e.cut.begin(), e.cut.end());
  e.cy += e.cut.size();
  e.cx = 0;
  e.modified = true;
  e.all = true;
}

static void search(NanoEd& e) {
  String q = e.prompt.length() ? e.prompt : e.lastSearch;
  if (!q.length()) { e.msg = F("Cancelled"); return; }
  e.lastSearch = q;
  int n = e.ln.size();
  for (int k = 0; k <= n; k++) {
    int y = (e.cy + k) % n;
    int from = k == 0 ? e.cx + 1 : 0;
    if (k == n) from = 0;  // wrapped back to the start of this line
    int at = from <= (int)e.ln[y].length() ? e.ln[y].indexOf(q, from) : -1;
    if (at >= 0 && (k < n || at <= e.cx)) {
      if (k > 0 && y <= e.cy) e.msg = F("Search Wrapped");
      e.cy = y;
      e.cx = at;
      return;
    }
  }
  e.msg = String('"') + q + F("\" not found");
}

// keys after ESC [ (or ESC O): arrows, Home/End, PgUp/PgDn, Delete, and the size report
static void escKey(LcSession& s, NanoEd& e, char c) {
  int tr = textRows(e);
  bool keepWant = false;
  if (c == 'R') {  // ESC [ rows ; cols R
    int semi = e.escArg.indexOf(';');
    int r = e.escArg.substring(0, semi).toInt(), co = e.escArg.substring(semi + 1).toInt();
    if (r >= 5 && co >= 20 && r < 500 && co < 1000) { e.rows = r; e.cols = co; }
    e.all = true;
    return;
  }
  int a = e.escArg.toInt();
  if (c == 'A') { moveV(e, -1); keepWant = true; }
  else if (c == 'B') { moveV(e, 1); keepWant = true; }
  else if (c == 'C') {
    if (e.cx < (int)e.ln[e.cy].length()) e.cx += u8len(e.ln[e.cy][e.cx]);
    else if (e.cy + 1 < (int)e.ln.size()) { e.cy++; e.cx = 0; }
  } else if (c == 'D') {
    if (e.cx > 0) { e.cx--; while (e.cx > 0 && cont(e.ln[e.cy][e.cx])) e.cx--; }
    else if (e.cy > 0) { e.cy--; e.cx = e.ln[e.cy].length(); }
  } else if (c == 'H' || (c == '~' && (a == 1 || a == 7))) e.cx = 0;
  else if (c == 'F' || (c == '~' && (a == 4 || a == 8))) e.cx = e.ln[e.cy].length();
  else if (c == '~' && a == 3) del(e);
  else if (c == '~' && a == 5) { moveV(e, -tr); keepWant = true; }
  else if (c == '~' && a == 6) { moveV(e, tr); keepWant = true; }
  if (!keepWant) e.want = -1;
  (void)s;
}

void nanoKey(LcSession& s, uint8_t c) {
  NanoEd* ep = s.nano;
  if (!ep) return;
  NanoEd& e = *ep;
  e.need = true;
  // escape sequences
  if (e.esc == 1) {
    if (c == '[' || c == 'O') { e.esc = 2; e.escArg = String(); return; }
    e.esc = 0;  // lone ESC: ignore
  } else if (e.esc == 2) {
    if ((c >= '0' && c <= '9') || c == ';') { if (e.escArg.length() < 12) e.escArg += (char)c; return; }
    e.esc = 0;
    if (e.mode == 'H') { e.mode = 0; e.all = true; return; }
    if (e.mode == 0) escKey(s, e, c);
    else if (c == 'R') escKey(s, e, c);
    return;
  }
  if (c == 0x1b) { e.esc = 1; return; }
  // CR LF / CR NUL count once
  if (e.lastCR && (c == '\n' || c == 0)) { e.lastCR = false; return; }
  e.lastCR = c == '\r';
  if (c == '\n') c = '\r';

  if (e.mode == 'H') { e.mode = 0; e.all = true; return; }
  if (e.mode == 'Q') {
    if (c == 'y' || c == 'Y') {
      e.mode = 0;
      if (nanoSave(s, e)) { nanoClose(s); return; }
    } else if (c == 'n' || c == 'N') { nanoClose(s); return; }
    else if (c == 0x03) { e.mode = 0; e.msg = F("Cancelled"); }
    return;
  }
  if (e.mode == 'W' || e.mode == 'N') {
    if (c == '\r') {
      char m = e.mode;
      e.mode = 0;
      if (m == 'W') search(e);
      else if (e.prompt.length()) {
        String p = fsResolve(s.ctx.cwd, homeOf(s.ctx.user), e.prompt);
        String old = e.path;
        e.path = p;
        if (!nanoSave(s, e)) e.path = old;
      } else e.msg = F("Cancelled");
      e.prompt = String();
    } else if (c == 0x03 || c == 0x07) { e.mode = 0; e.prompt = String(); e.msg = F("Cancelled"); }
    else if (c == 0x08 || c == 0x7f) {
      int p = e.prompt.length();
      if (p) { p--; while (p > 0 && cont(e.prompt[p])) p--; e.prompt.remove(p); }
    } else if (c >= 0x20 && e.prompt.length() < 120) e.prompt += (char)c;
    return;
  }

  e.msg = String();
  bool wasCut = false;
  switch (c) {
    case 0x13: case 0x0f:  // ^S ^O
      if (c == 0x0f) { e.mode = 'N'; e.prompt = e.path; }
      else nanoSave(s, e);
      break;
    case 0x18:  // ^X
      if (!e.modified) { nanoClose(s); return; }
      e.mode = 'Q';
      break;
    case 0x0b: cutLine(e); wasCut = true; break;   // ^K
    case 0x15: paste(e); break;                   // ^U
    case 0x17: e.mode = 'W'; e.prompt = String(); break;  // ^W
    case 0x07: e.mode = 'H'; e.all = true; break;  // ^G
    case 0x0c: e.all = true; s.term.print(F("\x1b[999;999H\x1b[6n")); break;  // ^L
    case 0x03:  // ^C
      e.msg = String(F("line ")) + (e.cy + 1) + '/' + e.ln.size() + F(", col ") + (colOf(e.ln[e.cy], e.cx) + 1);
      break;
    case 0x01: e.cx = 0; e.want = -1; break;                       // ^A
    case 0x05: e.cx = e.ln[e.cy].length(); e.want = -1; break;     // ^E
    case 0x19: moveV(e, -textRows(e)); break;                      // ^Y
    case 0x16: moveV(e, textRows(e)); break;                       // ^V
    case 0x04: del(e); e.want = -1; break;                         // ^D
    case '\r': newline(e); e.want = -1; break;
    case 0x08: case 0x7f: backspace(e); e.want = -1; break;
    case '\t': insertText(e, String('\t')); e.want = -1; break;
    default:
      if (c >= 0x20) {
        // collect a whole UTF-8 character before inserting it
        static String pend;
        if (c >= 0x80) {
          if (!cont(c)) pend = String();
          pend += (char)c;
          if ((int)pend.length() < u8len(pend[0])) return;
          insertText(e, pend);
          pend = String();
        } else insertText(e, String((char)c));
        e.want = -1;
      }
  }
  e.lastCut = wasCut;
}
#endif
