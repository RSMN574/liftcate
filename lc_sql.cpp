// lc_sql.cpp : SQLite for the shell (sqlite) and Python (/lib/sqlite3.py), with its own file layer.
// Statements run in a task with enough stack; one task at a time is inside SQLite (sqlMx).
#include "lc_engine.h"
#if LC_WITH_ENGINES
#include "lc_cmds.h"
#include "lc_limits.h"
#include "lc_vfs.h"
#include <esp_random.h>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include "src/sqlite/sqlite3.h"

#define SQL_STACK 20480
#define BLK 4096
static SemaphoreHandle_t sqlMx;

// ---------------------------------------------------------------- files
// All connections to a file share one Ino: one descriptor (LittleFS descriptors do not see each
// other's writes) and the locks. LittleFS copies everything behind a changed place to new flash
// blocks, so changes are collected in PSRAM and written in one go when SQLite asks for a sync.
// LittleFS makes that visible in one step, so a power cut leaves the old or the new content.
struct Ino {
  String path;
  int fd = -1, refs = 0;
  bool gather = false;                    // on LittleFS
  int64_t size = 0;
  std::map<uint32_t, uint8_t*> dirty;     // block number -> content
  int shared = 0;                         // locks
  void *reserved = nullptr, *exclusive = nullptr;
  bool pending = false;
};
struct LcFile { sqlite3_file base; Ino* in; int lock; bool del; };
static std::vector<Ino*> inos;

