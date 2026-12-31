// liftcate - a tiny Linux-like system for ESP8266
// lc_vnc.cpp : a small graphical desktop served over VNC (RFB 3.3/3.7/3.8), port 5900
//
// The ESP8266 has no room for a framebuffer (480x320 would need 150 KB), so the
// desktop is a scene - background, icons, windows, taskbar - that is rendered one
// row at a time while it is sent. Each row goes out as its own rectangle, either
// raw or RRE (runs of one colour), whichever is smaller. Only changed areas are
// sent again. One viewer at a time.
#include "lc_config.h"
#if LC_WITH_VNC
#include "lc_wifi.h"
#include <LittleFS.h>
#include <time.h>
#include <new>
#if defined(LC_ESP32)
#include <lwip/sockets.h>
#endif
#include "lc_crypto.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_shell.h"
#include "lc_cmds.h"
#include "lc_font.h"

static const int SW = 480, SH = 320;          // screen size
static const int TB = 22;                     // taskbar height
static const int TITLE = 17;                  // window title bar height
static const int TCOLS = 54, TROWS = 16;      // terminal window size in characters
static const int LINES = 14, LCOLS = 44;      // text windows (monitor, files, about)

// ---------------------------------------------------------------- palette
enum : uint8_t {
  C_DESK, C_DESK2, C_BAR, C_BARTXT, C_BTN, C_BTNON, C_WIN, C_BORDER, C_TITLE, C_TITLEOFF, C_TITLETXT,
  C_CLOSE, C_TEXT, C_DIM, C_TERMBG, C_ICONTXT, C_BARBG, C_BARFG, C_BARWARN, C_LINK, C_SEL,
  C_ANSI,  // 16 terminal colours follow
  C_COUNT = C_ANSI + 16
};
static const uint32_t PAL[C_COUNT] PROGMEM = {
  0x1d4e89, 0x2a6aa8, 0x161b22, 0xe6edf3, 0x2d333b, 0x3d6ea8, 0xf6f8fa, 0x57606a, 0x2f6fb0, 0x8c959f, 0xffffff,
  0xd1453b, 0x1f2328, 0x656d76, 0x0d1117, 0xffffff, 0xd0d7de, 0x2da44e, 0xd29922, 0x0969da, 0xddf4ff,
  // ANSI: black red green yellow blue magenta cyan white, then bright
  0x1e1e1e, 0xd2524c, 0x5fb35a, 0xd7ba52, 0x4f8ff0, 0xbd6fd6, 0x4fb7c4, 0xc9d1d9,
  0x6e7681, 0xff7b72, 0x7ee787, 0xf2cc60, 0x79c0ff, 0xd2a8ff, 0x76e3ea, 0xffffff,
};

// ---------------------------------------------------------------- windows
enum : uint8_t { W_TERM, W_MON, W_FILES, W_ABOUT, W_COUNT };
struct Win {
  int16_t x, y, w, h;
  bool open;
};
static Win wins[W_COUNT];
static uint8_t zorder[W_COUNT];  // zorder[W_COUNT-1] is on top
static const char* const WIN_TITLE[W_COUNT] = {"Terminal", "System Monitor", "Files", "About liftcate"};
static const uint8_t ICON_COL[W_COUNT] = {C_TERMBG, C_BARFG, C_BARWARN, C_TITLE};
static const char ICON_GLYPH[W_COUNT] = {'>', '%', '/', '?'};

struct Line {
  String text;
  int8_t bar = -1;  // 0..100 draws a bar after the text
  uint8_t color = C_TEXT;
};
static Line* lines[W_COUNT];  // text windows only, allocated while a viewer is connected

// terminal emulator
struct Term {
  char ch[TROWS][TCOLS];
  uint8_t fg[TROWS][TCOLS];
  int cx = 0, cy = 0;
  uint8_t cur = 7;
  uint8_t esc = 0;  // 0 none, 1 got ESC, 2 in CSI
  String par;
  int sess = -1;
  uint32_t token = 0;
};
static Term* T;

// files window state
static String filesDir = "/";
static String filesNames[LINES];
static bool filesIsDir[LINES];

// ---------------------------------------------------------------- connection
struct Px {
  uint8_t bpp = 8;  // 8, 16 or 32 bits per pixel
  bool big = false;
  uint16_t rmax = 7, gmax = 7, bmax = 3;
  uint8_t rsh = 0, gsh = 3, bsh = 6;
};
struct Vnc {
  WiFiClient c;
  uint8_t state = 0;  // 0 version, 1 sec type, 2 auth, 3 client init, 4 normal
  uint8_t minor = 8;
  uint8_t chal[16];
  std::vector<uint8_t> rx;
  Px px;
  uint8_t pix[C_COUNT][4];  // palette converted to the viewer's pixel format
  uint8_t* out = nullptr;   // one encoded row (RRE), or the next piece of a raw row
  uint16_t outLen = 0, outPos = 0;  // part of `out` still waiting for room in the TCP buffer
  bool rawPending = false;  // a raw row is being streamed from `row`, rawX is the next pixel
  int16_t rawX = 0;
  uint32_t skip = 0;        // bytes of an over-long clipboard message still to drop
  bool rre = false;
  // update requests and the update being sent
  bool want = false;
  int16_t dx0 = 0, dy0 = 0, dx1 = 0, dy1 = 0;  // dirty area (x1/y1 exclusive), empty when x0 >= x1
  int16_t sx0, sx1, sy, sy1;                   // rows being sent
  bool sending = false;
  // input
  uint8_t buttons = 0;
  int8_t drag = -1;
  int16_t dragDx = 0, dragDy = 0;
  bool ctrl = false;
  uint32_t lastMon = 0, lastClock = 0, last = 0;
};
static Vnc* V;
static const int OUTCAP = 512;   // bytes; raw rows are streamed through it in pieces
static const int RXCAP = 600;
static const uint32_t VNC_MIN_HEAP = 15000, VNC_LOW_HEAP = 6000;
static WiFiServer server(5900);

