#include "lc_auth.h"
#include "lc_fs.h"
#include "lc_crypto.h"
#ifndef LC_ESP32
#include <Hash.h>
#endif

#define DEFAULT_ROOT_PASSWORD "liftcate"

static String hashPw(const String& user, const String& pw) {
  return sha1(String("lc$") + user + "$" + pw);
}

String authDefaultPasswd() {
  return String("root:") + hashPw("root", DEFAULT_ROOT_PASSWORD) + "\n";
}

static String lookup(const String& user) {
  String all = fsReadFile("/etc/passwd");
  int i = 0;
  while (i < (int)all.length()) {
    int j = all.indexOf('\n', i);
    if (j < 0) j = all.length();
    String line = all.substring(i, j);
    line.trim();
    int c = line.indexOf(':');
    if (c > 0 && line.substring(0, c) == user) return line.substring(c + 1);
    i = j + 1;
  }
  return String();
}

bool authUserExists(const String& user) { return lookup(user).length() > 0; }

bool authCheck(const String& user, const String& password) {
  String h = lookup(user);
  return h.length() && h == hashPw(user, password);
}

static bool rewrite(const String& user, const String* newHash) {
  String all = fsReadFile("/etc/passwd");
  String out;
  bool found = false;
  int i = 0;
  while (i < (int)all.length()) {
    int j = all.indexOf('\n', i);
    if (j < 0) j = all.length();
    String line = all.substring(i, j);
    line.trim();
    i = j + 1;
    if (!line.length()) continue;
    int c = line.indexOf(':');
    if (c > 0 && line.substring(0, c) == user) {
      found = true;
      if (newHash) out += user + ":" + *newHash + "\n";
    } else {
      out += line + "\n";
    }
  }
  if (!found && newHash) out += user + ":" + *newHash + "\n";
  fsWriteFile("/etc/passwd", out);
  return found || newHash;
}

bool authSetPassword(const String& user, const String& password) {
  String h = hashPw(user, password);
  return rewrite(user, &h);
}

bool authDeleteUser(const String& user) {
  if (user == "root") return false;
  return rewrite(user, nullptr);
}

String authHomeOf(const String& user) {
  return user == "root" ? String("/root") : String("/home/") + user;
}
