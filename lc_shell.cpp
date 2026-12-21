// lc_shell.cpp : terminals, login, line editing and lsh statement execution
#include "lc_shell.h"
#include "lc_nano.h"
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_limits.h"
#include "lc_auth.h"
#include "lc_job.h"
#include "lc_app.h"
#include "lc_perm.h"

LcSession sessions[1 + LC_MAX_TELNET];
const int sessionCount = 1 + LC_MAX_TELNET;
static String hostname = "liftcate";
LcApp* lcApps = nullptr;

LcApp::LcApp(const char* name, CmdFn fn, const char* h) : help(h), next(lcApps) {
  cmd.name = name;
  cmd.fn = fn;
  lcApps = this;
}

Print& consoleOut() { return sessions[0].term; }
String homeOf(const String& user) { return authHomeOf(user); }

// ---------------- environment ----------------
static const int ENV_MAX = 24;
static String envK[ENV_MAX], envV[ENV_MAX];

String envGet(const String& k) {
  for (int i = 0; i < ENV_MAX; i++) if (envK[i] == k) return envV[i];
  return String();
}
void envSet(const String& k, const String& v) {
  for (int i = 0; i < ENV_MAX; i++) if (envK[i] == k) { envV[i] = v; return; }
  for (int i = 0; i < ENV_MAX; i++) if (!envK[i].length()) { envK[i] = k; envV[i] = v; return; }
}
bool envAt(int i, String& k, String& v) {
  if (i >= ENV_MAX) return false;
  k = envK[i];
  v = envV[i];
  return true;
}
void envUnset(const String& k) {
  for (int i = 0; i < ENV_MAX; i++) if (envK[i] == k) { envK[i] = String(); envV[i] = String(); }
}
void envPrint(Print& out) {
  for (int i = 0; i < ENV_MAX; i++)
    if (envK[i].length() && envK[i] != "?" && envK[i] != "!") out.println(envK[i] + "=" + envV[i]);
}

// aliases: "name=value\n" lines (shared by all sessions, like the environment)
static String aliases;
String aliasGet(const String& name) {
  String k = String('\n') + name + '=';
  String a = String('\n') + aliases;
  int i = a.indexOf(k);
  if (i < 0) return String();
  int e = a.indexOf('\n', i + 1);
  return a.substring(i + k.length(), e < 0 ? a.length() : e);
}
static void aliasDel(const String& name) {
  String a = String('\n') + aliases, k = String('\n') + name + '=';
  int i = a.indexOf(k);
  if (i < 0) return;
  int e = a.indexOf('\n', i + 1);
  a.remove(i, (e < 0 ? a.length() : e) - i);
  aliases = a.substring(1);
}
int cmd_alias(ShellCtx& s, Print& out, int argc, String* argv, const String* in) {
  if (argc < 2) { int st = 0; while (st < (int)aliases.length()) { int e = aliases.indexOf('\n', st); out.print(F("alias ")); String l = aliases.substring(st, e); int q = l.indexOf('='); out.print(l.substring(0, q + 1)); out.print('\''); out.print(l.substring(q + 1)); out.println('\''); st = e + 1; } return 0; }
  int rc = 0;
  for (int i = 1; i < argc; i++) {
    int q = argv[i].indexOf('=');
    if (q <= 0) {
      String v = aliasGet(argv[i]);
      if (v.length()) { out.print(F("alias ")); out.print(argv[i]); out.print(F("='")); out.print(v); out.println('\''); }
      else { out.print(F("alias: ")); out.print(argv[i]); out.println(F(": not found")); rc = 1; }
      continue;
    }
    String n = argv[i].substring(0, q);
    aliasDel(n);
    if (aliases.length() < 1024) aliases += n + '=' + argv[i].substring(q + 1) + '\n';
  }
  return rc;
}
int cmd_unalias(ShellCtx& s, Print& out, int argc, String* argv, const String* in) {
  if (argc > 1 && argv[1] == F("-a")) { aliases = String(); return 0; }
  for (int i = 1; i < argc; i++) aliasDel(argv[i]);
  return 0;
}

String shellHostname() { return hostname; }
void shellSetHostname(const String& h) {
  hostname = h;
  hostname.trim();
  if (!hostname.length()) hostname = "liftcate";
}

CmdFn findCommand(const String& name) {
  for (int i = 0; i < commandCount; i++)
    if (!strcmp_P(name.c_str(), commands[i].name)) return (CmdFn)pgm_read_ptr(&commands[i].fn);
  for (LcApp* a = lcApps; a; a = a->next)
    if (name == a->cmd.name) return a->cmd.fn;
  return nullptr;
}