static void markDirty(int x, int y, int w, int h) {
  if (!V) return;
  int x1 = x + w, y1 = y + h;
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x1 > SW) x1 = SW;
  if (y1 > SH) y1 = SH;
  if (x >= x1 || y >= y1) return;
  if (V->dx0 >= V->dx1) { V->dx0 = x; V->dy0 = y; V->dx1 = x1; V->dy1 = y1; return; }
  V->dx0 = min<int>(V->dx0, x);
  V->dy0 = min<int>(V->dy0, y);
  V->dx1 = max<int>(V->dx1, x1);
  V->dy1 = max<int>(V->dy1, y1);
}
static void markWin(int k) { markDirty(wins[k].x, wins[k].y, wins[k].w, wins[k].h); }
static void markAll() { markDirty(0, 0, SW, SH); }

static void buildPixels() {
  for (int i = 0; i < C_COUNT; i++) {
    uint32_t rgb = pgm_read_dword(&PAL[i]);
    uint32_t r = (rgb >> 16) & 255, g = (rgb >> 8) & 255, b = rgb & 255;
    uint32_t v = ((r * V->px.rmax + 127) / 255) << V->px.rsh | ((g * V->px.gmax + 127) / 255) << V->px.gsh |
                 ((b * V->px.bmax + 127) / 255) << V->px.bsh;
    int n = V->px.bpp / 8;
    for (int k = 0; k < n; k++) V->pix[i][k] = V->px.big ? (v >> (8 * (n - 1 - k))) & 255 : (v >> (8 * k)) & 255;
  }
}

// ---------------------------------------------------------------- text content
static void setLine(int w, int i, const String& t, int8_t bar = -1, uint8_t col = C_TEXT) {
  if (!lines[w] || i >= LINES) return;
  lines[w][i].text = t.substring(0, LCOLS);
  lines[w][i].bar = bar;
  lines[w][i].color = col;
}
static void clearLines(int w) { for (int i = 0; i < LINES; i++) setLine(w, i, ""); }

static void fillMonitor() {
  clearLines(W_MON);
  uint32_t freeH = ESP.getFreeHeap();
  FSInfo fi;
  fsInfo(fi);
  const uint32_t total = lcRamTotal();
  int memPct = 100 - (int)((uint64_t)freeH * 100 / total);
  int diskPct = fi.totalBytes ? (int)(fi.usedBytes * 100 / fi.totalBytes) : 0;
  setLine(W_MON, 0, String(F("Host     ")) + shellHostname());
  setLine(W_MON, 1, String(F("Uptime   ")) + uptimeString());
  setLine(W_MON, 2, String(F("Load     ")) + String(loadAvg[0], 2) + ' ' + String(loadAvg[1], 2) + ' ' + String(loadAvg[2], 2));
  setLine(W_MON, 3, String(F("Memory   ")) + (total - freeH) / 1024 + F("K used"), memPct, memPct > 75 ? C_BARWARN : C_TEXT);
  setLine(W_MON, 4, String(F("         largest free block ")) + ESP.getMaxFreeBlockSize() / 1024 + 'K', -1, C_DIM);
  setLine(W_MON, 5, String(F("Disk     ")) + (uint32_t)(fi.usedBytes / 1024) + '/' + (uint32_t)(fi.totalBytes / 1024) + 'K', diskPct);
  int rssi = WiFi.RSSI();
  int sig = WiFi.status() == WL_CONNECTED ? constrain(2 * (rssi + 100), 0, 100) : 0;
  setLine(W_MON, 6, String(F("WiFi     ")) + (WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(F("(not connected)"))), sig);
  setLine(W_MON, 7, String(F("IP       ")) + WiFi.localIP().toString());
  setLine(W_MON, 9, F("PID  %CPU  COMMAND"), -1, C_DIM);
  int row = 10;
  for (int i = 0; i < LC_MAX_PROCS && row < LINES; i++) {
    Proc& p = procs[i];
    if (!p.pid) continue;
    char b[16];
    snprintf(b, sizeof(b), "%4d  %3u  ", p.pid, p.pct);
    setLine(W_MON, row++, String(b) + p.cmd);
  }
}

static void fillFiles() {
  clearLines(W_FILES);
  setLine(W_FILES, 0, filesDir, -1, C_DIM);
  int n = 0;
  if (filesDir != "/") { filesNames[n] = ".."; filesIsDir[n] = true; setLine(W_FILES, 1 + n, "../", -1, C_LINK); n++; }
  LcDir d = fsOpenDir(filesDir);
  int more = 0;
  while (d.next()) {
    if (n >= LINES - 1) { more++; continue; }
    filesNames[n] = d.fileName();
    filesIsDir[n] = d.isDirectory();
    String t = d.fileName();
    if (d.isDirectory()) setLine(W_FILES, 1 + n, t + '/', -1, C_LINK);
    else {
      String sz = String((uint32_t)d.fileSize());
      while (t.length() + sz.length() < (unsigned)LCOLS - 2) t += ' ';
      setLine(W_FILES, 1 + n, t + sz);
    }
    n++;
  }
  for (int i = n; i < LINES - 1; i++) filesNames[i] = "";
  if (more) setLine(W_FILES, LINES - 1, String(F("... ")) + more + F(" more"), -1, C_DIM);
}

