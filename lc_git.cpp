// lc_git.cpp : git lite. Downloads a GitHub repository (or one folder of it) and keeps it up to date.
//
//   git clone <owner/repo | https://github.com/owner/repo> [dir] [-b branch] [-p path/in/repo]
//   git pull [-f]       fetch what changed since the last clone/pull
//   git status          files you changed locally (compared with git's blob SHA-1)
//   git log             repository, branch and commit of the copy
//
// There is no history, no push and no merge: liftcate asks the GitHub API for the commit and its file
// tree, then fetches only files whose blob SHA changed from raw.githubusercontent.com. Each file is
// one HTTPS request, so it suits small repos (scripts, web pages, configs).
// The copy remembers its state in <dir>/.gitlite:
//   repo=owner/name  branch=main  path=sub/dir  commit=<sha>  then one "<blob sha> <path>" line per file
// /etc/git.conf may set api= and raw= to use another server (a mirror, or a test server).
#include "lc_cmds.h"
#if LC_WITH_GIT
#include "lc_crypto.h"

int netFetchFile(ShellCtx& s, Print& out, const String& url, const String& path, bool quiet, bool insecure);

static const char GIT_STATE[] = ".gitlite";
static const char GIT_TMP[] = "/tmp/.git.json";

struct GitRepo { String repo, branch, sub, commit; };
struct GitFile { String sha, path; };

static String gitConf(const char* key, PGM_P def) {
  File f = LittleFS.open(F("/etc/git.conf"), "r");
  size_t kl = strlen(key);
  while (f && f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.startsWith(key) && l.length() > kl && l[kl] == '=') return l.substring(kl + 1);
  }
  return String(FPSTR(def));
}
static String apiBase() { return gitConf("api", PSTR("https://api.github.com")); }
static String rawBase() { return gitConf("raw", PSTR("https://raw.githubusercontent.com")); }

static String urlEnc(const String& p) {
  String o;
  for (size_t i = 0; i < p.length(); i++) {
    char c = p[i];
    if (isalnum((unsigned char)c) || strchr("/-_.~", c)) o += c;
    else { char b[4]; snprintf(b, sizeof b, "%%%02X", (uint8_t)c); o += b; }
  }
  return o;
}

// ---- a tiny streaming JSON reader: calls fn(key, value, depth) for every string/number value and
// fn("", "}", depth) at the end of every object. Strings longer than 200 bytes are cut.
template <typename F>
static void jsonScan(File& f, F fn) {
  String key, tok;
  int depth = 0;
  bool inStr = false, esc = false, haveKey = false, afterColon = false;
  int c;
  while ((c = f.read()) >= 0) {
    if (inStr) {
      if (esc) { esc = false; if (tok.length() < 200) tok += c == 'n' ? '\n' : (char)c; continue; }
      if (c == '\\') { esc = true; continue; }
      if (c == '"') {
        inStr = false;
        if (afterColon) { fn(key, tok, depth); afterColon = false; haveKey = false; }
        else { key = tok; haveKey = true; }
        continue;
      }
      if (tok.length() < 200) tok += (char)c;
      continue;
    }
    if (c == '"') { inStr = true; tok = String(); continue; }
    if (c == ':') { if (haveKey) afterColon = true; tok = String(); continue; }
    if (c == '{' || c == '[') { depth++; afterColon = false; haveKey = false; continue; }
    if (c == '}' || c == ']') {
      if (afterColon && tok.length()) fn(key, tok, depth);
      if (c == '}') fn(String(), String("}"), depth);
      depth--; afterColon = false; haveKey = false; tok = String();
      continue;
    }
    if (c == ',') {
      if (afterColon && tok.length()) fn(key, tok, depth);
      afterColon = false; haveKey = false; tok = String();
      continue;
    }
    if (afterColon && !isspace(c) && tok.length() < 24) tok += (char)c;  // number / true / false / null
    if ((f.position() & 1023) == 0) yield();
  }
}