// ---------------- arithmetic $(( )) ----------------
struct Arith {
  ShellCtx& s;
  String e;
  int i = 0;
  Arith(ShellCtx& c, const String& x) : s(c), e(x) {}
  void ws() { while (i < (int)e.length() && e[i] == ' ') i++; }
  bool eat(const char* t) {
    ws();
    int n = strlen(t);
    if (!strncmp(e.c_str() + i, t, n)) { i += n; return true; }
    return false;
  }
  long atom() {
    ws();
    if (eat("(")) { long v = orr(); eat(")"); return v; }
    if (eat("-")) return -atom();
    if (eat("!")) return !atom();
    if (i < (int)e.length() && e[i] == '$') {  // $1 $# $? and $NAME
      i++;
      if (i < (int)e.length() && isdigit(e[i])) return jobArg(e[i++] - '0').toInt();
      if (i < (int)e.length() && e[i] == '#') { i++; return jobArgCount(); }
      if (i < (int)e.length() && e[i] == '?') { i++; return envGet("?").toInt(); }
    }
    if (i < (int)e.length() && isdigit(e[i])) {
      long v = 0;
      while (i < (int)e.length() && isdigit(e[i])) v = v * 10 + (e[i++] - '0');
      return v;
    }
    int st = i;
    while (i < (int)e.length() && (isalnum(e[i]) || e[i] == '_')) i++;
    String name = e.substring(st, i);
    if (!name.length()) { i++; return 0; }
    if (name.length() == 1 && isdigit(name[0])) return jobArg(name.toInt()).toInt();
    return envGet(name).toInt();
  }
  long mul() {
    long v = atom();
    while (true) {
      if (eat("*")) v *= atom();
      else if (eat("/")) { long d = atom(); v = d ? v / d : 0; }
      else if (eat("%")) { long d = atom(); v = d ? v % d : 0; }
      else return v;
    }
  }
  long add() {
    long v = mul();
    while (true) {
      if (eat("+")) v += mul();
      else if (eat("-")) v -= mul();
      else return v;
    }
  }
  long cmp() {
    long v = add();
    while (true) {
      if (eat("<=")) v = v <= add();
      else if (eat(">=")) v = v >= add();
      else if (eat("<")) v = v < add();
      else if (eat(">")) v = v > add();
      else if (eat("==")) v = v == add();
      else if (eat("!=")) v = v != add();
      else return v;
    }
  }
  long andd() { long v = cmp(); while (eat("&&")) { long r = cmp(); v = v && r; } return v; }
  long orr() { long v = andd(); while (eat("||")) { long r = andd(); v = v || r; } return v; }
};

long shellArith(ShellCtx& s, const String& e) { Arith a(s, e); return a.orr(); }

// ---------------- expansion ----------------
static int matchParen(const String& w, int open) {  // index of the ')' matching w[open]=='('
  int depth = 0;
  char q = 0;
  for (int i = open; i < (int)w.length(); i++) {
    char c = w[i];
    if (q) { if (c == q) q = 0; continue; }
    if (c == '\'' || c == '"') { q = c; continue; }
    if (c == '(') depth++;
    if (c == ')' && --depth == 0) return i;
  }
  return -1;
}

String expandWord(ShellCtx& s, const String& w) {
  String out;
  for (int i = 0; i < (int)w.length(); i++) {
    char c = w[i];
    if (c == '\\' && i + 1 < (int)w.length()) {
      char n = w[++i];
      if (n == 'n') out += '\n';
      else if (n == 't') out += '\t';
      else out += n;
      continue;
    }
    if (c != '$' || i + 1 >= (int)w.length()) { out += c; continue; }
    char n = w[i + 1];
    if (n == '(' && i + 2 < (int)w.length() && w[i + 2] == '(') {  // $(( arithmetic ))
      int close = matchParen(w, i + 1);  // the outer ')' of "))"
      if (close < 0 || w[close - 1] != ')') { out += c; continue; }
      Arith a(s, w.substring(i + 3, close - 1));
      out += String(a.orr());
      i = close;
      continue;
    }
    if (n == '(') {  // $( command )
      int close = matchParen(w, i + 1);
      if (close < 0) { out += c; continue; }
      StringOut so;
      jobRunSync(w.substring(i + 2, close), s, so);
      String r = so.buf;
      while (r.endsWith("\n")) r.remove(r.length() - 1);
      out += r;
      i = close;
      continue;
    }
    if (n == '{') {
      int close = w.indexOf('}', i + 2);
      if (close < 0) { out += c; continue; }
      out += envGet(w.substring(i + 2, close));
      i = close;
      continue;
    }
    if (n == '?') { out += envGet("?").length() ? envGet("?") : String("0"); i++; continue; }
    if (n == '$') { out += String(curProc ? curProc->pid : 1); i++; continue; }
    if (n == '!') { out += String(lastBgPid); i++; continue; }
    if (n == '#') { out += String(jobArgCount()); i++; continue; }
    if (n == '@' || n == '*') {
      for (int k = 1; k <= jobArgCount(); k++) { if (k > 1) out += ' '; out += jobArg(k); }
      i++;
      continue;
    }
    if (isdigit(n)) { out += jobArg(n - '0'); i++; continue; }
    int j = i + 1;
    while (j < (int)w.length() && (isalnum(w[j]) || w[j] == '_')) j++;
    String k = w.substring(i + 1, j);
    if (!k.length()) { out += c; continue; }
    if (k == "USER" || k == "LOGNAME") out += s.user;
    else if (k == "HOME") out += homeOf(s.user);
    else if (k == "PWD") out += s.cwd;
    else if (k == "HOSTNAME") out += hostname;
    else if (k == "RANDOM") out += String(random(32768));
    else if (k == "SECONDS") out += String(millis() / 1000);
    else out += envGet(k);
    i = j - 1;
  }
  return out;
}