static void fillAbout() {
  clearLines(W_ABOUT);
  setLine(W_ABOUT, 0, F(LC_NAME " " LC_VERSION " \"" LC_CODENAME "\""), -1, C_TITLE);
  setLine(W_ABOUT, 1, F("a tiny Linux-like system for " LC_CHIP));
  setLine(W_ABOUT, 3, String(F("Chip     " LC_CHIP " @ ")) + ESP.getCpuFreqMHz() + F(" MHz, id ") + String(ESP.getChipId(), HEX));
  setLine(W_ABOUT, 4, String(F("Flash    ")) + (ESP.getFlashChipSize() >> 20) + F(" MB"));
  setLine(W_ABOUT, 5, String(F("Core     ")) + ESP.getCoreVersion());
  setLine(W_ABOUT, 7, F("Click an icon to open it."), -1, C_DIM);
  setLine(W_ABOUT, 8, F("Drag windows by their title bar."), -1, C_DIM);
  setLine(W_ABOUT, 9, F("Paste text into the terminal from your PC."), -1, C_DIM);
  setLine(W_ABOUT, 11, F("github.com/RSMN574/liftcate"), -1, C_LINK);
}

static void fillWindow(int k) {
  if (k == W_MON) fillMonitor();
  else if (k == W_FILES) fillFiles();
  else if (k == W_ABOUT) fillAbout();
  markWin(k);
}

// ---------------------------------------------------------------- terminal
static void termClear() {
  memset(T->ch, ' ', sizeof(T->ch));
  memset(T->fg, 7, sizeof(T->fg));
  T->cx = T->cy = 0;
}
static void termScroll() {
  memmove(T->ch[0], T->ch[1], (TROWS - 1) * TCOLS);
  memmove(T->fg[0], T->fg[1], (TROWS - 1) * TCOLS);
  memset(T->ch[TROWS - 1], ' ', TCOLS);
  memset(T->fg[TROWS - 1], 7, TCOLS);
}
static void termNewline() {
  if (++T->cy >= TROWS) { T->cy = TROWS - 1; termScroll(); }
}
static void termCsi(char f) {
  int p[4] = {0, 0, 0, 0}, np = 0;
  for (unsigned i = 0; i < T->par.length() && np < 4; i++) {
    char c = T->par[i];
    if (isdigit(c)) p[np] = p[np] * 10 + (c - '0');
    else if (c == ';') np++;
  }
  np++;
  switch (f) {
    case 'm':
      for (int i = 0; i < np; i++) {
        int v = p[i];
        if (v == 0) T->cur = 7;
        else if (v == 1 && T->cur < 8) T->cur += 8;
        else if (v >= 30 && v <= 37) T->cur = (T->cur >= 8 ? 8 : 0) + v - 30;
        else if (v >= 90 && v <= 97) T->cur = 8 + v - 90;
        else if (v == 39) T->cur = 7;
      }
      break;
    case 'J':
      if (p[0] == 2 || p[0] == 3) termClear();
      else if (p[0] == 0) {
        for (int x = T->cx; x < TCOLS; x++) T->ch[T->cy][x] = ' ';
        for (int y = T->cy + 1; y < TROWS; y++) memset(T->ch[y], ' ', TCOLS);
      }
      break;
    case 'K':
      for (int x = p[0] == 1 ? 0 : T->cx; x < (p[0] == 0 ? TCOLS : (p[0] == 1 ? T->cx + 1 : TCOLS)); x++) T->ch[T->cy][x] = ' ';
      break;
    case 'H': case 'f':
      T->cy = constrain((p[0] ? p[0] : 1) - 1, 0, TROWS - 1);
      T->cx = constrain((np > 1 && p[1] ? p[1] : 1) - 1, 0, TCOLS - 1);
      break;
    case 'A': T->cy = max(0, T->cy - (p[0] ? p[0] : 1)); break;
    case 'B': T->cy = min(TROWS - 1, T->cy + (p[0] ? p[0] : 1)); break;
    case 'C': T->cx = min(TCOLS - 1, T->cx + (p[0] ? p[0] : 1)); break;
    case 'D': T->cx = max(0, T->cx - (p[0] ? p[0] : 1)); break;
  }
}
static void termPut(uint8_t c) {
  if (T->esc == 1) { T->esc = c == '[' ? 2 : 0; T->par = ""; return; }
  if (T->esc == 2) {
    if ((c >= '0' && c <= '9') || c == ';' || c == '?') { if (T->par.length() < 16) T->par += (char)c; return; }
    T->esc = 0;
    termCsi(c);
    return;
  }
  switch (c) {
    case 27: T->esc = 1; return;
    case '\r': T->cx = 0; return;
    case '\n': termNewline(); return;
    case '\b': if (T->cx > 0) T->cx--; return;
    case '\t': T->cx = min(TCOLS - 1, (T->cx + 8) & ~7); return;
    case 7: return;
  }
  if (c < 32) return;
  if (c >= 0x80) {  // UTF-8: one '?' per character, skip continuation bytes
    if ((c & 0xC0) == 0x80) return;
    c = '?';
  }
  if (T->cx >= TCOLS) { T->cx = 0; termNewline(); }
  T->ch[T->cy][T->cx] = c;
  T->fg[T->cy][T->cx] = T->cur;
  T->cx++;
}
static WebPipe* termPipe() { return T && T->sess >= 0 ? shellWebPipe(T->sess, T->token) : nullptr; }
static void termStart() {
  if (termPipe()) return;
  termClear();
  String user = F("root");
  String conf = fsReadFile("/etc/vnc.conf");
  int at = conf.indexOf(F("user="));
  if (at >= 0) {
    int e = conf.indexOf('\n', at);
    user = conf.substring(at + 5, e < 0 ? conf.length() : e);
    user.trim();
  }
  T->sess = shellAttachWeb(user, "vnc/");
  if (T->sess < 0) {
    const char* m = "no free terminal (close a telnet/ssh session)";
    while (*m) termPut(*m++);
    return;
  }
  T->token = sessions[T->sess].pipe->token;
}
static void termSend(const String& s) {
  WebPipe* p = termPipe();
  if (p) p->in += s;
  else if (wins[W_TERM].open) { termStart(); markWin(W_TERM); }
}

