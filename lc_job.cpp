// lc_job.cpp : the lsh script interpreter. A script is compiled into a list of
// statements; the scheduler executes a few of them per time slice, so many
// scripts (and the terminals) run at the same time.
#include "lc_job.h"
#include "lc_hw.h"
#include "lc_basic.h"
#include "lc_fs.h"
#include "lc_lpy.h"
#include "lc_perm.h"
#include "lc_svc.h"
#include "lc_limits.h"
#include "lc_lua.h"

Job* curJob = nullptr;
int16_t lastBgPid = 0;

// ---------------- output ----------------
size_t JobOut::write(uint8_t c) { return write(&c, 1); }
void JobOut::flushLog() {
  if (!pending.length() || !logFile.length()) return;
  logAppend(logFile, pending);
  pending = String();
}
size_t JobOut::write(const uint8_t* b, size_t n) {
#if LC_WITH_CLUSTER
  if (keep) { if (keep->length() < 65536) for (size_t i = 0; i < n; i++) if (b[i] != '\r') *keep += (char)b[i]; return n; }
#endif
  if (logFile.length()) {
    for (size_t i = 0; i < n; i++) if (b[i] != '\r') pending += (char)b[i];
    if (pending.length() > 200 || (n && b[n - 1] == '\n')) flushLog();
    return n;
  }
  if (tty == -2) { consoleOut().write(b, n); return n; }
  if (tty < 0 || tty >= sessionCount) return n;
  LcSession& s = sessions[tty];
  if (s.state == LcSession::OFF || s.pid != ttyPid) return n;
  s.term.write(b, n);
  return n;
}

// ---------------- helpers ----------------
static String firstWord(const String& s, String* rest = nullptr) {
  int i = 0;
  while (i < (int)s.length() && s[i] != ' ' && s[i] != '\t') i++;
  String w = s.substring(0, i);  // s may alias *rest
  if (rest) { String r = s.substring(i); r.trim(); *rest = r; }
  return w;
}

static bool isKeyword(const String& w) {
  return w == "if" || w == "then" || w == "elif" || w == "else" || w == "fi" || w == "while" ||
         w == "until" || w == "for" || w == "do" || w == "done" || w == "break" || w == "continue";
}

String jobArg(int i) {
  if (!curJob || i < 0 || i >= curJob->nargs) return String();
  return curJob->args[i];
}
int jobArgCount() { return curJob ? max(0, curJob->nargs - 1) : 0; }

bool isScriptPath(ShellCtx& s, const String& word, String& path) {
  if (word.indexOf('/') >= 0) path = fsResolve(s.cwd, homeOf(s.user), word);
  else path = "/bin/" + word;
  return LittleFS.exists(path) && !fsIsDir(path);
}

// ---------------- compiler ----------------
static void pushStmt(Job& j, String s) {
  s.trim();
  if (!s.length() || s[0] == '#') return;
  // "then cmd", "do cmd", "else cmd" -> keyword + statement
  String rest;
  String w = firstWord(s, &rest);
  if ((w == "then" || w == "do" || w == "else") && rest.length()) {
    j.st.push_back(w);
    pushStmt(j, rest);
    return;
  }
  j.st.push_back(s);
}

// shell functions: name() { ...; } (shared by all sessions, like aliases)
struct ShFunc { String name, body; };
static std::vector<ShFunc> shFuncs;
static const String* funcBody(const String& name) {
  for (auto& f : shFuncs) if (f.name == name) return &f.body;
  return nullptr;
}
// "name() {" or "name() { first statement": the name, and in rest what follows the brace
static bool funcHeader(const String& s, String& name, String& rest) {
  int k = s.indexOf(F("()"));
  if (k <= 0) return false;
  for (int i = 0; i < k; i++) if (!isalnum((unsigned char)s[i]) && s[i] != '_') return false;
  rest = s.substring(k + 2);
  rest.trim();
  if (!rest.startsWith("{")) return false;
  rest.remove(0, 1);
  rest.trim();
  name = s.substring(0, k);
  return true;
}
// takes function definitions out of the statement list and stores them
static bool takeFunctions(Job& j, String& err) {
  for (size_t i = 0; i < j.st.size(); i++) {
    String name, first;
    if (!funcHeader(j.st[i], name, first)) continue;
    String body = first.length() ? first + '\n' : String();
    size_t e = i + 1;
    int depth = 1;
    for (; e < j.st.size(); e++) {
      String n2, r2;
      if (funcHeader(j.st[e], n2, r2)) depth++;
      if (j.st[e] == "}" && --depth == 0) break;
      body += j.st[e];
      body += '\n';
    }
    if (e >= j.st.size()) { err = String(F("missing } after ")) + name + F("()"); return false; }
    ShFunc* f = nullptr;
    for (auto& x : shFuncs) if (x.name == name) f = &x;
    if (!f) {
      if (shFuncs.size() >= 32) { err = F("too many functions"); return false; }
      shFuncs.push_back({name, String()});
      f = &shFuncs.back();
    }
    f->body = body;
    j.st.erase(j.st.begin() + i, j.st.begin() + e + 1);
    i--;
  }
  return true;
}

