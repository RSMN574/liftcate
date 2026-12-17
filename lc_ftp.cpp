// lc_ftp.cpp : ftpd, a small FTP server (passive mode, one client at a time).
// Log in with a liftcate user. root can write anywhere, other users only in their home.
// Transfers are done a few KB per scheduler tick so the shell stays responsive.
#include "lc_config.h"
#if LC_WITH_FTPD
#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_auth.h"
#include "lc_shell.h"
#include "lc_perm.h"

static const uint16_t FTP_PORT = 21, FTP_DATA_PORT = 50009;

static WiFiServer ctrlServer(FTP_PORT);
static WiFiServer dataServer(FTP_DATA_PORT);
static WiFiClient ctrl, data;
static String user, pendingUser, cwd = "/", line, renameFrom;
static bool loggedIn = false, pasv = false;
static int failed = 0;
static unsigned long lastActivity = 0;

enum Xfer { X_NONE, X_LIST, X_NLST, X_RETR, X_STOR };
static Xfer xfer = X_NONE;
static File xfile;
static String xpath, listBuf;
static size_t listPos = 0, xbytes = 0;

static void reply(int code, const String& msg) {
  ctrl.print(String(code) + " " + msg + "\r\n");
}

static bool canWrite(const String& p) { return permCanWrite(user, p); }
static String absPath(const String& arg) {
  if (!arg.length()) return cwd;
  return fsResolve(cwd, homeOf(user), arg);
}

static void endData() {
  if (xfile) xfile.close();
  data.stop();
  xfer = X_NONE;
  listBuf = String();
  pasv = false;
}

static bool openData() {
  if (!pasv) { reply(425, F("Use PASV first")); return false; }
  unsigned long t0 = millis();
  while (!dataServer.hasClient() && millis() - t0 < 5000) { delay(5); }
  if (!dataServer.hasClient()) { reply(425, F("Can't open data connection")); pasv = false; return false; }
  data = dataServer.accept();
  data.setNoDelay(true);
  return true;
}

static String listLine(Dir& d, bool full) {
  String n = d.fileName();
  if (!full) return n + "\r\n";
  char b[80];
  time_t t = d.fileTime();
  struct tm* tm = localtime(&t);
  char ds[16];
  strftime(ds, sizeof(ds), "%b %d %H:%M", tm);
  snprintf(b, sizeof(b), "%s 1 %s %s %10u %s ", d.isDirectory() ? "drwxr-xr-x" : "-rw-r--r--", "root", "root",
           (unsigned)(d.isDirectory() ? 0 : d.fileSize()), ds);
  return String(b) + n + "\r\n";
}

static void startList(const String& arg, bool full) {
  String a = arg;
  while (a.startsWith("-")) {  // ignore "ls -la" style flags clients send
    int sp = a.indexOf(' ');
    a = sp < 0 ? String() : a.substring(sp + 1);
  }
  String p = absPath(a);
  if (!fsIsDir(p)) { reply(550, F("No such directory")); return; }
  if (!openData()) return;
  reply(150, F("Here comes the directory listing"));
  Dir d = LittleFS.openDir(p);
  while (d.next() && listBuf.length() < 16000) listBuf += listLine(d, full);
  listPos = 0;
  xfer = full ? X_LIST : X_NLST;
}