// ---------------------------------------------------------------- rendering
static uint8_t* row;  // SW colour indexes

static inline void hline(int x0, int x1, uint8_t c) {
  if (x0 < 0) x0 = 0;
  if (x1 > SW) x1 = SW;
  for (int x = x0; x < x1; x++) row[x] = c;
}
// one row (gy) of the glyph for character ch at (x, top)
static inline void glyph(int x, int top, int gy, char ch, uint8_t col, int clipL = 0, int clipR = SW) {
  int gr = gy - top;
  if (gr < 0 || gr >= FONT_H) return;
  if (ch < 32 || ch > 126) ch = '?';
  uint8_t bits = pgm_read_byte(&FONT7x12[(ch - 32) * FONT_H + gr]);
  for (int i = 0; bits && i < FONT_W; i++, bits <<= 1)
    if ((bits & 0x80) && x + i >= clipL && x + i < clipR) row[x + i] = col;
}
static void text(int x, int top, int gy, const char* s, uint8_t col, int clipR = SW) {
  if (gy < top || gy >= top + FONT_H) return;
  for (; *s && x < clipR; s++, x += FONT_W) glyph(x, top, gy, *s, col, 0, clipR);
}

static void drawIcons(int y) {
  for (int k = 0; k < W_COUNT; k++) {
    int ix = 18, iy = 14 + k * 70;
    if (y >= iy && y < iy + 36) {  // rounded square
      int dy = y - iy, inset = (dy == 0 || dy == 35) ? 3 : (dy == 1 || dy == 34) ? 1 : 0;
      hline(ix + inset, ix + 36 - inset, ICON_COL[k]);
      glyph(ix + 15, iy + 12, y, ICON_GLYPH[k], C_ICONTXT);
      glyph(ix + 14, iy + 12, y, ICON_GLYPH[k], C_ICONTXT);  // bold
    }
    String lab = WIN_TITLE[k];
    if (k == W_MON) lab = F("Monitor");
    if (k == W_ABOUT) lab = F("About");
    text(ix + 18 - lab.length() * FONT_W / 2, iy + 40, y, lab.c_str(), C_ICONTXT);
  }
}

static void drawWin(int k, int y, bool top) {
  Win& w = wins[k];
  int yy = y - w.y, x0 = w.x, x1 = w.x + w.w;
  if (yy == 0 || yy == w.h - 1) { hline(x0, x1, C_BORDER); return; }
  hline(x0, x0 + 1, C_BORDER);
  hline(x1 - 1, x1, C_BORDER);
  if (yy < TITLE) {
    hline(x0 + 1, x1 - 1, top ? C_TITLE : C_TITLEOFF);
    text(x0 + 6, w.y + 3, y, WIN_TITLE[k], C_TITLETXT, x1 - 22);
    if (yy >= 3 && yy < 14) {  // close button
      hline(x1 - 17, x1 - 5, C_CLOSE);
      glyph(x1 - 14, w.y + 1, y, 'x', C_TITLETXT);
    }
    return;
  }
  int cy = yy - TITLE;  // client row
  if (k == W_TERM) {
    hline(x0 + 1, x1 - 1, C_TERMBG);
    int r = (cy - 3) / FONT_H, gy = (cy - 3) % FONT_H;
    if (cy < 3 || r >= TROWS || !T) return;
    int tx = x0 + 5;
    for (int c = 0; c < TCOLS; c++) {
      if (T->ch[r][c] != ' ') glyph(tx + c * FONT_W, 0, gy, T->ch[r][c], C_ANSI + T->fg[r][c]);
    }
    if (r == T->cy && gy >= FONT_H - 2 && top) hline(tx + T->cx * FONT_W, tx + T->cx * FONT_W + FONT_W, C_ANSI + 7);
    return;
  }
  hline(x0 + 1, x1 - 1, C_WIN);
  if (!lines[k]) return;
  int r = (cy - 4) / (FONT_H + 2), gy = (cy - 4) % (FONT_H + 2);
  if (cy < 4 || r >= LINES || gy >= FONT_H) return;
  Line& L = lines[k][r];
  int tx = x0 + 8;
  text(tx, 0, gy, L.text.c_str(), L.color, x1 - 4);
  if (L.bar >= 0 && gy >= 2 && gy < FONT_H - 1) {
    int bx = x1 - 128, bw = 116, fill = bw * L.bar / 100;
    hline(bx, bx + bw, C_BARBG);
    hline(bx, bx + fill, L.bar > 80 ? C_BARWARN : C_BARFG);
  }
}

static void drawTaskbar(int y) {
  int yy = y - (SH - TB);
  hline(0, SW, C_BAR);
  if (yy < 3 || yy >= TB - 3) return;
  // start button
  hline(4, 76, C_BTNON);
  text(12, SH - TB + 5, y, "liftcate", C_BARTXT);
  int bx = 84;
  for (int k = 0; k < W_COUNT; k++) {
    if (!wins[k].open) continue;
    bool top = zorder[W_COUNT - 1] == k;
    hline(bx, bx + 80, top ? C_BTNON : C_BTN);
    text(bx + 5, SH - TB + 5, y, WIN_TITLE[k], C_BARTXT, bx + 77);
    bx += 84;
  }
  char clk[6] = "--:--";
  time_t now = time(nullptr);
  if (now > 1600000000) {
    struct tm* t = localtime(&now);
    snprintf(clk, sizeof(clk), "%02d:%02d", t->tm_hour, t->tm_min);
  }
  text(SW - 44, SH - TB + 5, y, clk, C_BARTXT);
}

