// lc_cmds.cpp : built-in commands - files, system, processes, users
#include "lc_cmds.h"
#include "lc_auto.h"
#include "lc_basic.h"
#include "lc_job.h"
#include "lc_limits.h"
#include "lc_net.h"
#include "lc_app.h"
#include "lc_lpy.h"
#include "lc_wifi.h"
#include "lc_svc.h"
#include "lc_hw.h"
#include "lc_nano.h"
#include <time.h>

// ---------------- helpers ----------------
bool hasFlag(int argc, String* argv, const char* f) {
  for (int i = 1; i < argc; i++) if (argv[i] == f) return true;
  return false;
}

String humanSize(uint64_t b) {
  if (b < 1024) return String((uint32_t)b);
  if (b < 1024 * 1024) return String(b / 1024.0, 1) + "K";
  if (b < 1024ULL * 1048576) return String(b / 1048576.0, 1) + "M";
  return String(b / 1073741824.0, 1) + "G";
}

bool readAny(const String& p, String& text) {
  bool ok = false;
  text = procfsRead(p, ok);
  if (ok) return true;
  if (!LittleFS.exists(p) || fsIsDir(p)) return false;
  text = fsReadFile(p);
  return true;
}

bool getInput(ShellCtx& s, Print& out, const char* cmd, const String& fileArg, const String* in, String& text) {
  if (fileArg.length() && fileArg != "-") {
    if (!fileArg.startsWith(F("/proc")) && LittleFS.exists(P(fileArg)) && !chkRead(s, out, cmd, P(fileArg))) return false;
    if (!readAny(P(fileArg), text)) { out.println(String(cmd) + ": " + fileArg + F(": No such file")); return false; }
    return true;
  }
  if (in) { text = *in; return true; }
  out.println(String(cmd) + F(": missing file operand"));
  return false;
}

static bool denied(Print& out, const char* cmd, const String& path) {
  out.println(String(cmd) + ": " + path + F(": Permission denied"));
  return false;
}
bool chkRead(ShellCtx& s, Print& out, const char* cmd, const String& path) {
  return permCanRead(s.user, path) || denied(out, cmd, path);
}
bool chkWrite(ShellCtx& s, Print& out, const char* cmd, const String& path) {
  if (permCanWrite(s.user, path)) return true;
  if (limitsQuotaHit()) { out.println(String(cmd) + ": " + path + F(": Disk quota exceeded (quota)")); return false; }
  return denied(out, cmd, path);
}
bool chkDelete(ShellCtx& s, Print& out, const char* cmd, const String& path) {
  return permCanDelete(s.user, path) || denied(out, cmd, path);
}

bool needRoot(ShellCtx& s, Print& out, const char* cmd) {
  if (s.user == "root") return true;
  out.println(String(cmd) + F(": permission denied (are you root?)"));
  return false;
}

LcSession* sessionOf(ShellCtx& s) {
  if (s.sess < 0 || s.sess >= sessionCount) return nullptr;
  return &sessions[s.sess];
}

// ---------------- files ----------------
static int cmd_ls(ARGS) {
  bool lng = false, all = false;
  String targets[8];
  int nt = 0;
  for (int i = 1; i < argc; i++) {
    if (argv[i].startsWith("-") && argv[i].length() > 1) {
      if (argv[i].indexOf('l') >= 0) lng = true;
      if (argv[i].indexOf('a') >= 0) all = true;
    } else if (nt < 8) targets[nt++] = argv[i];
  }
  if (!nt) targets[nt++] = "";
  int rc = 0;
  for (int t = 0; t < nt; t++) {
    String p = targets[t].length() ? P(targets[t]) : s.cwd;
    if (nt > 1 && fsIsDir(p)) out.println(targets[t] + ":");
    if (p == "/proc" || p == "/dev" || p.startsWith(F("/proc/"))) { procfsList(p, out); continue; }
    if (!fsIsDir(p)) {
      if (!LittleFS.exists(p)) { out.println(String(F("ls: cannot access '")) + targets[t] + F("': No such file or directory")); rc = 2; continue; }
      File f = LittleFS.open(p, "r");
      if (lng) { PermInfo pi = permGet(p); out.printf_P(PSTR("%s %-6s %-6s %8s %s\n"), permModeString(pi).c_str(), pi.owner.c_str(), pi.group.c_str(), humanSize(f.size()).c_str(), targets[t].c_str()); }
      else out.println(targets[t]);
      f.close();
      continue;
    }
    if (!permCanRead(s.user, p)) { out.println(String(F("ls: cannot open directory '")) + targets[t] + F("': Permission denied")); rc = 2; continue; }
    LcDir d = fsOpenDir(p);
    int col = 0;
    if (p == "/" && (all || true)) {  // virtual mount points
      if (lng) { out.println(F("dr-xr-xr-x        -              \x1b[1;34mdev\x1b[0m/")); out.println(F("dr-xr-xr-x        -              \x1b[1;34mproc\x1b[0m/")); }
      else { out.print(F("\x1b[1;34mdev\x1b[0m/  \x1b[1;34mproc\x1b[0m/  ")); col = 2; }
    }
    while (d.next()) {
      String name = d.fileName();
      if (!all && name.startsWith(".")) continue;
      bool dir = d.isDirectory();
      if (lng) {
        time_t tm = d.fileTime();
        char tb[20] = "            ";
        if (tm > 1600000000) strftime(tb, sizeof(tb), "%b %d %H:%M", localtime(&tm));
        PermInfo pi = permGet(fsJoin(p, name));
        pi.dir = dir;
        out.printf_P(PSTR("%s %-6s %-6s %8s %s %s%s%s\n"), permModeString(pi).c_str(), pi.owner.c_str(), pi.group.c_str(),
                     dir ? "-" : humanSize(d.fileSize() - (secretPath(fsJoin(p, name).c_str()) && d.fileSize() >= 16 ? 16 : 0)).c_str(), tb, dir ? "\x1b[1;34m" : "", name.c_str(),
                     dir ? "\x1b[0m/" : "");
      } else {
        out.print(dir ? String(F("\x1b[1;34m")) + name + F("\x1b[0m/") : name);
        out.print(F("  "));
        if (++col % 6 == 0) out.println();
      }
    }
    if (!lng && col % 6) out.println();
  }
  return rc;
}

static int cmd_cd(ARGS) {
  String arg = argc > 1 ? argv[1] : String("~");
  if (arg == "-") arg = envGet("OLDPWD");
  String p = P(arg);
  if (!fsIsDir(p)) { out.println(String(F("cd: ")) + arg + F(": No such directory")); return 1; }
  if (s.user != "root" && !permAllowed(s.user, p, 'x')) { out.println(String(F("cd: ")) + arg + F(": Permission denied")); return 1; }
  envSet("OLDPWD", s.cwd);
  s.cwd = p;
  return 0;
}

static int cmd_pwd(ARGS) { out.println(s.cwd); return 0; }

static int cmd_cat(ARGS) {
  bool num = hasFlag(argc, argv, "-n");
  int files = 0, rc = 0, ln = 0;
  auto emit = [&](const String& t) {
    if (!num) { out.print(t); return; }
    int i = 0;
    while (i < (int)t.length()) {
      int j = t.indexOf('\n', i);
      if (j < 0) j = t.length();
      out.printf_P(PSTR("%6d  "), ++ln);
      out.println(t.substring(i, j));
      i = j + 1;
    }
  };
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-n") continue;
    files++;
    if (argv[i] == "-") { if (in) emit(*in); continue; }
    String p = P(argv[i]);
    bool ok;
    String v = procfsRead(p, ok);
    if (ok) { emit(v); continue; }
    if (LittleFS.exists(p) && !fsIsDir(p) && !chkRead(s, out, "cat", p)) { rc = 1; continue; }
    File f = LittleFS.open(p, "r");
    if (!f || f.isDirectory()) { out.println(String(F("cat: ")) + argv[i] + F(": No such file")); rc = 1; continue; }
    if (num) { String t = f.readString(); emit(t); }
    else {
      uint8_t buf[128];
      while (f.available()) { size_t n = f.read(buf, sizeof(buf)); out.write(buf, n); yield(); }
    }
    f.close();
  }
  if (!files && in) emit(*in);
  return rc;
}

static int cmd_echo(ARGS) {
  bool nl = true;
  int i = 1;
  if (argc > 1 && argv[1] == "-n") { nl = false; i = 2; }
  else if (argc > 1 && argv[1] == "-e") i = 2;  // escapes are always interpreted
  for (; i < argc; i++) { out.print(argv[i]); if (i < argc - 1) out.print(' '); }
  if (nl) out.println();
  return 0;
}