static bool compile(Job& j, const String& prog, String& err) {
  String cur;
  char q = 0;
  int paren = 0;
  for (unsigned i = 0; i < prog.length(); i++) {
    char c = prog[i];
    if (q) { cur += c; if (c == q) q = 0; continue; }
    if (c == '\\' && i + 1 < prog.length()) { cur += c; cur += prog[++i]; continue; }
    if (c == '\'' || c == '"') { q = c; cur += c; continue; }
    if (c == '(') paren++;
    if (c == ')' && paren) paren--;
    if (c == '#' && !paren && (cur.length() == 0 || cur.endsWith(" "))) {  // comment
      while (i + 1 < prog.length() && prog[i + 1] != '\n') i++;
      continue;
    }
    if ((c == '\n' || c == ';' || c == '\r') && !paren) { pushStmt(j, cur); cur = ""; continue; }
    cur += c;
  }
  pushStmt(j, cur);
  if (!takeFunctions(j, err)) return false;

  int n = j.st.size();
  j.jmp.assign(n, -1);
  j.end.assign(n, -1);
  j.iter.assign(n, -1);
  std::vector<int16_t> stack;     // open if/loop statements
  std::vector<int16_t> branches;  // if/elif/else indices of open ifs (-1 separates ifs)
  for (int i = 0; i < n; i++) {
    String w = firstWord(j.st[i]);
    if (w == "if") { stack.push_back(i); branches.push_back(-1); branches.push_back(i); }
    else if (w == "elif" || w == "else") {
      if (stack.empty() || firstWord(j.st[stack.back()]) != "if") { err = w + F(" without if"); return false; }
      j.jmp[branches.back()] = i;
      branches.push_back(i);
    } else if (w == "fi") {
      if (stack.empty() || firstWord(j.st[stack.back()]) != "if") { err = "fi without if"; return false; }
      j.jmp[branches.back()] = i;
      while (!branches.empty() && branches.back() != -1) { j.end[branches.back()] = i; branches.pop_back(); }
      if (!branches.empty()) branches.pop_back();
      stack.pop_back();
    } else if (w == "while" || w == "until" || w == "for") {
      stack.push_back(i);
    } else if (w == "done") {
      if (stack.empty() || firstWord(j.st[stack.back()]) == "if") { err = "done without do"; return false; }
      j.jmp[stack.back()] = i;
      j.jmp[i] = stack.back();
      stack.pop_back();
    } else if (w == "break" || w == "continue") {
      int loop = -1;
      for (int k = stack.size() - 1; k >= 0; k--)
        if (firstWord(j.st[stack[k]]) != "if") { loop = stack[k]; break; }
      if (loop < 0) { err = w + F(" outside a loop"); return false; }
      j.jmp[i] = loop;
    }
  }
  if (!stack.empty()) { err = "unexpected end of script (missing fi/done)"; return false; }
  return true;
}

// ---------------- execution ----------------
static Proc* spawnChild(Job& j, Proc* p, const String& prog, const String& name, bool share,
                        const String* args, int nargs, Job::Engine eng = Job::SHELL) {
  int tty = p ? p->tty : -1;
  Proc* c = jobSpawn(prog, name, share ? j.ctx : nullptr, *j.ctx, p ? p->pid : 1, tty,
                     p ? p->fg : false, args, nargs, eng);
  if (c && c->job) c->job->jout.logFile = j.jout.logFile;  // a service's python app logs too
  return c;
}

static int runScriptFile(Job& j, Proc* p, const String& path, int argc, String* argv, bool share,
                         bool& paused) {
  String prog = fsReadFile(path);
  bool py = path.endsWith(F(".py")) || prog.startsWith(F("#!/bin/python")) || prog.startsWith(F("#!/usr/bin/python"));
  bool bas = path.endsWith(F(".bas")) || prog.startsWith(F("#!/bin/basic"));
#if LC_WITH_LUA
  bool lua = path.endsWith(F(".lua")) || prog.startsWith(F("#!/bin/lua"));
  if (lua) {
    if (j.sync) return lpyRunSyncLua(prog, *j.ctx, *j.out, argv, argc);
    Proc* c = spawnChild(j, p, prog, path, share, argv, argc, Job::LUA);
    if (!c) return 1;
    p->waitPid = c->pid;
    p->state = 'S';
    paused = true;
    return 0;
  }
#endif
  if (j.sync) {
    if (py) return lpyRunSync(prog, *j.ctx, *j.out, argv, argc);
    if (bas) return basicRunSync(prog, *j.ctx, *j.out);
    return jobRunSync(prog, *j.ctx, *j.out, argv, argc);
  }
  Proc* c = spawnChild(j, p, prog, path, share, argv, argc, py ? Job::PYTHON : bas ? Job::BASIC : Job::SHELL);
  if (!c) return 1;  // jobSpawn already said why
  p->waitPid = c->pid;
  p->state = 'S';
  paused = true;
  return 0;
}

// the words of "for VAR in words...", with results of expansions like $(ls) split at spaces
static void forWords(Job& j, const String& items, std::vector<String>& words) {
  String argv[LC_MAX_ARGS];
  String rf, ri; bool ap;
  int n = tokenize(*j.ctx, items, argv, rf, ap, ri);
  for (int k = 0; k < n; k++) {
    String a = argv[k];
    a.replace('\n', ' ');
    int i = 0;
    while (i < (int)a.length()) {
      while (i < (int)a.length() && a[i] == ' ') i++;
      int e = a.indexOf(' ', i);
      if (e < 0) e = a.length();
      if (e > i) words.push_back(a.substring(i, e));
      i = e;
    }
  }
}

