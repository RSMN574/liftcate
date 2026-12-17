// lc_tar.cpp : tar (ustar, no compression) plus backup / restore of the settings
//   tar -cf out.tar <paths...>     tar -xf in.tar [-C dir]     tar -tf in.tar     (-v lists)
//   backup [file]   -> /root/backup-<date>.tar with /etc /root /home /lib
//   restore <file>  -> unpacks it over / (then reboot)
#include <Arduino.h>
#include <LittleFS.h>
#include <time.h>
#include "lc_cmds.h"
#include "lc_fs.h"
#include "lc_kernel.h"

static void octal(char* dst, int len, uint32_t v) {  // len includes the NUL
  dst[len - 1] = 0;
  for (int i = len - 2; i >= 0; i--) { dst[i] = '0' + (v & 7); v >>= 3; }
}
static uint32_t unoctal(const char* s, int len) {
  uint32_t v = 0;
  for (int i = 0; i < len && s[i]; i++) if (s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i] - '0');
  return v;
}

static bool header(File& out, const String& name, uint32_t size, bool dir, uint32_t mtime) {
  uint8_t h[512];
  memset(h, 0, sizeof(h));
  String n = name.startsWith("/") ? name.substring(1) : name;
  if (dir && !n.endsWith("/")) n += '/';
  if (n.length() > 99) {  // ustar prefix field for long paths
    int cut = n.lastIndexOf('/', n.length() - 2 - (dir ? 0 : 0));
    while (cut > 0 && (n.length() - cut - 1 > 99 || cut > 154)) cut = n.lastIndexOf('/', cut - 1);
    if (cut <= 0) return false;
    memcpy(h + 345, n.c_str(), cut);
    n = n.substring(cut + 1);
  }
  memcpy(h, n.c_str(), n.length());
  octal((char*)h + 100, 8, dir ? 0755 : 0644);
  octal((char*)h + 108, 8, 0);
  octal((char*)h + 116, 8, 0);
  octal((char*)h + 124, 12, dir ? 0 : size);
  octal((char*)h + 136, 12, mtime);
  memset(h + 148, ' ', 8);
  h[156] = dir ? '5' : '0';
  memcpy(h + 257, "ustar", 6);
  memcpy(h + 263, "00", 2);
  memcpy(h + 265, "root", 4);
  memcpy(h + 297, "root", 4);
  uint32_t sum = 0;
  for (int i = 0; i < 512; i++) sum += h[i];
  octal((char*)h + 148, 7, sum);
  h[155] = ' ';
  return out.write(h, 512) == 512;
}

static bool addPath(File& out, const String& path, bool verbose, Print& con, const String& skip, int& count) {
  if (path == skip) return true;
  if (fsIsDir(path)) {
    if (path != "/" && !header(out, path, 0, true, 0)) return false;
    if (verbose) con.println(path + "/");
    count++;
    fs::Dir d = LittleFS.openDir(path);
    std::vector<String> names;
    while (d.next()) names.push_back(fsJoin(path, d.fileName()));
    for (auto& n : names) {
      if (n == "/proc" || n == "/tmp") continue;
      if (!addPath(out, n, verbose, con, skip, count)) return false;
      lcIdle();
    }
    return true;
  }
  File f = LittleFS.open(path, "r");
  if (!f) { con.println(String(F("tar: cannot read ")) + path); return true; }
  if (!header(out, path, f.size(), false, f.getLastWrite())) return false;
  uint8_t buf[256];
  uint32_t total = 0;
  for (;;) {
    int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    if (out.write(buf, n) != (size_t)n) return false;
    total += n;
  }
  f.close();
  uint32_t pad = (512 - total % 512) % 512;
  memset(buf, 0, sizeof(buf));
  while (pad) { uint32_t k = pad > sizeof(buf) ? sizeof(buf) : pad; out.write(buf, k); pad -= k; }
  if (verbose) con.println(path);
  count++;
  return true;
}

static int tarCreate(ShellCtx& s, Print& out, const String& file, std::vector<String>& paths, bool verbose) {
  if (!chkWrite(s, out, "tar", file)) return 1;
  File o = LittleFS.open(file, "w");
  if (!o) { out.println(String(F("tar: cannot create ")) + file); return 1; }
  permCreated(s.user, file);
  int count = 0;
  bool ok = true;
  for (auto& p : paths) {
    if (!LittleFS.exists(p)) { out.println(String(F("tar: ")) + p + F(": No such file")); continue; }
    if (!chkRead(s, out, "tar", p)) continue;
    if (!addPath(o, p, verbose, out, file, count)) { ok = false; break; }
  }
  uint8_t z[512];
  memset(z, 0, sizeof(z));
  o.write(z, 512);
  o.write(z, 512);
  size_t size = o.size();
  o.close();
  if (!ok) { out.println(F("tar: write failed (disk full?)")); fsRemove(file); return 1; }
  out.printf_P(PSTR("%d entries, %u bytes -> %s\n"), count, (unsigned)size, file.c_str());
  return 0;
}