static int cmd_touch(ARGS) {
  if (argc < 2) { out.println(F("usage: touch <file>...")); return 1; }
  for (int i = 1; i < argc; i++) {
    String p = P(argv[i]);
    if (!chkWrite(s, out, "touch", p)) return 1;
    bool isNew = !LittleFS.exists(p);
    File f = LittleFS.open(p, "a");
    if (!f) { out.println(String(F("touch: cannot touch '")) + argv[i] + "'"); return 1; }
    f.close();
    if (isNew) permCreated(s.user, p);
  }
  return 0;
}

static int cmd_mkdir(ARGS) {
  if (argc < 2) { out.println(F("usage: mkdir [-p] <dir>...")); return 1; }
  bool pf = hasFlag(argc, argv, "-p");
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-p") continue;
    String p = P(argv[i]);
    if (LittleFS.exists(p)) { if (!pf) out.println(String(F("mkdir: '")) + argv[i] + F("' exists")); continue; }
    String top = p;  // the first directory that does not exist yet
    while (!LittleFS.exists(fsDirname(top)) && fsDirname(top) != "/") top = fsDirname(top);
    if (!chkWrite(s, out, "mkdir", top)) return 1;
    bool ok = pf ? fsMkdirs(p) : LittleFS.mkdir(p);
    if (!ok) { out.println(String(F("mkdir: cannot create '")) + argv[i] + "'"); return 1; }
    for (String q = p;; q = fsDirname(q)) { permCreated(s.user, q); if (q == top || q.length() <= 1) break; }
  }
  return 0;
}

static int cmd_rm(ARGS) {
  bool rec = false, force = false;
  int rc = 0, files = 0;
  for (int i = 1; i < argc; i++)
    if (argv[i].startsWith("-")) { if (argv[i].indexOf('r') >= 0 || argv[i].indexOf('R') >= 0) rec = true; if (argv[i].indexOf('f') >= 0) force = true; }
  for (int i = 1; i < argc; i++) {
    if (argv[i].startsWith("-")) continue;
    files++;
    String p = P(argv[i]);
    if (p == "/") { out.println(F("rm: refusing to remove '/'")); rc = 1; continue; }
    if (!LittleFS.exists(p)) { if (!force) { out.println(String(F("rm: ")) + argv[i] + F(": No such file")); rc = 1; } continue; }
    if (fsIsDir(p) && !rec) { out.println(String(F("rm: ")) + argv[i] + F(": is a directory (use -r)")); rc = 1; continue; }
    if (!chkDelete(s, out, "rm", p)) { rc = 1; continue; }
    if (!fsRemoveRecursive(p)) { out.println(String(F("rm: cannot remove ")) + argv[i]); rc = 1; }
    else permForget(p);
  }
  if (!files) { out.println(F("usage: rm [-rf] <path>...")); return 1; }
  return rc;
}

static int cmd_rmdir(ARGS) {
  if (argc < 2) { out.println(F("usage: rmdir <dir>")); return 1; }
  String p = P(argv[1]);
  if (!fsIsDir(p) || p == "/") { out.println(F("rmdir: not a directory")); return 1; }
  LcDir d = fsOpenDir(p);
  if (d.next()) { out.println(F("rmdir: directory not empty")); return 1; }
  if (!chkDelete(s, out, "rmdir", p)) return 1;
  if (!fsRemove(p)) { out.println(F("rmdir: failed")); return 1; }
  permForget(p);
  return 0;
}

static int copyFile(const String& from, const String& to) {
  File a = LittleFS.open(from, "r");
  if (!a || a.isDirectory()) return 1;
  File b = LittleFS.open(to, "w");
  if (!b) { a.close(); return 2; }
  uint8_t buf[256];
  while (a.available()) { size_t n = a.read(buf, sizeof(buf)); b.write(buf, n); yield(); }
  a.close();
  b.close();
  return 0;
}

static int copyTree(const String& from, const String& to) {
  if (!fsIsDir(from)) return copyFile(from, to);
  fsMkdirs(to);
  LcDir d = fsOpenDir(from);
  int rc = 0;
  while (d.next()) rc |= copyTree(fsJoin(from, d.fileName()), fsJoin(to, d.fileName()));
  return rc;
}

static String destPath(ShellCtx& s, const String& src, const String& dst) {
  String d = P(dst);
  if (fsIsDir(d)) d = fsJoin(d, fsBasename(src));
  return d;
}

static int cmd_cp(ARGS) {
  bool rec = hasFlag(argc, argv, "-r") || hasFlag(argc, argv, "-R");
  String a[LC_MAX_ARGS];
  int n = 0;
  for (int i = 1; i < argc; i++) if (!argv[i].startsWith("-")) a[n++] = argv[i];
  if (n < 2) { out.println(F("usage: cp [-r] <src>... <dst>")); return 1; }
  int rc = 0;
  for (int i = 0; i < n - 1; i++) {
    String src = P(a[i]);
    if (fsIsDir(src) && !rec) { out.println(String(F("cp: -r not specified; omitting directory '")) + a[i] + "'"); rc = 1; continue; }
    String dst = destPath(s, src, a[n - 1]);
    if (!chkRead(s, out, "cp", src) || !chkWrite(s, out, "cp", dst)) { rc = 1; continue; }
    bool isNew = !LittleFS.exists(dst);
    if (copyTree(src, dst)) { out.println(String(F("cp: failed to copy '")) + a[i] + "'"); rc = 1; }
    else if (isNew) permCreated(s.user, dst);
  }
  return rc;
}

static int cmd_mv(ARGS) {
  if (argc < 3) { out.println(F("usage: mv <src>... <dst>")); return 1; }
  int rc = 0;
  for (int i = 1; i < argc - 1; i++) {
    String src = P(argv[i]);
    if (!LittleFS.exists(src)) { out.println(String(F("mv: ")) + argv[i] + F(": No such file")); rc = 1; continue; }
    String dst = destPath(s, src, argv[argc - 1]);
    if (dst == src) continue;
    if (!chkDelete(s, out, "mv", src) || !chkWrite(s, out, "mv", dst)) { rc = 1; continue; }
    if (LittleFS.exists(dst) && !fsIsDir(dst)) { fsRemove(dst); permForget(dst); }
    if (!LittleFS.rename(src, dst)) { out.println(F("mv: failed")); rc = 1; }
    else permMove(src, dst);
  }
  return rc;
}

static void treeRec(Print& out, const String& path, const String& prefix, int& nd, int& nf, int depth) {
  if (depth > 8) return;
  LcDir d = fsOpenDir(path);
  String names[24];
  bool dirs[24];
  int n = 0;
  while (d.next() && n < 24) { names[n] = d.fileName(); dirs[n] = d.isDirectory(); n++; }
  for (int i = 0; i < n; i++) {
    bool last = i == n - 1;
    out.print(prefix + (last ? "`-- " : "|-- "));
    if (dirs[i]) {
      out.println(String(F("\x1b[1;34m")) + names[i] + F("\x1b[0m"));
      nd++;
      treeRec(out, fsJoin(path, names[i]), prefix + (last ? "    " : "|   "), nd, nf, depth + 1);
    } else {
      out.println(names[i]);
      nf++;
    }
    yield();
  }
}

static int cmd_tree(ARGS) {
  String p = argc > 1 ? P(argv[1]) : s.cwd;
  if (!fsIsDir(p)) { out.println(F("tree: not a directory")); return 1; }
  out.println(p);
  int nd = 0, nf = 0;
  treeRec(out, p, "", nd, nf, 0);
  out.printf_P(PSTR("\n%d directories, %d files\n"), nd, nf);
  return 0;
}

static bool globM(const char* p, const char* t) {
  if (*p == 0) return *t == 0;
  if (*p == '*') return globM(p + 1, t) || (*t && globM(p, t + 1));
  if (*t && (*p == '?' || *p == *t)) return globM(p + 1, t + 1);
  return false;
}

static void findRec(Print& out, const String& path, const String& pat, char type, int depth, int& n) {
  if (depth > 10 || n > 500) return;
  LcDir d = fsOpenDir(path);
  while (d.next()) {
    String full = fsJoin(path, d.fileName());
    bool dir = d.isDirectory();
    bool ok = (!pat.length() || globM(pat.c_str(), d.fileName().c_str())) &&
              (!type || (type == 'd') == dir);
    if (ok) { out.println(full); n++; }
    if (dir) findRec(out, full, pat, type, depth + 1, n);
    yield();
  }
}

static int cmd_find(ARGS) {
  String start = s.cwd, pat;
  char type = 0;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-name" && i + 1 < argc) pat = argv[++i];
    else if (argv[i] == "-type" && i + 1 < argc) type = argv[++i][0];
    else start = P(argv[i]);
  }
  if (!fsIsDir(start)) { out.println(F("find: no such directory")); return 1; }
  int n = 0;
  if (!pat.length() && !type) out.println(start);
  findRec(out, start, pat, type, 0, n);
  return 0;
}