static void renderRow(int y) {
  if (y >= SH - TB) { drawTaskbar(y); return; }
  // desktop: soft vertical gradient in two tones with a dither line
  hline(0, SW, (y > SH / 2 && (y & 1)) || y > SH * 3 / 4 ? C_DESK2 : C_DESK);
  drawIcons(y);
  for (int i = 0; i < W_COUNT; i++) {
    int k = zorder[i];
    Win& w = wins[k];
    if (w.open && y >= w.y && y < w.y + w.h) drawWin(k, y, i == W_COUNT - 1);
  }
}

// ---------------------------------------------------------------- window management
static int topWin() {
  for (int i = W_COUNT - 1; i >= 0; i--) if (wins[zorder[i]].open) return zorder[i];
  return -1;
}
static void winRaise(int k) {
  int i = 0;
  while (zorder[i] != k) i++;
  for (; i < W_COUNT - 1; i++) zorder[i] = zorder[i + 1];
  zorder[W_COUNT - 1] = k;
  markWin(k);
  markDirty(0, SH - TB, SW, TB);
}
static void openWin(int k) {
  bool was = wins[k].open;
  int prev = topWin();
  wins[k].open = true;
  if (k == W_TERM) { if (!termPipe()) termStart(); }
  else fillWindow(k);
  winRaise(k);
  if (prev >= 0 && prev != k) markWin(prev);
  if (!was) markDirty(0, SH - TB, SW, TB);
}
static void closeWin(int k) {
  wins[k].open = false;
  markWin(k);
  markDirty(0, SH - TB, SW, TB);
  int t = topWin();
  if (t >= 0) markWin(t);
}
static int winAt(int x, int y) {
  for (int i = W_COUNT - 1; i >= 0; i--) {
    Win& w = wins[zorder[i]];
    if (w.open && x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h) return zorder[i];
  }
  return -1;
}

static void click(int x, int y) {
  if (y >= SH - TB) {
    if (x < 80) { openWin(W_ABOUT); return; }
    int bx = 84;
    for (int k = 0; k < W_COUNT; k++) {
      if (!wins[k].open) continue;
      if (x >= bx && x < bx + 80) { winRaise(k); return; }
      bx += 84;
    }
    return;
  }
  int k = winAt(x, y);
  if (k >= 0) {
    Win& w = wins[k];
    if (topWin() != k) { int prev = topWin(); winRaise(k); if (prev >= 0) markWin(prev); }
    if (y - w.y < TITLE) {
      if (x >= w.x + w.w - 17 && x < w.x + w.w - 5) { closeWin(k); return; }
      V->drag = k;
      V->dragDx = x - w.x;
      V->dragDy = y - w.y;
      return;
    }
    if (k == W_FILES) {
      int r = (y - w.y - TITLE - 4) / (FONT_H + 2) - 1;
      if (r >= 0 && r < LINES - 1 && filesNames[r].length() && filesIsDir[r]) {
        if (filesNames[r] == "..") {
          int sl = filesDir.lastIndexOf('/');
          filesDir = sl <= 0 ? String("/") : filesDir.substring(0, sl);
        } else filesDir = (filesDir == "/" ? String("") : filesDir) + "/" + filesNames[r];
        fillWindow(W_FILES);
      }
    }
    return;
  }
  for (int i = 0; i < W_COUNT; i++) {
    int iy = 14 + i * 70;
    if (x >= 10 && x < 64 && y >= iy && y < iy + 56) { openWin(i); return; }
  }
}

static void moveDrag(int x, int y) {
  Win& w = wins[V->drag];
  int nx = constrain(x - V->dragDx, -w.w + 60, SW - 60), ny = constrain(y - V->dragDy, 0, SH - TB - TITLE);
  if (nx == w.x && ny == w.y) return;
  markWin(V->drag);
  w.x = nx;
  w.y = ny;
  markWin(V->drag);
}

// ---------------------------------------------------------------- protocol helpers
static void put16(uint8_t* b, uint16_t v) { b[0] = v >> 8; b[1] = v; }
static void put32(uint8_t* b, uint32_t v) { b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v; }
static uint16_t get16(const uint8_t* b) { return (b[0] << 8) | b[1]; }
static uint32_t get32(const uint8_t* b) { return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | (b[2] << 8) | b[3]; }

static String vncPassword() {
  String conf = fsReadFile("/etc/vnc.conf");
  int at = conf.indexOf(F("password="));
  if (at < 0) return F("liftcate");
  int e = conf.indexOf('\n', at);
  String p = conf.substring(at + 9, e < 0 ? conf.length() : e);
  p.trim();
  return p;
}

// VNC authentication: DES-encrypt the challenge with the password, key bits mirrored
static void vncDes(const String& pw, const uint8_t* in, uint8_t* out) {
  uint8_t key[8] = {0};
  for (int i = 0; i < 8 && i < (int)pw.length(); i++) {
    uint8_t c = pw[i], r = 0;
    for (int b = 0; b < 8; b++) if (c & (1 << b)) r |= 0x80 >> b;
    key[i] = r;
  }
  memcpy(out, in, 16);
  lcDesBlock(key, out);
  lcDesBlock(key, out + 8);
}

