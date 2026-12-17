// lc_apt.cpp : apt, a small package manager.
//
// A package is one text file, <name>.pkg, holding a header and the files it installs:
//
//   Package: hello
//   Version: 1.0
//   Description: prints a greeting
//   Depends: libfoo
//   === /bin/hello
//   #!/bin/python
//   print("hello")
//   === /lib/hello_util.py
//   ...
//
// A repository is a folder on a web server with index.txt (one "name|version|description|depends"
// line per package) and the .pkg files. Sources are listed in /etc/apt/sources.list, one URL per line.
// apt keeps its state in /var/lib/apt: the downloaded index and <name>.list (version + installed files).
#include "lc_cmds.h"

int netFetchFile(ShellCtx& s, Print& out, const String& url, const String& path, bool quiet, bool insecure);

static const char APT_DIR[] = "/var/lib/apt";
static const char APT_SOURCES[] = "/etc/apt/sources.list";
static const char APT_DEFAULT_SOURCE[] PROGMEM = "https://raw.githubusercontent.com/RSMN574/liftcate/main/packages\n";

struct PkgInfo { String name, version, desc, deps, source; };

static String lineField(const String& line, int idx) {
  int st = 0;
  for (int i = 0; i < idx; i++) { st = line.indexOf('|', st); if (st < 0) return String(); st++; }
  int e = line.indexOf('|', st);
  String f = line.substring(st, e < 0 ? line.length() : e);
  f.trim();
  return f;
}

static std::vector<String> aptSources() {
  String txt = fsReadFile(APT_SOURCES);
  if (!txt.length()) { txt = FPSTR(APT_DEFAULT_SOURCE); fsMkdirs("/etc/apt"); fsWriteFile(APT_SOURCES, txt); }
  std::vector<String> v;
  int st = 0;
  while (st < (int)txt.length()) {
    int e = txt.indexOf('\n', st);
    if (e < 0) e = txt.length();
    String l = txt.substring(st, e);
    l.trim();
    if (l.length() && l[0] != '#') { while (l.endsWith("/")) l.remove(l.length() - 1); v.push_back(l); }
    st = e + 1;
  }
  return v;
}

// every package in the downloaded index (source url appended as a 5th field by apt update)
static std::vector<PkgInfo> aptIndex() {
  std::vector<PkgInfo> v;
  String txt = fsReadFile(String(APT_DIR) + F("/index"));
  int st = 0;
  while (st < (int)txt.length()) {
    int e = txt.indexOf('\n', st);
    if (e < 0) e = txt.length();
    String l = txt.substring(st, e);
    st = e + 1;
    l.trim();
    if (!l.length() || l[0] == '#') continue;
    PkgInfo p;
    p.name = lineField(l, 0);
    p.version = lineField(l, 1);
    p.desc = lineField(l, 2);
    p.deps = lineField(l, 3);
    p.source = lineField(l, 4);
    if (p.name.length()) v.push_back(p);
  }
  return v;
}
static const PkgInfo* findPkg(const std::vector<PkgInfo>& idx, const String& name) {
  for (auto& p : idx) if (p.name == name) return &p;
  return nullptr;
}
static String listPath(const String& name) { return String(APT_DIR) + "/" + name + F(".list"); }
static String installedVersion(const String& name) {
  String t = fsReadFile(listPath(name));
  if (!t.startsWith(F("Version: "))) return String();
  int e = t.indexOf('\n');
  return t.substring(9, e < 0 ? t.length() : e);
}
static bool validName(const String& n) {
  if (!n.length() || n.length() > 32) return false;
  for (unsigned i = 0; i < n.length(); i++) if (!isalnum((unsigned char)n[i]) && !strchr("-_.+", n[i])) return false;
  return n[0] != '.';
}
// "1.10" > "1.9"
static int verCmp(const String& a, const String& b) {
  unsigned i = 0, j = 0;
  while (i < a.length() || j < b.length()) {
    long x = 0, y = 0;
    while (i < a.length() && isdigit((unsigned char)a[i])) x = x * 10 + (a[i++] - '0');
    while (j < b.length() && isdigit((unsigned char)b[j])) y = y * 10 + (b[j++] - '0');
    if (x != y) return x < y ? -1 : 1;
    if (i < a.length() && j < b.length() && a[i] != b[j]) return a[i] < b[j] ? -1 : 1;
    if (i < a.length()) i++;
    if (j < b.length()) j++;
  }
  return 0;
}

