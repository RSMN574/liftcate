// lc_perm.cpp : file permissions for a filesystem that has none
// LittleFS keeps no owner or mode, so liftcate derives them from where a file is
// (/home/<user> belongs to that user, /tmp is world-writable, the rest to root) and
// keeps exceptions - chmod, chown, files users made outside their home - in /etc/perms:
//   <octal mode> <owner> <group> <path>
#include "lc_perm.h"
#include <LittleFS.h>
#include "lc_fs.h"
#include "lc_auth.h"
#include "lc_limits.h"

static const char* DB = "/etc/perms";
static String db;
static bool dbLoaded = false;

static void load() {
  if (dbLoaded) return;
  db = fsReadFile(DB);
  if (db.length() && !db.endsWith("\n")) db += '\n';
  dbLoaded = true;
}
static void save() { fsWriteFile(DB, db); }

// finds the line for path; returns its start or -1
static int findLine(const String& path, int& end) {
  load();
  String key = " " + path + "\n";
  int at = 0;
  for (;;) {
    int k = db.indexOf(key, at);
    if (k < 0) return -1;
    int start = db.lastIndexOf('\n', k) + 1;
    // the path field starts after three spaces
    int sp = 0, i = start;
    for (; i < k && sp < 3; i++) if (db[i] == ' ') sp++;
    if (sp == 2 && i == k) { end = k + key.length(); return start; }
    at = k + 1;
  }
}

static String homeUser(const String& path) {  // /home/<user>/... -> user
  if (!path.startsWith(F("/home/"))) return String();
  int e = path.indexOf('/', 6);
  return e < 0 ? path.substring(6) : path.substring(6, e);
}

PermInfo permGet(const String& path) {
  PermInfo p;
  p.dir = path == "/" || fsIsDir(path);
  int end;
  int st = findLine(path, end);
  if (st >= 0) {
    String l = db.substring(st, end);
    int a = l.indexOf(' '), b = l.indexOf(' ', a + 1), c = l.indexOf(' ', b + 1);
    p.mode = strtol(l.substring(0, a).c_str(), nullptr, 8);
    p.owner = l.substring(a + 1, b);
    p.group = l.substring(b + 1, c);
    return p;
  }
  String hu = homeUser(path);
  if (hu.length() && authUserExists(hu)) {
    p.owner = hu;
    p.group = userGroup(hu);
    p.mode = p.dir ? (path.length() == 6 + hu.length() ? 0700 : 0755) : 0644;  // a home is private
  } else if ((strcmp_P(path.c_str(), PSTR("/tmp")) == 0)) {
    p.owner = p.group = "root";
    p.mode = 01777;
  } else if (path.startsWith(F("/tmp/"))) {
    p.owner = p.group = "root";
    p.mode = p.dir ? 0777 : 0666;
  } else {
    p.owner = p.group = "root";
    p.mode = p.dir ? 0755 : 0644;
    if ((strcmp_P(path.c_str(), PSTR("/root")) == 0) || (strcmp_P(path.c_str(), PSTR("/etc/passwd")) == 0) || (strcmp_P(path.c_str(), PSTR("/etc/ai.conf")) == 0) || (strcmp_P(path.c_str(), PSTR("/etc/vnc.conf")) == 0) || (strcmp_P(path.c_str(), PSTR("/etc/wifi.conf")) == 0) ||
        (strcmp_P(path.c_str(), PSTR("/etc/ssh/ssh_host_ecdsa_key")) == 0) || (strcmp_P(path.c_str(), PSTR("/etc/mqtt.conf")) == 0))
      p.mode = p.dir ? 0700 : 0600;
    else if (path.startsWith(F("/root/"))) p.mode = p.dir ? 0700 : 0600;
  }
  return p;
}

bool permAllowed(const String& user, const String& path, char op) {
  if ((strcmp_P(user.c_str(), PSTR("root")) == 0)) return true;
  PermInfo p = permGet(path);
  int bit = op == 'r' ? 4 : op == 'w' ? 2 : 1;
  int shift = p.owner == user ? 6 : userInGroup(user, p.group) ? 3 : 0;
  return (p.mode >> shift) & bit;
}