static size_t duRec(const String& path) {
  if (!fsIsDir(path)) { File f = LittleFS.open(path, "r"); size_t z = f ? f.size() : 0; if (f) f.close(); return z; }
  size_t t = 0;
  LcDir d = fsOpenDir(path);
  while (d.next()) t += d.isDirectory() ? duRec(fsJoin(path, d.fileName())) : d.fileSize();
  return t;
}

static int cmd_du(ARGS) {
  String p = argc > 1 && !argv[argc - 1].startsWith("-") ? P(argv[argc - 1]) : s.cwd;
  if (fsIsDir(p) && !hasFlag(argc, argv, "-s")) {
    LcDir d = fsOpenDir(p);
    while (d.next())
      if (d.isDirectory()) { String c = fsJoin(p, d.fileName()); out.printf_P(PSTR("%-8s %s\n"), humanSize(duRec(c)).c_str(), c.c_str()); }
  }
  out.printf_P(PSTR("%-8s %s\n"), humanSize(duRec(p)).c_str(), p.c_str());
  return 0;
}

static int cmd_stat(ARGS) {
  if (argc < 2) { out.println(F("usage: stat <path>")); return 1; }
  String p = P(argv[1]);
  if (!LittleFS.exists(p) && !fsIsDir(p)) { out.println(String(F("stat: cannot stat '")) + argv[1] + "'"); return 1; }
  File f = LittleFS.open(p, "r");
  bool dir = fsIsDir(p);
  out.println(String(F("  File: ")) + p);
  out.printf_P(PSTR("  Size: %u\t\tType: %s\n"), dir || !f ? 0 : (unsigned)f.size(), dir ? "directory" : "regular file");
  if (f) {
    time_t c = fsCtime(f), m = f.getLastWrite();
    if (m > 1600000000) out.print(String(F("Modify: ")) + ctime(&m));
    if (c > 1600000000) out.print(String(F(" Birth: ")) + ctime(&c));
    f.close();
  }
  return 0;
}

static int cmd_edit(ARGS) {
  if (argc < 2) { out.println(F("usage: edit <file>")); return 1; }
  LcSession* t = sessionOf(s);
  if (!t) { out.println(F("edit: needs a terminal (not in background)")); return 1; }
  String p = P(argv[1]);
  if (LittleFS.exists(p) && !chkRead(s, out, "edit", p)) return 1;
  shellBeginEdit(*t, p);
  return 0;
}

#if LC_WITH_NANO
static int cmd_nano(ARGS) {
  (void)in;
  if (argc < 2) { out.println(F("usage: nano <file>")); return 1; }
  LcSession* t = sessionOf(s);
  if (!t) { out.println(F("nano: needs a terminal (not in background)")); return 1; }
  String p = P(argv[1]);
  if (fsIsDir(p)) { out.println(String(F("nano: ")) + argv[1] + F(" is a directory")); return 1; }
  if (LittleFS.exists(p) && !chkRead(s, out, "nano", p)) return 1;
  String err;
  if (!nanoBegin(*t, p, err)) { out.println(String(F("nano: ")) + err); return 1; }
  return 0;
}
#endif

// ---------------- system info ----------------
static int cmd_uname(ARGS) {
  bool a = hasFlag(argc, argv, "-a");
  if (hasFlag(argc, argv, "-n")) { out.println(shellHostname()); return 0; }
  if (hasFlag(argc, argv, "-r")) { out.println(F(LC_VERSION)); return 0; }
  if (hasFlag(argc, argv, "-m")) { out.println(F(LC_ARCH)); return 0; }
  if (!a) { out.println(F(LC_NAME)); return 0; }
  out.printf_P(PSTR("%s %s %s #1 (%s) " LC_CORE_NAME " core %s " LC_CPU_NAME " @ %d MHz\n"), LC_NAME, shellHostname().c_str(),
               LC_VERSION, LC_CODENAME, ESP.getCoreVersion().c_str(), ESP.getCpuFreqMHz());
  return 0;
}

static int cmd_hostname(ARGS) {
  if (argc < 2) { out.println(shellHostname()); return 0; }
  if (!needRoot(s, out, "hostname")) return 1;
  shellSetHostname(argv[1]);
  fsWriteFile("/etc/hostname", shellHostname() + "\n");
  WiFi.hostname(shellHostname().c_str());
  out.println(F("hostname set (mDNS/OTA name updates after reboot)"));
  return 0;
}

static int cmd_uptime(ARGS) {
  int users = 0;
  for (int i = 0; i < sessionCount; i++) if (sessions[i].state >= LcSession::SHELL) users++;
  out.printf_P(PSTR(" up %s,  %d user%s,  load average: %.2f, %.2f, %.2f\n"), uptimeString().c_str(), users,
               users == 1 ? "" : "s", loadAvg[0], loadAvg[1], loadAvg[2]);
  return 0;
}