// installs one bundle file; returns false on a bad package
static bool installBundle(Print& out, const String& bundle, const String& expectName, String& name) {
  String txt = fsReadFile(bundle);
  if (!txt.length()) { out.println(F("E: empty package file")); return false; }
  String version;
  std::vector<String> files;
  // pass 1: header and sanity checks
  int st = 0;
  bool body = false;
  while (st < (int)txt.length()) {
    int e = txt.indexOf('\n', st);
    if (e < 0) e = txt.length();
    String l = txt.substring(st, e);
    st = e + 1;
    if (l.endsWith("\r")) l.remove(l.length() - 1);
    if (l.startsWith(F("=== "))) {
      String f = l.substring(4);
      f.trim();
      if (!f.startsWith("/") || f.indexOf("..") >= 0 || f.startsWith(F("/etc/passwd")) || f.startsWith(F("/etc/shadow")) ||
          f.startsWith(F("/var/lib/apt")) || f.startsWith(F("/proc")) || f.startsWith(F("/dev"))) {
        out.println(String(F("E: refusing to install to ")) + f);
        return false;
      }
      files.push_back(f);
      body = true;
      continue;
    }
    if (body) continue;
    if (l.startsWith(F("Package:"))) { name = l.substring(8); name.trim(); }
    else if (l.startsWith(F("Version:"))) { version = l.substring(8); version.trim(); }
  }
  if (!validName(name) || (expectName.length() && name != expectName)) { out.println(F("E: bad package header")); return false; }
  // pass 2: write the files
  String list = "Version: " + version + "\n";
  st = 0;
  String cur, data;
  auto flush = [&]() {
    if (!cur.length()) return;
    int sl = cur.lastIndexOf('/');
    if (sl > 0) fsMkdirs(cur.substring(0, sl));
    fsWriteFile(cur, data);
    list += cur + "\n";
  };
  while (st < (int)txt.length()) {
    int e = txt.indexOf('\n', st);
    int en = e < 0 ? txt.length() : e + 1;
    String l = txt.substring(st, en);
    st = en;
    if (l.startsWith(F("=== "))) {
      flush();
      cur = l.substring(4);
      cur.trim();
      data = String();
      continue;
    }
    if (cur.length()) data += l;
  }
  flush();
  fsMkdirs(APT_DIR);
  fsWriteFile(listPath(name), list);
  out.printf_P(PSTR("Setting up %s (%s): %d file(s)\n"), name.c_str(), version.c_str(), (int)files.size());
  return true;
}

static bool aptRemoveOne(Print& out, const String& name, bool quiet) {
  String t = fsReadFile(listPath(name));
  if (!t.length()) { if (!quiet) out.println(String(F("E: package '")) + name + F("' is not installed")); return false; }
  int st = t.indexOf('\n') + 1, n = 0;
  while (st > 0 && st < (int)t.length()) {
    int e = t.indexOf('\n', st);
    if (e < 0) e = t.length();
    String f = t.substring(st, e);
    st = e + 1;
    f.trim();
    if (f.length() && LittleFS.exists(f) && !fsIsDir(f)) { fsRemove(f); n++; }
  }
  fsRemove(listPath(name));
  if (!quiet) out.printf_P(PSTR("Removing %s: %d file(s)\n"), name.c_str(), n);
  return true;
}