// simple glob: * and ? in the last path component
static bool globMatch(const char* p, const char* t) {
  if (*p == 0) return *t == 0;
  if (*p == '*') return globMatch(p + 1, t) || (*t && globMatch(p, t + 1));
  if (*t && (*p == '?' || *p == *t)) return globMatch(p + 1, t + 1);
  return false;
}

static int globExpand(ShellCtx& s, const String& word, String* argv, int argc) {
  int slash = word.lastIndexOf('/');
  String dirPart = slash >= 0 ? word.substring(0, slash + 1) : String();
  String pat = word.substring(slash + 1);
  String dir = fsResolve(s.cwd, homeOf(s.user), dirPart.length() ? dirPart : String("."));
  String names[LC_MAX_ARGS];
  int n = 0;
  LcDir d = fsOpenDir(dir);
  while (d.next() && n < LC_MAX_ARGS) {
    String nm = d.fileName();
    if (nm.startsWith(".") && !pat.startsWith(".")) continue;
    if (globMatch(pat.c_str(), nm.c_str())) names[n++] = nm;
  }
  // sort
  for (int a = 1; a < n; a++)
    for (int b = a; b > 0 && names[b] < names[b - 1]; b--) { String t = names[b]; names[b] = names[b - 1]; names[b - 1] = t; }
  if (!n) { if (argc < LC_MAX_ARGS) argv[argc++] = word; return argc; }  // no match: keep the word
  for (int k = 0; k < n && argc < LC_MAX_ARGS; k++) argv[argc++] = dirPart + names[k];
  return argc;
}

int tokenize(ShellCtx& s, const String& line, String* argv, String& outFile, bool& append, String& inFile) {
  int argc = 0;
  outFile = "";
  inFile = "";
  append = false;
  int i = 0, n = line.length();
  int redir = 0;  // 1 = next word is output file, 2 = input file
  while (i < n) {
    while (i < n && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i >= n) break;
    if (line[i] == '>') {
      append = (i + 1 < n && line[i + 1] == '>');
      i += append ? 2 : 1;
      redir = 1;
      continue;
    }
    if (line[i] == '<') { i++; redir = 2; continue; }
    if (line[i] == '2' && i + 1 < n && line[i + 1] == '>') {  // 2>/dev/null etc: errors go to stdout here
      i += 2;
      while (i < n && line[i] == ' ') i++;
      while (i < n && line[i] != ' ') i++;
      continue;
    }
    String word;
    bool any = false, quoted = false;
    while (i < n && line[i] != ' ' && line[i] != '\t' && line[i] != '>' && line[i] != '<') {
      char c = line[i];
      if (c == '\'') {
        i++;
        while (i < n && line[i] != '\'') word += line[i++];
        i++;
        quoted = true;
      } else if (c == '"') {
        i++;
        String part;
        while (i < n && line[i] != '"') {
          if (line[i] == '\\' && i + 1 < n) { part += line[i++]; }
          part += line[i++];
        }
        i++;
        word += expandWord(s, part);
        quoted = true;
      } else if (c == '$' && i + 1 < n && line[i + 1] == '(') {
        int close = matchParen(line, i + 1);
        if (close < 0) close = n - 1;
        if (i + 2 < n && line[i + 2] == '(') { int c2 = line.indexOf("))", i); if (c2 > 0) close = c2 + 1; }
        word += expandWord(s, line.substring(i, close + 1));
        i = close + 1;
      } else {
        String part;
        while (i < n && line[i] != ' ' && line[i] != '\t' && line[i] != '>' && line[i] != '<' &&
               line[i] != '"' && line[i] != '\'' && !(line[i] == '$' && i + 1 < n && line[i + 1] == '(')) {
          if (line[i] == '\\' && i + 1 < n) part += line[i++];
          part += line[i++];
        }
        if (!quoted && (part.indexOf('*') >= 0 || part.indexOf('?') >= 0) && part.indexOf('$') < 0 && !word.length() && redir == 0 &&
            (i >= n || line[i] == ' ')) {
          argc = globExpand(s, part, argv, argc);
          any = false;
          word = "";
          break;
        }
        word += expandWord(s, part);
      }
      any = true;
    }
    if (!any) continue;
    if (redir == 1) { outFile = word; redir = 0; }
    else if (redir == 2) { inFile = word; redir = 0; }
    else if (argc < LC_MAX_ARGS) argv[argc++] = word;
  }
  return argc;
}

