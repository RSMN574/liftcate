#include "lc_fs.h"
#include "lc_kernel.h"
#include "lc_auth.h"
#include "lc_perm.h"

static void ensureDir(const char* p) {
  if (!LittleFS.exists(p)) LittleFS.mkdir(p);
}

// the Python modules in /lib come with the firmware: a new version rewrites them
static bool libStale = false;
static bool needWrite(const char* p, bool force) {
  return force || (libStale && strncmp_P(p, PSTR("/lib/"), 5) == 0) || !LittleFS.exists(p);
}
static void ensureFile(const char* p, const String& content, bool force) {
  if (needWrite(p, force)) fsWriteFile(p, content);
}
// default files live in flash (PROGMEM) so they don't take RAM
static void ensureFile(const char* p, const __FlashStringHelper* content, bool force) {
  if (needWrite(p, force)) fsWriteFile(p, String(content));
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
  ensureDir("/lib");
}

// ---- the Python modules that come with the firmware
// A small filesystem (128 KB on the 4 MB ESP32 boards) has no room for a copy of them, so there
// they stay in the program flash and `import` reads them with fsRomLib().
static bool libInRom = false;
static const char* romWant = nullptr;                  // set: look this path up, write nothing
static const __FlashStringHelper* romHit = nullptr;
static void libFile(const char* p, const __FlashStringHelper* content, bool force) {
  if (romWant) { if (!strcmp(p, romWant)) romHit = content; return; }
  if (libInRom) { if (LittleFS.exists(p)) LittleFS.remove(p); return; }
  ensureFile(p, content, force);
}