// every directory on the way must be searchable
static bool canReach(const String& user, const String& path) {
  if ((strcmp_P(user.c_str(), PSTR("root")) == 0)) return true;
  int i = 0;
  while ((i = path.indexOf('/', i + 1)) > 0)
    if (!permAllowed(user, path.substring(0, i), 'x')) return false;
  return true;
}

bool permCanRead(const String& user, const String& path) { return canReach(user, path) && permAllowed(user, path, 'r'); }

bool permCanWrite(const String& user, const String& path) {
  if ((strcmp_P(user.c_str(), PSTR("root")) == 0)) return true;
  if (limitsDiskFull(user, path)) return false;  // home quota (/etc/limits.conf); also clears limitsQuotaHit
  if (!canReach(user, path)) return false;
  if (LittleFS.exists(path)) return permAllowed(user, path, 'w');
  String d = fsDirname(path);
  return permAllowed(user, d, 'w') && permAllowed(user, d, 'x');
}

bool permCanDelete(const String& user, const String& path) {
  if ((strcmp_P(user.c_str(), PSTR("root")) == 0)) return true;
  if (!canReach(user, path)) return false;
  String d = fsDirname(path);
  if (!permAllowed(user, d, 'w')) return false;
  PermInfo pd = permGet(d);
  if (pd.mode & 01000) return permGet(path).owner == user || pd.owner == user;  // sticky (/tmp)
  return true;
}

void permCreated(const String& user, const String& path) {
  if ((strcmp_P(user.c_str(), PSTR("root")) == 0) || homeUser(path) == user) return;  // the default already says so
  int end;
  if (findLine(path, end) >= 0) return;
  bool dir = fsIsDir(path);
  char m[8];
  snprintf(m, sizeof(m), "%o", dir ? 0755 : 0644);
  db += String(m) + ' ' + user + ' ' + userGroup(user) + ' ' + path + '\n';
  save();
}

void permForget(const String& path) {
  load();
  bool changed = false;
  int end;
  int st = findLine(path, end);
  if (st >= 0) { db.remove(st, end - st); changed = true; }
  String pre = " " + path + "/";
  for (int k = db.indexOf(pre); k >= 0; k = db.indexOf(pre)) {
    int s = db.lastIndexOf('\n', k) + 1, e = db.indexOf('\n', k);
    db.remove(s, (e < 0 ? db.length() : e + 1) - s);
    changed = true;
  }
  if (changed) save();
}

void permMove(const String& from, const String& to) {
  load();
  String out, l;
  bool changed = false;
  int i = 0;
  while (i < (int)db.length()) {
    int e = db.indexOf('\n', i);
    if (e < 0) e = db.length();
    l = db.substring(i, e);
    i = e + 1;
    int c = 0, k = 0;
    for (; k < (int)l.length() && c < 3; k++) if (l[k] == ' ') c++;
    String p = l.substring(k);
    if (p == from || p.startsWith(from + "/")) { l = l.substring(0, k) + to + p.substring(from.length()); changed = true; }
    if (l.length()) out += l + '\n';
  }
  if (changed) { db = out; save(); }
}

bool permSet(const String& path, int mode, const String& owner, const String& group) {
  PermInfo p = permGet(path);
  if (mode >= 0) p.mode = mode;
  if (owner.length()) p.owner = owner;
  if (group.length()) p.group = group;
  int end;
  int st = findLine(path, end);
  if (st >= 0) db.remove(st, end - st);
  char m[8];
  snprintf(m, sizeof(m), "%o", p.mode);
  db += String(m) + ' ' + p.owner + ' ' + p.group + ' ' + path + '\n';
  save();
  return true;
}