static void vncFree() {
  if (V) { free(V->out); delete V; V = nullptr; }
  free(row);
  row = nullptr;
  for (int k = 0; k < W_COUNT; k++) { delete[] lines[k]; lines[k] = nullptr; }
}
// everything a viewer needs, or nothing: leaves enough heap for WiFi and the other services
static bool vncAlloc() {
  if (ESP.getFreeHeap() < VNC_MIN_HEAP + (T ? 0 : sizeof(Term)) || ESP.getMaxFreeBlockSize() < 2500) return false;
  V = new (std::nothrow) Vnc();
  if (!V) return false;
  V->out = (uint8_t*)malloc(OUTCAP);
  row = (uint8_t*)malloc(SW);
  bool ok = V->out && row;
  for (int k = W_MON; k < W_COUNT && ok; k++) ok = (lines[k] = new (std::nothrow) Line[LINES]) != nullptr;
  if (ok && !T) { T = new (std::nothrow) Term(); if (T) termClear(); else ok = false; }
  if (ok) { V->rx.reserve(RXCAP); ok = V->rx.capacity() >= (size_t)RXCAP; }
  if (!ok) vncFree();
  return ok;
}

static void closeVnc(const __FlashStringHelper* why) {
  if (!V) return;
  klog(String(F("vncd: viewer disconnected (")) + why + ")");
  V->c.stop();
  vncFree();
  // the terminal session keeps running for a minute, so a reconnect finds it again
}

static void sendFail(const char* why) {
  uint8_t b[4];
  put32(b, 1);
  V->c.write(b, 4);
  if (V->minor >= 8) {
    put32(b, strlen(why));
    V->c.write(b, 4);
    V->c.write((const uint8_t*)why, strlen(why));
  }
}

static void serverInit() {
  uint8_t b[24];
  put16(b, SW);
  put16(b + 2, SH);
  b[4] = 8; b[5] = 8; b[6] = 0; b[7] = 1;  // 8 bpp, depth 8, little endian, true colour
  put16(b + 8, 7); put16(b + 10, 7); put16(b + 12, 3);
  b[14] = 0; b[15] = 3; b[16] = 6; b[17] = b[18] = b[19] = 0;
  String name = String(F("liftcate on ")) + shellHostname();
  put32(b + 20, name.length());
  V->c.write(b, 24);
  V->c.write((const uint8_t*)name.c_str(), name.length());
  V->px = Px();
  buildPixels();
}

// hands the TCP stack as much as it takes right now, without waiting; 0 = no room (or closed)
static size_t sendSome(const uint8_t* b, size_t n) {
#if defined(LC_ESP32)
  // WiFiClient has no availableForWrite() on the ESP32 (Print's version always says 0)
  // and its write() waits for room, so ask the socket itself
  int fd = V->c.fd();
  if (fd < 0) return 0;
  int w = ::send(fd, b, n, MSG_DONTWAIT);
  if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK) V->c.stop();  // vncTick() cleans up
  return w > 0 ? w : 0;
#else
  size_t room = V->c.availableForWrite();
  return room ? V->c.write(b, min<size_t>(room, n)) : 0;
#endif
}

// writes what fits of the pending row; true when it is all out
static bool flushOut() {
  for (;;) {
    while (V->outPos < V->outLen) {
      size_t w = sendSome(V->out + V->outPos, V->outLen - V->outPos);
      if (!w) return false;
      V->outPos += w;
    }
    if (!V->rawPending) return true;
    // next piece of the raw row
    const int bpp = V->px.bpp / 8;
    uint8_t* p = V->out;
    while (V->rawX < V->sx1 && p + bpp <= V->out + OUTCAP) { memcpy(p, V->pix[row[V->rawX]], bpp); p += bpp; V->rawX++; }
    V->outLen = p - V->out;
    V->outPos = 0;
    if (V->rawX >= V->sx1) V->rawPending = false;
  }
}

// sends rows of the current update while the socket has room (lwIP's send
// buffer is about 1 KB here, smaller than one 32-bit row, so rows go out in parts)
static void pump() {
  if (!V->sending) return;
  const int bpp = V->px.bpp / 8;
  const int w = V->sx1 - V->sx0;
  uint8_t* out = V->out;
  for (int budget = 40; V->sy < V->sy1 && budget; budget--) {
    if (!flushOut()) return;  // wait for the network
    renderRow(V->sy);
    // runs of one colour in this row
    int runs = 1;
    for (int x = V->sx0 + 1; x < V->sx1; x++) if (row[x] != row[x - 1]) runs++;
    uint8_t bg = row[V->sx0];
    int sub = 0;
    if (V->rre) {
      for (int x = V->sx0; x < V->sx1;) {
        int e = x;
        while (e < V->sx1 && row[e] == row[x]) e++;
        if (row[x] != bg) sub++;
        x = e;
      }
    }
    size_t rawLen = w * bpp, rreLen = 4 + bpp + sub * (bpp + 8);
    bool useRre = V->rre && rreLen < rawLen && 12 + rreLen <= (size_t)OUTCAP;
    uint8_t* p = out;
    put16(p, V->sx0); put16(p + 2, V->sy); put16(p + 4, w); put16(p + 6, 1);
    put32(p + 8, useRre ? 2 : 0);
    p += 12;
    if (useRre) {
      put32(p, sub); p += 4;
      memcpy(p, V->pix[bg], bpp); p += bpp;
      for (int x = V->sx0; x < V->sx1;) {
        int e = x;
        while (e < V->sx1 && row[e] == row[x]) e++;
        if (row[x] != bg) {
          memcpy(p, V->pix[row[x]], bpp);
          put16(p + bpp, x - V->sx0); put16(p + bpp + 2, 0); put16(p + bpp + 4, e - x); put16(p + bpp + 6, 1);
          p += bpp + 8;
        }
        x = e;
      }
    } else {
      V->rawX = V->sx0;  // pixels follow from flushOut()
      V->rawPending = true;
    }
    V->outLen = p - out;
    V->outPos = 0;
    V->sy++;
  }
  if (V->sy >= V->sy1 && flushOut()) V->sending = false;
}