static bool aptInstallOne(ShellCtx& s, Print& out, const std::vector<PkgInfo>& idx, const String& name,
                          bool insecure, std::vector<String>& done, int depth) {
  for (auto& d : done) if (d == name) return true;
  done.push_back(name);
  const PkgInfo* p = findPkg(idx, name);
  if (!p) { out.println(String(F("E: Unable to locate package ")) + name + F(" (try 'apt update')")); return false; }
  if (depth > 8) { out.println(F("E: dependency chain too deep")); return false; }
  if (p->deps.length()) {
    String d = p->deps;
    d.replace(",", " ");
    int st = 0;
    while (st < (int)d.length()) {
      int e = d.indexOf(' ', st);
      if (e < 0) e = d.length();
      String dn = d.substring(st, e);
      st = e + 1;
      if (dn.length() && !installedVersion(dn).length())
        if (!aptInstallOne(s, out, idx, dn, insecure, done, depth + 1)) return false;
    }
  }
  String iv = installedVersion(name);
  if (iv.length() && verCmp(iv, p->version) >= 0) { out.println(name + F(" is already the newest version (") + iv + ")."); return true; }
  String tmp = String(APT_DIR) + F("/partial.pkg");
  String url = p->source + "/" + name + F(".pkg");
  out.println(String(F("Get: ")) + url);
  out.flush();
  fsMkdirs(APT_DIR);
  if (netFetchFile(s, out, url, tmp, true, insecure) != 0) { fsRemove(tmp); out.println(String(F("E: failed to fetch ")) + name); return false; }
  if (iv.length()) aptRemoveOne(out, name, true);  // upgrade: drop old files first
  String got;
  bool ok = installBundle(out, tmp, name, got);
  fsRemove(tmp);
  return ok;
}

static void aptUsage(Print& out) {
  out.println(F("usage: apt update                 download the package lists\n"
                "       apt list [--installed|--upgradable]\n"
                "       apt search <word>          apt show <pkg>\n"
                "       apt install [-k] <pkg>...  (or a local file: apt install ./x.pkg)\n"
                "       apt remove <pkg>...        apt upgrade\n"
                "sources: /etc/apt/sources.list (one repository URL per line; -k skips the https check)"));
}