class FileOut : public Print {
 public:
  File f;
  size_t write(uint8_t c) override { return f.write(c); }
  size_t write(const uint8_t* b, size_t n) override { return f.write(b, n); }
};

String procfsRead(const String& path, bool& ok);  // lc_procfs.cpp

// runs one simple command (no ; | && ||)
static int runSimple(ShellCtx& s, const String& seg, Print& out, const String* in, Print* pipeOut) {
  String argv[LC_MAX_ARGS];
  String outFile, inFile;
  bool append;
  int argc = tokenize(s, seg, argv, outFile, append, inFile);
  if (argc == 0) return 0;

  // VAR=value assignments
  int eq = argv[0].indexOf('=');
  if (eq > 0 && !argv[0].startsWith("=")) {
    bool allAssign = true;
    for (int k = 0; k < argc; k++) if (argv[k].indexOf('=') <= 0) allAssign = false;
    if (allAssign) {
      for (int k = 0; k < argc; k++) {
        int e = argv[k].indexOf('=');
        envSet(argv[k].substring(0, e), argv[k].substring(e + 1));
      }
      return 0;
    }
  }

  String inBuf;
  if (inFile.length()) {
    String p = fsResolve(s.cwd, homeOf(s.user), inFile);
    bool ok = false;
    inBuf = procfsRead(p, ok);
    if (!ok) {
      if (!LittleFS.exists(p) || fsIsDir(p)) { out.println(String(F("lsh: ")) + inFile + F(": No such file")); return 1; }
      if (!permCanRead(s.user, p)) { out.println(String(F("lsh: ")) + inFile + F(": Permission denied")); return 1; }
      inBuf = fsReadFile(p);
    }
    in = &inBuf;
  }

  CmdFn cmd = findCommand(argv[0]);
  if (!cmd) {
    String path;
    if (isScriptPath(s, argv[0], path)) {
      if (!permCanRead(s.user, path)) { out.println(String(F("lsh: ")) + argv[0] + F(": Permission denied")); return 126; }
      String prog = fsReadFile(path);
      return jobRunSync(prog, s, pipeOut ? *pipeOut : out, argv, argc);
    }
    out.println(String(F("lsh: ")) + argv[0] + F(": command not found"));
    return 127;
  }

  Print* target = pipeOut ? pipeOut : &out;
  FileOut fo;
  NullOut nul;
  if (outFile.length()) {
    String p = fsResolve(s.cwd, homeOf(s.user), outFile);
    if (p == "/dev/null") target = &nul;
    else if (p == "/dev/console" || p == "/dev/tty") target = &out;
    else {
      if (!permCanWrite(s.user, p)) { out.println(String(F("lsh: ")) + outFile + (limitsQuotaHit() ? F(": Disk quota exceeded") : F(": Permission denied"))); return 1; }
      bool isNew = !LittleFS.exists(p);
      fo.f = LittleFS.open(p, append ? "a" : "w");
      if (!fo.f) { out.println(String(F("lsh: cannot write ")) + outFile); return 1; }
      if (isNew) permCreated(s.user, p);
      target = &fo;
    }
  }
  int rc = cmd(s, *target, argc, argv, in);
  if (fo.f) fo.f.close();
  return rc;
}

// a | b | c
static int runPipeline(ShellCtx& s, const String& seg, Print& out) {
  String rest = seg;
  String input;
  bool haveInput = false;
  int rc = 0;
  while (true) {
    int bar = -1, paren = 0;
    char q = 0;
    for (int i = 0; i < (int)rest.length(); i++) {
      char c = rest[i];
      if (q) { if (c == q) q = 0; continue; }
      if (c == '"' || c == '\'') { q = c; continue; }
      if (c == '(') paren++;
      if (c == ')' && paren) paren--;
      if (c == '|' && !paren) { bar = i; break; }
    }
    String part = bar < 0 ? rest : rest.substring(0, bar);
    if (bar < 0) {
      rc = runSimple(s, part, out, haveInput ? &input : nullptr, nullptr);
      break;
    }
    StringOut buf;
    rc = runSimple(s, part, out, haveInput ? &input : nullptr, &buf);
    if (buf.overflow) out.println(F("lsh: pipe buffer full, output truncated"));
    input = buf.buf;
    haveInput = true;
    rest = rest.substring(bar + 1);
    if (lcKilled()) break;
  }
  return rc;
}