static int cmd_free(ARGS) {
  uint32_t freeH = ESP.getFreeHeap();
  const uint32_t total = lcRamTotal();
  out.println(F("              total        used        free   largest   frag"));
  out.printf_P(PSTR("Mem:   %12u %11u %11u %9u %5u%%\n"), total, total - freeH, freeH, ESP.getMaxFreeBlockSize(),
               ESP.getHeapFragmentation());
#if LC_PSRAM
  if (lcHasPsram()) {
    const uint32_t it = heap_caps_get_total_size(MALLOC_CAP_INTERNAL), fi = lcFreeInternal();
    out.printf_P(PSTR(" chip: %12u %11u %11u %9u\n"), it, it - fi, fi, lcMaxInternalBlock());
    out.printf_P(PSTR(" psram:%12u %11u %11u %9u\n"), total - it, total - it - (freeH - fi), freeH - fi, heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  }
#endif
  out.printf_P(PSTR("Flash: %12u    (system %u, free for OTA %u)\n"), ESP.getFlashChipRealSize(), ESP.getSketchSize(),
               ESP.getFreeSketchSpace());
  return 0;
}

static int cmd_df(ARGS) {
  FSInfo i;
  fsInfo(i);
  out.println(F("Filesystem     Size     Used    Avail  Use%  Mounted on"));
  out.printf_P(PSTR("littlefs   %8s %8s %8s  %3u%%  /\n"), humanSize(i.totalBytes).c_str(), humanSize(i.usedBytes).c_str(),
               humanSize(i.totalBytes - i.usedBytes).c_str(),
               (unsigned)(i.usedBytes * 100 / (i.totalBytes ? i.totalBytes : 1)));
  out.println(F("proc              0        0        0     -   /proc"));
  uint64_t t, u;
  if (sdInfo(t, u))
    out.printf_P(PSTR("sd         %8s %8s %8s  %3u%%  /sd\n"), humanSize(t).c_str(), humanSize(u).c_str(),
                 humanSize(t - u).c_str(), (unsigned)(u * 100 / (t ? t : 1)));
  return 0;
}

// mount: list; mount /sd [CS]: the SD card on the SPI bus; umount /sd
static int cmd_mount(ARGS) {
  if (argc < 2) { String t; bool ok; t = procfsRead("/proc/mounts", ok); out.print(t); return 0; }
  if (argv[1] != F("/sd") && argv[1] != F("sd")) { out.println(F("usage: mount [/sd [cs-pin]]")); return 1; }
  if (!needRoot(s, out, "mount")) return 1;
  int cs = argc > 2 ? hwPin(argv[2]) : LC_SD_CS;
  if (cs < 0) { out.println(F("mount: bad pin")); return 1; }
  String err;
  if (!sdMount(cs, err)) { out.println(String(F("mount: ")) + err); return 1; }
  uint64_t t, u;
  if (sdInfo(t, u)) out.printf_P(PSTR("SD card on /sd: %s, %s used\n"), humanSize(t).c_str(), humanSize(u).c_str());
  return 0;
}
static int cmd_umount(ARGS) {
  if (argc < 2 || (argv[1] != F("/sd") && argv[1] != F("sd"))) { out.println(F("usage: umount /sd")); return 1; }
  if (!needRoot(s, out, "umount")) return 1;
  if (!sdMounted()) { out.println(F("umount: /sd: not mounted")); return 1; }
  sdUnmount();
  return 0;
}
static int cmd_dmesg(ARGS) { klogPrint(out); return 0; }
static int cmd_sync(ARGS) { return 0; }
static int cmd_true(ARGS) { return 0; }
static int cmd_false(ARGS) { return 1; }
static int cmd_nproc(ARGS) { out.println(1); return 0; }
int cmd_lscpu(ARGS) {
  out.printf_P(PSTR("Architecture:        " LC_ARCH " (" LC_CPU_NAME ", 32-bit)\n"
                    "Model name:          " LC_CHIP "\n"
                    "CPU(s):              1\n"
                    "CPU MHz:             %u\n"
                    "Chip ID:             %06x\n"
                    "Flash ID:            %06x\n"
                    "Flash size:          %u KB (%u MHz)\n"
#ifdef LC_ESP8266
                    "IRAM:                32 KB code + 64 KB cache\n"
#endif
                    "DRAM:                " LC_STR(LC_RAM_KB) " KB (free %u)\n"
                    "Core / SDK:          %s / %s\n"),
               ESP.getCpuFreqMHz(), ESP.getChipId(), ESP.getFlashChipId(), ESP.getFlashChipRealSize() / 1024,
               ESP.getFlashChipSpeed() / 1000000, ESP.getFreeHeap(), ESP.getCoreVersion().c_str(), ESP.getSdkVersion());
  return 0;
}

// CPU clock: 160 MHz (default) or 80 MHz to save power; kept in /etc/cpu.conf
bool cpuSet(int mhz) {
  return lcSetCpuMHz(mhz);
}
void cpuApplyConf() {
  int mhz = fsReadFile(F("/etc/cpu.conf")).toInt();
  if (mhz == 80 || mhz == 160) cpuSet(mhz);
}
static int cmd_cpufreq(ARGS) {
  if (argc < 2) { out.printf_P(PSTR("%u MHz\n"), ESP.getCpuFreqMHz()); return 0; }
  int mhz = argv[1].toInt();
  if (mhz != 80 && mhz != 160) { out.println(F("usage: cpufreq [80|160]")); return 1; }
  if (s.user != "root") { out.println(F("cpufreq: only root can change the clock")); return 1; }
  if (!cpuSet(mhz)) { out.println(F("cpufreq: failed")); return 1; }
  fsWriteFile(F("/etc/cpu.conf"), String(mhz) + '\n');
  out.printf_P(PSTR("cpu now runs at %d MHz (saved in /etc/cpu.conf)\n"), mhz);
  return 0;
}

static int cmd_date(ARGS) {
  time_t now = time(nullptr);
  if (now < 1600000000) { out.println(F("date: clock not synced yet (needs WiFi + ntpd)")); return 1; }
  String fmt = "%a %b %d %H:%M:%S %Z %Y";
  if (argc > 1 && argv[1].startsWith("+")) fmt = argv[1].substring(1);
  char buf[96];
  strftime(buf, sizeof(buf), fmt.c_str(), localtime(&now));
  out.println(buf);
  return 0;
}

static int cmd_env(ARGS) {
  out.println(String(F("USER=")) + s.user);
  out.println(String(F("HOME=")) + homeOf(s.user));
  out.println(String(F("PWD=")) + s.cwd);
  out.println(String(F("HOSTNAME=")) + shellHostname());
  envPrint(out);
  return 0;
}

static int cmd_export(ARGS) {
  if (argc < 2) return cmd_env(s, out, argc, argv, in);
  for (int i = 1; i < argc; i++) {
    int eq = argv[i].indexOf('=');
    if (eq > 0) envSet(argv[i].substring(0, eq), argv[i].substring(eq + 1));
  }
  return 0;
}

static int cmd_unset(ARGS) { for (int i = 1; i < argc; i++) envUnset(argv[i]); return 0; }

static int cmd_history(ARGS) {
  LcSession* t = sessionOf(s);
  if (!t) return 0;
  int start = max(0, t->histCount - LC_HISTORY);
  for (int i = start; i < t->histCount; i++) out.printf_P(PSTR("%5d  %s\n"), i + 1, t->history[i % LC_HISTORY].c_str());
  return 0;
}

static int cmd_clear(ARGS) { out.print(F("\x1b[2J\x1b[H")); return 0; }
static int cmd_whoami(ARGS) { out.println(s.user); return 0; }
static int cmd_id(ARGS) {
  bool r = s.user == "root";
  String u = argc > 1 ? argv[1] : s.user;
  r = u == "root";
  String g = userGroups(u);
  g.replace(" ", ",");
  out.printf_P(PSTR("uid=%d(%s) gid=%d(%s) groups=%s\n"), r ? 0 : 1000, u.c_str(), r ? 0 : 100, userGroup(u).c_str(), g.c_str());
  return 0;
}

static int cmd_who(ARGS) {
  for (int i = 0; i < sessionCount; i++) {
    LcSession& x = sessions[i];
    if (x.state < LcSession::SHELL) continue;
    out.printf_P(PSTR("%-8s %-8s %s\n"), x.ctx.user.c_str(), x.tty.c_str(),
                 x.telnet ? x.client.remoteIP().toString().c_str() : "console");
  }
  return 0;
}

static int cmd_exit(ARGS) {
  if (s.suUser.length()) {  // leave `su` and go back to the previous user
    s.user = s.suUser;
    s.cwd = s.suCwd;
    s.suUser = "";
    return 0;
  }
  if (s.sess >= 0) s.exitRequested = true;
  return argc > 1 ? argv[1].toInt() : 0;
}

static int cmd_reboot(ARGS) {
  if (!needRoot(s, out, "reboot")) return 1;
  out.println(F("The system is going down for reboot NOW!"));
  klog(String(F("init: reboot requested by ")) + s.user);
  out.flush();
  lcSleep(300);
  ESP.restart();
  return 0;
}

static int cmd_poweroff(ARGS) {
  if (!needRoot(s, out, "poweroff")) return 1;
  out.println(F("System halted. Press RESET to start again."));
  out.flush();
  lcSleep(300);
  ESP.deepSleep(0);
  return 0;
}

static int cmd_sleep(ARGS) {  // used inside && / | chains; plain `sleep` is handled by the scheduler
  float sec = argc > 1 ? argv[1].toFloat() : 1;
  return lcSleep((uint32_t)(sec * 1000)) ? 0 : 130;
}

static int cmd_mkfs(ARGS) {
  if (!needRoot(s, out, "mkfs")) return 1;
  if (!hasFlag(argc, argv, "-y")) { out.println(F("mkfs: this ERASES all files. Run 'mkfs -y' to confirm.")); return 1; }
  out.println(F("formatting..."));
  LittleFS.format();
  LittleFS.begin();
  fsPopulateDefaults(true);
  s.cwd = "/root";
  out.println(F("done. default files restored (root password reset to 'liftcate')."));
  return 0;
}

static int cmd_logger(ARGS) {
  String m;
  for (int i = 1; i < argc; i++) { if (i > 1) m += ' '; m += argv[i]; }
  if (in && !m.length()) m = *in;
  m.trim();
  klog(s.user + ": " + m);
  return 0;
}

static int cmd_time(ARGS) {
  String c;
  for (int i = 1; i < argc; i++) {   // time 'a command line'  or  time cmd arg...: an argument stays one word
    if (i > 1) c += ' ';
    bool plain = argc == 2 || (argv[i].length() && strcspn(argv[i].c_str(), " ;|&<>()$`\\\"'*?#~\t\n") == argv[i].length());
    if (plain) { c += argv[i]; continue; }
    String q = argv[i];
    q.replace("'", "'\"'\"'");
    c += '\'' + q + '\'';
  }
  uint32_t t0 = micros();
  int rc = jobRunSync(c, s, out);
  uint32_t us = micros() - t0;
  out.printf_P(PSTR("\nreal\t%lu.%03lus\n"), us / 1000000, (us / 1000) % 1000);
  return rc;
}

// ---------------- processes ----------------
static const char* typeName(const Proc& p) {
  switch (p.type) { case P_INIT: return "init"; case P_DAEMON: return "daemon"; case P_SESSION: return "tty"; default: return "job"; }
}

static String ttyName(const Proc& p) {
  if (p.tty >= 0 && p.tty < sessionCount && sessions[p.tty].state != LcSession::OFF) return sessions[p.tty].tty;
  if (p.tty == -2) return "console";
  return "?";
}

static void psRow(Print& out, const Proc& p) {
  uint32_t ms = p.cpuUs / 1000;
  out.printf_P(PSTR("%5d %5d %-8s %c%c %3u %3lu:%02lu.%02lu %-7s %s\n"), p.pid, p.ppid, p.user.c_str(), p.state,
               p.fg ? '+' : ' ', p.pct, ms / 60000, (ms / 1000) % 60, (ms / 10) % 100, ttyName(p).c_str(), p.cmd.c_str());
}

static int cmd_ps(ARGS) {
  out.println(F("  PID  PPID USER     STAT %CPU     TIME TTY     CMD"));
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) psRow(out, procs[i]);
  return 0;
}

static String memK(int32_t b) {
  if (b < 0) b = 0;
  char t[12];
  if (b < 10240) snprintf_P(t, sizeof(t), PSTR("%u.%uK"), (unsigned)(b / 1024), (unsigned)(b % 1024 * 10 / 1024));
  else snprintf_P(t, sizeof(t), PSTR("%uK"), (unsigned)(b / 1024));
  return t;
}