static void command(const String& ln) {
  int sp = ln.indexOf(' ');
  String cmd = sp < 0 ? ln : ln.substring(0, sp), arg = sp < 0 ? String() : ln.substring(sp + 1);
  cmd.toUpperCase();
  lastActivity = millis();
  if (cmd == "QUIT") { reply(221, F("Goodbye")); ctrl.stop(); return; }
  if (cmd == "USER") { pendingUser = arg; reply(331, F("Password please")); return; }
  if (cmd == "PASS") {
    if (authCheck(pendingUser, arg)) {
      user = pendingUser;
      loggedIn = true;
      cwd = homeOf(user);
      if (!fsIsDir(cwd)) cwd = "/";
      klog(String(F("ftpd: login ")) + user + F(" from ") + ctrl.remoteIP().toString());
      reply(230, F("Logged in"));
    } else {
      klog(String(F("ftpd: FAILED login for '")) + pendingUser + "'");
      reply(530, F("Login incorrect"));
      if (++failed >= 3) ctrl.stop();
    }
    return;
  }
  if (cmd == "SYST") { reply(215, F("UNIX Type: L8")); return; }
  if (cmd == "NOOP") { reply(200, F("OK")); return; }
  if (cmd == "FEAT") { ctrl.print(F("211-Features:\r\n SIZE\r\n UTF8\r\n EPSV\r\n PASV\r\n211 End\r\n")); return; }
  if (cmd == "OPTS") { reply(200, F("OK")); return; }
  if (!loggedIn) { reply(530, F("Please login with USER and PASS")); return; }
  if (cmd == "PWD" || cmd == "XPWD") { reply(257, "\"" + cwd + "\""); return; }
  if (cmd == "CWD" || cmd == "XCWD") {
    String p = absPath(arg);
    if (fsIsDir(p)) { cwd = p; reply(250, F("OK")); } else reply(550, F("No such directory"));
    return;
  }
  if (cmd == "CDUP") { cwd = fsDirname(cwd); reply(250, F("OK")); return; }
  if (cmd == "TYPE" || cmd == "MODE" || cmd == "STRU") { reply(200, F("OK")); return; }
  if (cmd == "PASV" || cmd == "EPSV") {
    data.stop();
    pasv = true;
    if (cmd == "EPSV") { reply(229, String(F("Entering Extended Passive Mode (|||")) + FTP_DATA_PORT + "|)"); return; }
    IPAddress ip = ctrl.localIP();
    reply(227, String(F("Entering Passive Mode (")) + ip[0] + "," + ip[1] + "," + ip[2] + "," + ip[3] + "," +
               (FTP_DATA_PORT >> 8) + "," + (FTP_DATA_PORT & 255) + ")");
    return;
  }
  if (cmd == "PORT" || cmd == "EPRT") { reply(502, F("Active mode not supported, use passive")); return; }
  if (cmd == "LIST") { startList(arg, true); return; }
  if (cmd == "NLST") { startList(arg, false); return; }
  if (cmd == "SIZE") {
    String p = absPath(arg);
    if (!LittleFS.exists(p) || fsIsDir(p)) { reply(550, F("No such file")); return; }
    File f = LittleFS.open(p, "r");
    reply(213, String((uint32_t)f.size()));
    f.close();
    return;
  }
  if (cmd == "RETR") {
    String p = absPath(arg);
    if (!LittleFS.exists(p) || fsIsDir(p)) { reply(550, F("No such file")); return; }
    if (!permCanRead(user, p)) { reply(550, F("Permission denied")); return; }
    if (!openData()) return;
    xfile = LittleFS.open(p, "r");
    reply(150, String(F("Sending ")) + p + " (" + xfile.size() + F(" bytes)"));
    xfer = X_RETR;
    xbytes = 0;
    return;
  }
  if (cmd == "STOR" || cmd == "APPE") {
    String p = absPath(arg);
    if (!canWrite(p)) { reply(550, F("Permission denied")); return; }
    if (!openData()) return;
    fsMkdirs(fsDirname(p));
    bool isNew = !LittleFS.exists(p);
    xfile = LittleFS.open(p, cmd == "APPE" ? "a" : "w");
    if (!xfile) { reply(550, F("Cannot write")); endData(); return; }
    if (isNew) permCreated(user, p);
    reply(150, F("Ready to receive"));
    xfer = X_STOR;
    xpath = p;
    xbytes = 0;
    return;
  }
  if (cmd == "DELE" || cmd == "RMD" || cmd == "XRMD") {
    String p = absPath(arg);
    if (!permCanDelete(user, p) || p == "/") { reply(550, F("Permission denied")); return; }
    if (!LittleFS.exists(p)) { reply(550, F("No such file")); return; }
    bool ok = fsIsDir(p) ? fsRemoveRecursive(p) : fsRemove(p);
    if (ok) permForget(p);
    reply(ok ? 250 : 550, ok ? F("Deleted") : F("Delete failed"));
    return;
  }
  if (cmd == "MKD" || cmd == "XMKD") {
    String p = absPath(arg);
    if (!canWrite(p)) { reply(550, F("Permission denied")); return; }
    if (fsMkdirs(p)) { permCreated(user, p); reply(257, "\"" + p + "\" created"); } else reply(550, F("Failed"));
    return;
  }
  if (cmd == "RNFR") {
    renameFrom = absPath(arg);
    if (!LittleFS.exists(renameFrom)) { reply(550, F("No such file")); return; }
    reply(350, F("Ready for RNTO"));
    return;
  }
  if (cmd == "RNTO") {
    String p = absPath(arg);
    if (!canWrite(p) || !permCanDelete(user, renameFrom)) { reply(550, F("Permission denied")); return; }
    bool ok = LittleFS.rename(renameFrom, p);
    if (ok) permMove(renameFrom, p);
    reply(ok ? 250 : 550, ok ? F("Rename done") : F("Rename failed"));
    return;
  }
  reply(502, F("Command not implemented"));
}