// a && b || c
int shellExecStatement(ShellCtx& s, const String& line, Print& out) {
  String l = line;
  l.trim();
  if (!l.length()) return 0;
  bool negate = false;
  if (l.startsWith("! ")) { negate = true; l = l.substring(2); l.trim(); }
  int rc = 0;
  int start = 0, paren = 0;
  char q = 0;
  int op = 0;  // 0 = always run, 1 = run if previous ok (&&), 2 = run if previous failed (||)
  for (int i = 0; i <= (int)l.length(); i++) {
    char c = i < (int)l.length() ? l[i] : 0;
    if (q) { if (c == q) q = 0; continue; }
    if (c == '"' || c == '\'') { q = c; continue; }
    if (c == '(') paren++;
    if (c == ')' && paren) paren--;
    bool andand = c == '&' && i + 1 < (int)l.length() && l[i + 1] == '&' && !paren;
    bool oror = c == '|' && i + 1 < (int)l.length() && l[i + 1] == '|' && !paren;
    if (c == 0 || andand || oror) {
      String seg = l.substring(start, i);
      seg.trim();
      bool run = op == 0 || (op == 1 && rc == 0) || (op == 2 && rc != 0);
      if (seg.length() && run) rc = runPipeline(s, seg, out);
      if (c == 0) break;
      op = andand ? 1 : 2;
      i++;
      start = i + 1;
      if (s.exitRequested || lcKilled()) break;
    }
  }
  if (negate) rc = rc ? 0 : 1;
  envSet("?", String(rc));
  return rc;
}

// ---------------- prompt / login ----------------
void shellPrompt(LcSession& s) {
  Print& o = s.term;
  if (s.state == LcSession::LOGIN_USER) { o.print(hostname + F(" login: ")); return; }
  if (s.state == LcSession::LOGIN_PASS) { o.print(F("Password: ")); return; }
  if (s.state == LcSession::EDIT || s.state == LcSession::NANO || s.fgPid) return;
  String home = homeOf(s.ctx.user);
  String shown = s.ctx.cwd;
  if (shown == home) shown = "~";
  else if (shown.startsWith(home + "/")) shown = "~" + shown.substring(home.length());
  String ps1 = envGet("PS1");
  if (ps1.length()) { o.print(expandWord(s.ctx, ps1)); return; }
  bool root = s.ctx.user == "root";
  o.print(String(F("\x1b[1;32m")) + s.ctx.user + "@" + hostname + F("\x1b[0m:\x1b[1;34m") + shown +
          F("\x1b[0m") + (root ? "# " : "$ "));
}

static void setSessionProc(LcSession& s, const String& cmd, const String& user) {
  Proc* p = procFind(s.pid);
  if (!p || p->type != P_SESSION) {
    p = procAlloc(P_SESSION, cmd, user, 1);
    if (!p) return;
    s.pid = p->pid;
    p->tty = s.idx;
    p->ttyPid = p->pid;
    p->state = 'S';
  }
  p->cmd = cmd;
  p->user = user;
}

static void startLogin(LcSession& s) {
  s.state = LcSession::LOGIN_USER;
  s.line = "";
  s.fgPid = 0;
  s.ctx = ShellCtx();
  s.ctx.sess = s.idx;
  setSessionProc(s, "login", "root");
  s.term.println();
  s.term.println(String(F(LC_NAME " " LC_VERSION " ")) + hostname + " " + s.tty);
  s.term.println();
  shellPrompt(s);
}

static void loginOk(LcSession& s, const String& user) {
  s.state = LcSession::SHELL;
  s.ctx = ShellCtx();
  s.ctx.user = user;
  s.ctx.cwd = homeOf(user);
  s.ctx.sess = s.idx;
  if (!LittleFS.exists(s.ctx.cwd)) fsMkdirs(s.ctx.cwd);
  s.loginAt = millis();
  s.failedLogins = 0;
  setSessionProc(s, "-lsh", user);
  klog(String(F("login: ")) + user + F(" on ") + s.tty);
  s.term.print(fsReadFile("/etc/motd"));
  String profile = homeOf(user) + F("/.profile");
  if (LittleFS.exists(profile)) {
    Proc* p = jobSpawn(fsReadFile(profile), profile, &s.ctx, s.ctx, s.pid, s.idx, true);
    if (p) { s.fgPid = p->pid; return; }
  }
  shellPrompt(s);
}

static void closeSession(LcSession& s) {
  klog(String(F("logout: ")) + (s.state >= LcSession::SHELL ? s.ctx.user : String("-")) + F(" on ") + s.tty);
  if (s.fgPid) { int f = s.fgPid; s.fgPid = 0; procKill(f, 1); }
#if LC_WITH_NANO
  nanoFree(s);
#endif
  if (s.telnet || s.web) {
    s.term.flushOut();
    if (s.telnet) s.client.stop();
    if (s.pipe) { delete s.pipe; s.pipe = nullptr; }
    s.web = false;
    s.state = LcSession::OFF;
    s.io = nullptr;
    s.term.io = nullptr;
    Proc* p = procFind(s.pid);
    if (p && p->type == P_SESSION) { p->pid = 0; p->cmd = String(); p->user = String(); }
    s.pid = 0;
  } else {
    startLogin(s);  // serial console just shows login again (like getty)
  }
}