static bool rawRead(Ino& in, int64_t off, uint8_t* b, int n) {   // zeros behind the end
  int k = lseek(in.fd, off, SEEK_SET) == off ? read(in.fd, b, n) : 0;
  if (k < 0) return false;
  memset(b + k, 0, n - k);
  return true;
}
static uint8_t* block(Ino& in, uint32_t no) {                    // for writing
  auto it = in.dirty.find(no);
  if (it != in.dirty.end()) return it->second;
  uint8_t* b = (uint8_t*)heap_caps_malloc(BLK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!b) return nullptr;
  if (!rawRead(in, (int64_t)no * BLK, b, BLK)) { heap_caps_free(b); return nullptr; }
  return in.dirty[no] = b;
}
static bool flush(Ino& in) {
  if (in.dirty.empty()) return true;
  uint32_t a = in.dirty.begin()->first, z = in.dirty.rbegin()->first;
  if (z - a - in.dirty.size() < 256) for (uint32_t i = a; i <= z; i++) if (!block(in, i)) break;   // one run is one copy
  bool ok = true;
  for (auto& d : in.dirty) {
    int64_t off = (int64_t)d.first * BLK;
    int n = min<int64_t>(BLK, in.size - off);
    if (n > 0 && ok) ok = lseek(in.fd, off, SEEK_SET) == off && write(in.fd, d.second, n) == n;
    heap_caps_free(d.second);
  }
  in.dirty.clear();
  return ok;
}
static int xClose(sqlite3_file* f) {
  LcFile* p = (LcFile*)f;
  Ino* in = p->in;
  if (!in) return SQLITE_OK;
  p->base.pMethods->xUnlock(f, SQLITE_LOCK_NONE);
  p->in = nullptr;
  if (--in->refs) return SQLITE_OK;
  if (!p->del) flush(*in);
  for (auto& d : in->dirty) heap_caps_free(d.second);
  close(in->fd);
  if (p->del) unlink(in->path.c_str());
  for (size_t i = 0; i < inos.size(); i++) if (inos[i] == in) { inos.erase(inos.begin() + i); break; }
  delete in;
  return SQLITE_OK;
}
static int xRead(sqlite3_file* f, void* buf, int n, sqlite3_int64 off) {
  Ino& in = *((LcFile*)f)->in;
  uint8_t* b = (uint8_t*)buf;
  bool cut = off + n > in.size;
  if (in.dirty.empty()) { if (!rawRead(in, off, b, n)) return SQLITE_IOERR_READ; }
  else for (int64_t o = off; o < off + n;) {
    int at = o % BLK, k = min<int64_t>(BLK - at, off + n - o);
    auto it = in.dirty.find(o / BLK);
    if (it != in.dirty.end()) memcpy(b + (o - off), it->second + at, k);
    else if (!rawRead(in, o, b + (o - off), k)) return SQLITE_IOERR_READ;
    o += k;
  }
  if (!cut) return SQLITE_OK;
  int have = max<int64_t>(0, in.size - off);
  memset(b + have, 0, n - have);
  return SQLITE_IOERR_SHORT_READ;
}
static int xWrite(sqlite3_file* f, const void* buf, int n, sqlite3_int64 off) {
  Ino& in = *((LcFile*)f)->in;
  const uint8_t* b = (const uint8_t*)buf;
  if (!in.gather) {
    if (lseek(in.fd, off, SEEK_SET) != off || write(in.fd, b, n) != n) return SQLITE_FULL;
  } else for (int64_t o = off; o < off + n;) {
    int at = o % BLK, k = min<int64_t>(BLK - at, off + n - o);
    uint8_t* d = block(in, o / BLK);
    if (!d) return SQLITE_IOERR_NOMEM;
    memcpy(d + at, b + (o - off), k);
    o += k;
  }
  in.size = max<int64_t>(in.size, off + n);
  if (in.dirty.size() > 384 && !flush(in)) return SQLITE_FULL;
  return SQLITE_OK;
}
static int xTruncate(sqlite3_file* f, sqlite3_int64 size) {
  Ino& in = *((LcFile*)f)->in;
  if (!flush(in) || ftruncate(in.fd, size)) return SQLITE_IOERR_TRUNCATE;
  in.size = size;
  return SQLITE_OK;
}
static int xSync(sqlite3_file* f, int) {
  Ino& in = *((LcFile*)f)->in;
  return flush(in) && fsync(in.fd) == 0 ? SQLITE_OK : SQLITE_FULL;
}
static int xFileSize(sqlite3_file* f, sqlite3_int64* n) { *n = ((LcFile*)f)->in->size; return SQLITE_OK; }
static int xLock(sqlite3_file* f, int want) {
  LcFile* p = (LcFile*)f;
  Ino& in = *p->in;
  if (p->lock >= want) return SQLITE_OK;
  if (p->lock == SQLITE_LOCK_NONE) {
    if (in.pending || in.exclusive) return SQLITE_BUSY;
    in.shared++;
    p->lock = SQLITE_LOCK_SHARED;
  }
  if (want == SQLITE_LOCK_SHARED) return SQLITE_OK;
  if (in.reserved && in.reserved != p) return SQLITE_BUSY;
  in.reserved = p;
  if (want == SQLITE_LOCK_RESERVED) { p->lock = want; return SQLITE_OK; }
  in.pending = true;                       // no new readers
  p->lock = SQLITE_LOCK_PENDING;
  if (in.shared > 1) return SQLITE_BUSY;
  in.exclusive = p;
  p->lock = SQLITE_LOCK_EXCLUSIVE;
  return SQLITE_OK;
}
static int xUnlock(sqlite3_file* f, int to) {
  LcFile* p = (LcFile*)f;
  Ino& in = *p->in;
  if (p->lock <= to) return SQLITE_OK;
  if (in.reserved == p) { in.reserved = in.exclusive = nullptr; in.pending = false; }
  if (to == SQLITE_LOCK_NONE) in.shared--;
  p->lock = to;
  return SQLITE_OK;
}
static int xCheckLock(sqlite3_file* f, int* out) { *out = ((LcFile*)f)->in->reserved != nullptr; return SQLITE_OK; }
static int xControl(sqlite3_file*, int, void*) { return SQLITE_NOTFOUND; }
static int xSector(sqlite3_file*) { return BLK; }
static int xCaps(sqlite3_file*) { return 0; }
static const sqlite3_io_methods IO = {1, xClose, xRead, xWrite, xTruncate, xSync, xFileSize, xLock, xUnlock, xCheckLock, xControl, xSector, xCaps,
                                      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};