static void startUpdate() {
  if (V->sending || !V->want || V->dx0 >= V->dx1) return;
  V->want = false;
  V->sx0 = V->dx0; V->sx1 = V->dx1; V->sy = V->dy0; V->sy1 = V->dy1;
  V->dx0 = V->dx1 = 0;
  uint8_t h[4] = {0, 0};
  put16(h + 2, V->sy1 - V->sy);
  V->c.write(h, 4);
  V->sending = true;
}

static String keyString(uint32_t ks) {
  switch (ks) {
    case 0xff0d: case 0xff8d: return "\r";
    case 0xff08: return "\x7f";
    case 0xff09: return "\t";
    case 0xff1b: return "\x1b";
    case 0xff51: return "\x1b[D";
    case 0xff52: return "\x1b[A";
    case 0xff53: return "\x1b[C";
    case 0xff54: return "\x1b[B";
    case 0xff50: return "\x1b[H";
    case 0xff57: return "\x1b[F";
    case 0xffff: return "\x1b[3~";
  }
  if (ks >= 0x20 && ks < 0x7f) {
    char c = ks;
    if (V->ctrl) c = (c >= 'a' && c <= 'z') ? c - 96 : (c >= '@' && c <= '_') ? c - 64 : c;
    return String(c);
  }
  return "";
}

// returns the number of bytes used, 0 if the message is not complete yet, -1 on error
static int handleMsg(const uint8_t* b, size_t n) {
  switch (b[0]) {
    case 0:  // SetPixelFormat
      if (n < 20) return 0;
      if (!b[7] || (b[4] != 8 && b[4] != 16 && b[4] != 32)) return -1;  // colour maps are not supported
      V->px.bpp = b[4]; V->px.big = b[6];
      V->px.rmax = get16(b + 8); V->px.gmax = get16(b + 10); V->px.bmax = get16(b + 12);
      V->px.rsh = b[14]; V->px.gsh = b[15]; V->px.bsh = b[16];
      buildPixels();
      markAll();
      return 20;
    case 2: {  // SetEncodings
      if (n < 4) return 0;
      size_t len = 4 + 4 * get16(b + 2);
      if (n < len) return 0;
      V->rre = false;
      for (size_t i = 4; i < len; i += 4) if (get32(b + i) == 2) V->rre = true;
      return len;
    }
    case 3:  // FramebufferUpdateRequest
      if (n < 10) return 0;
      if (!b[1]) markDirty(get16(b + 2), get16(b + 4), get16(b + 6), get16(b + 8));
      V->want = true;
      return 10;
    case 4: {  // KeyEvent
      if (n < 8) return 0;
      uint32_t ks = get32(b + 4);
      if (ks == 0xffe3 || ks == 0xffe4) V->ctrl = b[1];
      else if (b[1] && topWin() == W_TERM) termSend(keyString(ks));
      return 8;
    }
    case 5: {  // PointerEvent
      if (n < 6) return 0;
      uint8_t bt = b[1];
      int x = get16(b + 2), y = get16(b + 4);
      if ((bt & 1) && !(V->buttons & 1)) click(x, y);
      else if ((bt & 1) && V->drag >= 0) moveDrag(x, y);
      if (!(bt & 1)) V->drag = -1;
      V->buttons = bt;
      return 6;
    }
    case 6: {  // ClientCutText: paste into the terminal
      if (n < 8) return 0;
      uint32_t len = get32(b + 4);
      if (len > (uint32_t)RXCAP - 8) { V->skip = len; return 8; }  // too long to paste: drop it
      if (n < 8 + len) return 0;
      if (topWin() == W_TERM) {
        String s;
        s.concat((const char*)b + 8, len);
        s.replace("\r\n", "\r");
        s.replace("\n", "\r");
        termSend(s);
      }
      return 8 + len;
    }
  }
  return -1;
}

static void setupDesktop() {
  wins[W_TERM] = {82, 16, TCOLS * FONT_W + 10, TITLE + TROWS * FONT_H + 8, false};
  wins[W_MON] = {150, 40, LCOLS * FONT_W + 16, TITLE + LINES * (FONT_H + 2) + 8, false};
  wins[W_FILES] = {120, 28, LCOLS * FONT_W + 16, TITLE + LINES * (FONT_H + 2) + 8, false};
  wins[W_ABOUT] = {170, 70, LCOLS * FONT_W + 16, TITLE + 13 * (FONT_H + 2) + 8, false};
  for (int k = 0; k < W_COUNT; k++) zorder[k] = k;
}

// ---------------------------------------------------------------- service
void vncStart() {
  server.begin();
  server.setNoDelay(true);
  setupDesktop();
  if (vncPassword() == F("liftcate")) klog(F("vncd: default password, change it with: vncpasswd <new>"));
}
void vncStop() {
  closeVnc(F("vncd stopped"));
  server.stop();
  if (T) {
    if (termPipe()) shellKillSession(T->sess);
    delete T;
    T = nullptr;
  }
}