// Executes the statement at pc. Returns false when the job must pause.
void topScreen(Print& out);
static bool execSimple(Job& j, Proc* p, String stmt, String w, String rest);
static bool stepStmt(Job& j, Proc* p) {
  String stmt = j.st[j.pc];
  String rest;
  String w = firstWord(stmt, &rest);
  if (w.length() && !isKeyword(w)) {  // alias ll='ls -l': replace the first word once
    String a = aliasGet(w);
    if (a.length()) { stmt = a + ' ' + rest; w = firstWord(stmt, &rest); }
  }
  if (w == "local" && rest.length()) { stmt = rest; w = firstWord(stmt, &rest); }  // variables are global
  Print& out = *j.out;
  bool jumped = j.jumped;
  j.jumped = false;

  if (isKeyword(w)) {
    if (w == "if" || w == "elif") {
      if (w == "elif" && !jumped) { j.pc = j.end[j.pc] + 1; return true; }  // previous branch ran
      int rc = shellExecStatement(*j.ctx, rest, out);
      if (rc == 0) j.pc++;
      else { j.pc = j.jmp[j.pc]; j.jumped = true; if (firstWord(j.st[j.pc]) == "fi") j.pc++; }
    } else if (w == "else") {
      if (jumped) j.pc++;
      else j.pc = j.end[j.pc] + 1;
    } else if (w == "then" || w == "do" || w == "fi") {
      j.pc++;
    } else if (w == "while" || w == "until") {
      j.resume = false;
      int rc = shellExecStatement(*j.ctx, rest, out);
      bool ok = (rc == 0) != (w == "until");
      j.pc = ok ? j.pc + 1 : j.jmp[j.pc] + 1;
      if (!ok) return true;
      return !(p && p->killed);
    } else if (w == "for") {
      // for VAR in words...
      String var, items;
      var = firstWord(rest, &items);
      String inw = firstWord(items, &items);
      if (inw != "in") { out.println(F("lsh: for: expected 'for VAR in ...'")); j.pc = j.jmp[j.pc] + 1; return true; }
      std::vector<String> words;
      forWords(j, items, words);
      int16_t& it = j.iter[j.pc];
      it = j.resume ? it + 1 : 0;
      j.resume = false;
      if (it < (int)words.size()) { envSet(var, words[it]); j.pc++; }
      else { it = -1; j.pc = j.jmp[j.pc] + 1; }
    } else if (w == "done") {
      j.pc = j.jmp[j.pc];
      j.resume = true;
      return !(p && p->killed);  // let other jobs run between iterations
    } else if (w == "break") {
      int loop = j.jmp[j.pc];
      j.iter[loop] = -1;
      j.pc = j.jmp[loop] + 1;
    } else if (w == "continue") {
      j.pc = j.jmp[j.pc];
      j.resume = true;
    }
    return true;
  }

  j.pc++;
  bool cont = execSimple(j, p, stmt, w, rest);
  if (j.again) { j.again = false; j.pc--; }
  if (j.quit) { j.quit = false; j.pc = j.st.size(); }
  return cont;
}