void shellKillSession(int idx) {
  if (idx < 0 || idx >= sessionCount) return;
  LcSession& s = sessions[idx];
  if (s.state == LcSession::OFF) return;
  s.term.println(F("\nkilled."));
  closeSession(s);
}

// called by the kernel whenever a process exits
void shellOnProcExit(Proc& p) {
  if (p.type != P_JOB || p.tty < 0 || p.tty >= sessionCount) return;
  LcSession& s = sessions[p.tty];
  if (s.state == LcSession::OFF || s.pid != p.ttyPid) return;
  if (s.fgPid == p.pid) {
    s.fgPid = 0;
    s.term.flushOut();
    Proc* nf = procFind(s.pendingFg);
    s.pendingFg = 0;
    if (nf) {
      nf->fg = true;
      if (nf->state == 'T') nf->state = 'R';
      s.fgPid = nf->pid;
      return;
    }
    if (s.ctx.exitRequested) {
      s.ctx.exitRequested = false;
      s.term.println(F("logout"));
      closeSession(s);
      return;
    }
    if (s.state == LcSession::SHELL) shellPrompt(s);
  } else if (!p.fg && p.ppid == s.pid && s.state == LcSession::SHELL) {
    s.term.printf_P(PSTR("\n[%d]+  Done                    %s\n"), p.pid, p.cmd.c_str());
    if (!s.fgPid) { shellPrompt(s); s.term.print(s.line); }
  }
}

// ---------------- editor ----------------
void shellBeginEdit(LcSession& s, const String& path) {
  s.state = LcSession::EDIT;
  s.editPath = path;
  s.editBuf = fsReadFile(path);
  Print& o = s.term;
  o.println(String(F("-- lce: editing ")) + path + F(" --"));
  o.println(F("   type lines to append.  :p print  :d delete last line  :c clear"));
  o.println(F("   :wq save & quit  :q quit without saving"));
  if (s.editBuf.length()) {
    o.println(F("-- current content --"));
    o.print(s.editBuf);
    if (!s.editBuf.endsWith("\n")) o.println();
    o.println(F("---------------------"));
  }
}

static void editLine(LcSession& s, const String& line) {
  Print& o = s.term;
  if (line == ":wq" || line == ":w" || line == ":x") {
    if (!permCanWrite(s.ctx.user, s.editPath)) o.println(F("lce: permission denied, not saved"));
    else if (bool isNew = !LittleFS.exists(s.editPath); fsWriteFile(s.editPath, s.editBuf)) {
      if (isNew) permCreated(s.ctx.user, s.editPath);
      o.println(String(F("saved ")) + s.editBuf.length() + F(" bytes"));
    } else o.println(F("lce: write failed"));
    if (line == ":w") return;
    s.state = LcSession::SHELL;
  } else if (line == ":q") {
    o.println(F("lce: quit without saving"));
    s.state = LcSession::SHELL;
  } else if (line == ":p") {
    o.print(s.editBuf);
  } else if (line == ":c") {
    s.editBuf = "";
  } else if (line == ":d") {
    String b = s.editBuf;
    if (b.endsWith("\n")) b.remove(b.length() - 1);
    int i = b.lastIndexOf('\n');
    s.editBuf = i < 0 ? String() : b.substring(0, i + 1);
  } else {
    if (s.editBuf.length() > 12288) { o.println(F("lce: file too large")); return; }
    s.editBuf += line + "\n";
  }
  if (s.state == LcSession::SHELL) { s.editBuf = String(); shellPrompt(s); }
}

// ---------------- input handling ----------------
static void submitLine(LcSession& s) {
  String line = s.line;
  s.line = "";
  Print& o = s.term;
  o.println();

  if (s.fgPid) {  // a foreground job is running: the line goes to it (read)
    Proc* p = procFind(s.fgPid);
    if (p) jobDeliverLine(*p, line);
    return;
  }

  switch (s.state) {
    case LcSession::LOGIN_USER:
      line.trim();
      if (!line.length()) { shellPrompt(s); return; }
      s.pendingUser = line;
      s.state = LcSession::LOGIN_PASS;
      shellPrompt(s);
      return;
    case LcSession::LOGIN_PASS:
      if (authCheck(s.pendingUser, line)) {
        loginOk(s, s.pendingUser);
      } else {
        klog(String(F("login: FAILED for '")) + s.pendingUser + F("' on ") + s.tty);
        o.println(F("Login incorrect"));
        s.failedLogins++;
        if ((s.telnet || s.web) && s.failedLogins >= 3) { closeSession(s); return; }
        s.state = LcSession::LOGIN_USER;
        shellPrompt(s);
      }
      return;
    case LcSession::EDIT:
      editLine(s, line);
      return;
    case LcSession::SHELL: {
      String t = line;
      t.trim();
      if (!t.length()) { shellPrompt(s); return; }
      if (s.histCount == 0 || s.history[(s.histCount - 1) % LC_HISTORY] != t) {
        s.history[s.histCount % LC_HISTORY] = t;
        s.histCount++;
      }
      s.histPos = s.histCount;
      if (t.startsWith("!") && t.length() > 1 && t != "!" ) {  // !! and !n history expansion
        int idx = t == "!!" ? s.histCount - 2 : t.substring(1).toInt() - 1;
        if (idx >= 0 && idx < s.histCount && idx >= s.histCount - LC_HISTORY - 1) {
          t = s.history[idx % LC_HISTORY];
          o.println(t);
        }
      }
      bool bg = t.endsWith("&") && !t.endsWith("&&");
      if (bg) { t.remove(t.length() - 1); t.trim(); }
      Proc* p = bg ? jobSpawn(t, t, nullptr, s.ctx, s.pid, s.idx, false)
                   : jobSpawn(t, t, &s.ctx, s.ctx, s.pid, s.idx, true);
      if (!p) { shellPrompt(s); return; }
      if (bg) {
        lastBgPid = p->pid;
        envSet("!", String(p->pid));
        o.printf_P(PSTR("[%d]\n"), p->pid);
        shellPrompt(s);
      } else {
        s.fgPid = p->pid;
      }
      return;
    }
    default:
      return;
  }
}