static bool parseRepo(String r, String& out) {
  r.trim();
  if (r.startsWith(F("https://github.com/"))) r = r.substring(19);
  else if (r.startsWith(F("http://github.com/"))) r = r.substring(18);
  else if (r.startsWith(F("github.com/"))) r = r.substring(11);
  if (r.endsWith("/")) r.remove(r.length() - 1);
  if (r.endsWith(F(".git"))) r.remove(r.length() - 4);
  int sl = r.indexOf('/');
  if (sl <= 0 || r.indexOf('/', sl + 1) >= 0 || sl == (int)r.length() - 1) return false;
  for (size_t i = 0; i < r.length(); i++)
    if (!isalnum((unsigned char)r[i]) && !strchr("/-_.", r[i])) return false;
  out = r;
  return true;
}

static bool readState(const String& dir, GitRepo& g, std::vector<GitFile>* files) {
  File f = LittleFS.open(dir + "/" + GIT_STATE, "r");
  if (!f) return false;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    if (l.startsWith(F("repo="))) g.repo = l.substring(5);
    else if (l.startsWith(F("branch="))) g.branch = l.substring(7);
    else if (l.startsWith(F("path="))) g.sub = l.substring(5);
    else if (l.startsWith(F("commit="))) g.commit = l.substring(7);
    else if (files && l.length() > 41 && l[40] == ' ') files->push_back({l.substring(0, 40), l.substring(41)});
  }
  return g.repo.length() > 0;
}

static String findRepoDir(String dir) {
  while (dir.length()) {
    if (LittleFS.exists(((strcmp_P(dir.c_str(), PSTR("/")) == 0) ? String() : dir) + "/" + GIT_STATE)) return dir;
    if ((strcmp_P(dir.c_str(), PSTR("/")) == 0)) break;
    int sl = dir.lastIndexOf('/');
    dir = sl <= 0 ? String("/") : dir.substring(0, sl);
  }
  return String();
}

// git's blob id: sha1("blob <size>\0" + content)
static String blobSha(const String& path) {
  File f = LittleFS.open(path, "r");
  if (!f) return String();
  br_sha1_context c;
  br_sha1_init(&c);
  char hdr[24];
  int n = snprintf(hdr, sizeof hdr, "blob %u", (unsigned)f.size());
  br_sha1_update(&c, hdr, n + 1);
  uint8_t buf[256];
  int r;
  while ((r = f.read(buf, sizeof buf)) > 0) { br_sha1_update(&c, buf, r); yield(); }
  uint8_t h[20];
  br_sha1_out(&c, h);
  char hex[41];
  for (int i = 0; i < 20; i++) sprintf(hex + i * 2, "%02x", h[i]);
  return String(hex);
}

static String jsonGetFile(ShellCtx& s, Print& out, const String& url) {
  LittleFS.remove(GIT_TMP);
  if (netFetchFile(s, out, url, GIT_TMP, true, false) != 0) {
    File f = LittleFS.open(GIT_TMP, "r");
    String msg;
    if (f) {
      jsonScan(f, [&](const String& k, const String& v, int) { if ((strcmp_P(k.c_str(), PSTR("message")) == 0) && !msg.length()) msg = v; });
    }
    out.println(String(F("git: request failed: ")) + url + (msg.length() ? " (" + msg + ")" : String()));
    LittleFS.remove(GIT_TMP);
    return String();
  }
  return GIT_TMP;
}