void topScreen(Print& out) {
  int run = 0, sleep = 0, stop = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    if (!procs[i].pid) continue;
    if (procs[i].state == 'R') run++; else if (procs[i].state == 'T') stop++; else sleep++;
  }
  uint32_t freeH = ESP.getFreeHeap();
  out.printf_P(PSTR("top - up %s,  load average: %.2f, %.2f, %.2f\n"), uptimeString().c_str(), loadAvg[0], loadAvg[1], loadAvg[2]);
  out.printf_P(PSTR("Tasks: %d total, %d running, %d sleeping, %d stopped\n"), run + sleep + stop, run, sleep, stop);
  out.printf_P(PSTR("Mem:   %s free, largest block %s, frag %u%%   CPU %u MHz\n\n"), memK(freeH).c_str(),
               memK(ESP.getMaxFreeBlockSize()).c_str(), ESP.getHeapFragmentation(), ESP.getCpuFreqMHz());
  out.println(F("  PID USER     STAT %CPU    MEM     TIME COMMAND"));
  // sort by %CPU, then cpu time
  int order[LC_MAX_PROCS], n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) order[n++] = i;
  for (int a = 1; a < n; a++)
    for (int b = a; b > 0; b--) {
      Proc& x = procs[order[b]];
      Proc& y = procs[order[b - 1]];
      if (x.pct > y.pct || (x.pct == y.pct && x.cpuUs > y.cpuUs)) { int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t; }
    }
  for (int k = 0; k < n; k++) {
    const Proc& p = procs[order[k]];
    uint32_t ms = p.cpuUs / 1000;
    out.printf_P(PSTR("%5d %-8s %c%c  %3u %6s %3lu:%02lu.%02lu %s\n"), p.pid, p.user.c_str(), p.state, p.fg ? '+' : ' ',
                 p.pct, memK(p.mem).c_str(), ms / 60000, (ms / 1000) % 60, (ms / 10) % 100, p.cmd.c_str());
  }
}

// top [-b] [-n count] [-d seconds]: typed at a prompt it refreshes until Ctrl-C (the job engine
// runs that loop, see lc_job.cpp); here, inside pipes and $(...), it prints one screen
static int cmd_top(ARGS) {
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-b") continue;
    if ((argv[i] == "-n" || argv[i] == "-d") && i + 1 < argc) { i++; continue; }
    out.println(F("usage: top [-b] [-n count] [-d seconds]   (Ctrl-C to quit)"));
    return 2;
  }
  topScreen(out);
  return 0;
}

// meminfo: where the RAM goes
static int cmd_meminfo(ARGS) {
  const uint32_t total = lcRamTotal(), stat = staticRam(), freeH = ESP.getFreeHeap();
  const uint32_t heap = stat ? total - stat : total;
  out.printf_P(PSTR("RAM (%u KB for programs)\n"), (unsigned)(total / 1024));
  if (stat) out.printf_P(PSTR("  static data (.data/.bss)  %7s\n"), memK(stat).c_str());
  out.printf_P(PSTR("  heap                      %7s\n"), memK(heap).c_str());
  out.printf_P(PSTR("    used                    %7s  %u%%\n"), memK(heap - freeH).c_str(), (unsigned)((heap - freeH) * 100 / heap));
  out.printf_P(PSTR("    free                    %7s\n"), memK(freeH).c_str());
  out.printf_P(PSTR("    largest free block      %7s  (fragmentation %u%%)\n"), memK(ESP.getMaxFreeBlockSize()).c_str(),
               ESP.getHeapFragmentation());
#ifndef HOST_MOCK
  out.printf_P(PSTR("  stack free (4 KB)         %7s\n"), memK(ESP.getFreeContStack()).c_str());
#endif
  out.println(F("\nHeap held by (approximate):"));
  int32_t sum = 0;
  int order[LC_MAX_PROCS], n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) order[n++] = i;
  for (int a = 1; a < n; a++)
    for (int b = a; b > 0 && procs[order[b]].mem > procs[order[b - 1]].mem; b--) { int t = order[b]; order[b] = order[b - 1]; order[b - 1] = t; }
  for (int k = 0; k < n; k++) {
    const Proc& p = procs[order[k]];
    if (p.mem <= 0) continue;
    out.printf_P(PSTR("  %7s  %-6d %s\n"), memK(p.mem).c_str(), p.pid, p.cmd.c_str());
    sum += p.mem;
  }
  if (shellMem > 0) { out.printf_P(PSTR("  %7s  -      login sessions\n"), memK(shellMem).c_str()); sum += shellMem; }
  int32_t rest = (int32_t)(heap - freeH) - sum;
  out.printf_P(PSTR("  %7s  -      system (WiFi, TCP/IP, boot-time setup)\n"), memK(rest).c_str());
  return 0;
}

static int sigNum(const String& a) {
  String x = a;
  x.toUpperCase();
  if (x.startsWith(F("SIG"))) x = x.substring(3);
  if (x == "KILL") return 9;
  if (x == "TERM") return 15;
  if (x == "INT") return 2;
  if (x == "HUP") return 1;
  if (x == "STOP" || x == "TSTP") return 19;
  if (x == "CONT") return 18;
  return x.toInt();
}

static bool mayKill(ShellCtx& s, Proc* p) { return s.user == "root" || (p && p->user == s.user); }

static int cmd_kill(ARGS) {
  int sig = 15, rc = 0, n = 0;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == "-l") { out.println(F("1 HUP  2 INT  9 KILL  15 TERM  18 CONT  19 STOP")); return 0; }
    if (argv[i] == "-s" && i + 1 < argc) { sig = sigNum(argv[++i]); continue; }
    if (argv[i].startsWith("-")) { sig = sigNum(argv[i].substring(1)); continue; }
    String a = argv[i];
    if (a.startsWith("%")) a = a.substring(1);
    int pid = a.toInt();
    n++;
    Proc* p = procFind(pid);
    if (!p) { out.println(String(F("kill: (")) + a + F(") - No such process")); rc = 1; continue; }
    if (pid == 1) { out.println(F("kill: cannot kill init")); rc = 1; continue; }
    if (!mayKill(s, p)) { out.println(String(F("kill: (")) + a + F(") - Operation not permitted")); rc = 1; continue; }
    if (curProc && pid == curProc->pid) { curProc->killed = true; continue; }
    procKill(pid, sig);
  }
  if (!n) { out.println(F("usage: kill [-9|-STOP|-CONT|-s SIG] <pid>...   (kill -l lists signals)")); return 2; }
  return rc;
}

static int cmd_killall(ARGS) {
  if (argc < 2) { out.println(F("usage: killall <name>")); return 2; }
  int n = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid || p.type == P_INIT || (curProc && p.pid == curProc->pid)) continue;
    String first = p.cmd;
    int sp = first.indexOf(' ');
    if (sp > 0) first = first.substring(0, sp);
    if ((first == argv[1] || fsBasename(first) == argv[1]) && mayKill(s, &p)) { procKill(p.pid, 15); n++; }
  }
  if (!n) { out.println(argv[1] + F(": no process found")); return 1; }
  return 0;
}

static int cmd_pidof(ARGS) {
  if (argc < 2) return 1;
  bool any = false;
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid) continue;
    String first = p.cmd;
    int sp = first.indexOf(' ');
    if (sp > 0) first = first.substring(0, sp);
    if (first == argv[1] || fsBasename(first) == argv[1]) { if (any) out.print(' '); out.print(p.pid); any = true; }
  }
  if (any) out.println();
  return any ? 0 : 1;
}

static int cmd_jobs(ARGS) {
  LcSession* t = sessionOf(s);
  int me = curProc ? curProc->pid : 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid || p.type != P_JOB || p.pid == me) continue;
    if (t && p.tty != t->idx) continue;
    if (curProc && p.ppid == me) continue;  // children of this statement
    if (t && p.ppid != t->pid) continue;     // only jobs started from this shell, not their children
    out.printf_P(PSTR("[%d]  %-8s %s\n"), p.pid, p.state == 'T' ? "Stopped" : "Running", p.cmd.c_str());
  }
  return 0;
}

static Proc* pickJob(ShellCtx& s, int argc, String* argv) {
  if (argc > 1) { String a = argv[1]; if (a.startsWith("%")) a = a.substring(1); return procFind(a.toInt()); }
  LcSession* t = sessionOf(s);
  Proc* best = nullptr;
  for (int i = 0; i < LC_MAX_PROCS; i++) {
    Proc& p = procs[i];
    if (!p.pid || p.type != P_JOB || (curProc && p.pid == curProc->pid)) continue;
    if (t && p.tty != t->idx) continue;
    if (!best || p.pid > best->pid) best = &p;
  }
  return best;
}