static int xOpen(sqlite3_vfs*, const char* name, sqlite3_file* f, int flags, int* outFlags) {
  LcFile* p = (LcFile*)f;
  memset(p, 0, sizeof *p);
  if (!name) return SQLITE_CANTOPEN;       // temporary files stay in memory (SQLITE_TEMP_STORE=3)
  Ino* in = nullptr;
  for (Ino* i : inos) if (i->path == name) in = i;
  if (!in) {
    int fd = open(name, O_RDWR | (flags & SQLITE_OPEN_CREATE ? O_CREAT : 0), 0644);
    if (fd < 0) return SQLITE_CANTOPEN;
    in = new Ino;
    in->path = name;
    in->fd = fd;
    in->gather = !strncmp(name, "/littlefs/", 10);
    in->size = max<int64_t>(0, lseek(fd, 0, SEEK_END));
    inos.push_back(in);
  }
  in->refs++;
  p->in = in;
  p->del = flags & SQLITE_OPEN_DELETEONCLOSE;
  p->base.pMethods = &IO;
  if (outFlags) *outFlags = flags;
  return SQLITE_OK;
}
static int xDelete(sqlite3_vfs*, const char* name, int) { return unlink(name) && access(name, F_OK) == 0 ? SQLITE_IOERR_DELETE : SQLITE_OK; }
static int xAccess(sqlite3_vfs*, const char* name, int, int* res) { struct stat st; *res = stat(name, &st) == 0; return SQLITE_OK; }
static int xFull(sqlite3_vfs*, const char* name, int n, char* out) { snprintf(out, n, "%s", name); return SQLITE_OK; }
static int xRandom(sqlite3_vfs*, int n, char* b) { esp_fill_random(b, n); return n; }
static int xSleep(sqlite3_vfs*, int us) { delay(max(1, us / 1000)); return us; }
static int xNow64(sqlite3_vfs*, sqlite3_int64* t) {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  *t = 210866760000000LL + tv.tv_sec * 1000LL + tv.tv_usec / 1000;
  return SQLITE_OK;
}
static int xNow(sqlite3_vfs* v, double* t) { sqlite3_int64 i; xNow64(v, &i); *t = i / 86400000.0; return SQLITE_OK; }
static int xLast(sqlite3_vfs*, int, char*) { return 0; }
static sqlite3_vfs VFS = {2, sizeof(LcFile), 200, nullptr, "liftcate", nullptr, xOpen, xDelete, xAccess, xFull,
                          nullptr, nullptr, nullptr, nullptr, xRandom, xSleep, xNow, xLast, xNow64, nullptr, nullptr, nullptr};
extern "C" int sqlite3_os_init(void) { return sqlite3_vfs_register(&VFS, 1); }
extern "C" int sqlite3_os_end(void) { return SQLITE_OK; }

// ---------------------------------------------------------------- connections
// SQLite fills a block up to the size xSize tells, and heap_caps_get_allocated_size() also counts
// the heap's guard bytes: keep the size in front of the block
static void* pKeep(size_t* p, int n) { if (!p) return nullptr; p[0] = n; return p + 2; }
static void* pMalloc(int n) { return pKeep((size_t*)heap_caps_malloc_prefer(n + 8, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT), n); }
static void* pRealloc(void* p, int n) { return pKeep((size_t*)heap_caps_realloc_prefer((size_t*)p - 2, n + 8, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_8BIT), n); }
static void pFree(void* p) { heap_caps_free((size_t*)p - 2); }
static int pSize(void* p) { return p ? ((size_t*)p)[-2] : 0; }
static int pRound(int n) { return (n + 7) & ~7; }
static int pInit(void*) { return SQLITE_OK; }
static void pDown(void*) {}
static const sqlite3_mem_methods MEM = {pMalloc, pFree, pRealloc, pSize, pRound, pInit, pDown, nullptr};