// commit sha of a branch ("" = the default branch, filled in)
static bool remoteCommit(ShellCtx& s, Print& out, GitRepo& g) {
  if (!g.branch.length()) {
    if (!jsonGetFile(s, out, apiBase() + F("/repos/") + g.repo).length()) return false;
    File f = LittleFS.open(GIT_TMP, "r");
    jsonScan(f, [&](const String& k, const String& v, int d) { if (d == 1 && (strcmp_P(k.c_str(), PSTR("default_branch")) == 0)) g.branch = v; });
    f.close();
    if (!g.branch.length()) { out.println(F("git: no default branch?")); return false; }
  }
  if (!jsonGetFile(s, out, apiBase() + F("/repos/") + g.repo + F("/branches/") + urlEnc(g.branch)).length()) return false;
  File f = LittleFS.open(GIT_TMP, "r");
  String sha;
  jsonScan(f, [&](const String& k, const String& v, int d) {
    if (d == 2 && (strcmp_P(k.c_str(), PSTR("sha")) == 0) && !sha.length()) sha = v;  // {"name":..,"commit":{"sha":..}}
  });
  f.close();
  if (sha.length() != 40) { out.println(F("git: could not read the branch commit")); return false; }
  g.commit = sha;
  return true;
}

// fetch the file tree of g.commit into /tmp/.git.json; returns blobs under g.sub (paths relative to it)
static bool remoteTree(ShellCtx& s, Print& out, const GitRepo& g, std::vector<GitFile>& files, uint32_t& bytes) {
  if (!jsonGetFile(s, out, apiBase() + F("/repos/") + g.repo + F("/git/trees/") + g.commit + F("?recursive=1")).length())
    return false;
  File f = LittleFS.open(GIT_TMP, "r");
  String path, type, sha, pre = g.sub.length() ? g.sub + "/" : String();
  uint32_t size = 0;
  bool truncated = false;
  bytes = 0;
  jsonScan(f, [&](const String& k, const String& v, int d) {
    if (d == 1 && (strcmp_P(k.c_str(), PSTR("truncated")) == 0) && (strcmp_P(v.c_str(), PSTR("true")) == 0)) truncated = true;
    if (d != 3) return;
    if ((strcmp_P(k.c_str(), PSTR("path")) == 0)) path = v;
    else if ((strcmp_P(k.c_str(), PSTR("type")) == 0)) type = v;
    else if ((strcmp_P(k.c_str(), PSTR("sha")) == 0)) sha = v;
    else if ((strcmp_P(k.c_str(), PSTR("size")) == 0)) size = v.toInt();
    else if ((strcmp_P(v.c_str(), PSTR("}")) == 0)) {
      if ((strcmp_P(type.c_str(), PSTR("blob")) == 0) && sha.length() == 40 && path.startsWith(pre) && path.length() > pre.length() &&
          files.size() < 400) {
        files.push_back({sha, path.substring(pre.length())});
        bytes += size;
      }
      path = type = sha = String();
      size = 0;
    }
  });
  f.close();
  LittleFS.remove(GIT_TMP);
  if (truncated) out.println(F("git: warning: the repository is very large, the file list is incomplete"));
  return true;
}

static void writeState(const String& dir, const GitRepo& g, const std::vector<GitFile>& files) {
  File f = LittleFS.open(dir + "/" + GIT_STATE, "w");
  if (!f) return;
  f.print(String(F("repo=")) + g.repo + "\nbranch=" + g.branch + "\npath=" + g.sub + "\ncommit=" + g.commit + "\n");
  for (auto& x : files) f.print(x.sha + " " + x.path + "\n");
  f.close();
}

static const GitFile* findFile(const std::vector<GitFile>& v, const String& path) {
  for (auto& x : v) if (x.path == path) return &x;
  return nullptr;
}

static bool safeRel(const String& p) { return p.length() && p[0] != '/' && p.indexOf("..") < 0 && p.length() < 120; }