static void replaceLine(LcSession& s, const String& nl) {
  for (unsigned i = 0; i < s.line.length(); i++) s.term.print(F("\b \b"));
  s.line = nl;
  s.term.print(nl);
}

static void handleChar(LcSession& s, uint8_t c) {
  // telnet IAC negotiation: just swallow it
  if (s.telnet) {
    if (s.iac == 1) {
      if (c >= 251 && c <= 254) { s.iac = 2; return; }
      if (c == 250) { s.iac = 3; return; }
      s.iac = 0;
      if (c != 255) return;
    } else if (s.iac == 2) { s.iac = 0; return; }
    else if (s.iac == 3) { if (c == 255) s.iac = 4; return; }
    else if (s.iac == 4) { s.iac = (c == 240) ? 0 : 3; return; }
    else if (c == 255) { s.iac = 1; return; }
  }
#if LC_WITH_NANO
  if (s.state == LcSession::NANO) { nanoKey(s, c); return; }
#endif
  // ANSI escape: arrow keys
  if (s.esc == 1) { s.esc = (c == '[') ? 2 : 0; return; }
  if (s.esc == 2) {
    s.esc = 0;
    if (s.state != LcSession::SHELL || s.fgPid) return;
    if (c == 'A' && s.histPos > 0 && s.histPos > s.histCount - LC_HISTORY) {
      s.histPos--;
      replaceLine(s, s.history[s.histPos % LC_HISTORY]);
    } else if (c == 'B' && s.histPos < s.histCount) {
      s.histPos++;
      replaceLine(s, s.histPos == s.histCount ? String() : s.history[s.histPos % LC_HISTORY]);
    }
    return;
  }
  if (c == 0x1b) { s.esc = 1; return; }

  if (c == '\r' || c == '\n') {
    if (c == '\n' && s.lastCR) { s.lastCR = false; return; }
    s.lastCR = (c == '\r');
    submitLine(s);
    return;
  }
  s.lastCR = false;
  if (c == 0) return;
  if (c == 0x08 || c == 0x7f) {
    if (s.line.length()) {
      s.line.remove(s.line.length() - 1);
      if (s.state != LcSession::LOGIN_PASS) s.term.print(F("\b \b"));
    }
    return;
  }
  if (c == 0x03) {  // Ctrl-C
    s.term.println(F("^C"));
    s.line = "";
    if (s.fgPid) { procKill(s.fgPid, 2); return; }
    if (s.state == LcSession::EDIT) s.state = LcSession::SHELL;
    shellPrompt(s);
    return;
  }
  if (c == 0x1a && s.fgPid) {  // Ctrl-Z: stop the foreground job
    Proc* p = procFind(s.fgPid);
    s.fgPid = 0;
    if (p) {
      procKill(p->pid, 19);
      p->fg = false;
      s.term.printf_P(PSTR("^Z\n[%d]+  Stopped                 %s\n"), p->pid, p->cmd.c_str());
    }
    shellPrompt(s);
    return;
  }
  if (c == 0x04 && s.line.length() == 0 && s.state == LcSession::SHELL && !s.fgPid) {  // Ctrl-D
    s.term.println(F("logout"));
    closeSession(s);
    return;
  }
  if (c == 0x0c && !s.fgPid) {  // Ctrl-L
    s.term.print(F("\x1b[2J\x1b[H"));
    shellPrompt(s);
    s.term.print(s.line);
    return;
  }
  if (c == '\t' && s.state == LcSession::SHELL && !s.fgPid) {  // tab completion of commands and files
    int sp = s.line.lastIndexOf(' ');
    String word = s.line.substring(sp + 1);
    String match;
    int count = 0;
    if (sp < 0) {
      for (int i = 0; i < commandCount; i++)
        if (strncmp_P(word.c_str(), commands[i].name, word.length()) == 0) { match = FPSTR(commands[i].name); count++; }
      for (LcApp* a = lcApps; a; a = a->next)
        if (String(a->cmd.name).startsWith(word)) { match = a->cmd.name; count++; }
    }
    if (!count) {
      int sl = word.lastIndexOf('/');
      String dirPart = sl >= 0 ? word.substring(0, sl + 1) : String();
      String pre = word.substring(sl + 1);
      String dir = fsResolve(s.ctx.cwd, homeOf(s.ctx.user), dirPart.length() ? dirPart : String("."));
      LcDir d = fsOpenDir(dir);
      while (d.next()) {
        if (d.fileName().startsWith(pre)) {
          match = dirPart + d.fileName() + (d.isDirectory() ? "/" : "");
          count++;
        }
      }
    }
    if (count == 1) {
      String add = match.substring(word.length());
      if (!match.endsWith("/")) add += ' ';
      s.line += add;
      s.term.print(add);
    }
    return;
  }
  if (c < 32) return;
  if (s.line.length() >= 240) return;
  s.line += (char)c;
  if (s.state != LcSession::LOGIN_PASS) s.term.write(c);
}

