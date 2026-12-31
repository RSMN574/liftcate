#!/bin/bash
# Put the C engines of the 16 MB ESP32-S3 build into DEST/src (called by build-s3-16m.sh):
#   SQLite (public domain), MicroQuickJS (MIT), wasm3 (MIT)
#   tools/vendor-s3.sh DEST
# They are fetched once, at the commits below, into LC_VENDOR (default ~/.cache/liftcate-vendor).
# git checks the content against the commit id. Needs git and a C compiler for this computer (CC).
set -e
DEST=${1:?usage: vendor-s3.sh DEST}
HERE=$(cd "$(dirname "$0")/.." && pwd)
V=${LC_VENDOR:-$HOME/.cache/liftcate-vendor}
get() {  # name repository commit
  [ "$(git -C "$V/$1" rev-parse HEAD 2>/dev/null)" = "$3" ] && return
  rm -rf "${V:?}/$1"; mkdir -p "$V/$1"
  git -C "$V/$1" init -q
  git -C "$V/$1" fetch -q --depth 1 "https://github.com/$2" "$3"
  git -C "$V/$1" checkout -q FETCH_HEAD
}
get mquickjs bellard/mquickjs 7dbcb772e3370951dda120de9ce38a749b5ca6eb
get wasm3 wasm3/wasm3 28ecb9af6d2040e474a70f7cb7f43666740141fb
get sqlite WiseLibs/better-sqlite3 e6f92bfec30f843d9b48f6e68dba9ab170361e7f   # carries the unchanged amalgamation

T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/js" "$T/wasm" "$T/sqlite"
cp "$HERE"/boards/esp32s3-16M/src/js_glue.c "$HERE"/boards/esp32s3-16M/src/js_glue_host.h "$T/js/"
Q=$V/mquickjs
cp $Q/{mquickjs.c,dtoa.c,libm.c,cutils.c,cutils.h,dtoa.h,libm.h,list.h,mquickjs.h,mquickjs_priv.h,mquickjs_opcode.h,softfp_template.h,softfp_template_icvt.h} "$T/js/"
# the table of built-in functions is made by a program that runs here: add liftcate's functions to it
python3 - "$Q/mqjs_stdlib.c" "$T/stdlib.c" <<'P'
import sys
s = open(sys.argv[1]).read()
a = '    JS_CFUNC_DEF("gc", 0, js_gc),\n'
assert s.count(a) == 1 and s.count('static const JSPropDef js_global_object[] = {') == 1
gpio = '''static const JSPropDef js_gpio[] = {
    JS_CFUNC_MAGIC_DEF("read", 1, js_lc_gpio, 0),
    JS_CFUNC_MAGIC_DEF("write", 2, js_lc_gpio, 1),
    JS_CFUNC_MAGIC_DEF("mode", 2, js_lc_gpio, 2),
    JS_CFUNC_MAGIC_DEF("adc", 1, js_lc_gpio, 3),
    JS_PROP_END,
};
static const JSClassDef js_gpio_obj = JS_OBJECT_DEF("Gpio", js_gpio);

'''
s = s.replace('static const JSPropDef js_global_object[] = {', gpio + 'static const JSPropDef js_global_object[] = {')
s = s.replace(a, a + '''    JS_PROP_CLASS_DEF("gpio", &js_gpio_obj),
    JS_CFUNC_DEF("sleep", 1, js_lc_sleep),
    JS_CFUNC_DEF("exit", 1, js_lc_exit),
    JS_CFUNC_MAGIC_DEF("sh", 1, js_lc_ask, 's'),
    JS_CFUNC_MAGIC_DEF("readFile", 1, js_lc_ask, 'r'),
    JS_CFUNC_MAGIC_DEF("writeFile", 2, js_lc_ask, 'w'),
    JS_CFUNC_MAGIC_DEF("appendFile", 2, js_lc_ask, 'a'),
''')
open(sys.argv[2], 'w').write(s)
P
${CC:-cc} -O1 -w -I "$Q" -o "$T/gen" "$T/stdlib.c" "$Q/mquickjs_build.c"
"$T/gen" -a -m32 > "$T/js/mquickjs_atom.h"
"$T/gen" -m32 > "$T/js/lc_js_stdlib.h"

