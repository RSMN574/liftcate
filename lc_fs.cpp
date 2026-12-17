#include "lc_fs.h"
#include "lc_kernel.h"
#include "lc_auth.h"
#include "lc_perm.h"

static void ensureDir(const char* p) {
  if (!LittleFS.exists(p)) LittleFS.mkdir(p);
}

static void ensureFile(const char* p, const String& content, bool force) {
  if (force || !LittleFS.exists(p)) fsWriteFile(p, content);
}
// default files live in flash (PROGMEM) so they don't take RAM
static void ensureFile(const char* p, const __FlashStringHelper* content, bool force) {
  if (force || !LittleFS.exists(p)) fsWriteFile(p, String(content));
}

static void ensureStdDirs() {
  ensureDir("/bin");
  ensureDir("/etc");
  ensureDir("/home");
  ensureDir("/root");
  ensureDir("/tmp");
  ensureDir("/var");
  ensureDir("/var/log");
  ensureDir("/var/www");
}

void fsPopulateDefaults(bool force) {
  ensureStdDirs();
  ensureFile("/etc/hostname", F("liftcate\n"), force);
  ensureFile("/etc/os-release", F("NAME=\"" LC_NAME "\"\nVERSION=\"" LC_VERSION " (" LC_CODENAME ")\"\n"
             "ID=liftcate\nPRETTY_NAME=\"" LC_NAME " " LC_VERSION "\"\n"
             "HOME_URL=\"local\"\n"), force);
  ensureFile("/etc/motd", F("\n  Welcome to liftcate!\n"
             "  Type 'help' to see available commands.\n\n"), force);
  ensureFile("/etc/timezone", F("CST-8\n"), force);
  ensureFile("/etc/rc.local", F("# commands here run at boot (one per line)\n"
             "# example: gpio mode 2 out\n"), force);
  ensureFile("/etc/passwd", authDefaultPasswd(), force);
  ensureFile("/etc/group", groupsDefaultFile(), force);
  ensureFile("/etc/ai.conf", F("# settings for the `ai` command (Claude API)\n"
             "# get a key at https://console.anthropic.com and put it here:\n"
             "# key=sk-ant-...\n"
             "model=claude-opus-5-5\n"
             "effort=low\n"
             "max_tokens=2048\n"), force);
  ensureFile("/var/www/index.html", F("<!doctype html><meta charset=utf-8><title>liftcate</title>"
             "<h1>liftcate " LC_VERSION "</h1><p>This page is /var/www/index.html on the board.</p>"
             "<ul><li><a href=/term>Terminal</a></li><li><a href=/files>Files</a></li>"
             "<li><a href=/update>Firmware update</a></li></ul>\n"), force);
  ensureFile("/root/hello.py", F("# run me: python hello.py   (or in the background: python hello.py &)\n"
             "import time\n"
             "name = input('your name? ')\n"
             "for i in range(3):\n"
             "    print(f'hello {name}! ({i + 1}/3)')\n"
             "    time.sleep(1)\n"
             "print('free heap is shown by: free')\n"), force);
  ensureFile("/root/blink.py", F("# blink the on-board LED 10 times (Ctrl-C to stop early)\n"
             "import gpio, time\n"
             "for i in range(10):\n"
             "    gpio.led(i % 2 == 0)\n"
             "    time.sleep(0.5)\n"
             "gpio.led(False)\n"), force);
  ensureFile("/root/readme.txt", F("This is root's home directory on liftcate.\n"
             "Try: ls -l /, cat /etc/os-release, wifi scan, liftfetch\n"), force);
}

bool fsInit() {
  if (!LittleFS.begin()) {
    klog("fs: mount failed, formatting LittleFS (first boot?)");
    if (!LittleFS.format() || !LittleFS.begin()) {
      klog("fs: FATAL - cannot format filesystem");
      return false;
    }
  }
  FSInfo info;
  LittleFS.info(info);
  klog(String("fs: LittleFS mounted on / (") + (info.usedBytes / 1024) + "K/" +
       (info.totalBytes / 1024) + "K used)");
  fsPopulateDefaults(false);
  return true;
}

String fsJoin(const String& dir, const String& name) {
  if (dir.endsWith("/")) return dir + name;
  return dir + "/" + name;
}

String fsBasename(const String& path) {
  int i = path.lastIndexOf('/');
  return i < 0 ? path : path.substring(i + 1);
}

// Turn any user path into a clean absolute path.
String fsResolve(const String& cwd, const String& home, const String& path) {
  String p = path;
  if (p.length() == 0) p = home;
  if (p == "~") p = home;
  else if (p.startsWith("~/")) p = home + p.substring(1);
  if (!p.startsWith("/")) p = fsJoin(cwd, p);

  // normalize . and ..
  String parts[24];
  int n = 0;
  int i = 0;
  while (i < (int)p.length()) {
    int j = p.indexOf('/', i);
    if (j < 0) j = p.length();
    String seg = p.substring(i, j);
    if (seg.length() == 0 || seg == ".") {
      // skip
    } else if (seg == "..") {
      if (n > 0) n--;
    } else if (n < 24) {
      parts[n++] = seg;
    }
    i = j + 1;
  }
  String out = "";
  for (int k = 0; k < n; k++) out += "/" + parts[k];
  return out.length() ? out : String("/");
}

bool procfsIsDir(const String& p);
bool fsIsDir(const String& path) {
  if (path == "/") return true;
  if (procfsIsDir(path)) return true;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  bool d = f.isDirectory();
  f.close();
  return d;
}

String fsDirname(const String& path) {
  int i = path.lastIndexOf('/');
  return i <= 0 ? String("/") : path.substring(0, i);
}

bool fsMkdirs(const String& path) {
  if (path == "/" || fsIsDir(path)) return true;
  if (!fsMkdirs(fsDirname(path))) return false;
  return LittleFS.mkdir(path);
}

// ESP8266's LittleFS silently deletes parent directories that become empty
// after a remove. A Linux user expects them to stay, so re-create them.
bool fsRemove(const String& path) {
  if (path == "/") return false;
  bool ok = LittleFS.remove(path);
  fsMkdirs(fsDirname(path));
  ensureStdDirs();
  return ok;
}

bool fsRemoveRecursive(const String& path) {
  if (!fsIsDir(path)) return fsRemove(path);
  for (int guard = 0; guard < 64; guard++) {
    Dir dir = LittleFS.openDir(path);
    if (!dir.next()) break;
    String child = fsJoin(path, dir.fileName());
    if (!fsRemoveRecursive(child)) return false;
    yield();
  }
  if (path == "/") return true;
  return fsRemove(path);
}

String fsReadFile(const String& path) {
  File f = LittleFS.open(path, "r");
  if (!f || f.isDirectory()) return String();
  String s = f.readString();
  f.close();
  return s;
}

bool fsWriteFile(const String& path, const String& data, bool append) {
  File f = LittleFS.open(path, append ? "a" : "w");
  if (!f) return false;
  f.print(data);
  f.close();
  return true;
}