int cmd_apt(ARGS) {
  if (argc < 2) { aptUsage(out); return 1; }
  String sub = argv[1];
  bool insecure = hasFlag(argc, argv, "-k");
  if (sub == "update") {
    if (!needRoot(s, out, "apt")) return 1;
    fsMkdirs(APT_DIR);
    String all;
    int n = 0, srcN = 0;
    for (auto& src : aptSources()) {
      String tmp = String(APT_DIR) + F("/index.part");
      out.println(String(F("Get:")) + String(++srcN) + " " + src + F("/index.txt"));
      out.flush();
      if (netFetchFile(s, out, src + "/index.txt", tmp, true, insecure) != 0) { out.println(String(F("W: failed to fetch ")) + src); continue; }
      String t = fsReadFile(tmp);
      fsRemove(tmp);
      int st = 0;
      while (st < (int)t.length()) {
        int e = t.indexOf('\n', st);
        if (e < 0) e = t.length();
        String l = t.substring(st, e);
        st = e + 1;
        l.trim();
        if (!l.length() || l[0] == '#' || l.indexOf('|') < 0) continue;
        String nm = lineField(l, 0);
        if (!validName(nm)) continue;
        all += nm + "|" + lineField(l, 1) + "|" + lineField(l, 2) + "|" + lineField(l, 3) + "|" + src + "\n";
        n++;
      }
    }
    if (!n) { out.println(F("E: no package lists could be downloaded")); return 1; }
    fsWriteFile(String(APT_DIR) + "/index", all);
    int up = 0;
    for (auto& p : aptIndex()) { String iv = installedVersion(p.name); if (iv.length() && verCmp(iv, p.version) < 0) up++; }
    out.printf_P(PSTR("Reading package lists... Done. %d packages available"), n);
    if (up) out.printf_P(PSTR(", %d can be upgraded (apt list --upgradable)"), up);
    out.println();
    return 0;
  }
  if (sub == "list" || sub == "search") {
    bool inst = hasFlag(argc, argv, "--installed"), upg = hasFlag(argc, argv, "--upgradable");
    String word = sub == "search" && argc > 2 ? argv[argc - 1] : String();
    word.toLowerCase();
    auto idx = aptIndex();
    if (idx.empty() && !inst) { out.println(F("no package lists yet, run 'apt update' first")); }
    int n = 0;
    for (auto& p : idx) {
      String iv = installedVersion(p.name);
      if (inst && !iv.length()) continue;
      if (upg && !(iv.length() && verCmp(iv, p.version) < 0)) continue;
      if (word.length()) { String h = p.name + " " + p.desc; h.toLowerCase(); if (h.indexOf(word) < 0) continue; }
      out.printf_P(PSTR("%-14s %-8s %s%s\n"), p.name.c_str(), p.version.c_str(), p.desc.c_str(),
                   iv.length() ? (verCmp(iv, p.version) < 0 ? " [upgradable]" : " [installed]") : "");
      n++;
    }
    if (inst) {  // packages installed from local files are not in the index
      Dir d = LittleFS.openDir(APT_DIR);
      while (d.next()) {
        String f = d.fileName();
        if (!f.endsWith(F(".list"))) continue;
        String nm = f.substring(0, f.length() - 5);
        if (findPkg(idx, nm)) continue;
        out.printf_P(PSTR("%-14s %-8s (local) [installed]\n"), nm.c_str(), installedVersion(nm).c_str());
        n++;
      }
    }
    if (!n && sub == "search") out.println(F("no matching packages"));
    return 0;
  }
  if (sub == "show") {
    if (argc < 3) { aptUsage(out); return 1; }
    const auto idx = aptIndex();
    const PkgInfo* p = findPkg(idx, argv[2]);
    String iv = installedVersion(argv[2]);
    if (!p && !iv.length()) { out.println(String(F("E: no package '")) + argv[2] + "'"); return 1; }
    out.println(String(F("Package: ")) + argv[2]);
    if (p) {
      out.println(String(F("Version: ")) + p->version);
      if (p->deps.length()) out.println(String(F("Depends: ")) + p->deps);
      out.println(String(F("Source: ")) + p->source);
      out.println(String(F("Description: ")) + p->desc);
    }
    if (iv.length()) {
      out.println(String(F("Installed: ")) + iv);
      String t = fsReadFile(listPath(argv[2]));
      out.print("Files:\n" + t.substring(t.indexOf('\n') + 1));
    }
    return 0;
  }
  if (sub == "install" || sub == "reinstall") {
    if (!needRoot(s, out, "apt")) return 1;
    auto idx = aptIndex();
    std::vector<String> done;
    int bad = 0;
    for (int i = 2; i < argc; i++) {
      if (argv[i].startsWith("-")) continue;
      if (argv[i].endsWith(F(".pkg"))) {  // local package file
        String nm;
        if (!installBundle(out, P(argv[i]), String(), nm)) bad++;
        continue;
      }
      if (sub == "reinstall") aptRemoveOne(out, argv[i], true);
      if (!aptInstallOne(s, out, idx, argv[i], insecure, done, 0)) bad++;
    }
    if (done.empty() && !bad && argc < 3) { aptUsage(out); return 1; }
    return bad ? 1 : 0;
  }
  if (sub == "remove" || sub == "purge") {
    if (!needRoot(s, out, "apt")) return 1;
    int bad = 0;
    for (int i = 2; i < argc; i++) if (!aptRemoveOne(out, argv[i], false)) bad++;
    return bad ? 1 : 0;
  }
  if (sub == "upgrade") {
    if (!needRoot(s, out, "apt")) return 1;
    auto idx = aptIndex();
    std::vector<String> done;
    int n = 0, bad = 0;
    for (auto& p : idx) {
      String iv = installedVersion(p.name);
      if (!iv.length() || verCmp(iv, p.version) >= 0) continue;
      out.println(String(F("Upgrading ")) + p.name + " " + iv + F(" -> ") + p.version);
      if (aptInstallOne(s, out, idx, p.name, insecure, done, 0)) n++; else bad++;
    }
    out.printf_P(PSTR("%d upgraded, %d failed.\n"), n, bad);
    return bad ? 1 : 0;
  }
  aptUsage(out);
  return 1;
}