cp "$V"/wasm3/source/*.h "$T/wasm/"
for f in bind code compile core env exec function info module parse validate; do cp "$V/wasm3/source/m3_$f.c" "$T/wasm/"; done
[ ! -f "$V/wasm3/source/m3_snapshot.c" ] || cp "$V/wasm3/source/m3_snapshot.c" "$T/wasm/"
cat - "$V/wasm3/source/m3_config.h" > "$T/wasm/m3_config.h" <<'H'
// liftcate: the interpreter runs from flash, on a 512 KB stack in PSRAM
#define M3_IN_IRAM
#define d_m3MaxNativeStack (470 * 1024)
#define d_m3NativeStackMargin (12 * 1024)
#define d_m3MaxFunctionStackHeight 512
#define d_m3VerboseErrorMessages 1
#define d_m3HasMultiMemory 0
#define d_m3HasMemory64 0
#define d_m3HasCompactImports 0
#define d_m3HasWideArithmetic 0
#define d_m3HasAtomics 0
#define d_m3HasExceptionHandling 0
#define d_m3HasTypedRefs 0
#define d_m3HasStackSwitching 0
#define d_m3HasSnapshots 0
#define d_m3HasGasMetering 0
H

# The operations call each other and this compiler makes no tail calls, so a long stretch of code
# without a loop uses a lot of stack: check it at every operation, not only at calls and loops.
python3 - "$T/wasm/m3_exec_defs.h" <<'P'
import sys
s = open(sys.argv[1]).read()
for f in ('nextOpImpl()', 'jumpOpImpl((pc_t)(PC))'):
    a = 'M3_MUSTTAIL return ' + f
    assert s.count(a) == 1
    s = s.replace(a, 'return M3_UNLIKELY(lc_sp < lc_wasm_stack_end) ? m3Err_trapStackOverflow : ' + f)
s = s.replace('#define nextOpDirect()', 'extern char* lc_wasm_stack_end;\nregister char* lc_sp __asm__("a1");\n#define nextOpDirect()', 1)
open(sys.argv[1], 'w').write(s)
P
# loops also ask whether the program has to stop, not only calls
python3 - "$T/wasm/m3_exec.h" <<'P'
import sys
s = open(sys.argv[1]).read()
a = "        _mem = memory->mallocated;\n    } while (r == _pc);"
assert s.count(a) == 1
s = s.replace(a, "        _mem = memory->mallocated;\n        if (r == _pc) { m3ret_t y = m3_Yield(); if (M3_UNLIKELY(y)) { r = y; break; } }\n    } while (r == _pc);")
open(sys.argv[1], 'w').write(s)
P

cp "$V"/sqlite/deps/sqlite3/sqlite3.h "$T/sqlite/"
sed 's/^#include <assert.h>/&\n#undef assert\n#define assert(X) ((void)0)/' "$V/sqlite/deps/sqlite3/sqlite3.c" > "$T/s.c"   # assert.h here ignores NDEBUG
cat - "$T/s.c" > "$T/sqlite/sqlite3.c" <<'H'
/* liftcate: one thread at a time, our own file layer (lc_engine.cpp) */
#define SQLITE_OS_OTHER 1
#define SQLITE_THREADSAFE 0
#define SQLITE_TEMP_STORE 3
#define SQLITE_DEFAULT_MEMSTATUS 0
#define SQLITE_DEFAULT_CACHE_SIZE -512
#define SQLITE_DEFAULT_LOOKASIDE 0,0
#define SQLITE_MAX_EXPR_DEPTH 60
#define SQLITE_MAX_ATTACHED 2
#define SQLITE_MAX_MMAP_SIZE 0
#define SQLITE_DQS 0
#define SQLITE_OMIT_WAL 1
#define SQLITE_OMIT_LOAD_EXTENSION 1
#define SQLITE_OMIT_SHARED_CACHE 1
#define SQLITE_OMIT_DEPRECATED 1
#define SQLITE_OMIT_AUTOINIT 1
#define SQLITE_OMIT_DESERIALIZE 1
#define SQLITE_OMIT_TCL_VARIABLE 1
#define SQLITE_OMIT_UTF16 1
#define SQLITE_UNTESTABLE 1
H
# only copy what changed: the time stamps make a second build quick
for d in js wasm sqlite; do
  mkdir -p "$DEST/src/$d"
  for f in "$DEST/src/$d"/*; do [ ! -e "$f" ] || [ -e "$T/$d/${f##*/}" ] || rm "$f"; done
  for f in "$T/$d"/*; do cmp -s "$f" "$DEST/src/$d/${f##*/}" || cp "$f" "$DEST/src/$d/"; done
done