// Runs one command statement (not if/while/for...). Returns false when the job must pause; sets
// j.again to run the same statement again later, j.quit for exit.
static bool execSimple(Job& j, Proc* p, String stmt, String w, String rest) {
  Print& out = *j.out;
  // background: cmd &
  if (stmt.endsWith("&") && !stmt.endsWith("&&")) {
    String cmd = stmt.substring(0, stmt.length() - 1);
    cmd.trim();
    Proc* c = jobSpawn(cmd, cmd, nullptr, *j.ctx, p ? p->pid : 1, p ? p->tty : -1, false);
    if (!c) { j.lastRc = 1; return true; }
    lastBgPid = c->pid;
    envSet("!", String(c->pid));
    if (p && p->fg && p->tty >= 0 && j.ctx->sess >= 0) out.printf_P(PSTR("[%d]\n"), c->pid);
    j.lastRc = 0;
    return true;
  }

  bool simple = true;  // no unquoted | & > < (those go through the full shell)
  {
    char q = 0;
    for (unsigned i = 0; i < stmt.length() && simple; i++) {
      char c = stmt[i];
      if (q) { if (c == q) q = 0; }
      else if (c == '"' || c == '\'') q = c;
      else if (c == '|' || c == '&' || c == '>' || c == '<') simple = false;
    }
  }
  if (simple && !j.sync && p && (j.task || w == "ping" || w == "wifi" || w == "mqtt" || w == "ir" || w == "stepper")) {
    if (!j.task) {
      String argv[LC_MAX_ARGS], of, inf;
      bool ap;
      int argc = tokenize(*j.ctx, stmt, argv, of, ap, inf);
      if (argc) j.task = stepCmdNew(*j.ctx, argc, argv);
    }
    if (j.task) {
      uint32_t ms = 0;
      int rc = p->killed ? 130 : j.task->step(out, ms);
      if (rc >= 0) {
        delete j.task;
        j.task = nullptr;
        j.lastRc = rc;
        envSet("?", String(rc));
        return true;
      }
      j.again = true;
      p->wakeAt = millis() + ms;
      if (!p->wakeAt) p->wakeAt = 1;
      p->state = 'S';
      return false;
    }
  }
  if (simple) {
    // top / watch / led blink: one round per step, then sleep like `sleep` does. Waiting inside
    // the command would run the network and other sessions nested on this stack (crashed boards)
    if (!j.rep && !j.sync && p && (w == "top" || w == "watch" || w == "led" || w == "gpio")) {
      String a = expandWord(*j.ctx, rest), t;
      if (w == "gpio") {
        // gpio wait PIN EDGE [timeout s]: check every 5 ms; the edge counter catches short pulses
        if (firstWord(a, &a) == F("wait")) {
          int pin = hwPin(firstWord(a, &a));
          char e = edgeArg(firstWord(a, &a));
          float sec = a.length() ? a.toFloat() : 0;
          if (pin >= 0 && e && e != 'N' && (pin < 16 || e == 'H' || e == 'L')) {
            j.rep = 'G'; j.repLeft = 0; j.repPin = pin; j.repEdge = e; j.repMs = 5;
            j.repBase = hwWaitStart(pin, e);
            j.repEnd = sec > 0 ? millis() + (uint32_t)(sec * 1000) : 0;
            if (!j.repEnd && sec > 0) j.repEnd = 1;
          }
        }
      } else if (w == "top") {
        int count = 0;
        float sec = 2;
        bool ok = true;
        while (a.length()) {
          t = firstWord(a, &a);
          if (t == F("-b")) count = 1;
          else if (t == F("-n") && a.length()) count = firstWord(a, &a).toInt();
          else if (t == F("-d") && a.length()) sec = firstWord(a, &a).toFloat();
          else ok = false;
        }
        if (ok && count != 1) { j.rep = 'T'; j.repLeft = count; j.repMs = sec < 0.5f ? 500 : sec > 60 ? 60000 : (uint16_t)(sec * 1000); }
      } else if (w == "watch") {
        float sec = 2;
        if (a.startsWith(F("-n "))) { firstWord(a, &a); sec = firstWord(a, &a).toFloat(); }
        a.trim();
        if (a.length()) {
          j.rep = 'W';
          j.repLeft = 0;
          j.repMs = sec < 0.1f ? 100 : sec > 60 ? 60000 : (uint16_t)(sec * 1000);
          j.repCmd = a;
        }
      } else if (firstWord(a, &a) == F("blink")) {
        int n = a.length() ? a.toInt() : 3;
        if (n > 0) { j.rep = 'L'; j.repLeft = n * 2; j.repMs = 200; pinMode(LED_BUILTIN, OUTPUT); }
      }
    }
    if (j.rep && (w == "top" || w == "watch" || w == "led" || w == "gpio")) {
      if (p->killed) {
        if (j.rep == 'L') digitalWrite(LED_BUILTIN, !LC_LED_ON);
        j.rep = 0; j.repCmd = String(); j.lastRc = 130; return true;
      }
      if (j.rep == 'G') {
        bool done = hwWaitDone(j.repPin, j.repEdge, j.repBase);
        if (done || (j.repEnd && (int32_t)(millis() - j.repEnd) >= 0)) { j.rep = 0; j.lastRc = done ? 0 : 1; envSet("?", String(j.lastRc)); return true; }
      } else if (j.rep == 'T') { out.print(F("\x1b[2J\x1b[H")); topScreen(out); }
      else if (j.rep == 'W') {
        out.print(F("\x1b[2J\x1b[H"));
        out.printf_P(PSTR("Every %.1fs: %s\n\n"), j.repMs / 1000.0f, j.repCmd.c_str());
        jobRunSync(j.repCmd, *j.ctx, out);
      } else digitalWrite(LED_BUILTIN, (j.repLeft & 1) ? !LC_LED_ON : LC_LED_ON);  // even = on
      if (j.repLeft && --j.repLeft == 0) {
        if (j.rep == 'L') digitalWrite(LED_BUILTIN, !LC_LED_ON);
        j.rep = 0; j.repCmd = String(); j.lastRc = 0; return true;
      }
      j.again = true;  // run this statement again
      p->wakeAt = millis() + j.repMs;
      if (!p->wakeAt) p->wakeAt = 1;
      p->state = 'S';
      return false;
    }
    if (w == "sleep") {
      String a = expandWord(*j.ctx, rest);
      uint32_t ms = (uint32_t)(a.toFloat() * 1000);
      if (j.sync || !p) { j.lastRc = lcSleep(ms) ? 0 : 130; return true; }
      p->wakeAt = millis() + ms;
      if (!p->wakeAt) p->wakeAt = 1;
      p->state = 'S';
      j.lastRc = 0;
      return false;
    }
    // `exit` ends a script or background job; typed at the prompt it logs out (cmd_exit)
    if (w == "return" && j.nargs > 0) w = "exit";  // return [n] from a function
    if (w == "exit" && (j.nargs > 0 || j.sync || !p || !p->fg)) {
      j.lastRc = rest.length() ? expandWord(*j.ctx, rest).toInt() : j.lastRc;
      j.quit = true;
      return true;
    }
    if (w == "wait") {
      if (!p) return true;
      for (int i = 0; i < LC_MAX_PROCS; i++)
        if (procs[i].pid && procs[i].ppid == p->pid && procs[i].type == P_JOB) {
          j.again = true;  // check again later
          if (j.sync) { lcIdle(); return true; }
          p->wakeAt = millis() + 50;
          p->state = 'S';
          return false;
        }
      j.lastRc = 0;
      return true;
    }
    if (w == "read") {
      String var = rest.length() ? firstWord(rest) : String("REPLY");
      if (j.sync || !p || !p->fg || p->tty < 0) { envSet(var, ""); j.lastRc = 1; return true; }
      j.readVar = var;
      j.readWait = true;
      p->state = 'S';
      p->wakeAt = 0;
      sessions[p->tty].term.flushOut();
      return false;
    }
    // scripts, sh, source / .
    String argv[LC_MAX_ARGS];
    String rf, ri; bool ap;
    if (const String* fb = funcBody(w)) {  // a shell function: runs like a script sharing this shell
      int argc = tokenize(*j.ctx, stmt, argv, rf, ap, ri);
      String body = *fb;
      if (j.sync || !p) { j.lastRc = jobRunSync(body, *j.ctx, out, argv, argc); return true; }
      Proc* c = spawnChild(j, p, body, w, true, argv, argc);
      if (!c) { j.lastRc = 1; return true; }
      p->waitPid = c->pid;
      p->state = 'S';
      return false;
    }
    if (w == "sh" || w == "source" || w == "." || w == "python" || w == "python3" || w == "lpy" || w == "basic" ||
        (findCommand(w) == nullptr && w.indexOf('=') < 0 && w.indexOf('$') < 0 && isScriptPath(*j.ctx, w, rf))) {
      int argc = tokenize(*j.ctx, stmt, argv, rf, ap, ri);
      if (argc == 0) return true;
      String path;
      bool paused = false;
      if (w == "sh" || w == "source" || w == ".") {
        if (argc < 2) { out.println(F("usage: sh <script> [args]")); j.lastRc = 2; return true; }
        path = fsResolve(j.ctx->cwd, homeOf(j.ctx->user), argv[1]);
        if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("sh: ")) + argv[1] + F(": No such file")); j.lastRc = 127; return true; }
        j.lastRc = runScriptFile(j, p, path, argc - 1, argv + 1, w != "sh", paused);
        return !paused;
      }
      if (w == "basic") {
        String prog, name = F("basic");
        if (argc >= 2) {
          path = fsResolve(j.ctx->cwd, homeOf(j.ctx->user), argv[1]);
          if (!LittleFS.exists(path) && !argv[1].endsWith(F(".bas")) && LittleFS.exists(path + F(".bas"))) path += ".bas";
          if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("basic: can't open file '")) + argv[1] + "'"); j.lastRc = 2; return true; }
          if (!permCanRead(j.ctx->user, path)) { out.println(String(F("basic: ")) + argv[1] + F(": Permission denied")); j.lastRc = 1; return true; }
          prog = fsReadFile(path);
          name += " " + argv[1];
        }
        if (j.sync || !p) {
          if (!prog.length()) { out.println(F("basic: interactive mode needs a terminal")); j.lastRc = 2; return true; }
          j.lastRc = basicRunSync(prog, *j.ctx, out);
          return true;
        }
        Proc* c = spawnChild(j, p, prog, name, true, argv + 1, argc - 1, Job::BASIC);
        if (!c) { j.lastRc = 1; return true; }
        p->waitPid = c->pid; p->state = 'S';
        return false;
      }