// ---------------- public ----------------
void shellInit() {
  shellSetHostname(fsReadFile("/etc/hostname"));
  envSet("PATH", "/bin");
  envSet("SHELL", "/bin/lsh");
  envSet("TERM", "vt100");
  for (int i = 0; i < sessionCount; i++) sessions[i].idx = i;
  LcSession& s = sessions[0];
  s.telnet = false;
  s.io = &Serial;
  s.term.io = &Serial;
  s.tty = "ttyS0";
  startLogin(s);
}

bool shellAttachTelnet(WiFiClient& c) {
  for (int i = 1; i < sessionCount; i++) {
    LcSession& s = sessions[i];
    if (s.state != LcSession::OFF && (s.web || s.client.connected())) continue;
    if (s.state != LcSession::OFF) closeSession(s);
    s = LcSession();
    s.idx = i;
    s.telnet = true;
    s.client = c;
    s.client.setNoDelay(true);
    s.io = &s.client;
    s.term.io = &s.client;
    s.tty = String(F("pts/")) + (i - 1);
    // IAC WILL ECHO, IAC WILL SUPPRESS-GO-AHEAD, IAC DO SUPPRESS-GO-AHEAD
    const uint8_t neg[] = {255, 251, 1, 255, 251, 3, 255, 253, 3};
    s.client.write(neg, sizeof(neg));
    klog(String(F("telnetd: connection from ")) + c.remoteIP().toString() + F(" -> ") + s.tty);
    startLogin(s);
    return true;
  }
  return false;
}

int shellAttachWeb(const String& user, const char* tty) {
  for (int i = 1; i < sessionCount; i++) {
    LcSession& s = sessions[i];
    if (s.state != LcSession::OFF) {
      if (s.telnet && !s.client.connected()) closeSession(s);
      else continue;
    }
    s = LcSession();
    s.idx = i;
    s.web = true;
    s.pipe = new WebPipe();
    s.pipe->lastPoll = millis();
    s.pipe->token = RANDOM_REG32;
    s.io = s.pipe;
    s.term.io = s.pipe;
    s.tty = String(tty) + (i - 1);
    klog(String(F("terminal for ")) + user + F(" -> ") + s.tty);
    loginOk(s, user);
    return i;
  }
  return -1;
}
WebPipe* shellWebPipe(int idx, uint32_t token) {
  if (idx < 1 || idx >= sessionCount) return nullptr;
  LcSession& s = sessions[idx];
  if (s.state == LcSession::OFF || !s.web || !s.pipe || s.pipe->token != token) return nullptr;
  s.pipe->lastPoll = millis();
  return s.pipe;
}

static uint8_t shellDepth = 0;
void shellLoop() {
  if (shellDepth) return;  // not re-entrant (lcIdle inside a command)
  shellDepth++;
  for (int i = 0; i < sessionCount; i++) {
    LcSession& s = sessions[i];
    if (s.state == LcSession::OFF || !s.io) continue;
    if (s.telnet && !s.client.connected()) {
      klog(String(F("telnetd: ")) + s.tty + F(" disconnected"));
      closeSession(s);
      continue;
    }
    if (s.web && s.pipe && millis() - s.pipe->lastPoll > 60000) {
      klog(String(F("httpd: web terminal ")) + s.tty + F(" timed out"));
      closeSession(s);
      continue;
    }
    uint32_t t0 = micros();
    int budget = 64;
    while (s.io && s.io->available() && budget--) handleChar(s, s.io->read());
#if LC_WITH_NANO
    if (s.state == LcSession::NANO) nanoRender(s);
#endif
    s.term.flushOut();
    Proc* p = procFind(s.pid);
    if (p) { uint32_t dt = micros() - t0; p->cpuUs += dt; p->winUs += dt; }
  }
  shellDepth--;
}
