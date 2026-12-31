/* js_glue.c : liftcate's side of MicroQuickJS: print, timers, files, shell and GPIO for JavaScript.
   Runs in a task of its own; what needs the main loop is asked for through lcjs_ask() (lc_engine.cpp). */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/time.h>
#include "cutils.h"
#include "mquickjs.h"
#include "js_glue_host.h"

#define MAX_TIMERS 16
typedef struct { BOOL used; JSGCRef func; int64_t at; } Timer;
typedef struct { void* host; Timer t[MAX_TIMERS]; int quit, code; } Js;
static Js* self(JSContext* ctx) { return JS_GetContextOpaque(ctx); }

static int64_t now_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}
static void lc_js_log(void* opaque, const void* buf, size_t n) { lcjs_out(((Js*)opaque)->host, buf, n); }
static int js_stop(JSContext* ctx, void* opaque) { Js* j = opaque; return j->quit || lcjs_stop(j->host); }

static JSValue js_print(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  Js* j = self(ctx);
  for (int i = 0; i < argc; i++) {
    if (i) lcjs_out(j->host, " ", 1);
    if (JS_IsString(ctx, argv[i])) {
      JSCStringBuf b;
      size_t n;
      const char* s = JS_ToCStringLen(ctx, &n, argv[i], &b);
      if (s) lcjs_out(j->host, s, n);
    } else JS_PrintValueF(ctx, argv[i], JS_DUMP_LONG);
  }
  lcjs_out(j->host, "\n", 1);
  return JS_UNDEFINED;
}
static JSValue js_gc(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) { JS_GC(ctx); return JS_UNDEFINED; }
static JSValue js_date_now(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) { return JS_NewInt64(ctx, now_ms()); }
static JSValue js_performance_now(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) { return JS_NewInt64(ctx, lcjs_millis()); }
JSValue js_date_constructor(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  double v;
  argc &= ~FRAME_CF_CTOR;
  if (argc == 0) v = now_ms();
  else if (argc != 1 || !JS_IsNumber(ctx, argv[0])) return JS_ThrowTypeError(ctx, "unsupported Date() parameter");
  else if (JS_ToNumber(ctx, &v, argv[0])) return JS_EXCEPTION;
  return JS_NewDate(ctx, v);
}

/* kind s: shell command, r: read, w: write, a: append. The answer is a string (s, r) */
static JSValue ask(JSContext* ctx, int kind, int argc, JSValue* argv, int* prc) {
  JSCStringBuf b1, b2;
  size_t na, nb = 0, nr;
  const char *p = JS_ToCStringLen(ctx, &na, argv[0], &b1), *q;
  char *a, *b = NULL, *r;
  int rc = 0;
  JSValue v;
  if (!p) return JS_EXCEPTION;
  if (!(a = malloc(na + 1))) return JS_ThrowOutOfMemory(ctx);   /* the next conversion may move p */
  memcpy(a, p, na);
  a[na] = 0;
  if (kind == 'w' || kind == 'a') {
    q = JS_ToCStringLen(ctx, &nb, argv[1], &b2);
    if (!q) { free(a); return JS_EXCEPTION; }
    b = (char*)q;
  }
  r = lcjs_ask(self(ctx)->host, kind, a, na, b, nb, &nr, &rc);
  if (rc < 0) v = JS_ThrowError(ctx, JS_CLASS_ERROR, "%s: %s", a, r ? r : "stopped");
  else v = kind == 's' || kind == 'r' || kind == 'l' ? JS_NewStringLen(ctx, r ? r : "", r ? nr : 0) : JS_UNDEFINED;
  free(a);
  free(r);
  if (prc) *prc = rc;
  return v;
}
static JSValue js_lc_ask(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv, int magic) { return ask(ctx, magic, argc, argv, NULL); }
static JSValue js_load(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  JSCStringBuf b;
  size_t n;
  const char* s;
  char* c;
  JSValue v = ask(ctx, 'r', argc, argv, NULL);
  if (JS_IsException(v)) return v;
  s = JS_ToCStringLen(ctx, &n, v, &b);
  if (!s || !(c = malloc(n + 1))) return JS_ThrowOutOfMemory(ctx);
  memcpy(c, s, n);
  c[n] = 0;
  v = JS_Eval(ctx, c, n, "load", 0);
  free(c);
  return v;
}
static JSValue js_lc_sleep(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  int ms;
  if (JS_ToInt32(ctx, &ms, argv[0])) return JS_EXCEPTION;
  lcjs_sleep(self(ctx)->host, ms);
  return JS_UNDEFINED;
}
static JSValue js_lc_exit(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  Js* j = self(ctx);
  int c = 0;
  if (!JS_IsUndefined(argv[0]) && JS_ToInt32(ctx, &c, argv[0])) return JS_EXCEPTION;
  j->quit = 1;
  j->code = c;
  return JS_ThrowInternalError(ctx, "exit");
}
static JSValue js_lc_gpio(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv, int op) {
  JSCStringBuf b;
  char pin[12], mode[4] = "";
  int v = 0;
  const char* s = JS_ToCString(ctx, argv[0], &b);
  if (!s) return JS_EXCEPTION;
  pstrcpy(pin, sizeof pin, s);
  if (op == 1) {
    if (JS_IsBool(argv[1])) v = argv[1] == JS_TRUE;
    else if (JS_ToInt32(ctx, &v, argv[1])) return JS_EXCEPTION;
  } else if (op == 2) {
    s = JS_ToCString(ctx, argv[1], &b);
    if (!s) return JS_EXCEPTION;
    pstrcpy(mode, sizeof mode, s);
  }
  v = lcjs_gpio(op, pin, mode, v);
  if (v == -1000) return JS_ThrowError(ctx, JS_CLASS_ERROR, "bad pin %s", pin);
  return op == 0 || op == 3 ? JS_NewInt32(ctx, v) : JS_UNDEFINED;
}
static JSValue js_setTimeout(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  Js* j = self(ctx);
  int ms;
  if (!JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "not a function");
  if (JS_ToInt32(ctx, &ms, argv[1])) return JS_EXCEPTION;
  for (int i = 0; i < MAX_TIMERS; i++) {
    Timer* t = &j->t[i];
    if (t->used) continue;
    *JS_AddGCRef(ctx, &t->func) = argv[0];
    t->at = lcjs_millis() + ms;
    t->used = TRUE;
    return JS_NewInt32(ctx, i);
  }
  return JS_ThrowInternalError(ctx, "too many timers");
}
static JSValue js_clearTimeout(JSContext* ctx, JSValue* this_val, int argc, JSValue* argv) {
  Js* j = self(ctx);
  int i;
  if (JS_ToInt32(ctx, &i, argv[0])) return JS_EXCEPTION;
  if (i >= 0 && i < MAX_TIMERS && j->t[i].used) { JS_DeleteGCRef(ctx, &j->t[i].func); j->t[i].used = FALSE; }
  return JS_UNDEFINED;
}