#if LC_WITH_LUA
      if (w == "lua") {
        String prog, name = "lua";
        if (argc >= 3 && argv[1] == "-e") { prog = argv[2]; name = "lua -e"; }
        else if (argc >= 2) {
          path = fsResolve(j.ctx->cwd, homeOf(j.ctx->user), argv[1]);
          if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("lua: cannot open ")) + argv[1]); j.lastRc = 1; return true; }
          if (!permCanRead(j.ctx->user, path)) { out.println(String(F("lua: ")) + argv[1] + F(": Permission denied")); j.lastRc = 1; return true; }
          prog = fsReadFile(path);
          name += " " + argv[1];
        } else { out.println(F("usage: lua file.lua [args]  or  lua -e 'code'")); j.lastRc = 1; return true; }
        int skip = argv[1] == "-e" ? 2 : 1;
        if (j.sync || !p) { j.lastRc = lpyRunSyncLua(prog, *j.ctx, out, argv + skip, argc - skip); return true; }
        Proc* c = spawnChild(j, p, prog, name, true, argv + skip, argc - skip, Job::LUA);
        if (!c) { j.lastRc = 1; return true; }
        p->waitPid = c->pid; p->state = 'S';
        return false;
      }
#endif
      if (w == "python" || w == "python3" || w == "lpy") {
        if (argc < 2) {
          out.println(F("lpy: interactive mode is not supported, run: python <file.py>"));
          j.lastRc = 2;
          return true;
        }
        if (argv[1] == "-c" && argc > 2) {
          String code = argv[2];
          if (j.sync || !p) { j.lastRc = lpyRunSync(code, *j.ctx, out, argv + 2, argc - 2); return true; }
          Proc* c = spawnChild(j, p, code, "python -c", true, argv + 2, argc - 2, Job::PYTHON);
          if (!c) { j.lastRc = 1; return true; }
          p->waitPid = c->pid; p->state = 'S';
          return false;
        }
        path = fsResolve(j.ctx->cwd, homeOf(j.ctx->user), argv[1]);
        if (!LittleFS.exists(path) || fsIsDir(path)) { out.println(String(F("python: can't open file '")) + argv[1] + "'"); j.lastRc = 2; return true; }
        if (!permCanRead(j.ctx->user, path)) { out.println(String(F("python: ")) + argv[1] + F(": Permission denied")); j.lastRc = 1; return true; }
        String prog = fsReadFile(path);
        if (j.sync || !p) { j.lastRc = lpyRunSync(prog, *j.ctx, out, argv + 1, argc - 1); return true; }
        Proc* c = spawnChild(j, p, prog, "python " + argv[1], true, argv + 1, argc - 1, Job::PYTHON);
        if (!c) { j.lastRc = 1; return true; }
        p->waitPid = c->pid; p->state = 'S';
        return false;
      }
      if (isScriptPath(*j.ctx, argv[0], path)) {
        j.lastRc = runScriptFile(j, p, path, argc, argv, false, paused);
        return !paused;
      }
    }
  }
  j.lastRc = shellExecStatement(*j.ctx, stmt, out);
  envSet("?", String(j.lastRc));
  return true;
}