void vncTick() {
  if (server.hasClient()) {
    WiFiClient c = server.accept();
    if (V) { c.stop(); }
    else if (!vncAlloc()) {
      // tell the viewer why instead of just hanging up (RFB 3.3: security type 0 + reason)
      static const char why[] PROGMEM = "liftcate: not enough free memory for VNC, stop some services (ftpd, httpd) and try again";
      uint8_t b[8];
      put32(b, 0);
      put32(b + 4, sizeof(why) - 1);
      c.write((const uint8_t*)"RFB 003.003\n", 12);
      c.write(b, 8);
      c.write(why, sizeof(why) - 1);
      c.stop();
      klog(String(F("vncd: not enough memory for a viewer (")) + ESP.getFreeHeap() + F(" bytes free)"));
    } else {
      V->c = c;
      V->c.setNoDelay(true);
      V->last = millis();
      V->c.write((const uint8_t*)"RFB 003.008\n", 12);
      klog(String(F("vncd: connection from ")) + c.remoteIP().toString());
    }
  }
  // terminal output is read even without a viewer, so the session never blocks
  if (T) {
    WebPipe* p = termPipe();
    if (p && p->out.length()) {
      for (unsigned i = 0; i < p->out.length(); i++) termPut(p->out[i]);
      p->out = String();
      if (wins[W_TERM].open) markWin(W_TERM);
    }
  }
  if (!V) return;
  if (!V->c.connected()) { closeVnc(F("closed")); return; }
  if (ESP.getFreeHeap() < VNC_LOW_HEAP) { closeVnc(F("memory is running low")); return; }
  while (V->c.available() && V->rx.size() < RXCAP) V->rx.push_back(V->c.read());
  if (V->rx.size()) V->last = millis();
  size_t used = 0;
  switch (V->state) {
    case 0:
      if (V->rx.size() < 12) break;
      if (memcmp(V->rx.data(), "RFB 003.", 8)) { closeVnc(F("not a VNC viewer")); return; }
      V->minor = atoi((const char*)V->rx.data() + 8) >= 8 ? 8 : atoi((const char*)V->rx.data() + 8) == 7 ? 7 : 3;
      used = 12;
      for (int i = 0; i < 16; i++) V->chal[i] = RANDOM_REG32;
      if (V->minor == 3) {
        uint8_t b[20];
        put32(b, 2);  // VNC authentication
        memcpy(b + 4, V->chal, 16);
        V->c.write(b, 20);
        V->state = 2;
      } else {
        uint8_t b[2] = {1, 2};
        V->c.write(b, 2);
        V->state = 1;
      }
      break;
    case 1:
      if (V->rx.size() < 1) break;
      used = 1;
      if (V->rx[0] != 2) { sendFail("only VNC authentication is supported"); closeVnc(F("bad security type")); return; }
      V->c.write(V->chal, 16);
      V->state = 2;
      break;
    case 2: {
      if (V->rx.size() < 16) break;
      used = 16;
      uint8_t want[16];
      vncDes(vncPassword(), V->chal, want);
      if (memcmp(want, V->rx.data(), 16)) {
        klog(String(F("vncd: wrong password from ")) + V->c.remoteIP().toString());
        sendFail("wrong password");
        V->c.flush();
        delay(500);
        closeVnc(F("wrong password"));
        return;
      }
      uint8_t ok[4] = {0, 0, 0, 0};
      V->c.write(ok, 4);
      V->state = 3;
      break;
    }
    case 3:
      if (V->rx.size() < 1) break;
      used = 1;
      serverInit();
      V->state = 4;
      klog(F("vncd: viewer logged in"));
      if (!wins[W_TERM].open) openWin(W_TERM);
      markAll();
      break;
    default:
      while (used < V->rx.size()) {
        if (V->skip) {
          size_t d = min<size_t>(V->skip, V->rx.size() - used);
          used += d;
          V->skip -= d;
          continue;
        }
        int r = handleMsg(V->rx.data() + used, V->rx.size() - used);
        if (r < 0) { closeVnc(F("protocol error")); return; }
        if (r == 0) break;
        used += r;
      }
  }
  if (used) V->rx.erase(V->rx.begin(), V->rx.begin() + used);
  if (V->state != 4) {
    if (millis() - V->last > 30000) closeVnc(F("login timeout"));
    return;
  }
  // live content
  if (millis() - V->lastMon > 2000) {
    V->lastMon = millis();
    if (wins[W_MON].open) fillWindow(W_MON);
  }
  if (millis() - V->lastClock > 20000) {
    V->lastClock = millis();
    markDirty(SW - 50, SH - TB, 50, TB);
  }
  if (wins[W_TERM].open && !termPipe() && T->sess >= 0) {  // the shell exited
    T->sess = -1;
    const char* m = "\r\n[session ended - press a key for a new one]";
    while (*m) termPut(*m++);
    markWin(W_TERM);
  }
  startUpdate();
  pump();
}

// vncpasswd <new password>  (VNC passwords are at most 8 characters)
int cmd_vncpasswd(ARGS) {
  (void)in;
  if (s.user != "root") { out.println(F("vncpasswd: only root can change the VNC password")); return 1; }
  if (argc < 2 || argv[1].length() < 4) { out.println(F("usage: vncpasswd <password>   (4 to 8 characters)")); return 1; }
  if (argv[1].length() > 8) out.println(F("vncpasswd: VNC only uses the first 8 characters"));
  String conf = fsReadFile("/etc/vnc.conf"), outConf;
  int st = 0;
  while (st < (int)conf.length()) {
    int e = conf.indexOf('\n', st);
    if (e < 0) e = conf.length();
    String line = conf.substring(st, e);
    if (!line.startsWith(F("password="))) outConf += line + '\n';
    st = e + 1;
  }
  outConf += String(F("password=")) + argv[1].substring(0, 8) + '\n';
  fsWriteFile("/etc/vnc.conf", outConf);
  out.println(F("vncpasswd: password changed"));
  return 0;
}
#endif