// list (extract == false) or extract into dir
static int tarRead(ShellCtx& s, Print& out, const String& file, const String& dir, bool extract, bool verbose) {
  if (LittleFS.exists(file) && !chkRead(s, out, "tar", file)) return 1;
  File in = LittleFS.open(file, "r");
  if (!in) { out.println(String(F("tar: cannot open ")) + file); return 1; }
  uint8_t h[512];
  int count = 0, rc = 0;
  while (in.read(h, 512) == 512) {
    if (!h[0]) break;  // end of archive
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++) sum += (i >= 148 && i < 156) ? ' ' : h[i];
    if (sum != unoctal((char*)h + 148, 8)) { out.println(F("tar: not a tar file (bad checksum)")); rc = 1; break; }
    String name;
    if (h[345]) { char p[156]; memcpy(p, h + 345, 155); p[155] = 0; name = String(p) + '/'; }
    char n[101];
    memcpy(n, h, 100);
    n[100] = 0;
    name += n;
    uint32_t size = unoctal((char*)h + 124, 12);
    char type = h[156];
    bool isDir = type == '5' || name.endsWith("/");
    if (name.endsWith("/")) name.remove(name.length() - 1);
    uint32_t skip = (size + 511) / 512 * 512;
    String target = fsResolve(dir, dir, name.startsWith("/") ? name.substring(1) : name);
    bool safe = name.indexOf("..") < 0 && target.length() > 1;
    if (!extract) {
      if (verbose) out.printf_P(PSTR("%c %8u %s\n"), isDir ? 'd' : '-', (unsigned)size, name.c_str());
      else out.println(name);
    } else if (!safe) {
      out.println(String(F("tar: skipping unsafe path ")) + name);
    } else if (!permCanWrite(s.user, target) && !(isDir && LittleFS.exists(target))) {
      out.println(String(F("tar: ")) + target + F(": permission denied"));
      rc = 1;
    } else if (isDir) {
      if (!LittleFS.exists(target)) { fsMkdirs(target); permCreated(s.user, target); }
      if (verbose) out.println(target + "/");
    } else if (type == '0' || type == 0) {
      fsMkdirs(fsDirname(target));
      bool isNew = !LittleFS.exists(target);
      File o = LittleFS.open(target, "w");
      if (o && isNew) permCreated(s.user, target);
      if (!o) { out.println(String(F("tar: cannot write ")) + target); rc = 1; }
      uint8_t buf[256];
      uint32_t left = size;
      while (left) {
        int k = in.read(buf, left > sizeof(buf) ? sizeof(buf) : left);
        if (k <= 0) break;
        if (o) o.write(buf, k);
        left -= k;
      }
      if (o) o.close();
      skip -= size;
      if (verbose) out.println(target);
      lcIdle();
    }
    count++;
    in.seek(in.position() + skip, SeekSet);
  }
  in.close();
  if (extract && !rc) out.printf_P(PSTR("%d entries extracted to %s\n"), count, dir.c_str());
  return rc;
}

int cmd_tar(ARGS) {
  (void)in;
  char mode = 0;
  bool verbose = false;
  String file, dir = s.cwd;
  std::vector<String> paths;
  for (int i = 1; i < argc; i++) {
    String a = argv[i];
    if (a == "-C" && i + 1 < argc) { dir = P(argv[++i]); continue; }
    if (i == 1 && !a.startsWith("-") && a.indexOf('f') >= 0) a = "-" + a;  // tar cvf x.tar ...
    if (a.startsWith("-") && a.length() > 1 && !file.length()) {
      for (unsigned k = 1; k < a.length(); k++) {
        char c = a[k];
        if (c == 'c' || c == 'x' || c == 't') mode = c;
        else if (c == 'v') verbose = true;
        else if (c == 'f') { if (i + 1 < argc) file = P(argv[++i]); }
        else if (c == 'z') { out.println(F("tar: compression is not supported")); return 2; }
      }
      continue;
    }
    paths.push_back(P(a));
  }
  if (!mode || !file.length()) {
    out.println(F("usage: tar -cf out.tar <paths...> | tar -xf in.tar [-C dir] | tar -tf in.tar   (-v: list files)"));
    return 2;
  }
  if (mode == 'c') {
    if (paths.empty()) { out.println(F("tar: nothing to archive")); return 2; }
    return tarCreate(s, out, file, paths, verbose);
  }
  return tarRead(s, out, file, dir, mode == 'x', verbose);
}

int cmd_backup(ARGS) {
  (void)in;
  if (!needRoot(s, out, "backup")) return 1;
  String file;
  if (argc > 1) file = P(argv[1]);
  else {
    time_t now = time(nullptr);
    char d[16] = "";
    if (now > 1600000000) strftime(d, sizeof(d), "%Y%m%d", localtime(&now));
    else snprintf_P(d, sizeof(d), PSTR("%lu"), millis() / 1000);
    file = String(F("/root/backup-")) + d + F(".tar");
  }
  std::vector<String> paths;
  const char* dirs[] = {"/etc", "/root", "/home", "/lib"};
  for (auto d : dirs) if (LittleFS.exists(d)) paths.push_back(d);
  int rc = tarCreate(s, out, file, paths, false);
  if (!rc) out.println(F("download it from the web page /files, with scp, or keep it for: restore <file>"));
  return rc;
}

int cmd_restore(ARGS) {
  (void)in;
  if (!needRoot(s, out, "restore")) return 1;
  if (argc < 2) { out.println(F("usage: restore <backup.tar>   (unpacks /etc /root /home /lib, then reboot)")); return 2; }
  int rc = tarRead(s, out, P(argv[1]), "/", true, false);
  if (!rc) out.println(F("restore: done. Type 'reboot' to use the restored settings."));
  return rc;
}