// ---------------- bytecode ----------------
// A script with if/while/for becomes lpy source: the control flow is Python, every command and
// condition is a call into _sh with its statement number (the commands still run through
// execSimple / shellExecStatement, so aliases, functions, top, read, sleep... behave the same).
//   while [ $i -lt 9 ]; do i=$((i+1)); done   ->  while _sh.t(0,'$i','-lt','9'):
//                                                  pass
//                                                  _sh.a('i','i+1')
static bool hasControl(const Job& j) {
  for (auto& s : j.st) {
    String w = firstWord(s);
    if (w == "if" || w == "while" || w == "until" || w == "for") return true;
  }
  return false;
}

// Two forms run without the full shell (no tokenizing, pipelines, redirections): they make most
// of the work of counting loops. NAME=$((expr)) and [ a op b ] with plain words or $variables.
static bool arithAssign(const String& s, String* name, String* expr) {
  int eq = s.indexOf('=');
  if (eq <= 0 || !s.endsWith("))") || s.substring(eq + 1, eq + 4) != "$((") return false;
  for (int k = 0; k < eq; k++)
    if (!(isalpha((unsigned char)s[k]) || s[k] == '_' || (k && isdigit((unsigned char)s[k])))) return false;
  String e = s.substring(eq + 4, s.length() - 2);
  for (unsigned k = 0; k < e.length(); k++) {
    char c = e[k];
    if (!isalnum((unsigned char)c) && !strchr("_ +-*/%()<>=!&|$#?", c)) return false;
    if (c == '$' && k + 1 < e.length() && e[k + 1] == '(') return false;
  }
  if (name) *name = s.substring(0, eq);
  if (expr) *expr = e;
  return true;
}
static bool simpleTest(const String& s, String* a, String* op, String* b) {
  if (!s.startsWith("[ ") || !s.endsWith(" ]")) return false;
  String t[3], r = s.substring(2, s.length() - 2);
  r.trim();
  for (int k = 0; k < 3; k++) {
    t[k] = firstWord(r, &r);
    if (!t[k].length()) return false;
    for (unsigned c = 0; c < t[k].length(); c++)
      if (!isalnum((unsigned char)t[k][c]) && !strchr("_${}\"-.:", t[k][c])) return false;
  }
  if (r.length() || t[0][0] == '-' || t[2][0] == '-') return false;
  static const char* const ops[] = {"-eq", "-ne", "-lt", "-le", "-gt", "-ge", "=", "!=", "=="};
  bool ok = false;
  for (auto o : ops) if (t[1] == o) ok = true;
  if (!ok) return false;
  if (a) { *a = t[0]; *op = t[1]; *b = t[2]; }
  return true;
}

// appends one line: ind spaces, then the template with each '#' replaced by the next argument
static void put(String& py, int ind, PGM_P t, const String& a = String(), const String& b = String(),
                const String& c = String(), const String& d = String()) {
  const String* v[] = {&a, &b, &c, &d};
  int k = 0;
  while (ind-- > 0) py += ' ';
  for (char ch; (ch = pgm_read_byte(t)); t++)
    if (ch == '#' && k < 4) py += *v[k++];
    else py += ch;
  py += '\n';
}

static bool toBytecode(const Job& j, String& py) {
  py = F("import _sh\n");
  int ind = 0, ifs = 0;
  for (size_t i = 0; i < j.st.size(); i++) {
    String rest, w = firstWord(j.st[i], &rest), n(i), x, y, z;
    String cond = "_sh.c(" + n + ")";  // conditions never pause: they are expressions
    if (simpleTest(rest, &x, &y, &z)) { String t; put(t, 0, PSTR("_sh.t(#,'#','#','#')"), n, x, y, z); t.trim(); cond = t; }
    if (rest == "true" || rest == ":") cond = F("_sh.y()");
    if (w == "if" || w == "while" || w == "until") {
      put(py, ind, w == "if" ? PSTR("if #:") : w == "while" ? PSTR("while #:") : PSTR("while not #:"), cond);
      put(py, ++ind, PSTR("pass"));
      if (w == "if") ifs++;
    } else if (w == "elif" || w == "else") {
      if (!ifs) return false;
      put(py, ind - 1, w == "elif" ? PSTR("elif #:") : PSTR("else:"), cond);
      put(py, ind, PSTR("pass"));
    } else if (w == "fi" || w == "done") {
      if (w == "fi" && !ifs--) return false;
      ind--;
    } else if (w == "then" || w == "do") {
    } else if (w == "for") {
      String items, var = firstWord(rest, &items);
      if (firstWord(items, &items) != "in" || !var.length()) return false;
      for (unsigned k = 0; k < var.length(); k++)
        if (!isalnum((unsigned char)var[k]) && var[k] != '_') return false;
      put(py, ind, PSTR("for __f# in _sh.w(#):"), n, n);
      put(py, ++ind, PSTR("_sh.v('#', __f#)"), var, n);
    } else if (w == "break" || w == "continue") {
      put(py, ind, PSTR("#"), w);
    } else if (arithAssign(j.st[i], &x, &y)) {
      put(py, ind, PSTR("_sh.a('#','#')"), x, y);
    } else {
      put(py, ind, PSTR("_sh.x(#)"), n);
    }
    if (ind < 0) return false;
  }
  if (ind || ifs) return false;
  py += F("_sh.end()\n");
  return true;
}