static int cmd_fg(ARGS) {
  LcSession* t = sessionOf(s);
  Proc* p = pickJob(s, argc, argv);
  if (!t || !p || p->type != P_JOB) { out.println(F("fg: no such job")); return 1; }
  out.println(p->cmd);
  t->pendingFg = p->pid;  // takes over the terminal when this command finishes
  return 0;
}

static int cmd_bg(ARGS) {
  Proc* p = pickJob(s, argc, argv);
  if (!p || p->type != P_JOB) { out.println(F("bg: no such job")); return 1; }
  p->fg = false;
  if (p->state == 'T') p->state = 'R';
  out.printf_P(PSTR("[%d]+ %s &\n"), p->pid, p->cmd.c_str());
  return 0;
}

static int cmd_service(ARGS) {
  if (argc < 2) {
    for (int i = 0; i < serviceCount; i++)
      out.printf_P(PSTR(" [ %s ]  %-8s %s\n"), services[i].pid ? "+" : "-", services[i].name,
                   serviceEnabled(services[i].name) ? "" : "(disabled at boot)");
    usvcList(out);
    return 0;
  }
  if (argc < 3) { out.println(F("usage: service <name> start|stop|restart|status|enable|disable|log")); return 1; }
  Service* sv = findService(argv[1]);
  if (!sv && usvcExists(argv[1])) {  // one of yours: /etc/services/<name>.conf
    if (argv[2] != "status" && argv[2] != "log" && !needRoot(s, out, "service")) return 1;
    return usvcCommand(argv[1], argv[2], out);
  }
  if (!sv) { out.println(String(F("service: unknown service ")) + argv[1]); return 1; }
  if (argv[2] == "status") { out.println(String(sv->name) + (sv->pid ? F(" is running") : F(" is stopped"))); return sv->pid ? 0 : 3; }
  if (!needRoot(s, out, "service")) return 1;
  if (argv[2] == "enable" || argv[2] == "disable") {
    serviceSetEnabled(argv[1], argv[2] == "enable");
    out.println(String(sv->name) + (argv[2] == "enable" ? String(F(" will start at boot")) : String(F(" will not start at boot (service ")) + argv[1] + F(" start runs it now)")));
    return 0;
  }
  if (argv[2] == "stop" || argv[2] == "restart") serviceStop(argv[1]);
  if (argv[2] == "start" || argv[2] == "restart") serviceStart(argv[1]);
  return 0;
}

static int cmd_rules(ARGS) {
  if (argc > 1 && argv[1] == "run" && !needRoot(s, out, "rules")) return 1;
#if LC_WITH_AUTO
  if (argc > 2 && argv[1] == "fire") {     // rules fire mqtt home/door open   rules fire ws - "text"
    if (!needRoot(s, out, "rules")) return 1;
    String key = argc > 3 && argv[3] != "-" ? argv[3] : String();
    if (autoEvent(argv[2].c_str(), key, "test", argc > 4 ? argv[4] : String())) return 0;
    out.println(F("rules: no \"on\" line for this (svcd reads the file every 2 seconds)"));
    return 1;
  }
#endif
  return rulesCommand(argc > 1 ? argv[1] : String(), out);
}

static int cmd_crontab(ARGS) {
  if (hasFlag(argc, argv, "-e")) {
    if (!needRoot(s, out, "crontab")) return 1;
    LcSession* t = sessionOf(s);
    if (!t) return 1;
    shellBeginEdit(*t, "/etc/crontab");
    return 0;
  }
  String t = fsReadFile("/etc/crontab");
  out.print(t);
  return 0;
}

static int cmd_nohup(ARGS) {
  if (argc < 2) { out.println(F("usage: nohup <command> [args]")); return 1; }
  String c;
  for (int i = 1; i < argc; i++) { if (i > 1) c += ' '; c += argv[i]; }
  Proc* p = jobSpawn(c, c, nullptr, s, 1, -1, false);
  if (!p) return 1;
  out.printf_P(PSTR("nohup: started pid %d (output discarded)\n"), p->pid);
  return 0;
}

// ---------------- users ----------------
static int cmd_passwd(ARGS) {
  String who = argc > 2 ? argv[1] : s.user;
  String pw = argc > 2 ? argv[2] : (argc > 1 ? argv[1] : String());
  if (!pw.length()) { out.println(F("usage: passwd [user] <new-password>")); return 1; }
  if (who != s.user && !needRoot(s, out, "passwd")) return 1;
  if (!authUserExists(who)) { out.println(String(F("passwd: user '")) + who + F("' does not exist")); return 1; }
  authSetPassword(who, pw);
  out.println(String(F("passwd: password updated for ")) + who);
  return 0;
}

static int cmd_useradd(ARGS) {
  if (argc < 3) { out.println(F("usage: useradd <user> <password>")); return 1; }
  if (!needRoot(s, out, "useradd")) return 1;
  if (authUserExists(argv[1])) { out.println(F("useradd: user exists")); return 1; }
  authSetPassword(argv[1], argv[2]);
  fsMkdirs(homeOf(argv[1]));
  out.println(String(F("useradd: created ")) + argv[1] + F(" (home ") + homeOf(argv[1]) + ")");
  return 0;
}

static int cmd_userdel(ARGS) {
  if (argc < 2) { out.println(F("usage: userdel <user>")); return 1; }
  if (!needRoot(s, out, "userdel")) return 1;
  if (!authDeleteUser(argv[1])) { out.println(String(F("userdel: cannot delete ")) + argv[1]); return 1; }
  String all = fsReadFile(F("/etc/group"));  // drop the user from every group
  for (int i = 0; i < (int)all.length();) {
    int e = all.indexOf('\n', i);
    if (e < 0) e = all.length();
    int c = all.indexOf(':', i);
    if (c > i && c < e) groupAddMember(all.substring(i, c), argv[1], false);
    i = e + 1;
  }
  return 0;
}

static int cmd_su(ARGS) {
  String who = argc > 1 ? argv[1] : String("root");
  if (s.user != "root") {
    if (argc < 3) { out.println(F("usage: su <user> <password>")); return 1; }
    if (!authCheck(who, argv[2])) { out.println(F("su: Authentication failure")); return 1; }
  } else if (!authUserExists(who)) { out.println(F("su: no such user")); return 1; }
  if (!s.suUser.length()) { s.suUser = s.user; s.suCwd = s.cwd; }
  s.user = who;
  s.cwd = homeOf(who);
  if (!LittleFS.exists(s.cwd)) fsMkdirs(s.cwd);
  return 0;
}

// ---------------- fun ----------------
static int cmd_liftfetch(ARGS) {
  FSInfo fi;
  fsInfo(fi);
  static const char l0[] PROGMEM = "\x1b[1;36m   _ _  __ _            _       \x1b[0m";
  static const char l1[] PROGMEM = "\x1b[1;36m  | (_)/ _| |_ ___ __ _| |_ ___ \x1b[0m";
  static const char l2[] PROGMEM = "\x1b[1;36m  | | |  _|  _/ __/ _` |  _/ -_)\x1b[0m";
  static const char l3[] PROGMEM = "\x1b[1;36m  |_|_|_|  \\__\\___\\__,_|\\__\\___|\x1b[0m";
  const char* logo[] = {l0, l1, l2, l3};
  int nj = 0;
  for (int i = 0; i < LC_MAX_PROCS; i++) if (procs[i].pid) nj++;
  String info[9] = {
    String(F("\x1b[1;32m")) + s.user + "@" + shellHostname() + F("\x1b[0m"),
    F("OS:      " LC_NAME " " LC_VERSION " (" LC_CODENAME ")"),
    String(F("Kernel:  esp8266 core ")) + ESP.getCoreVersion(),
    String(F("Uptime:  ")) + uptimeString(),
    String(F("Procs:   ")) + nj + F(" (cooperative multitasking)"),
    F("Shell:   lsh   Python: lpy"),
    String(F("CPU:     " LC_CPU_NAME " @ ")) + ESP.getCpuFreqMHz() + F(" MHz"),
    String(F("Memory:  ")) + (ESP.getFreeHeap() / 1024) + F("K free of " LC_STR(LC_RAM_KB) "K"),
    String(F("Disk:    ")) + humanSize(fi.usedBytes) + " / " + humanSize(fi.totalBytes) + F("   IP: ") +
        (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String(F("offline"))),
  };
  out.println();
  for (int i = 0; i < 9; i++) {
    if (i < 4) out.print(FPSTR(logo[i])); else out.print(F("                                "));
    out.print(F("   "));
    out.println(info[i]);
  }
  out.println();
  return 0;
}