// bring dir up to date with the remote. old = what the last pull wrote (empty for clone)
static int gitSync(ShellCtx& s, Print& out, const String& dir, GitRepo& g, const std::vector<GitFile>& old, bool force) {
  String prevCommit = g.commit;
  if (!remoteCommit(s, out, g)) return 1;
  if (prevCommit == g.commit && old.size() && !force) {
    out.println(F("Already up to date. (git pull -f also restores files changed here)"));
    return 0;
  }
  std::vector<GitFile> files;
  uint32_t bytes = 0;
  if (!remoteTree(s, out, g, files, bytes)) return 1;
  if (!files.size()) { out.println(F("git: nothing to download (wrong path?)")); return 1; }
  FSInfo fi;
  fsInfo(fi);
  if (!old.size() && bytes + 8192 > fi.totalBytes - fi.usedBytes) {
    out.printf_P(PSTR("git: needs %s but only %s free\n"), humanSize(bytes).c_str(),
                 humanSize(fi.totalBytes - fi.usedBytes).c_str());
    return 1;
  }
  out.printf_P(PSTR("%s %s -> %s (%u files)\n"), g.repo.c_str(), g.branch.c_str(), g.commit.substring(0, 7).c_str(),
               (unsigned)files.size());
  int got = 0, kept = 0, skipped = 0, failed = 0, removed = 0;
  std::vector<GitFile> state;
  for (auto& x : files) {
    if (!safeRel(x.path)) continue;
    String local = dir + "/" + x.path;
    const GitFile* was = findFile(old, x.path);
    bool exists = LittleFS.exists(local);
    if (exists && !force && was && was->sha == x.sha) { state.push_back(x); kept++; continue; }
    if (exists) {
      String cur = blobSha(local);
      if (cur == x.sha) { state.push_back(x); kept++; continue; }
      if (!force && (!was || cur != was->sha)) {  // changed here since the last pull: keep the user's version
        out.println(String(F("  skip ")) + x.path + F(" (local changes, use git pull -f)"));
        if (was) state.push_back(*was);
        skipped++;
        continue;
      }
    }
    if (!permCanWrite(s.user, local)) { out.println(String(F("  ")) + x.path + F(": Permission denied")); failed++; continue; }
    int sl = local.lastIndexOf('/');
    fsMkdirs(local.substring(0, sl));
    String tmp = local.substring(0, sl) + F("/.gitdl");
    out.println(String(exists ? F("  update ") : F("  new    ")) + x.path);
    out.flush();
    if (netFetchFile(s, out, rawBase() + "/" + g.repo + "/" + g.commit + "/" + urlEnc((g.sub.length() ? g.sub + "/" : String()) + x.path),
                     tmp, true, false) != 0) {
      LittleFS.remove(tmp);
      failed++;
      if (was) state.push_back(*was);
      continue;
    }
    LittleFS.remove(local);
    LittleFS.rename(tmp, local);
    if (!exists) permCreated(s.user, local);
    state.push_back(x);
    got++;
    yield();
  }
  // files deleted upstream: remove them unless changed here
  for (auto& w : old) {
    if (findFile(files, w.path) || !safeRel(w.path)) continue;
    String local = dir + "/" + w.path;
    if (!LittleFS.exists(local)) continue;
    if (!force && blobSha(local) != w.sha) { out.println(String(F("  keep ")) + w.path + F(" (deleted upstream, changed here)")); continue; }
    if (permCanDelete(s.user, local) && fsRemove(local)) { permForget(local); out.println(String(F("  delete ")) + w.path); removed++; }
  }
  writeState(dir, g, state);
  out.printf_P(PSTR("%d downloaded, %d unchanged, %d deleted"), got, kept, removed);
  if (skipped) out.printf_P(PSTR(", %d kept local"), skipped);
  if (failed) out.printf_P(PSTR(", %d FAILED"), failed);
  out.println();
  return failed ? 1 : 0;
}

static void gitUsage(Print& out) {
  out.println(F("usage: git clone <owner/repo|github url> [dir] [-b branch] [-p path]\n"
                "       git pull [-f]     update the copy in this folder\n"
                "       git status        show files changed here\n"
                "       git log           show repository, branch and commit"));
}