bool shbcExec(int idx, bool cond) {
  Job* jp = curJob;
  if (!jp || idx < 0 || idx >= (int)jp->st.size()) return true;
  Job& j = *jp;
  Proc* p = j.sync ? nullptr : j.self;
  String rest, w = firstWord(j.st[idx], &rest);
  if (cond) {  // the condition of if / elif / while / until
    j.lastRc = shellExecStatement(*j.ctx, rest, *j.out);
    return true;
  }
  String stmt = j.st[idx];
  if (w.length()) {
    String a = aliasGet(w);
    if (a.length()) { stmt = a + ' ' + rest; w = firstWord(stmt, &rest); }
  }
  if (w == "local" && rest.length()) { stmt = rest; w = firstWord(stmt, &rest); }
  for (;;) {
    bool cont = execSimple(j, p, stmt, w, rest);
    if (j.again) {
      j.again = false;
      if (cont) continue;  // sync wait: it already idled
      j.pend = idx;        // jobStep runs it again when the job wakes up
    }
    if (cont) envSet("?", String(j.lastRc));
    return cont;
  }
}
void shbcAssign(const String& name, const String& e) {
  if (!curJob) return;
  envSet(name, String(shellArith(*curJob->ctx, e)));
  curJob->lastRc = 0;
  envSet("?", "0");
}
void shbcOk() { if (curJob) curJob->lastRc = 0; }
bool shbcTest(String a, const String& op, String b) {
  if (!curJob) return false;
  String* w[2] = {&a, &b};
  for (auto x : w) {  // "$x" or $x; an empty unquoted word or a number test on text: the full shell
    bool q = x->length() >= 2 && x->startsWith("\"") && x->endsWith("\"");
    if (q) *x = x->substring(1, x->length() - 1);
    if (x->indexOf('"') >= 0) return false;
    *x = expandWord(*curJob->ctx, *x);
    if (!q && !x->length()) return false;
    if (op[0] == '-') {
      const char* c = x->c_str();
      if (*c == '-') c++;
      if (!*c) return false;
      for (; *c; c++) if (!isdigit((unsigned char)*c)) return false;
    }
  }
  bool r;
  if (op[0] != '-') r = (a == b) == (op != "!=");
  else {
    long x = a.toInt(), y = b.toInt();
    char c1 = op[1], c2 = op[2];
    r = c1 == 'e' ? x == y : c1 == 'n' ? x != y : c1 == 'l' ? (c2 == 't' ? x < y : x <= y) : (c2 == 't' ? x > y : x >= y);
  }
  curJob->lastRc = r ? 0 : 1;
  return true;
}
bool shbcQuit(int& code) {
  if (!curJob || !curJob->quit) return false;
  curJob->quit = false;
  code = curJob->lastRc;
  return true;
}
int shbcRc() { return curJob ? curJob->lastRc : 0; }
void shbcWords(int idx, std::vector<String>& out) {
  if (!curJob || idx < 0 || idx >= (int)curJob->st.size()) return;
  String items;
  firstWord(curJob->st[idx], &items);  // for
  firstWord(items, &items);            // VAR
  firstWord(items, &items);            // in
  forWords(*curJob, items, out);
}
void shbcSet(const String& var, const String& val) { envSet(var, val); }

// ---------------- public ----------------
static Job* newJob(const String& prog, ShellCtx* shared, const ShellCtx& base, const String* args,
                   int nargs, Job::Engine engine, String& err) {
  Job* j = new Job();
  j->engine = engine;
  if (shared) j->ctx = shared;
  else { j->own = base; j->own.sess = -1; j->ctx = &j->own; }
  j->nargs = min(nargs, 10);
  for (int i = 0; i < j->nargs; i++) j->args[i] = args[i];
  if (engine == Job::PYTHON) {
    String dir = j->ctx->cwd;
    if (j->nargs > 0 && j->args[0].endsWith(F(".py"))) dir = fsDirname(fsResolve(j->ctx->cwd, homeOf(j->ctx->user), j->args[0]));
    j->py = lpyCreate(prog, err, dir);
    if (!j->py) { delete j; return nullptr; }
    return j;
  }
#if LC_WITH_LUA
  if (engine == Job::LUA) {
    String py;
    std::vector<uint16_t> map;
    if (!luaToPy(prog, py, map, err)) { delete j; return nullptr; }
    String dir = j->ctx->cwd;
    j->py = lpyCreateLua(py, map, err, dir);
    if (!j->py) { delete j; return nullptr; }
    j->engine = Job::PYTHON;
    return j;
  }
#endif
  if (engine == Job::BASIC) {
    j->bas = basicCreate(prog, j->nargs > 0 ? j->args[0] : String(), err);
    if (!j->bas) { delete j; return nullptr; }
    return j;
  }
  if (!compile(*j, prog, err)) { delete j; return nullptr; }
  if (hasControl(*j) && envGet(F("LSH_BYTECODE")) != "0") {
    String py, perr;
    if (toBytecode(*j, py)) j->py = lpyCreate(py, perr);  // on any problem: the statement interpreter
  }
  return j;
}

int stepCmdRun(StepCmd* t, Print& out) {
  int rc;
  for (;;) {
    uint32_t ms = 0;
    if ((rc = t->step(out, ms)) >= 0) break;
    out.flush();
    if (!lcSleep(ms ? ms : 1)) { rc = 130; break; }
  }
  delete t;
  return rc;
}