// ---------------- command table ----------------
// defined in lc_cmds_text.cpp
int cmd_head(ARGS); int cmd_tail(ARGS); int cmd_wc(ARGS); int cmd_grep(ARGS); int cmd_hexdump(ARGS);
int cmd_sort(ARGS); int cmd_uniq(ARGS); int cmd_cut(ARGS); int cmd_tr(ARGS); int cmd_rev(ARGS);
int cmd_tee(ARGS); int cmd_nl(ARGS); int cmd_basename(ARGS); int cmd_dirname(ARGS); int cmd_seq(ARGS);
int cmd_printf(ARGS); int cmd_expr(ARGS); int cmd_test(ARGS); int cmd_which(ARGS); int cmd_md5sum(ARGS);
int cmd_sha1sum(ARGS); int cmd_alias(ARGS); int cmd_unalias(ARGS); int cmd_lscpu(ARGS); int cmd_sha256sum(ARGS); int cmd_sed(ARGS); int cmd_tac(ARGS); int cmd_cmp(ARGS); int cmd_paste(ARGS); int cmd_shuf(ARGS); int cmd_realpath(ARGS); int cmd_mktemp(ARGS); int cmd_diff(ARGS); int cmd_xargs(ARGS); int cmd_yes(ARGS); int cmd_watch(ARGS); int cmd_chmod(ARGS); int cmd_chown(ARGS); int cmd_chgrp(ARGS); int cmd_groups(ARGS); int cmd_groupadd(ARGS); int cmd_groupdel(ARGS); int cmd_usermod(ARGS); int cmd_tar(ARGS); int cmd_backup(ARGS); int cmd_restore(ARGS); int cmd_crashlog(ARGS); int cmd_watchdog(ARGS); int cmd_devmem(ARGS); int cmd_memdump(ARGS); int cmd_regs(ARGS); int cmd_flashread(ARGS); int cmd_dht(ARGS); int cmd_ds18b20(ARGS); int cmd_neopixel(ARGS); int cmd_spi(ARGS); int cmd_rtcmem(ARGS); int cmd_deepsleep(ARGS);
int cmd_base64(ARGS); int cmd_cal(ARGS);
// defined in lc_cmds_net.cpp
int cmd_display(ARGS); int cmd_ir(ARGS); int cmd_stepper(ARGS); int cmd_encoder(ARGS); int cmd_touchread(ARGS); int cmd_ble(ARGS); int cmd_secret(ARGS);
int cmd_ifconfig(ARGS); int cmd_wifi(ARGS); int cmd_nslookup(ARGS); int cmd_ping(ARGS); int cmd_wget(ARGS);
int cmd_curl(ARGS); int cmd_ota(ARGS); int cmd_mqtt(ARGS); int cmd_vncpasswd(ARGS); int cmd_gpio(ARGS); int cmd_adc(ARGS); int cmd_led(ARGS);
int cmd_tone(ARGS); int cmd_servo(ARGS); int cmd_i2cdetect(ARGS); int cmd_i2cget(ARGS); int cmd_i2cset(ARGS);
int cmd_ai(ARGS); int cmd_httpd(ARGS);
int cmd_apt(ARGS);  // lc_apt.cpp
int cmd_git(ARGS);  // lc_git.cpp
#if LC_WITH_LINK
int cmd_uart(ARGS); int cmd_espnow(ARGS); int cmd_ws(ARGS); int cmd_usb(ARGS);  // lc_link.cpp
#endif
#if LC_WITH_BUS
int cmd_modbus(ARGS); int cmd_coap(ARGS); int cmd_can(ARGS);  // lc_bus.cpp
#endif
#if LC_WITH_AUDIO
int cmd_audio(ARGS);  // lc_audio.cpp
#endif
#if LC_WITH_CLUSTER
int cmd_cluster(ARGS);  // lc_cluster.cpp
#endif
#if LC_WITH_ENGINES
int cmd_engine(ARGS);  // lc_engine.cpp
#endif
#if LC_WITH_NETTOOLS
int cmd_arp(ARGS); int cmd_netstat(ARGS); int cmd_nettool(ARGS); int cmd_wol(ARGS);  // lc_nettools.cpp
#endif
int cmd_ulimit(ARGS); int cmd_quota(ARGS);  // lc_limits.cpp
static int cmd_help(ARGS);
static int cmd_apps(ARGS);
static int cmd_noop(ARGS) { return 0; }  // keywords handled by the interpreter

// python / sh used inside a pipe or redirection (e.g. python app.py | grep x) run here, synchronously
static int cmd_python(ARGS) {
  if (argc < 2) { out.println(F("usage: python <file.py> [args...]  |  python -c 'code'")); return 2; }
  if (argv[1] == "-c" && argc > 2) return lpyRunSync(argv[2], s, out, argv + 2, argc - 2);
  String path = P(argv[1]);
  if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("python: can't open file '")) + argv[1] + "'"); return 2; }
  return lpyRunSync(fsReadFile(path), s, out, argv + 1, argc - 1);
}
static int cmd_basic(ARGS) {
  if (argc < 2) { out.println(F("usage: basic <file.bas>  (or just `basic` at the prompt for interactive mode)")); return 2; }
  String path = P(argv[1]);
  if (!LittleFS.exists(path) && LittleFS.exists(path + F(".bas"))) path += ".bas";
  if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("basic: can't open file '")) + argv[1] + "'"); return 2; }
  if (!chkRead(s, out, "basic", path)) return 1;
  return basicRunSync(fsReadFile(path), s, out);
}
#if LC_WITH_LUA
static int cmd_lua(ARGS) {
  if (argc < 2) { out.println(F("usage: lua file.lua [args]  or  lua -e 'code'")); return 1; }
  if (argv[1] == "-e" && argc > 2) return lpyRunSyncLua(argv[2], s, out, argv + 2, argc - 2);
  String path = P(argv[1]);
  if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("lua: cannot open ")) + argv[1]); return 1; }
  if (!chkRead(s, out, "lua", path)) return 1;
  return lpyRunSyncLua(fsReadFile(path), s, out, argv + 1, argc - 1);
}
#endif
static int cmd_sh(ARGS) {
  if (argc < 2) { if (in) return jobRunSync(*in, s, out); out.println(F("usage: sh <script> [args...]")); return 2; }
  if (argv[1] == "-c" && argc > 2) return jobRunSync(argv[2], s, out, argv + 2, argc - 2);
  String path = P(argv[1]);
  if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("sh: ")) + argv[1] + F(": No such file")); return 127; }
  return jobRunSync(fsReadFile(path), s, out, argv + 1, argc - 1);
}