struct Run { BgState* st = nullptr; uint32_t last = 0, end = 0; bool late = false; };   // the statement in progress
struct Conn { sqlite3* db = nullptr; Run run; };
// Called now and then in the middle of a statement: other connections get their turn meanwhile
// (SQLite allows calls for another connection inside a callback)
static void sqlPause(int ms) { xSemaphoreGive(sqlMx); delay(ms); xSemaphoreTake(sqlMx, portMAX_DELAY); }
static int onProgress(void* p) {
  Run& r = ((Conn*)p)->run;
  uint32_t t = millis();
  if (t - r.last > 50) { sqlPause(1); r.last = millis(); }
  if (r.end && (int32_t)(t - r.end) > 0) r.late = true;
  return r.late || (r.st && r.st->stop);
}
static int onBusy(void* p, int n) {
  if (n > 100 || onProgress(p)) return 0;
  sqlPause(20);
  return 1;
}
// a statement only reaches the file whose permissions were checked
static int onAuth(void*, int what, const char* a, const char* b, const char*, const char*) {
  if (what == SQLITE_ATTACH && (!a || a[0])) return SQLITE_DENY;
  if (what == SQLITE_PRAGMA && b && !strcasecmp(a, "journal_mode")) return SQLITE_DENY;
  return SQLITE_OK;
}
struct Lock {
  bool ok;
  explicit Lock(uint32_t ms = portMAX_DELAY) : ok(xSemaphoreTake(sqlMx, ms == portMAX_DELAY ? ms : pdMS_TO_TICKS(ms)) == pdTRUE) {}
  ~Lock() { if (ok) xSemaphoreGive(sqlMx); }
};
static void sqlInit() {                 // from the main loop
  if (sqlMx) return;
  sqlMx = xSemaphoreCreateMutex();
  sqlite3_config(SQLITE_CONFIG_MALLOC, &MEM);
}
// checks what the user may do; the real file name goes to `real`
static bool sqlPath(ShellCtx& s, const String& name, String& real, bool& ro, bool& fresh, String& err) {
  fresh = ro = false;
  if (name == ":memory:") { real = name; return true; }
  String p = P(name);
  if (secretPath(p.c_str()) || p.startsWith("/proc/") || p.startsWith("/dev/")) { err = p + F(": a database cannot be here"); return false; }
  if (p.length() > 150) { err = F("name too long"); return false; }
  fresh = !LittleFS.exists(p);
  if (fsIsDir(p)) { err = p + F(": is a directory"); return false; }
  if (fresh && !fsIsDir(fsDirname(p))) { err = p + F(": no such directory"); return false; }
  bool w = permCanWrite(s.user, p);
  if (fresh ? !w : !permCanRead(s.user, p)) { err = p + (limitsQuotaHit() ? F(": disk quota exceeded") : F(": permission denied")); return false; }
  ro = !w;
  real = p.startsWith("/sd/") && sdMounted() ? p : "/littlefs" + p;
  return true;
}
static bool dbOpen(Conn& c, const String& real, bool ro, String& err) {   // in the task, with the lock
  int rc = sqlite3_initialize();
  if (!rc) rc = sqlite3_open_v2(real.c_str(), &c.db, ro ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
  if (rc) { err = c.db ? sqlite3_errmsg(c.db) : sqlite3_errstr(rc); sqlite3_close_v2(c.db); c.db = nullptr; return false; }
  sqlite3_extended_result_codes(c.db, 0);
  if (real.startsWith("/littlefs/")) sqlite3_exec(c.db, "PRAGMA journal_mode=MEMORY", nullptr, nullptr, nullptr);   // see Ino
  sqlite3_exec(c.db, "PRAGMA foreign_keys=ON", nullptr, nullptr, nullptr);
  sqlite3_progress_handler(c.db, 2000, onProgress, &c);
  sqlite3_busy_handler(c.db, onBusy, &c);
  sqlite3_set_authorizer(c.db, onAuth, nullptr);
  sqlite3_limit(c.db, SQLITE_LIMIT_LENGTH, 1000000);
  return true;
}
static void bindAll(sqlite3_stmt* q, const std::vector<SqlVal>& v) {
  for (int i = 0; i < (int)v.size(); i++) {
    const SqlVal& x = v[i];
    if (x.t == 'i') sqlite3_bind_int64(q, i + 1, x.i);
    else if (x.t == 'f') sqlite3_bind_double(q, i + 1, x.f);
    else if (x.t == 's') sqlite3_bind_text(q, i + 1, x.s.c_str(), x.s.length(), SQLITE_TRANSIENT);
  }
}
static SqlVal column(sqlite3_stmt* q, int i) {
  switch (sqlite3_column_type(q, i)) {
    case SQLITE_NULL: return {'n', 0, 0, String()};
    case SQLITE_INTEGER: return {'i', sqlite3_column_int64(q, i), 0, String()};
    case SQLITE_FLOAT: return {'f', 0, sqlite3_column_double(q, i), String()};
  }
  SqlVal v{'s', 0, 0, String()};
  const char* t = (const char*)sqlite3_column_blob(q, i);
  if (t) v.s.concat(t, sqlite3_column_bytes(q, i));
  return v;
}

// ---------------------------------------------------------------- the command
static String csv(const String& s) {
  if (s.indexOf(',') < 0 && s.indexOf('"') < 0 && s.indexOf('\n') < 0) return s;
  String t = s;
  t.replace("\"", "\"\"");
  return '"' + t + '"';
}
static String json(const String& s) {
  String o = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else if ((uint8_t)c < 32) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += c;
  }
  return o + '"';
}
static int sqlCmd(BgState& st, const String& real, bool ro, const String& sql, const std::vector<SqlVal>& args, char fmt, bool header) {
  Conn c;
  String err;
  c.run.st = &st;
  { Lock l; if (!dbOpen(c, real, ro, err)) { st.print("sqlite: " + err + '\n'); return 1; } }
  const char *p = sql.c_str(), *tail;
  int rc = SQLITE_OK;
  while (*p && !st.stop) {
    sqlite3_stmt* q = nullptr;
    { Lock l; rc = sqlite3_prepare_v2(c.db, p, -1, &q, &tail); if (rc) err = sqlite3_errmsg(c.db); }
    if (rc) break;
    p = tail;
    if (!q) continue;                    // a comment or white space
    int n = sqlite3_column_count(q);
    { Lock l; bindAll(q, args); }
    bool first = true;
    for (;;) {
      std::vector<SqlVal> row;
      { Lock l; rc = sqlite3_step(q); if (rc == SQLITE_ROW) for (int i = 0; i < n; i++) row.push_back(column(q, i)); else if (rc != SQLITE_DONE) err = sqlite3_errmsg(c.db); }
      if (rc != SQLITE_ROW) break;
      String o;
      if (first && header && fmt != 'j') {
        for (int i = 0; i < n; i++) o += String(i ? (fmt == 'c' ? "," : "|") : "") + (fmt == 'c' ? csv(sqlite3_column_name(q, i)) : String(sqlite3_column_name(q, i)));
        o += '\n';
      }
      if (fmt == 'j') o += first ? "[{" : ",\n {";
      first = false;
      for (int i = 0; i < n; i++) {
        SqlVal& v = row[i];
        char num[32] = "";
        if (v.t == 'i') snprintf(num, sizeof num, "%lld", (long long)v.i);
        if (v.t == 'f') sqlite3_snprintf(sizeof num, num, "%!.15g", v.f);
        String t = v.t == 's' ? v.s : String(num);
        if (fmt == 'j') o += String(i ? "," : "") + json(sqlite3_column_name(q, i)) + ':' + (v.t == 's' ? json(t) : v.t == 'n' ? String("null") : t);
        else o += String(i ? (fmt == 'c' ? "," : "|") : "") + (fmt == 'c' ? csv(t) : t);
      }
      o += fmt == 'j' ? "}" : "\n";
      st.write(o.c_str(), o.length());
      if (st.stop) break;
    }
    if (fmt == 'j' && n && !st.stop) st.write(first ? "[]\n" : "]\n", first ? 3 : 2);
    { Lock l; sqlite3_finalize(q); }
    if (rc != SQLITE_DONE) break;
  }
  if (rc && rc != SQLITE_DONE && !st.stop) st.print("sqlite: " + err + '\n');
  { Lock l; sqlite3_close_v2(c.db); }
  return rc && rc != SQLITE_DONE ? 1 : 0;
}
struct SqlFail : StepCmd {
  String m;
  explicit SqlFail(const String& t) : m(t) {}
  int step(Print& out, uint32_t&) override { out.println(m); return 1; }
};
struct SqlTask : BgTask {                // tells the permission table about a new file
  String user, path;
  SqlTask(const BgPtr& s, const String& u, const String& p) : BgTask(s), user(u), path(p) {}
  int step(Print& out, uint32_t& waitMs) override {
    int r = BgTask::step(out, waitMs);
    if (r >= 0 && path.length() && LittleFS.exists(path)) permCreated(user, path);
    waitMs = 5;
    return r;
  }
};
StepCmd* sqlStepNew(ShellCtx& s, int argc, String* argv, const String* in) {
  bool header = false;
  char fmt = 'l';
  int i = 1;
  for (; i < argc && argv[i][0] == '-' && argv[i].length() > 1; i++) {
    if (argv[i] == "-header") header = true;
    else if (argv[i] == "-csv") fmt = 'c';
    else if (argv[i] == "-json") fmt = 'j';
    else { i = argc; break; }
  }
  if (i >= argc || (i + 1 >= argc && !in))
    return new SqlFail(F("usage: sqlite [-header] [-csv|-json] FILE \"SQL; SQL...\" [value for ?1 ...]\n"
                         "       sqlite FILE .tables | .schema        ... | sqlite FILE     (SQL from a pipe)\n"
                         "FILE :memory: is a database that is gone at the end"));
  sqlInit();
  String real, err, name = argv[i++];
  bool ro, fresh;
  if (!sqlPath(s, name, real, ro, fresh, err)) return new SqlFail("sqlite: " + err);
  String sql = i < argc ? argv[i++] : *in;
  if (sql == ".tables") sql = F("SELECT name FROM sqlite_schema WHERE type IN ('table','view') AND name NOT LIKE 'sqlite_%' ORDER BY 1");
  else if (sql == ".schema") sql = F("SELECT sql||';' FROM sqlite_schema WHERE sql IS NOT NULL ORDER BY tbl_name, type DESC, name");
  std::vector<SqlVal> args;
  for (; i < argc; i++) {                // 12 and 3.5 are numbers, anything else is text
    const char* t = argv[i].c_str();
    char *e1, *e2;
    long long n = strtoll(t, &e1, 10);
    double f = strtod(t, &e2);
    bool dig = isDigit(t[0]) || ((t[0] == '-' || t[0] == '.') && (isDigit(t[1]) || t[1] == '.'));
    if (dig && !*e1) args.push_back({'i', n, 0, String()});
    else if (dig && !*e2) args.push_back({'f', 0, f, String()});
    else args.push_back({'s', 0, 0, argv[i]});
  }
  BgPtr st = bgStart("sqlite", SQL_STACK, [=](BgState& b) { return sqlCmd(b, real, ro, sql, args, fmt, header); });
  if (!st) return new SqlFail(F("sqlite: no memory"));
  return new SqlTask(st, s.user, fresh ? P(name) : String());
}