void jobDestroy(Job* j) {
  if (!j) return;
  if (j->py) lpyDestroy(j->py);
  if (j->bas) basicDestroy(j->bas);
  delete j->task;
  delete j;
}

Proc* jobSpawn(const String& prog, const String& name, ShellCtx* shared, const ShellCtx& base,
               int ppid, int tty, bool fg, const String* args, int nargs, Job::Engine engine) {
#if LC_WITH_LIMITS
  {
    JobOut o; o.tty = tty; o.ttyPid = (tty >= 0 && tty < sessionCount) ? sessions[tty].pid : 0;
    if (!fg && !limitsJobAllowed(shared ? shared->user : base.user, shared ? *shared : base, o)) return nullptr;
  }
#endif
  String err;
  Job* j = newJob(prog, shared, base, args, nargs, engine, err);
  if (!j) {
    JobOut o; o.tty = tty; o.ttyPid = (tty >= 0 && tty < sessionCount) ? sessions[tty].pid : 0;
    o.println((engine == Job::PYTHON ? String(F("lpy: ")) : engine == Job::LUA ? String(F("lua: ")) : engine == Job::BASIC ? String(F("basic: ")) : String(F("lsh: syntax error: "))) + err);
    return nullptr;
  }
  String cmd = name;
  cmd.replace('\n', ' ');
  if (cmd.length() > 40) cmd = cmd.substring(0, 37) + "...";
  Proc* p = procAlloc(P_JOB, cmd, j->ctx->user, ppid);
  if (!p) {
    jobDestroy(j);
    JobOut o; o.tty = tty; o.ttyPid = (tty >= 0 && tty < sessionCount) ? sessions[tty].pid : 0;
    o.println(F("lsh: fork: no free process slot (too many jobs, see ps)"));
    return nullptr;
  }
  p->job = j;
  p->fg = fg;
  p->tty = tty;
  p->ttyPid = (tty >= 0 && tty < sessionCount) ? sessions[tty].pid : 0;
  j->jout.tty = tty;
  j->jout.ttyPid = p->ttyPid;
  j->out = &j->jout;
  return p;
}

void jobStep(Proc& p) {
  Job& j = *p.job;
  j.self = &p;
  Job* saved = curJob;
  curJob = &j;
  uint32_t t0 = millis();
  if (j.engine == Job::PYTHON) {
    int rc = lpyStep(j.py, *j.ctx, *j.out, j.args, j.nargs, p, LC_SLICE_MS);
    curJob = saved;
    if (rc >= 0) procExit(&p, rc);
    return;
  }
  if (j.engine == Job::BASIC) {
    int rc = basicStep(j.bas, *j.ctx, *j.out, &p, LC_SLICE_MS);
    curJob = saved;
    if (rc >= 0) procExit(&p, rc);
    return;
  }
  if (j.childWait && !p.waitPid) {  // a script or function we waited for has ended: its exit code is $?
    j.childWait = false;
    j.lastRc = p.exitCode;
    envSet("?", String(j.lastRc));
  }
  if (j.py) {  // a script compiled to bytecode
    int rc = -1;
    if (j.pend >= 0 && !p.killed) {  // top / watch / gpio wait / wait: one more round
      int idx = j.pend;
      j.pend = -1;
      if (!shbcExec(idx, false)) { if (p.waitPid) { p.exitCode = 0; j.childWait = true; } curJob = saved; return; }
    }
    if (p.state == 'R' && !p.waitPid) rc = lpyRunBasic(j.py, *j.ctx, *j.out, &p, LC_SLICE_MS);
    if (p.waitPid) { p.exitCode = 0; j.childWait = true; }
    curJob = saved;
    if (rc >= 0) procExit(&p, rc);
    return;
  }
  int n = 0;
  while (p.pid && !p.killed && p.state == 'R' && !p.waitPid) {
    if (j.pc >= (int)j.st.size()) {
      curJob = saved;
      procExit(&p, j.lastRc);
      return;
    }
    if (!stepStmt(j, &p)) break;
    if (++n >= 64 || millis() - t0 >= LC_SLICE_MS) break;
  }
  if (p.waitPid) { p.exitCode = 0; j.childWait = true; }
  curJob = saved;
}

int jobRunSync(const String& prog, ShellCtx& ctx, Print& out, const String* args, int nargs) {
  String err;
  Job* j = newJob(prog, &ctx, ctx, args, nargs, Job::SHELL, err);
  if (!j) { out.println(String(F("lsh: syntax error: ")) + err); return 2; }
  j->sync = true;
  j->out = &out;
  Job* saved = curJob;
  curJob = j;
  if (j->py) {
    int rc = lpyRunBasic(j->py, ctx, out, nullptr, 0);
    curJob = saved;
    jobDestroy(j);
    return rc;
  }
  uint32_t t0 = millis();
  while (j->pc < (int)j->st.size() && !lcKilled()) {
    stepStmt(*j, nullptr);
    if (millis() - t0 > 50) { lcIdle(); t0 = millis(); }  // stay responsive in long loops
  }
  int rc = j->lastRc;
  curJob = saved;
  jobDestroy(j);
  return rc;
}

bool jobDeliverLine(Proc& p, const String& line) {
  if (p.job && !p.job->readWait && p.waitPid) {  // the reader may be a child (python app.py)
    Proc* c = procFind(p.waitPid);
    if (c) return jobDeliverLine(*c, line);
  }
  if (!p.job || !p.job->readWait) return false;
  envSet(p.job->readVar, line);
  p.job->readWait = false;
  p.job->lastRc = 0;
  p.state = 'R';
  return true;
}