static void libFiles(bool force) {
  // small pure-Python modules (import heapq, bisect, functools, itertools)
  libFile("/lib/heapq.py", F(R"PY(# heapq: a min-heap in a plain list
def heappush(h, x):
    h.append(x)
    i = len(h) - 1
    while i > 0:
        p = (i - 1) // 2
        if h[i] < h[p]:
            h[i], h[p] = h[p], h[i]
            i = p
        else:
            break

def _down(h, i):
    n = len(h)
    while True:
        c = 2 * i + 1
        if c >= n:
            return
        if c + 1 < n and h[c + 1] < h[c]:
            c += 1
        if h[c] < h[i]:
            h[i], h[c] = h[c], h[i]
            i = c
        else:
            return

def heappop(h):
    last = h.pop()
    if not h:
        return last
    top = h[0]
    h[0] = last
    _down(h, 0)
    return top

def heappushpop(h, x):
    if h and h[0] < x:
        x, h[0] = h[0], x
        _down(h, 0)
    return x

def heapreplace(h, x):
    top = h[0]
    h[0] = x
    _down(h, 0)
    return top

def heapify(h):
    for i in range(len(h) // 2 - 1, -1, -1):
        _down(h, i)

def nsmallest(n, items, key=None):
    return sorted(items, key=key)[:n]

def nlargest(n, items, key=None):
    return sorted(items, key=key, reverse=True)[:n]
)PY"), force);
  libFile("/lib/bisect.py", F(R"PY(# bisect: binary search in sorted lists (use bisect_right for bisect.bisect)
def bisect_left(a, x, lo=0, hi=None):
    if hi is None:
        hi = len(a)
    while lo < hi:
        mid = (lo + hi) // 2
        if a[mid] < x:
            lo = mid + 1
        else:
            hi = mid
    return lo

def bisect_right(a, x, lo=0, hi=None):
    if hi is None:
        hi = len(a)
    while lo < hi:
        mid = (lo + hi) // 2
        if x < a[mid]:
            hi = mid
        else:
            lo = mid + 1
    return lo


def insort_left(a, x):
    a.insert(bisect_left(a, x), x)

def insort_right(a, x):
    a.insert(bisect_right(a, x), x)

insort = insort_right
)PY"), force);
  libFile("/lib/functools.py", F(R"PY(# functools: reduce, partial, lru_cache (simple)
def reduce(f, items, *init):
    it = list(items)
    if init:
        acc = init[0]
    else:
        if not it:
            raise TypeError("reduce() of empty sequence with no initial value")
        acc = it.pop(0)
    for x in it:
        acc = f(acc, x)
    return acc

def partial(f, *pargs, **pkw):
    def call(*args, **kw):
        k = dict(pkw)
        k.update(kw)
        return f(*(list(pargs) + list(args)), **k)
    return call

def lru_cache(maxsize=128):
    def deco(f):
        memo = {}
        def call(*args):
            if args in memo:
                return memo[args]
            v = f(*args)
            if len(memo) < 500:
                memo[args] = v
            return v
        return call
    if callable(maxsize):
        return deco(maxsize)
    return deco

cache = lru_cache
)PY"), force);
  libFile("/lib/itertools.py", F(R"PY(# itertools: generators, so count() and cycle() may run forever
def count(start=0, step=1):
    n = start
    while True:
        yield n
        n += step

def cycle(items):
    saved = list(items)
    while saved:
        for x in saved:
            yield x

def repeat(x, times=None):
    if times is None:
        while True:
            yield x
    for i in range(times):
        yield x

def chain(*its):
    for it in its:
        yield from it

def accumulate(items, func=None, initial=None):
    acc = initial
    if initial is not None:
        yield initial
    for x in items:
        if acc is None:
            acc = x
        elif func:
            acc = func(acc, x)
        else:
            acc = acc + x
        yield acc

def islice(items, *a):
    start, stop, step = 0, None, 1
    if len(a) == 1:
        stop = a[0]
    elif len(a) > 1:
        start, stop = a[0] or 0, a[1]
        if len(a) > 2 and a[2]:
            step = a[2]
    if stop is not None and stop <= start:
        return
    nxt = start
    for i, x in enumerate(items):
        if i == nxt:
            yield x
            nxt += step
        if stop is not None and i + 1 >= stop:
            return

def takewhile(pred, items):
    for x in items:
        if not pred(x):
            return
        yield x

def dropwhile(pred, items):
    going = False
    for x in items:
        if going or not pred(x):
            going = True
            yield x

def filterfalse(pred, items):
    for x in items:
        if not (pred(x) if pred else x):
            yield x

def starmap(f, items):
    for a in items:
        yield f(*a)

def compress(items, sel):
    for x, s in zip(items, sel):
        if s:
            yield x

def pairwise(items):
    first = True
    for x in items:
        if not first:
            yield (prev, x)
        prev, first = x, False

def product(*its, repeat=1):
    pools = [list(p) for p in its] * repeat
    res = [()]
    for p in pools:
        res = [r + (x,) for r in res for x in p]
    return res

def permutations(items, r=None):
    pool = list(items)
    if r is None:
        r = len(pool)
    if r == 0:
        return [()]
    out = []
    for i in range(len(pool)):
        rest = pool[:i] + pool[i + 1:]
        for p in permutations(rest, r - 1):
            out.append((pool[i],) + p)
    return out

def combinations(items, r):
    pool = list(items)
    if r == 0:
        return [()]
    out = []
    for i in range(len(pool)):
        for c in combinations(pool[i + 1:], r - 1):
            out.append((pool[i],) + c)
    return out

def zip_longest(*its, fillvalue=None):
    ls = [list(i) for i in its]
    n = max([len(l) for l in ls]) if ls else 0
    for i in range(n):
        yield tuple([l[i] if i < len(l) else fillvalue for l in ls])

def groupby(items, key=None):
    group, k0, first = [], None, True
    for x in items:
        k = key(x) if key else x
        if not first and k != k0:
            yield (k0, group)
            group = []
        group.append(x)
        k0, first = k, False
    if not first:
        yield (k0, group)
)PY"), force);
#if LC_WITH_LUA
  libFile("/lib/_lua.py", F(R"PY(# _lua: runtime for Lua programs (`lua file.lua` translates Lua to Python that uses this)
# Lua tables are dicts; a function returning several values returns a list.
import math as _math
import time as _time
import os as _os
import sys as _sys
_mts = {}
_va = tuple(_sys.argv[1:])
arg = {}
for _i in range(len(_sys.argv)):
    arg[_i] = _sys.argv[_i]
try:
    import gpio
except Exception:
    gpio = None
try:
    import display
except Exception:
    display = None

class LuaError(Exception):
    def __init__(self, v):
        self.v = v
        super().__init__(tostring(v))

def _t(v):
    return v is not None and (v is not False or type(v) is not bool)

def _1(v):
    if type(v) is list:
        return v[0] if v else None
    return v

def _sp(v):
    return v if type(v) is list else [v]

def _ex(v, n):
    if type(v) is tuple:
        v = list(v)
    elif type(v) is not list:
        v = [v]
    if len(v) == n:
        return v
    return (v + [None] * n)[:n]

def _tl(a, d):
    for i in range(len(a)):
        d[i + 1] = a[i]
    return d

def _g(t, k):
    if type(t) is dict:
        v = t.get(k)
        if v is None and _mts:
            mt = _mts.get(id(t))
            if mt is not None:
                h = mt.get("__index")
                if type(h) is dict:
                    return _g(h, k)
                if h is not None:
                    return _1(h(t, k))
        return v
    if type(t) is str:
        return string.get(k)
    if t is None:
        raise LuaError("attempt to index a nil value (field '" + tostring(k) + "')")
    return getattr(t, k, None)

def _s(t, k, v):
    if type(t) is dict:
        if v is None:
            t.pop(k, None)
        else:
            t[k] = v
    elif t is None:
        raise LuaError("attempt to index a nil value (field '" + tostring(k) + "')")
    else:
        setattr(t, k, v)

def _m(o, k, *a):
    if type(o) is str:
        return string[k](o, *a)
    if type(o) is dict:
        f = _g(o, k)
        if f is None:
            raise LuaError("attempt to call a nil value (method '" + k + "')")
        return f(o, *a)
    return getattr(o, k)(*a)

def _n(t):
    if type(t) is str:
        return len(t)
    if type(t) is not dict:
        raise LuaError("attempt to get length of a " + type_(t) + " value")
    n = len(t)
    if n == 0 or (t.get(n) is not None and t.get(n + 1) is None):
        return n
    n = 0
    while t.get(n + 1) is not None:
        n += 1
    return n

def _c(a, b):
    if type(a) is not str:
        a = _cs(a)
    if type(b) is not str:
        b = _cs(b)
    return a + b

def _cs(v):
    if type(v) is int or type(v) is float:
        return tostring(v)
    raise LuaError("attempt to concatenate a " + type_(v) + " value")

def _fr(a, b, c=1):
    if type(a) is int and type(b) is int and type(c) is int:
        return range(a, b + 1, c) if c > 0 else range(a, b - 1, c)
    return _frf(a, b, c)

def _frf(a, b, c):
    while (c > 0 and a <= b) or (c < 0 and a >= b):
        yield a
        a += c

def _it(f, s=None, v=None):
    if type(f) is list:
        f, s, v = _ex(f, 3)
    if not callable(f):
        return f
    return _itf(f, s, v)

def _itf(f, s, v):
    while True:
        r = f(s, v)
        if type(r) is list:
            if not r or r[0] is None:
                return
            v = r[0]
            yield r
        else:
            if r is None:
                return
            v = r
            yield r

def _pairsg(t):
    for k, v in list(t.items()):
        if v is not None:
            yield (k, v)

def pairs(t):
    if type(t) is not dict:
        raise LuaError("bad argument #1 to 'pairs' (table expected)")
    return _pairsg(t)

def _ipairsg(t):
    i = 1
    while True:
        v = t.get(i)
        if v is None:
            return
        yield (i, v)
        i += 1

def ipairs(t):
    return _ipairsg(t)

def type_(v):
    if v is None:
        return "nil"
    if type(v) is bool:
        return "boolean"
    if type(v) is int or type(v) is float:
        return "number"
    if type(v) is str:
        return "string"
    if type(v) is dict:
        return "table"
    if callable(v):
        return "function"
    return "userdata"

def tostring(v):
    if v is None:
        return "nil"
    if type(v) is bool:
        return "true" if v else "false"
    if type(v) is str:
        return v
    if type(v) is int or type(v) is float:
        return str(v)
    if type(v) is dict:
        mt = _mts.get(id(v))
        if mt is not None and mt.get("__tostring") is not None:
            return _1(mt["__tostring"](v))
        return "table: 0x%08x" % (id(v) & 0xffffffff)
    if callable(v):
        return "function: 0x%08x" % (id(v) & 0xffffffff)
    return str(v)

def tonumber(v, base=None):
    if type(v) is int or type(v) is float:
        return v
    if type(v) is not str:
        return None
    s = v.strip()
    try:
        if base is not None:
            return int(s, base)
        if s[:2] in ("0x", "0X"):
            return int(s[2:], 16)
        if "." in s or "e" in s or "E" in s or "n" in s:
            return float(s)
        return int(s)
    except Exception:
        return None

def print_(*a):
    _sys.stdout.write("\t".join([tostring(x) for x in a]) + "\n")

def error(msg=None, level=1):
    raise LuaError(msg)

def assert_(v, msg="assertion failed!", *rest):
    if not _t(v):
        raise LuaError(msg)
    return [v, msg] + list(rest)

def pcall(f, *a):
    try:
        return [True] + _sp(f(*a))
    except SystemExit:
        raise
    except LuaError as e:
        return [False, e.v]
    except Exception as e:
        return [False, str(e)]

def select(n, *a):
    if n == "#":
        return len(a)
    if n < 0:
        n = len(a) + n + 1
    return list(a[n - 1:])

def unpack(t, i=1, j=None):
    if j is None:
        j = _n(t)
    return [t.get(k) for k in range(i, j + 1)]

def setmetatable(t, mt):
    if mt is None:
        _mts.pop(id(t), None)
    else:
        _mts[id(t)] = mt
    return t

def getmetatable(t):
    return _mts.get(id(t))

def rawget(t, k):
    return t.get(k)

def rawset(t, k, v):
    _s(t, k, v)
    return t

def rawequal(a, b):
    return a is b or a == b

def rawlen(t):
    return _n(t)

def next_(t, k=None):
    ks = [x for x in t if t[x] is not None]
    i = 0 if k is None else ks.index(k) + 1
    if i >= len(ks):
        return None
    return [ks[i], t[ks[i]]]

def _ins(t, a, b=None):
    if b is None:
        t[_n(t) + 1] = a
        return
    n = _n(t)
    i = n
    while i >= a:
        t[i + 1] = t[i]
        i -= 1
    t[a] = b

def _rem(t, i=None):
    n = _n(t)
    if i is None:
        i = n
    if n == 0:
        return None
    v = t.get(i)
    while i < n:
        t[i] = t[i + 1]
        i += 1
    t.pop(n, None)
    return v

def _concat(t, sep="", i=1, j=None):
    if j is None:
        j = _n(t)
    return sep.join([tostring(t[k]) for k in range(i, j + 1)])

def _sort(t, f=None):
    a = [t[k] for k in range(1, _n(t) + 1)]
    if f is None:
        a.sort()
    else:
        for i in range(1, len(a)):
            x = a[i]
            j = i - 1
            while j >= 0 and _t(f(x, a[j])):
                a[j + 1] = a[j]
                j -= 1
            a[j + 1] = x
    for k in range(len(a)):
        t[k + 1] = a[k]

table = {"insert": _ins, "remove": _rem, "concat": _concat, "sort": _sort, "unpack": unpack,
         "pack": lambda *a: _tbl(a)}

def _tbl(a):
    d = {"n": len(a)}
    for i in range(len(a)):
        if a[i] is not None:
            d[i + 1] = a[i]
    return d

def _sub(s, i=1, j=-1):
    n = len(s)
    if i < 0:
        i = max(n + i + 1, 1)
    elif i == 0:
        i = 1
    if j < 0:
        j = n + j + 1
    elif j > n:
        j = n
    return s[i - 1:j] if i <= j else ""

def _byte(s, i=1, j=None):
    if j is None:
        j = i
    r = [ord(c) for c in _sub(s, i, j)]
    return r if len(r) != 1 else r[0]

def _fmt(f, *a):
    a = list(a)
    out = ""
    i = 0
    k = 0
    while i < len(f):
        c = f[i]
        if c != "%":
            out += c
            i += 1
            continue
        j = i + 1
        while j < len(f) and f[j] in "-+ #0123456789.":
            j += 1
        if j >= len(f):
            break
        spec = f[i:j + 1]
        t = f[j]
        if t == "%":
            out += "%"
        else:
            v = a[k] if k < len(a) else None
            k += 1
            if t == "s":
                v = tostring(v)
            elif t == "q":
                spec = spec[:-1] + "s"
                v = '"' + tostring(v).replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n") + '"'
            elif t in "dixXoc":
                v = int(v)
            out += spec % v if t != "c" else chr(v)
        i = j + 1
    return out

def _rep(s, n, sep=""):
    return sep.join([s] * n) if n > 0 else ""

def _pat(p):
    import _luapat
    return _luapat

string = {"len": len, "sub": _sub, "upper": lambda s: s.upper(), "lower": lambda s: s.lower(),
          "rep": _rep, "reverse": lambda s: s[::-1], "byte": _byte,
          "char": lambda *a: "".join([chr(x) for x in a]), "format": _fmt,
          "find": lambda s, p, i=1, plain=False: _pat(0).find(s, p, i, plain),
          "match": lambda s, p, i=1: _pat(0).match(s, p, i),
          "gmatch": lambda s, p: _pat(0).gmatch(s, p),
          "gsub": lambda s, p, r, n=None: _pat(0).gsub(s, p, r, n)}

def _rand(m=None, n=None):
    import random
    if m is None:
        return random.random()
    if n is None:
        return random.randint(1, m)
    return random.randint(m, n)

def _seed(x=None):
    import random
    random.seed(x)

def _modf(x):
    i = float(int(x))
    return [i, x - i]

def _toint(x):
    if type(x) is int:
        return x
    if type(x) is float and x == int(x):
        return int(x)
    return None

def _mtype(x):
    if type(x) is int:
        return "integer"
    if type(x) is float:
        return "float"
    return None

math = {"floor": lambda x: int(_math.floor(x)), "ceil": lambda x: int(_math.ceil(x)), "abs": abs,
        "max": max, "min": min, "sqrt": _math.sqrt, "sin": _math.sin, "cos": _math.cos, "tan": _math.tan,
        "asin": _math.asin, "acos": _math.acos, "atan": lambda y, x=1: _math.atan2(y, x),
        "exp": _math.exp, "log": lambda x, b=None: _math.log(x) if b is None else _math.log(x) / _math.log(b),
        "pi": _math.pi, "huge": _math.inf, "fmod": _math.fmod, "modf": _modf, "random": _rand,
        "randomseed": _seed, "tointeger": _toint, "type": _mtype,
        "maxinteger": 2147483647, "mininteger": -2147483648}

def _date(f="%c", t=None):
    if f.startswith("!"):
        f = f[1:]
    if f == "*t":
        lt = _time.localtime(t) if t is not None else _time.localtime()
        return {"year": lt[0], "month": lt[1], "day": lt[2], "hour": lt[3], "min": lt[4], "sec": lt[5],
                "wday": (lt[6] + 1) % 7 + 1, "yday": lt[7]}
    if t is None:
        return _time.strftime(f)
    return _time.strftime(f, _time.localtime(t))

os = {"time": lambda t=None: int(_time.time()), "clock": lambda: _time.ticks_ms() / 1000,
      "date": _date, "getenv": _os.getenv, "remove": _os.remove, "rename": _os.rename,
      "execute": lambda c=None: [True, "exit", _os.system(c)] if c else True,
      "exit": lambda c=0: _sys.exit((0 if c else 1) if type(c) is bool else c)}

def _write(*a):
    for x in a:
        _sys.stdout.write(tostring(x))

def _read(f="l"):
    s = input()
    if f in ("n", "*n"):
        return tonumber(s)
    return s

class _File:
    def __init__(self, f):
        self.f = f
    def read(self, fmt="l"):
        if fmt in ("a", "*a"):
            return self.f.read()
        if fmt in ("n", "*n"):
            return tonumber(self.f.readline())
        line = self.f.readline()
        if line == "":
            return None
        return line if fmt in ("L", "*L") else line.rstrip("\n")
    def write(self, *a):
        for x in a:
            self.f.write(tostring(x))
        return self
    def lines(self):
        return lambda s=None, v=None: self.read("l")
    def close(self):
        self.f.close()
        return True

def _open(path, mode="r"):
    try:
        return _File(open(path, mode.replace("b", "")))
    except Exception as e:
        return [None, str(e)]

def _lines(path=None):
    if path is None:
        return lambda s=None, v=None: input()
    f = _File(open(path))
    def nxt(s=None, v=None):
        l = f.read("l")
        if l is None:
            f.close()
        return l
    return nxt

io = {"write": _write, "read": _read, "open": _open, "lines": _lines}

def require(name):
    raise LuaError("require is not supported: put your functions in the same file")

def sleep(s):
    _time.sleep(s)
)PY"), force);
  libFile("/lib/_luapat.py", F(R"PY(# _luapat: Lua string patterns (find, match, gmatch, gsub) on top of re
import re
_cls = {"a": "A-Za-z", "d": "0-9", "l": "a-z", "u": "A-Z", "s": " \\t\\n\\r\\f\\v", "w": "A-Za-z0-9",
        "x": "0-9A-Fa-f", "c": "\\x00-\\x1f", "p": "!-/:-@\\[-`{-~"}
_cache = {}

def _conv(p):
    r = _cache.get(p)
    if r is not None:
        return r
    out = ""
    i = 0
    n = len(p)
    if p[:1] == "^":
        out = "^"
        i = 1
    while i < n:
        c = p[i]
        if c == "%":
            i += 1
            d = p[i] if i < n else "%"
            if d in "bf":
                raise Exception("pattern %" + d + " is not supported")
            k = _cls.get(d.lower())
            if k is None:
                out += "\\" + d
            elif d.islower():
                out += "[" + k + "]"
            else:
                out += "[^" + k + "]"
        elif c == "[":
            j = i + 1
            s = "["
            if j < n and p[j] == "^":
                s += "^"
                j += 1
            first = True
            while j < n and (p[j] != "]" or first):
                first = False
                if p[j] == "%" and j + 1 < n:
                    k = _cls.get(p[j + 1])
                    s += k if k is not None else "\\" + p[j + 1]
                    j += 2
                    continue
                s += "\\\\" if p[j] == "\\" else p[j]
                j += 1
            out += s + "]"
            i = j
        elif c == "-":
            out += "*?"
        elif c == "$" and i == n - 1:
            out += "$"
        elif c in "\\{}|$^":
            out += "\\" + c
        else:
            out += c
        i += 1
    r = re.compile(out)
    if len(_cache) < 32:
        _cache[p] = r
    return r

def _caps(m):
    g = m.groups()
    if not g:
        return [m.group(0)]
    return list(g)

def _start(s, i):
    if i < 0:
        i = max(len(s) + i + 1, 1)
    return max(i, 1) - 1

def find(s, p, i=1, plain=False):
    st = _start(s, i)
    if plain or not any([c in p for c in "^$*+?.([%-"]):
        k = s.find(p, st)
        return None if k < 0 else [k + 1, k + len(p)]
    m = _conv(p).search(s[st:])
    if m is None:
        return None
    r = [st + m.start() + 1, st + m.end()]
    if m.groups():
        r += list(m.groups())
    return r

def match(s, p, i=1):
    st = _start(s, i)
    m = _conv(p).search(s[st:])
    if m is None:
        return None
    return _caps(m)

def gmatch(s, p):
    r = _conv(p)
    st = 0
    def nxt(a=None, b=None):
        nonlocal st
        while st <= len(s):
            m = r.search(s[st:])
            if m is None:
                st = len(s) + 1
                return None
            e = st + m.end()
            st = e + 1 if m.end() == m.start() else e
            return _caps(m)
        return None
    return nxt

def gsub(s, p, repl, n=None):
    r = _conv(p)
    out = ""
    st = 0
    cnt = 0
    while st <= len(s) and (n is None or cnt < n):
        m = r.search(s[st:])
        if m is None:
            break
        a = st + m.start()
        e = st + m.end()
        whole = m.group(0)
        caps = _caps(m)
        if type(repl) is str:
            v = ""
            k = 0
            while k < len(repl):
                c = repl[k]
                if c == "%" and k + 1 < len(repl):
                    d = repl[k + 1]
                    k += 2
                    if d == "0":
                        v += whole
                    elif d.isdigit():
                        v += str(caps[int(d) - 1])
                    else:
                        v += d
                    continue
                v += c
                k += 1
        elif type(repl) is dict:
            v = repl.get(caps[0])
        else:
            v = repl(*caps)
            if type(v) is list:
                v = v[0] if v else None
        if v is None or (type(v) is bool and not v):
            v = whole
        out += s[st:a] + str(v)
        cnt += 1
        if e == a:
            if a < len(s):
                out += s[a]
            st = a + 1
        else:
            st = e
    if st < len(s):
        out += s[st:]
    return [out, cnt]
)PY"), force);
#endif
#if LC_WITH_PYLIB
  libFile("/lib/enum.py", F(R"PY(# enum: class Color(Enum): RED = 1 ... (lpy turns the attributes into members)
class Enum:
    pass

class IntEnum(Enum):
    pass

class Flag(Enum):
    pass

class auto:
    pass

def unique(cls):
    return cls
)PY"), force);
  libFile("/lib/abc.py", F(R"PY(# abc: abstract base classes (not enforced by lpy)
class ABC:
    pass

ABCMeta = ABC

def abstractmethod(f):
    return f
)PY"), force);
  libFile("/lib/io.py", F(R"PY(# io: in-memory text files
class StringIO:
    def __init__(self, initial=""):
        self._s = initial
        self._p = 0
    def write(self, s):
        s = str(s)
        self._s = self._s[:self._p] + s + self._s[self._p + len(s):]
        self._p += len(s)
        return len(s)
    def read(self, n=-1):
        end = len(self._s) if n < 0 else min(len(self._s), self._p + n)
        r = self._s[self._p:end]
        self._p = end
        return r
    def readline(self):
        i = self._s.find("\n", self._p)
        end = len(self._s) if i < 0 else i + 1
        r = self._s[self._p:end]
        self._p = end
        return r
    def readlines(self):
        out = []
        while True:
            l = self.readline()
            if not l:
                return out
            out.append(l)
    def __iter__(self):
        while True:
            l = self.readline()
            if not l:
                return
            yield l
    def getvalue(self):
        return self._s
    def seek(self, p, whence=0):
        self._p = p if whence == 0 else self._p + p if whence == 1 else len(self._s) + p
        return self._p
    def tell(self):
        return self._p
    def truncate(self, n=None):
        self._s = self._s[:self._p if n is None else n]
    def close(self):
        pass
    def __enter__(self):
        return self
    def __exit__(self, *a):
        return False

BytesIO = StringIO
)PY"), force);
  libFile("/lib/datetime.py", F(R"PY(# datetime: date, time of day and timedelta on top of the time module (whole seconds)
import time

class timedelta:
    def __init__(self, days=0, seconds=0, minutes=0, hours=0, weeks=0, milliseconds=0):
        self._s = int((((weeks * 7 + days) * 24 + hours) * 60 + minutes) * 60 + seconds + milliseconds // 1000)
    @property
    def days(self):
        return self._s // 86400
    @property
    def seconds(self):
        return self._s % 86400
    def total_seconds(self):
        return self._s
    def __add__(self, o):
        if isinstance(o, timedelta):
            return timedelta(seconds=self._s + o._s)
        return o + self
    def __sub__(self, o):
        return timedelta(seconds=self._s - o._s)
    def __neg__(self):
        return timedelta(seconds=-self._s)
    def __mul__(self, k):
        return timedelta(seconds=self._s * k)
    def __eq__(self, o):
        return isinstance(o, timedelta) and self._s == o._s
    def __lt__(self, o):
        return self._s < o._s
    def __le__(self, o):
        return self._s <= o._s
    def __str__(self):
        d, r = self.days, self.seconds
        t = "%d:%02d:%02d" % (r // 3600, r // 60 % 60, r % 60)
        return t if not d else "%d day%s, %s" % (d, "" if abs(d) == 1 else "s", t)
    def __repr__(self):
        return "datetime.timedelta(seconds=%d)" % self._s

class datetime:
    def __init__(self, year, month=1, day=1, hour=0, minute=0, second=0, microsecond=0):
        self.year, self.month, self.day = year, month, day
        self.hour, self.minute, self.second, self.microsecond = hour, minute, second, 0
    @classmethod
    def fromtimestamp(cls, t):
        lt = time.localtime(int(t))
        return cls(lt[0], lt[1], lt[2], lt[3], lt[4], lt[5])
    @classmethod
    def now(cls):
        return cls.fromtimestamp(time.time())
    @classmethod
    def today(cls):
        return cls.now()
    @classmethod
    def fromisoformat(cls, s):
        d = [int(x) for x in s[:10].split("-")]
        t = [int(x) for x in s[11:19].split(":")] if len(s) >= 19 else [0, 0, 0]
        return cls(d[0], d[1], d[2], t[0], t[1], t[2])
    def _tuple(self):
        return (self.year, self.month, self.day, self.hour, self.minute, self.second, self.weekday())
    def timestamp(self):
        return time.mktime((self.year, self.month, self.day, self.hour, self.minute, self.second, 0, 0))
    def weekday(self):
        y, m = (self.year - 1, self.month + 12) if self.month < 3 else (self.year, self.month)
        return (self.day + (13 * (m + 1)) // 5 + y + y // 4 - y // 100 + y // 400 + 5) % 7
    def isoweekday(self):
        return self.weekday() + 1
    def date(self):
        return date(self.year, self.month, self.day)
    def replace(self, **kw):
        d = type(self).fromtimestamp(self.timestamp())
        for k in kw:
            setattr(d, k, kw[k])
        return d
    def strftime(self, fmt):
        return time.strftime(fmt, self._tuple())
    def isoformat(self, sep="T"):
        return "%04d-%02d-%02d%s%02d:%02d:%02d" % (self.year, self.month, self.day, sep, self.hour, self.minute, self.second)
    def __str__(self):
        return self.isoformat(" ")
    def __repr__(self):
        return "datetime.datetime(%d, %d, %d, %d, %d, %d)" % (self.year, self.month, self.day, self.hour, self.minute, self.second)
    def __add__(self, td):
        return type(self).fromtimestamp(self.timestamp() + td._s)
    def __sub__(self, o):
        if isinstance(o, timedelta):
            return type(self).fromtimestamp(self.timestamp() - o._s)
        return timedelta(seconds=self.timestamp() - o.timestamp())
    def __eq__(self, o):
        return self.timestamp() == o.timestamp()
    def __lt__(self, o):
        return self.timestamp() < o.timestamp()
    def __le__(self, o):
        return self.timestamp() <= o.timestamp()

class date(datetime):
    def __init__(self, year, month=1, day=1):
        super().__init__(year, month, day)
    @classmethod
    def fromtimestamp(cls, t):
        lt = time.localtime(int(t))
        return cls(lt[0], lt[1], lt[2])
    def isoformat(self):
        return "%04d-%02d-%02d" % (self.year, self.month, self.day)
    def __str__(self):
        return self.isoformat()
    def __repr__(self):
        return "datetime.date(%d, %d, %d)" % (self.year, self.month, self.day)
)PY"), force);
#endif
#if LC_WITH_LINK
// ordinary string literals: GCC 10 (ESP8266) rejects a raw string of several lines in a #define
#define LC_PY_UART \
  "import uart as _uart\n" \
  "class UART:\n" \
  "    # port 1 or 2 (0 is the serial console); read() returns None when nothing has arrived\n" \
  "    def __init__(self, id=1, baudrate=115200, bits=8, parity=None, stop=1, tx=17, rx=18):\n" \
  "        self.id = id\n" \
  "        self.init(baudrate, bits, parity, stop, tx, rx)\n" \
  "    def init(self, baudrate=115200, bits=8, parity=None, stop=1, tx=17, rx=18):\n" \
  "        p = \"N\" if parity is None else \"O\" if parity else \"E\"\n" \
  "        _uart.open(_p(tx), _p(rx), baudrate, str(bits) + p + str(stop), self.id)\n" \
  "        self.buf = \"\"\n" \
  "    def any(self):\n" \
  "        return len(self.buf) + _uart.any(self.id)\n" \
  "    def write(self, b):\n" \
  "        return _uart.write(b, self.id)\n" \
  "    def read(self, n=None):\n" \
  "        self.buf += _uart.read(None, self.id)\n" \
  "        if n is None:\n" \
  "            n = len(self.buf)\n" \
  "        r = self.buf[:n]\n" \
  "        self.buf = self.buf[n:]\n" \
  "        return r if r else None\n" \
  "    def readline(self):\n" \
  "        self.buf += _uart.read(None, self.id)\n" \
  "        i = self.buf.find(\"\\n\")\n" \
  "        return self.read(i + 1) if i >= 0 else None\n" \
  "    def deinit(self):\n" \
  "        _uart.close(self.id)\n"
#else
#define LC_PY_UART
#endif
  libFile("/lib/machine.py", F(R"PY(# machine: MicroPython-style Pin, Signal, PWM, ADC, I2C, SPI, RTC and mem32 on top of gpio
import gpio
def _p(p):
    return p.id if hasattr(p, "id") else gpio.pin(p)
class Pin:
    IN = 0
    OUT = 1
    OPEN_DRAIN = 2
    PULL_UP = 1
    PULL_DOWN = 2
    IRQ_RISING = 1
    IRQ_FALLING = 2
    def __init__(self, id, mode=-1, pull=None, value=None):
        self.id = gpio.pin(id)
        self.handler = None
        self.seen = 0
        self.init(mode, pull, value)
    def init(self, mode=-1, pull=None, value=None):
        if mode == 1:
            gpio.mode(self.id, "out")
        elif mode == 2:
            gpio.mode(self.id, "opendrain")
        elif pull == 1:
            gpio.mode(self.id, "pullup")
        elif mode == 0:
            gpio.mode(self.id, "in")
        if value is not None:
            gpio.write(self.id, value)
    def value(self, v=None):
        if v is None:
            return gpio.read(self.id)
        gpio.write(self.id, v)
    def __call__(self, v=None):
        return self.value(v)
    def on(self):
        gpio.write(self.id, 1)
    def off(self):
        gpio.write(self.id, 0)
    def high(self):
        gpio.write(self.id, 1)
    def low(self):
        gpio.write(self.id, 0)
    def toggle(self):
        return gpio.toggle(self.id)
    def irq(self, handler=None, trigger=3):
        # an interrupt counts the edges; Python handlers run from poll_irq() (or machine.poll())
        gpio.edge(self.id, "rising" if trigger == 1 else "falling" if trigger == 2 else "both")
        self.handler = handler
        self.seen = gpio.count(self.id)
        if handler and self not in _irqs:
            _irqs.append(self)
        return self
    def count(self, reset=False):
        return gpio.count(self.id, reset)
    def poll_irq(self):
        n = gpio.count(self.id)
        k = n - self.seen
        self.seen = n
        if k > 0 and self.handler:
            self.handler(self)
        return k
    def __repr__(self):
        return "Pin(" + str(self.id) + ")"
_irqs = []
def poll():
    # run the handlers of pins that saw an edge since the last call; returns how many edges
    t = 0
    for p in _irqs:
        t += p.poll_irq()
    return t
class Signal:
    def __init__(self, pin, invert=False):
        self.pin = pin if hasattr(pin, "id") else Pin(pin, Pin.OUT)
        self.inv = 1 if invert else 0
    def value(self, v=None):
        if v is None:
            return self.pin.value() ^ self.inv
        self.pin.value((1 if v else 0) ^ self.inv)
    def __call__(self, v=None):
        return self.value(v)
    def on(self):
        self.value(1)
    def off(self):
        self.value(0)
class PWM:
    def __init__(self, pin, freq=1000, duty=None, duty_u16=None):
        self.id = _p(pin)
        self.f = freq
        self.d = 512 if duty is None else duty
        if duty_u16 is not None:
            self.d = duty_u16 >> 6
        gpio.pwm(self.id, self.d, self.f)
    def freq(self, f=None):
        if f is None:
            return self.f
        self.f = f
        gpio.pwm(self.id, self.d, f)
    def duty(self, d=None):
        if d is None:
            return self.d
        self.d = d
        gpio.pwm(self.id, d)
    def duty_u16(self, d=None):
        if d is None:
            return self.d << 6
        self.duty(d >> 6)
    def deinit(self):
        gpio.pwm(self.id, 0)
        gpio.mode(self.id, "in")
class ADC:
    def __init__(self, id=0):
        pass
    def read(self):
        return gpio.adc()
    def read_u16(self):
        return gpio.adc() * 64
def _bytes(b):
    if isinstance(b, str):
        return [ord(c) for c in b]
    if isinstance(b, int):
        return [b]
    return list(b)
class I2C:
    # the pins come from /etc/i2c.conf (sda=4 scl=5 by default)
    def __init__(self, id=-1, scl=None, sda=None, freq=100000):
        pass
    def scan(self):
        return gpio.i2c_scan()
    def readfrom(self, addr, n):
        return gpio.i2c_read(addr, n)
    def writeto(self, addr, buf):
        gpio.i2c_write(addr, _bytes(buf))
        return len(_bytes(buf))
    def readfrom_mem(self, addr, reg, n):
        return gpio.i2c_read(addr, n, reg)
    def writeto_mem(self, addr, reg, buf):
        gpio.i2c_write(addr, [reg] + _bytes(buf))
SoftI2C = I2C
class SPI:
    # HSPI: SCK 14 (D5), MISO 12 (D6), MOSI 13 (D7); drive your own CS Pin
    def __init__(self, id=1, baudrate=1000000, polarity=0, phase=0):
        self.init(baudrate, polarity, phase)
    def init(self, baudrate=1000000, polarity=0, phase=0):
        self.hz = baudrate
        self.mode = polarity * 2 + phase
    def write(self, buf):
        gpio.spi(_bytes(buf), self.hz, self.mode, None)
    def read(self, n, write=0):
        return gpio.spi([write] * n, self.hz, self.mode, None)
    def write_readinto(self, wbuf, rbuf):
        r = gpio.spi(_bytes(wbuf), self.hz, self.mode, None)
        for i in range(min(len(r), len(rbuf))):
            rbuf[i] = r[i]
    def readinto(self, rbuf, write=0):
        self.write_readinto([write] * len(rbuf), rbuf)
    def deinit(self):
        pass
SoftSPI = SPI
class RTC:
    # 64 numbered slots of RTC memory that survive reset and deep sleep
    def memory(self, slot=0, value=None):
        if value is None:
            return gpio.rtc_mem(slot)
        gpio.rtc_mem(slot, value)
class _Mem:
    def __init__(self, f):
        self.f = f
    def __getitem__(self, a):
        return self.f(a)
    def __setitem__(self, a, v):
        self.f(a, v)
    def __call__(self, a, v=None):
        if v is None:
            return self.f(a)
        self.f(a, v)
mem8 = _Mem(gpio.mem8)
mem16 = _Mem(gpio.mem16)
mem32 = _Mem(gpio.mem32)
def freq(f=None):
    if f is None:
        return gpio.freq()
    gpio.freq(f)
def reset():
    gpio.reset()
def soft_reset():
    gpio.reset()
def unique_id():
    return gpio.unique_id()
def deepsleep(ms=0):
    gpio.deepsleep(ms)
def time_pulse_us(pin, level, timeout_us=1000000):
    r = gpio.pulse_in(_p(pin), level, timeout_us)
    return -1 if r < 0 else r
def disable_irq():
    return 0
def enable_irq(state=0):
    pass
)PY" LC_PY_UART), force);
#if LC_WITH_DISPLAY
  libFile("/lib/ssd1306.py", F(R"PY(# ssd1306: MicroPython's SSD1306 driver API on top of liftcate's display module
import display

class SSD1306:
    def __init__(self, width, height, addr=0x3C, kind="ssd1306"):
        display.init(kind, addr, height)
        self.width = width
        self.height = height

    def fill(self, c):
        display.fill(c)

    def pixel(self, x, y, c=1):
        display.pixel(x, y, c)

    def text(self, s, x, y, c=1):
        display.text(s, x, y, c)

    def line(self, x0, y0, x1, y1, c):
        display.line(x0, y0, x1, y1, c)

    def hline(self, x, y, w, c):
        display.line(x, y, x + w - 1, y, c)

    def vline(self, x, y, h, c):
        display.line(x, y, x, y + h - 1, c)

    def rect(self, x, y, w, h, c):
        display.rect(x, y, w, h, c)

    def fill_rect(self, x, y, w, h, c):
        display.rect(x, y, w, h, c, True)

    def show(self):
        display.show()

    def poweroff(self):
        display.power(False)

    def poweron(self):
        display.power(True)

    def contrast(self, v):
        pass

    def invert(self, v):
        pass

class SSD1306_I2C(SSD1306):
    def __init__(self, width, height, i2c=None, addr=0x3C, external_vcc=False):
        super().__init__(width, height, addr)
)PY"), force);
#endif
#if LC_WITH_SENSORS
  libFile("/lib/neopixel.py", F(R"PY(# neopixel: WS2812 strips, MicroPython style  np = NeoPixel(Pin(4), 8); np[0] = (255, 0, 0); np.write()
import gpio
class NeoPixel:
    def __init__(self, pin, n, bpp=3):
        self.pin = pin.id if hasattr(pin, "id") else gpio.pin(pin)
        self.n = n
        self.buf = [(0, 0, 0)] * n
    def __len__(self):
        return self.n
    def __setitem__(self, i, v):
        self.buf[i] = v
    def __getitem__(self, i):
        return self.buf[i]
    def fill(self, v):
        self.buf = [v] * self.n
    def write(self):
        gpio.neopixel(self.pin, self.buf)
)PY"), force);
  libFile("/lib/dht.py", F(R"PY(# dht: d = DHT22(Pin(4)); d.measure(); d.temperature(), d.humidity()
import gpio
class DHT11:
    kind = 11
    def __init__(self, pin):
        self.pin = pin.id if hasattr(pin, "id") else gpio.pin(pin)
        self.t = 0
        self.h = 0
    def measure(self):
        r = gpio.dht(self.pin, self.kind)
        self.t = r[0]
        self.h = r[1]
    def temperature(self):
        return self.t
    def humidity(self):
        return self.h
class DHT22(DHT11):
    kind = 22
)PY"), force);
  libFile("/lib/ds18x20.py", F(R"PY(# ds18x20: every DS18B20 on one pin. s = DS18X20(Pin(5)); for rom in s.scan(): print(rom, s.read_temp(rom))
import gpio
class DS18X20:
    def __init__(self, pin):
        self.pin = pin.id if hasattr(pin, "id") else gpio.pin(pin)
        self.last = {}
    def scan(self):
        self.convert_temp()
        return list(self.last.keys())
    def convert_temp(self):
        self.last = {}
        for r in gpio.ds18b20(self.pin):
            self.last[r[0]] = r[1]
    def read_temp(self, rom):
        return self.last.get(rom)
)PY"), force);
#if LC_WITH_CLUSTER
  libFile("/lib/cluster.py", F(R"PY(# cluster: work on several boards. cluster.map("python /root/work.py {}", range(10)) -> outputs in order
import os, json
class ClusterError(Exception): pass
def _q(s): return "'" + str(s).replace("'", "'\"'\"'") + "'"
def _do(cmd):
    t = os.popen("cluster " + cmd).read()
    if not t.startswith("["): raise ClusterError(t.strip())
    return json.loads(t)
def nodes():
    """names of the boards, this one included"""
    return [n["node"] for n in _do("nodes -json")]
def run(cmd, node=None, timeout=60):
    """run cmd on every board (or on one): a list of {"node", "rc", "out"}"""
    return _do("run -json -t " + str(timeout) + (" -n " + _q(node) if node else "") + " " + _q(cmd))
def map(cmd, items, timeout=60):
    """cmd once for each item ({} is replaced), shared among the boards; the outputs in the order of the items"""
    items = [str(i) for i in items]
    if not items: return []
    r = _do("map -json -t " + str(timeout) + " " + _q(cmd) + " " + " ".join([_q(i) for i in items]))
    for i in range(len(r)):
        if r[i]["rc"]: raise ClusterError(items[i] + ": " + r[i]["out"].strip())
    return [x["out"].rstrip("\n") for x in r]
)PY"), force);
#endif
#if LC_WITH_ENGINES
  libFile("/lib/sqlite3.py", F(R"PY(# sqlite3: databases, as in Python. con = sqlite3.connect("/root/data.db"); con.execute("SELECT ...").fetchall()
import _sql
apilevel = "2.0"
paramstyle = "qmark"
class Error(Exception): pass
class DatabaseError(Error): pass
class OperationalError(DatabaseError): pass
class IntegrityError(DatabaseError): pass
class ProgrammingError(DatabaseError): pass

def _run(h, sql, args, script):
    try:
        return _sql.run(h, sql, args, script)
    except OSError as e:
        m = str(e)
        if "constraint failed" in m: raise IntegrityError(m)
        if "parameters, got" in m or "one statement" in m or "closed" in m: raise ProgrammingError(m)
        raise OperationalError(m)

class Row:
    def __init__(self, cur, vals):
        self._k = [d[0] for d in cur.description]
        self._v = vals
    def keys(self): return self._k
    def __getitem__(self, i): return self._v[self._k.index(i)] if isinstance(i, str) else self._v[i]
    def __len__(self): return len(self._v)
    def __iter__(self): return iter(self._v)
    def __repr__(self): return "<Row " + str(dict(zip(self._k, self._v))) + ">"

class Cursor:
    def __init__(self, con):
        self.connection = con
        self.description = None
        self.lastrowid = None
        self.rowcount = -1
        self._rows = []
        self._i = 0
    def _do(self, sql, args):
        w = sql.strip()[:7].upper()
        if self.connection.isolation_level is not None and (w[:6] in ("INSERT", "UPDATE", "DELETE") or w == "REPLACE"):
            self.connection._begin()
        r = _run(self.connection._h, sql, args, False)
        if w[:5] == "BEGIN": self.connection.in_transaction = True
        elif w[:6] == "COMMIT" or w[:3] == "END" or w == "ROLLBAC": self.connection.in_transaction = False
        self.description = None if r[0] is None else [(c, None, None, None, None, None, None) for c in r[0]]
        self._rows = r[1]
        self._i = 0
        self.rowcount = r[2] if r[0] is None else -1
        if w[:6] == "INSERT" or w == "REPLACE": self.lastrowid = r[3]
    def execute(self, sql, args=()):
        self._do(sql, args)
        return self
    def executemany(self, sql, rows):
        n = 0
        for a in rows:
            self._do(sql, a)
            n += self.rowcount
        self.rowcount = n
        return self
    def executescript(self, sql):
        self.connection.commit()
        _run(self.connection._h, sql, (), True)
        return self
    def fetchone(self):
        if self._i >= len(self._rows): return None
        r = self._rows[self._i]
        self._i += 1
        f = self.connection.row_factory
        return f(self, r) if f else r
    def fetchmany(self, n=1):
        l = []
        while len(l) < n and self._i < len(self._rows): l.append(self.fetchone())
        return l
    def fetchall(self): return self.fetchmany(len(self._rows))
    def __iter__(self): return self
    def __next__(self):
        r = self.fetchone()
        if r is None: raise StopIteration
        return r
    def close(self): self._rows = []

class Connection:
    def __init__(self, path):
        try:
            self._h = _sql.open(path)
        except OSError as e:
            raise OperationalError(str(e))
        self.row_factory = None
        self.isolation_level = ""
        self.in_transaction = False
    def _begin(self):
        if not self.in_transaction:
            _run(self._h, "BEGIN", (), False)
            self.in_transaction = True
    def cursor(self): return Cursor(self)
    def execute(self, sql, args=()): return Cursor(self).execute(sql, args)
    def executemany(self, sql, rows): return Cursor(self).executemany(sql, rows)
    def executescript(self, sql): return Cursor(self).executescript(sql)
    def commit(self):
        if self.in_transaction:
            _run(self._h, "COMMIT", (), False)
            self.in_transaction = False
    def rollback(self):
        if self.in_transaction:
            _run(self._h, "ROLLBACK", (), False)
            self.in_transaction = False
    def close(self):
        if self._h >= 0: _sql.close(self._h)
        self._h = -1
    def __enter__(self): return self
    def __exit__(self, t, v, tb):
        if t is None: self.commit()
        else: self.rollback()
        return False

def connect(database, timeout=5): return Connection(database)
)PY"), force);
#endif
#endif
}

const __FlashStringHelper* fsRomLib(const String& path) {
  if (!libInRom) return nullptr;
  romWant = path.c_str();
  romHit = nullptr;
  libFiles(false);
  romWant = nullptr;
  return romHit;
}

static void libDefaults(bool force) {
  FSInfo info;
  fsInfo(info);
  libInRom = info.totalBytes < 512 * 1024;
  if (libInRom) {
    // /lib/.version marks copies written by an older firmware: free their space once
    if (!LittleFS.exists("/lib/.version")) return;
    libFiles(false);
    LittleFS.remove("/lib/.version");
    ensureDir("/lib");
    return;
  }
  String lv = fsReadFile(F("/lib/.version"));
  lv.trim();
  libStale = lv != F(LC_VERSION);
  if (libStale) fsWriteFile(F("/lib/.version"), F(LC_VERSION "\n"));
  libFiles(force);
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
#if LC_WITH_LIMITS
  ensureFile("/etc/limits.conf", F("# limits for everyone except root (0 or - = no limit; the most specific line wins)\n"
             "# who      jobs  mem(KB)  disk(KB)\n"
             "# *        4     24       512        everybody\n"
             "# @users   6     24       1024       members of a group\n"
             "# nick     8     32       2048       one user\n"), force);
#endif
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
             "Try: ls -l /, cat /etc/os-release, wifi scan, liftfetch\n"), force);  libDefaults(force);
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
  fsInfo(info);
  klog(String("fs: LittleFS mounted on / (") + (uint32_t)(info.usedBytes / 1024) + "K/" +
       (uint32_t)(info.totalBytes / 1024) + F("K used)"));
  fsPopulateDefaults(false);
#if LC_WITH_SECRET
  secretBoot();
  if (secretState() == SECRET_LOCKED) klog(F("fs: /secret is locked (secret unlock <passphrase>)"));
#endif
#if LC_WITH_SD
  // /etc/fstab: a line "sd" or "sd <cs-pin>" mounts the SD card at boot
  String t = fsReadFile(F("/etc/fstab"));
  int at = t.startsWith(F("sd")) ? 0 : t.indexOf(F("\nsd"));
  if (at >= 0) {
    if (at) at++;
    int e = t.indexOf('\n', at);
    String line = t.substring(at + 2, e < 0 ? t.length() : e);
    line.trim();
    String err;
    if (sdMount(line.length() ? line.toInt() : LC_SD_CS, err)) klog(F("fs: SD card mounted on /sd"));
    else klog(String(F("fs: SD card: ")) + err);
  }
#endif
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
    LcDir dir = fsOpenDir(path);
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