// ---------------------------------------------------------------- for Python
static Conn* conns[8];
static bool inTask(std::function<void()> fn, String& err) {
  BgPtr st = bgStart("sqlite", SQL_STACK, [=](BgState&) { fn(); return 0; });
  if (!st) { err = F("no memory"); return false; }
  while (!st->done) delay(1);
  return true;
}
int sqlOpen(ShellCtx& s, const String& path, String& err) {
  int h = 0;
  while (h < 8 && conns[h]) h++;
  if (h == 8) { err = F("too many open databases"); return -1; }
  sqlInit();
  String real;
  bool ro, fresh, ok = false;
  if (!sqlPath(s, path, real, ro, fresh, err)) return -1;
  Conn* c = new Conn;
  if (!inTask([&] {
        Lock l(20000);
        if (!l.ok) { err = F("database is busy"); return; }
        ok = dbOpen(*c, real, ro, err);
      }, err) || !ok) { delete c; return -1; }
  if (fresh && LittleFS.exists(P(path))) permCreated(s.user, P(path));
  conns[h] = c;
  return h;
}
void sqlClose(int h) {
  if (h < 0 || h > 7 || !conns[h]) return;
  Conn* c = conns[h];
  conns[h] = nullptr;
  String err;
  if (inTask([&] { Lock l; sqlite3_close_v2(c->db); }, err)) delete c;
}
bool sqlRun(int h, const String& sql, const std::vector<SqlVal>& args, bool script, SqlResult& r, String& err) {
  if (h < 0 || h > 7 || !conns[h]) { err = F("the database is closed"); return false; }
  Conn& c = *conns[h];
  bool ok = false;
  if (!inTask([&] {
    Lock l(20000);
    if (!l.ok) { err = F("database is busy"); return; }
    c.run = Run();
    c.run.end = max<uint32_t>(1, millis() + 20000);
    const char *p = sql.c_str(), *tail;
    int rc = SQLITE_OK, done = 0;
    while (*p) {
      sqlite3_stmt* q = nullptr;
      if ((rc = sqlite3_prepare_v2(c.db, p, -1, &q, &tail))) break;
      p = tail;
      if (!q) continue;
      if (done++ && !script) { sqlite3_finalize(q); err = F("one statement at a time (use executescript)"); return; }
      if (!script && (int)args.size() != sqlite3_bind_parameter_count(q)) {
        err = String(F("the statement has ")) + sqlite3_bind_parameter_count(q) + F(" parameters, got ") + args.size();
        sqlite3_finalize(q);
        return;
      }
      bindAll(q, args);
      int n = sqlite3_column_count(q);
      r.isQuery = n > 0;
      if (!script) for (int i = 0; i < n; i++) r.cols.push_back(sqlite3_column_name(q, i));
      int before = sqlite3_total_changes(c.db);
      while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
        if (script) continue;
        std::vector<SqlVal> row;
        for (int i = 0; i < n; i++) row.push_back(column(q, i));
        r.rows.push_back(std::move(row));
        if (r.rows.size() > 20000) { rc = SQLITE_TOOBIG; break; }
      }
      r.changes = sqlite3_total_changes(c.db) - before;
      if (rc != SQLITE_DONE) break;
      sqlite3_finalize(q);
      rc = SQLITE_OK;
    }
    if (rc) err = c.run.late ? String(F("the statement took longer than 20 seconds")) : rc == SQLITE_TOOBIG ? String(F("more than 20000 rows: use LIMIT")) : String(sqlite3_errmsg(c.db));
    if (rc) for (sqlite3_stmt* q; (q = sqlite3_next_stmt(c.db, nullptr));) sqlite3_finalize(q);
    r.lastId = sqlite3_last_insert_rowid(c.db);
    ok = !rc;
  }, err)) return false;
  return ok;
}
#endif