const BuiltinCmd commands[] PROGMEM = {
  {"help", cmd_help}, {"ls", cmd_ls}, {"cd", cmd_cd}, {"pwd", cmd_pwd}, {"cat", cmd_cat},
  {"echo", cmd_echo}, {"touch", cmd_touch}, {"mkdir", cmd_mkdir}, {"rm", cmd_rm}, {"rmdir", cmd_rmdir},
  {"cp", cmd_cp}, {"mv", cmd_mv}, {"tree", cmd_tree}, {"find", cmd_find}, {"du", cmd_du}, {"stat", cmd_stat},
  {"head", cmd_head}, {"tail", cmd_tail}, {"wc", cmd_wc}, {"grep", cmd_grep}, {"hexdump", cmd_hexdump},
  {"sort", cmd_sort}, {"uniq", cmd_uniq}, {"cut", cmd_cut}, {"tr", cmd_tr}, {"rev", cmd_rev},
  {"tee", cmd_tee}, {"nl", cmd_nl}, {"diff", cmd_diff}, {"xargs", cmd_xargs}, {"yes", cmd_yes},
  {"base64", cmd_base64}, {"md5sum", cmd_md5sum}, {"sha1sum", cmd_sha1sum}, {"sha256sum", cmd_sha256sum},
  {"sed", cmd_sed}, {"tac", cmd_tac}, {"cmp", cmd_cmp}, {"paste", cmd_paste}, {"shuf", cmd_shuf}, {"realpath", cmd_realpath},
  {"mktemp", cmd_mktemp},
  {"basename", cmd_basename}, {"dirname", cmd_dirname}, {"seq", cmd_seq}, {"printf", cmd_printf},
  {"expr", cmd_expr}, {"test", cmd_test}, {"[", cmd_test}, {"true", cmd_true}, {"false", cmd_false},
  {"which", cmd_which}, {"type", cmd_which}, {"edit", cmd_edit}, {"vi", cmd_edit},
#if LC_WITH_NANO
  {"nano", cmd_nano},
#endif
  {"sh", cmd_sh}, {"source", cmd_sh}, {".", cmd_sh}, {"read", cmd_noop}, {"wait", cmd_noop},
  {"python", cmd_python}, {"python3", cmd_python}, {"lpy", cmd_python}, {"basic", cmd_basic},
#if LC_WITH_LUA
  {"lua", cmd_lua},
#endif
 
  {"uname", cmd_uname}, {"hostname", cmd_hostname}, {"uptime", cmd_uptime}, {"free", cmd_free},
  {"df", cmd_df}, {"mount", cmd_mount}, {"umount", cmd_umount}, {"dmesg", cmd_dmesg}, {"date", cmd_date}, {"cal", cmd_cal},
  {"env", cmd_env}, {"printenv", cmd_env}, {"export", cmd_export}, {"unset", cmd_unset}, {"alias", cmd_alias}, {"unalias", cmd_unalias},
  {"history", cmd_history}, {"clear", cmd_clear}, {"sleep", cmd_sleep}, {"time", cmd_time}, {"watch", cmd_watch},
  {"sync", cmd_sync}, {"nproc", cmd_nproc}, {"lscpu", cmd_lscpu}, {"cpufreq", cmd_cpufreq}, {"logger", cmd_logger},
  {"ps", cmd_ps}, {"top", cmd_top}, {"meminfo", cmd_meminfo}, {"crashlog", cmd_crashlog}, {"tar", cmd_tar}, {"chmod", cmd_chmod}, {"chown", cmd_chown}, {"chgrp", cmd_chgrp}, {"groups", cmd_groups}, {"groupadd", cmd_groupadd}, {"groupdel", cmd_groupdel}, {"usermod", cmd_usermod}, {"backup", cmd_backup}, {"restore", cmd_restore}, {"watchdog", cmd_watchdog}, {"devmem", cmd_devmem}, {"memdump", cmd_memdump}, {"regs", cmd_regs}, {"flashread", cmd_flashread}, {"rtcmem", cmd_rtcmem}, {"deepsleep", cmd_deepsleep}, {"kill", cmd_kill}, {"killall", cmd_killall}, {"pidof", cmd_pidof},
  {"jobs", cmd_jobs}, {"fg", cmd_fg}, {"bg", cmd_bg}, {"nohup", cmd_nohup}, {"service", cmd_service},
  {"crontab", cmd_crontab}, {"rules", cmd_rules},
#if LC_WITH_LIMITS
  {"ulimit", cmd_ulimit}, {"quota", cmd_quota},
#endif
  {"whoami", cmd_whoami}, {"id", cmd_id}, {"who", cmd_who}, {"passwd", cmd_passwd}, {"useradd", cmd_useradd},
  {"userdel", cmd_userdel}, {"su", cmd_su},
  {"ifconfig", cmd_ifconfig}, {"ip", cmd_ifconfig}, {"wifi", cmd_wifi}, {"nslookup", cmd_nslookup},
  {"ping", cmd_ping}, {"wget", cmd_wget}, {"curl", cmd_curl}, {"httpd", cmd_httpd}, {"ota", cmd_ota}, {"mqtt", cmd_mqtt},
#if LC_WITH_VNC
  {"vncpasswd", cmd_vncpasswd},
#endif
  {"ai", cmd_ai}, {"apt", cmd_apt}, {"apt-get", cmd_apt},
#if LC_WITH_GIT
  {"git", cmd_git},
#endif
  {"gpio", cmd_gpio}, {"adc", cmd_adc}, {"led", cmd_led}, {"tone", cmd_tone}, {"servo", cmd_servo},
  {"i2cdetect", cmd_i2cdetect}, {"i2cget", cmd_i2cget}, {"i2cset", cmd_i2cset}, {"spi", cmd_spi},
#if LC_WITH_SENSORS
  {"dht", cmd_dht}, {"ds18b20", cmd_ds18b20}, {"neopixel", cmd_neopixel},
#endif
#if LC_WITH_DISPLAY
  {"display", cmd_display},
#endif
#if LC_WITH_IO2
  {"ir", cmd_ir}, {"stepper", cmd_stepper}, {"encoder", cmd_encoder},
#endif
#if defined(LC_ESP32)
  {"touchread", cmd_touchread},
#endif
#if LC_WITH_BLE
  {"ble", cmd_ble},
#endif
#if LC_WITH_SECRET
  {"secret", cmd_secret},
#endif
#if LC_WITH_LINK
  {"uart", cmd_uart}, {"espnow", cmd_espnow}, {"ws", cmd_ws},
#endif
#if LC_WITH_USB
  {"usb", cmd_usb},
#endif
#if LC_WITH_BUS
  {"modbus", cmd_modbus}, {"coap", cmd_coap}, {"can", cmd_can},
#endif
#if LC_WITH_AUDIO
  {"audio", cmd_audio},
#endif
#if LC_WITH_CLUSTER
  {"cluster", cmd_cluster},
#endif
#if LC_WITH_ENGINES
  {"js", cmd_engine}, {"wasm", cmd_engine}, {"sqlite", cmd_engine},
#endif
#if LC_WITH_NETTOOLS
  {"arp", cmd_arp}, {"netstat", cmd_netstat}, {"nmap", cmd_nettool}, {"traceroute", cmd_nettool}, {"dig", cmd_nettool},
  {"nc", cmd_nettool}, {"iperf", cmd_nettool}, {"wol", cmd_wol},
#endif
  {"mkfs", cmd_mkfs}, {"reboot", cmd_reboot}, {"poweroff", cmd_poweroff}, {"liftfetch", cmd_liftfetch},
  {"apps", cmd_apps}, {"exit", cmd_exit}, {"logout", cmd_exit},
};
const int commandCount = sizeof(commands) / sizeof(commands[0]);

static const char HELP[] PROGMEM =
  "files      ls cd pwd cat touch mkdir rm rmdir cp mv tree find du stat edit nano tar backup restore chmod chown chgrp\n"
  "text       echo printf head tail wc grep sed sort uniq cut tr rev tac tee nl diff cmp paste shuf\n"
  "           hexdump base64 md5sum sha1sum sha256sum xargs yes seq basename dirname realpath mktemp\n"
  "shell      sh source read test [ expr true false which export unset env alias unalias\n"
  "           history clear sleep time watch exit logout\n"
  "processes  ps top kill killall pidof jobs fg bg wait nohup service crontab rules\n"
  "system     uname hostname uptime free meminfo df mount umount secret dmesg crashlog watchdog date cal sync nproc lscpu cpufreq\n"
  "           logger reboot poweroff mkfs liftfetch\n"
  "low level  devmem memdump regs flashread rtcmem deepsleep\n"
  "users      whoami id who passwd useradd userdel usermod groups groupadd groupdel su vncpasswd ulimit quota\n"
  "network    ifconfig wifi nslookup ping wget curl httpd ota mqtt ai\n"
#if LC_WITH_NETTOOLS
  "           arp netstat nmap traceroute dig nc iperf wol\n"
#endif
#if LC_WITH_LINK
  "devices    uart espnow ws"
#if LC_WITH_USB
  " usb"
#endif
#if LC_WITH_BUS
  " modbus coap can"
#endif
#if LC_WITH_AUDIO
  " audio"
#endif
  "\n"
#endif
#if LC_WITH_ENGINES
  "programs   js wasm sqlite\n"
#endif
#if LC_WITH_CLUSTER
  "boards     cluster [join|nodes|run|map|push]\n"
#endif
  "hardware   gpio [readall|mode|write|toggle|read|pwm|edge|count|wait|pulse|shiftout|shiftin] adc led\n"
  "           tone servo i2cdetect i2cget i2cset spi dht ds18b20 neopixel display ir stepper encoder\n"
#if defined(LC_ESP32)
  "           touchread ble\n"
#endif
  "packages   apt update | install | remove | list | search | show | upgrade\n"
  "           git clone owner/repo [dir] [-p path] | git pull | git status | git log\n"
  "programs   python <file.py>   basic [file.bas]   lua <file.lua>   apps (C++ programs built into the firmware)\n"
  "\n"
  "lsh syntax: a | b   a > f   a >> f   a < f   a; b   a && b   a || b   cmd &\n"
  "  if/elif/else/fi  while/until/do/done  for x in ...; do ...; done  break  f() { ...; }  alias\n"
  "  $VAR $1 $# $? $! $$  $(cmd)  $((1+2))  *.txt  'quotes' \"quotes\"\n"
  "keys: Tab complete  Up/Down history  Ctrl-C stop  Ctrl-Z suspend  Ctrl-D logout\n";

static int cmd_help(ARGS) {
  out.println(F(LC_NAME " " LC_VERSION " - built-in commands"));
  out.print(FPSTR(HELP));
  return 0;
}

static int cmd_apps(ARGS) {
  int n = 0;
  for (LcApp* a = lcApps; a; a = a->next) { out.printf_P(PSTR("  %-12s %s\n"), a->cmd.name, a->help); n++; }
  if (!n) out.println(F("no C++ apps built in (add app_<name>.cpp, see lc_app.h)"));
  return 0;
}