int cmd_git(ARGS) {
  if (argc < 2 || (strcmp_P(argv[1].c_str(), PSTR("help")) == 0) || (strcmp_P(argv[1].c_str(), PSTR("--help")) == 0)) { gitUsage(out); return argc < 2; }
  String sub = argv[1];
  if ((strcmp_P(sub.c_str(), PSTR("clone")) == 0)) {
    GitRepo g;
    String repoArg, dirArg;
    for (int i = 2; i < argc; i++) {
      if ((strcmp_P(argv[i].c_str(), PSTR("-b")) == 0) && i + 1 < argc) g.branch = argv[++i];
      else if ((strcmp_P(argv[i].c_str(), PSTR("-p")) == 0) && i + 1 < argc) g.sub = argv[++i];
      else if (!repoArg.length()) repoArg = argv[i];
      else dirArg = argv[i];
    }
    while (g.sub.startsWith("/")) g.sub.remove(0, 1);
    while (g.sub.endsWith("/")) g.sub.remove(g.sub.length() - 1);
    if (!parseRepo(repoArg, g.repo)) { gitUsage(out); return 1; }
    if (g.sub.indexOf("..") >= 0) { out.println(F("git: bad path")); return 1; }
    if (!dirArg.length()) dirArg = g.sub.length() ? fsBasename(g.sub) : g.repo.substring(g.repo.indexOf('/') + 1);
    String dir = P(dirArg);
    if (LittleFS.exists(dir) && (!fsIsDir(dir) || fsOpenDir(dir).next())) {
      out.println(String(F("git: destination '")) + dirArg + F("' already exists and is not empty"));
      return 1;
    }
    if (!chkWrite(s, out, "git", dir)) return 1;
    out.println(String(F("Cloning ")) + g.repo + (g.sub.length() ? " (" + g.sub + ")" : String()) + F(" into '") + dirArg + F("'..."));
    bool made = !LittleFS.exists(dir);
    fsMkdirs(dir);
    if (made) permCreated(s.user, dir);
    std::vector<GitFile> none;
    int r = gitSync(s, out, dir, g, none, true);
    if (!LittleFS.exists(dir + "/" + GIT_STATE)) { fsRemoveRecursive(dir); permForget(dir); }
    return r;
  }
  String dir = findRepoDir(s.cwd);
  if (!dir.length()) { out.println(F("git: not a git lite folder (run git clone first)")); return 1; }
  if ((strcmp_P(dir.c_str(), PSTR("/")) == 0)) dir = String();
  GitRepo g;
  std::vector<GitFile> files;
  readState(dir, g, &files);
  if ((strcmp_P(sub.c_str(), PSTR("pull")) == 0)) {
    if (!chkWrite(s, out, "git", dir + "/" + GIT_STATE)) return 1;
    return gitSync(s, out, dir, g, files, hasFlag(argc, argv, "-f"));
  }
  if ((strcmp_P(sub.c_str(), PSTR("log")) == 0)) {
    out.println(String(F("repo    ")) + g.repo + "\nbranch  " + g.branch + (g.sub.length() ? "\npath    " + g.sub : String()) +
                "\ncommit  " + g.commit + "\nfiles   " + String(files.size()) + "\nweb     https://github.com/" +
                g.repo + F("/commit/") + g.commit);
    return 0;
  }
  if ((strcmp_P(sub.c_str(), PSTR("status")) == 0)) {
    out.println(String(F("On branch ")) + g.branch + F(" of ") + g.repo + " (" + g.commit.substring(0, 7) + ")");
    int n = 0;
    for (auto& x : files) {
      String local = dir + "/" + x.path;
      if (!LittleFS.exists(local)) { out.println(String(F("  deleted:  ")) + x.path); n++; }
      else if (blobSha(local) != x.sha) { out.println(String(F("  modified: ")) + x.path); n++; }
    }
    if (!n) out.println(F("nothing changed here"));
    return 0;
  }
  gitUsage(out);
  return 1;
}
#endif  // LC_WITH_GIT