String permModeString(const PermInfo& p) {
  char s[11] = "----------";
  if (p.dir) s[0] = 'd';
  const char* rwx = "rwx";
  for (int i = 0; i < 9; i++) if (p.mode & (0400 >> i)) s[1 + i] = rwx[i % 3];
  if (p.mode & 01000) s[9] = (p.mode & 1) ? 't' : 'T';
  return s;
}

// ---------------- groups ----------------
String groupsDefaultFile() { return F("root:x:0:\nusers:x:100:\n"); }

static String groupLine(const String& group) {
  String all = fsReadFile(F("/etc/group"));
  if (!all.length()) all = groupsDefaultFile();
  String key = group + ":";
  int i = 0;
  while (i < (int)all.length()) {
    int e = all.indexOf('\n', i);
    if (e < 0) e = all.length();
    if (all.substring(i, e).startsWith(key)) return all.substring(i, e);
    i = e + 1;
  }
  return String();
}

String userGroup(const String& user) { return (strcmp_P(user.c_str(), PSTR("root")) == 0) ? String(F("root")) : String(F("users")); }

bool groupExists(const String& group) { return groupLine(group).length() > 0; }

bool userInGroup(const String& user, const String& group) {
  if (userGroup(user) == group) return true;
  String l = groupLine(group);
  int c = l.lastIndexOf(':');
  if (c < 0) return false;
  String m = "," + l.substring(c + 1) + ",";
  return m.indexOf("," + user + ",") >= 0;
}

String userGroups(const String& user) {
  String all = fsReadFile(F("/etc/group"));
  if (!all.length()) all = groupsDefaultFile();
  String r = userGroup(user);
  int i = 0;
  while (i < (int)all.length()) {
    int e = all.indexOf('\n', i);
    if (e < 0) e = all.length();
    String l = all.substring(i, e);
    i = e + 1;
    int c = l.indexOf(':');
    if (c <= 0) continue;
    String g = l.substring(0, c);
    if (g != userGroup(user) && userInGroup(user, g)) r += " " + g;
  }
  return r;
}

static bool rewriteGroups(const String& group, const String* newLine) {
  String all = fsReadFile(F("/etc/group"));
  if (!all.length()) all = groupsDefaultFile();
  String out;
  bool found = false;
  int i = 0;
  while (i < (int)all.length()) {
    int e = all.indexOf('\n', i);
    if (e < 0) e = all.length();
    String l = all.substring(i, e);
    i = e + 1;
    if (!l.length()) continue;
    if (l.startsWith(group + ":")) { found = true; if (newLine) out += *newLine + '\n'; }
    else out += l + '\n';
  }
  if (!found && newLine) out += *newLine + '\n';
  fsWriteFile(F("/etc/group"), out);
  return true;
}

bool groupAdd(const String& group) {
  if (groupExists(group) || !group.length() || group.indexOf(':') >= 0 || group.indexOf(' ') >= 0) return false;
  String all = fsReadFile(F("/etc/group"));
  int gid = 1000;
  for (int i = all.indexOf(":x:"); i >= 0; i = all.indexOf(":x:", i + 1)) gid = max(gid, (int)all.substring(i + 3).toInt() + 1);
  String l = group + ":x:" + gid + ":";
  return rewriteGroups(group, &l);
}

bool groupDel(const String& group) {
  if (!groupExists(group) || (strcmp_P(group.c_str(), PSTR("root")) == 0) || (strcmp_P(group.c_str(), PSTR("users")) == 0)) return false;
  return rewriteGroups(group, nullptr);
}

bool groupAddMember(const String& group, const String& user, bool add) {
  String l = groupLine(group);
  if (!l.length()) return false;
  int c = l.lastIndexOf(':');
  String head = l.substring(0, c + 1), m = "," + l.substring(c + 1) + ",";
  m.replace("," + user + ",", ",");
  if (add) m += user + ",";
  while (m.startsWith(",")) m.remove(0, 1);
  while (m.endsWith(",")) m.remove(m.length() - 1);
  while (m.indexOf(",,") >= 0) m.replace(",,", ",");
  String nl = head + m;
  return rewriteGroups(group, &nl);
}