static void pumpData() {
  if (xfer == X_NONE) return;
  uint8_t buf[512];
  for (int k = 0; k < 8; k++) {  // up to 4 KB per tick
    if (xfer == X_LIST || xfer == X_NLST) {
      if (listPos >= listBuf.length()) { endData(); reply(226, F("Directory send OK")); return; }
      size_t n = std::min((size_t)512, listBuf.length() - listPos);
      size_t w = data.write((const uint8_t*)listBuf.c_str() + listPos, n);
      if (!w) return;
      listPos += w;
    } else if (xfer == X_RETR) {
      int n = xfile.read(buf, sizeof(buf));
      if (n <= 0) { endData(); reply(226, F("Transfer complete")); return; }
      size_t w = data.write(buf, n);
      if (w < (size_t)n) xfile.seek(xfile.position() - (n - w));
      if (!w) return;
    } else if (xfer == X_STOR) {
      int n = data.available();
      if (n <= 0) {
        if (!data.connected()) {
          endData();
          klog(String(F("ftpd: ")) + user + F(" uploaded ") + xpath + " (" + xbytes + F(" bytes)"));
          reply(226, F("Transfer complete"));
        }
        return;
      }
      n = data.read(buf, std::min(n, (int)sizeof(buf)));
      if (n > 0 && xfile.write(buf, n) != (size_t)n) { endData(); reply(552, F("Disk full")); return; }
      xbytes += n;
    }
  }
}

void ftpStart() {
  ctrlServer.begin();
  dataServer.begin();
}
void ftpStop() {
  endData();
  ctrl.stop();
  ctrlServer.stop();
  dataServer.stop();
}
void ftpTick() {
  if (ctrlServer.hasClient()) {
    WiFiClient c = ctrlServer.accept();
    if (ctrl.connected()) { c.print(F("421 Only one FTP client at a time\r\n")); c.stop(); }
    else {
      endData();
      ctrl = c;
      ctrl.setNoDelay(true);
      loggedIn = false;
      failed = 0;
      line = String();
      lastActivity = millis();
      reply(220, String(F(LC_NAME " " LC_VERSION " ftpd ready")));
    }
  }
  if (!ctrl.connected()) { if (xfer != X_NONE) endData(); return; }
  while (ctrl.available()) {
    char ch = ctrl.read();
    if (ch == '\n') {
      line.trim();
      if (line.length()) command(line);
      line = String();
    } else if (line.length() < 300) line += ch;
  }
  pumpData();
  if (millis() - lastActivity > 300000 && xfer == X_NONE) { reply(421, F("Timeout")); ctrl.stop(); }
}

#endif
