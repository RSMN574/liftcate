// lc_cmds_perm.cpp : chmod chown chgrp groups groupadd groupdel usermod
#include <Arduino.h>
#include <LittleFS.h>
#include "lc_cmds.h"
#include "lc_fs.h"
#include "lc_auth.h"
#include "lc_perm.h"

// "755", "u+x", "go-w", "a=r", "+x"; -1 when invalid
static int parseMode(const String& spec, int cur, bool dir) {
  if (spec.length() && isdigit(spec[0])) {
    for (unsigned i = 0; i < spec.length(); i++) if (spec[i] < '0' || spec[i] > '7') return -1;
    return strtol(spec.c_str(), nullptr, 8) & 07777;
  }
  int m = cur;
  int st = 0;
  while (st < (int)spec.length()) {
    int e = spec.indexOf(',', st);
    if (e < 0) e = spec.length();
    String part = spec.substring(st, e);
    st = e + 1;
    int who = 0, i = 0;
    for (; i < (int)part.length() && strchr("ugoa", part[i]); i++)
      who |= part[i] == 'u' ? 0700 : part[i] == 'g' ? 0070 : part[i] == 'o' ? 0007 : 0777;
    if (!who) who = 0777;
    if (i >= (int)part.length() || !strchr("+-=", part[i])) return -1;
    char op = part[i++];
    int bits = 0;
    bool sticky = false;
    for (; i < (int)part.length(); i++) {
      char c = part[i];
      if (c == 'r') bits |= 0444;
      else if (c == 'w') bits |= 0222;
      else if (c == 'x') bits |= 0111;
      else if (c == 'X') { if (dir || (cur & 0111)) bits |= 0111; }
      else if (c == 't') sticky = true;
      else return -1;
    }
    bits &= who;
    if (op == '+') m |= bits | (sticky ? 01000 : 0);
    else if (op == '-') m &= ~(bits | (sticky ? 01000 : 0));
    else m = (m & ~who) | bits;
  }
  return m;
}

static void walk(const String& p, bool rec, std::function<void(const String&)> fn) {
  fn(p);
  if (!rec || !fsIsDir(p)) return;
  fs::Dir d = LittleFS.openDir(p);
  std::vector<String> names;
  while (d.next()) names.push_back(fsJoin(p, d.fileName()));
  for (auto& n : names) walk(n, true, fn);
}

int cmd_chmod(ARGS) {
  (void)in;
  bool rec = false;
  int i = 1;
  if (i < argc && argv[i] == "-R") { rec = true; i++; }
  if (argc - i < 2) { out.println(F("usage: chmod [-R] <mode> <path>...   (mode: 755, u+x, go-w, a=r ...)")); return 2; }
  String spec = argv[i++];
  int rc = 0;
  for (; i < argc; i++) {
    String p = P(argv[i]);
    if (!LittleFS.exists(p)) { out.println(String(F("chmod: ")) + argv[i] + F(": No such file")); rc = 1; continue; }
    walk(p, rec, [&](const String& q) {
      PermInfo pi = permGet(q);
      if (s.user != "root" && pi.owner != s.user) { out.println(String(F("chmod: ")) + q + F(": Operation not permitted")); rc = 1; return; }
      int m = parseMode(spec, pi.mode, pi.dir);
      if (m < 0) { out.println(String(F("chmod: invalid mode: ")) + spec); rc = 2; return; }
      permSet(q, m, "", "");
    });
    if (rc == 2) return 2;
  }
  return rc;
}

static int chownCommon(ShellCtx& s, Print& out, int argc, String* argv, bool grpOnly) {
  const char* name = grpOnly ? "chgrp" : "chown";
  bool rec = false;
  int i = 1;
  if (i < argc && argv[i] == "-R") { rec = true; i++; }
  if (argc - i < 2) {
    out.println(grpOnly ? F("usage: chgrp [-R] <group> <path>...") : F("usage: chown [-R] <user>[:group] <path>..."));
    return 2;
  }
  String who = argv[i++], user, group;
  if (grpOnly) group = who;
  else {
    int c = who.indexOf(':');
    user = c < 0 ? who : who.substring(0, c);
    if (c >= 0) group = who.substring(c + 1);
  }
  if (user.length() && !authUserExists(user)) { out.println(String(name) + F(": unknown user ") + user); return 1; }
  if (group.length() && !groupExists(group)) { out.println(String(name) + F(": unknown group ") + group); return 1; }
  if (user.length() && s.user != "root") { out.println(String(name) + F(": only root can change the owner")); return 1; }
  if (group.length() && s.user != "root" && !userInGroup(s.user, group)) {
    out.println(String(name) + F(": you are not in group ") + group);
    return 1;
  }
  int rc = 0;
  for (; i < argc; i++) {
    String p = P(argv[i]);
    if (!LittleFS.exists(p)) { out.println(String(name) + ": " + argv[i] + F(": No such file")); rc = 1; continue; }
    walk(p, rec, [&](const String& q) {
      if (s.user != "root" && permGet(q).owner != s.user) { out.println(String(name) + ": " + q + F(": Operation not permitted")); rc = 1; return; }
      permSet(q, -1, user, group);
    });
  }
  return rc;
}
int cmd_chown(ARGS) { (void)in; return chownCommon(s, out, argc, argv, false); }
int cmd_chgrp(ARGS) { (void)in; return chownCommon(s, out, argc, argv, true); }

int cmd_groups(ARGS) {
  (void)in;
  String u = argc > 1 ? argv[1] : s.user;
  if (!authUserExists(u)) { out.println(String(F("groups: ")) + u + F(": no such user")); return 1; }
  out.println(userGroups(u));
  return 0;
}

int cmd_groupadd(ARGS) {
  (void)in;
  if (!needRoot(s, out, "groupadd")) return 1;
  if (argc < 2) { out.println(F("usage: groupadd <group>")); return 2; }
  if (!groupAdd(argv[1])) { out.println(String(F("groupadd: cannot add group ")) + argv[1] + F(" (exists or bad name)")); return 1; }
  return 0;
}

int cmd_groupdel(ARGS) {
  (void)in;
  if (!needRoot(s, out, "groupdel")) return 1;
  if (argc < 2) { out.println(F("usage: groupdel <group>")); return 2; }
  if (!groupDel(argv[1])) { out.println(String(F("groupdel: cannot remove group ")) + argv[1]); return 1; }
  return 0;
}

// usermod -aG group user   /   usermod -rG group user
int cmd_usermod(ARGS) {
  (void)in;
  if (!needRoot(s, out, "usermod")) return 1;
  if (argc != 4 || (argv[1] != "-aG" && argv[1] != "-rG")) {
    out.println(F("usage: usermod -aG <group> <user>  (add to group)  |  usermod -rG <group> <user>  (remove)"));
    return 2;
  }
  if (!authUserExists(argv[3])) { out.println(String(F("usermod: no such user ")) + argv[3]); return 1; }
  if (!groupExists(argv[2])) { out.println(String(F("usermod: no such group ")) + argv[2]); return 1; }
  groupAddMember(argv[2], argv[3], (strcmp_P(argv[1].c_str(), PSTR("-aG")) == 0));
  return 0;
}