#include "lc_js_stdlib.h"

static int failed(JSContext* ctx, Js* j) {
  if (j->quit) return j->code;
  if (!lcjs_stop(j->host)) { JS_PrintValueF(ctx, JS_GetException(ctx), JS_DUMP_LONG); lcjs_out(j->host, "\n", 1); }
  return 1;
}
int lcjs_run(void* host, const char* code, size_t len, const char* name, void* mem, size_t size, int argc, const char** argv, int show) {
  Js* j = calloc(1, sizeof(Js));
  JSContext* ctx;
  JSGCRef a_ref;
  JSValue v, a;
  int rc = 0;
  if (!j) return 1;
  j->host = host;
  ctx = JS_NewContext(mem, size, &js_stdlib);
  JS_SetContextOpaque(ctx, j);
  JS_SetLogFunc(ctx, lc_js_log);
  JS_SetInterruptHandler(ctx, js_stop);
  JS_SetRandomSeed(ctx, lcjs_seed());
  a = JS_NewArray(ctx, argc);
  JS_PUSH_VALUE(ctx, a);
  for (int i = 0; i < argc; i++) { v = JS_NewString(ctx, argv[i]); JS_SetPropertyUint32(ctx, a_ref.val, i, v); }
  v = JS_GetGlobalObject(ctx);
  JS_SetPropertyStr(ctx, v, "args", a_ref.val);
  JS_POP_VALUE(ctx, a);
  v = JS_Eval(ctx, code, len, name, show ? JS_EVAL_RETVAL | JS_EVAL_REPL : 0);
  if (JS_IsException(v)) rc = failed(ctx, j);
  else {
    if (show && !JS_IsUndefined(v)) { JS_PrintValueF(ctx, v, JS_DUMP_LONG); lcjs_out(host, "\n", 1); }
    while (!rc && !js_stop(ctx, j)) {       /* timers */
      Timer* next = NULL;
      for (int i = 0; i < MAX_TIMERS; i++) if (j->t[i].used && (!next || j->t[i].at < next->at)) next = &j->t[i];
      if (!next) break;
      int64_t d = next->at - lcjs_millis();
      if (d > 0) { lcjs_sleep(host, d < 50 ? d : 50); continue; }
      if (JS_StackCheck(ctx, 2)) { rc = failed(ctx, j); break; }
      JS_PushArg(ctx, next->func.val);
      JS_PushArg(ctx, JS_NULL);
      JS_DeleteGCRef(ctx, &next->func);
      next->used = FALSE;
      if (JS_IsException(JS_Call(ctx, 0))) rc = failed(ctx, j);
    }
    if (j->quit) rc = j->code;
  }
  JS_FreeContext(ctx);
  free(j);
  return rc;
}
