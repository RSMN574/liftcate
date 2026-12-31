// lc_lpy.cpp : lpy - a small Python subset for liftcate.
//
// The source is compiled once into compact bytecode (no syntax tree is kept),
// then a stack VM runs it in time slices. That keeps RAM use low (the source
// text can be freed after compiling) and lets a Python program share the CPU
// with the shell, servers and other jobs.
//
// Supported: int/float/str/list/tuple/dict/set/None/bool, + - * / // % ** & | ^ ~ << >>,
// chained comparisons, and/or/not, in, x if c else y, f-strings, "%" and str.format,
// if/elif/else, while, for, loop else, break/continue, def (defaults, keyword args,
// *args, **kwargs), lambda, closures (captured by value), class (inheritance, super(),
// __init__/__str__/__eq__/__lt__/__len__/__getitem__/... , @staticmethod/@classmethod/
// @property), decorators, global, return, yield (collected eagerly into a list),
// try/except/else/finally, raise, assert, with, del, import/from (also your own
// modules: /lib/<name>.py or ./<name>.py), list/dict/set comprehensions, slices with step.
// async def / await with asyncio (run, sleep, create_task, gather, wait_for, Event, Queue): tasks are
// green threads that switch when they wait.
// Library: time math random os os.path sys gpio json re collections string base64 requests mqtt asyncio struct shelve.
// Not supported: generators that never end, async for / async with, big integers (ints are 32 bit).
#include "lc_lpy.h"
#include <vector>
#include <algorithm>
#include <math.h>
#include <time.h>
#include <LittleFS.h>
#include "lc_fs.h"
#include "lc_limits.h"
#include "lc_lua.h"
#include "lc_dev.h"
#include "lc_job.h"
#include "lc_mqtt.h"
#include "lc_link.h"
#include "lc_engine.h"
#include "lc_perm.h"
#include "lc_mem.h"
#include "lc_hw.h"
bool cpuSet(int mhz);  // lc_cmds.cpp

// ============================================================ values
enum VT : uint8_t { T_UNDEF, T_NONE, T_BOOL, T_INT, T_FLOAT, T_FUNC, T_BUILTIN, T_MODULE,
                    T_STR, T_LIST, T_DICT, T_RANGE, T_ITER, T_FILE, T_CLASS, T_INST, T_BOUND,
                    T_CLOS, T_WRAP, T_SUPER, T_ASYNC, T_SHELF, T_GEN };
static inline bool isObjT(uint8_t t) { return t >= T_STR; }

struct LObj { int16_t rc = 0; virtual ~LObj() {} };

struct Value {
  uint8_t t;
  union U { int32_t i; float f; LObj* o; } u;
  Value() : t(T_NONE) { u.o = nullptr; u.i = 0; }
  Value(const Value& v) : t(v.t), u(v.u) { if (isObjT(t)) u.o->rc++; }
  Value(Value&& v) noexcept : t(v.t), u(v.u) { v.t = T_NONE; }
  ~Value() { release(); }
  Value& operator=(const Value& v) {
    if (isObjT(v.t)) v.u.o->rc++;
    release();
    t = v.t; u = v.u;
    return *this;
  }
  Value& operator=(Value&& v) noexcept {
    if (this != &v) { release(); t = v.t; u = v.u; v.t = T_NONE; }
    return *this;
  }
  void release() { if (isObjT(t) && --u.o->rc <= 0) delete u.o; t = T_NONE; }
};

struct StrObj : LObj { String s; };
struct ListObj : LObj { std::vector<Value> v; bool tuple = false, set = false; };
// dflt: defaultdict factory. ix: hash index over k (positions + 1, 0 = empty slot) for
// dicts with 8+ keys, covering k[0..ixN); rebuilt when keys were removed.
#if LC_S3_16M
typedef uint32_t DictIx;   // PSRAM: dicts may grow far past 30000 keys
static const size_t DICT_HASHED = 1000000;
#else
typedef uint16_t DictIx;
static const size_t DICT_HASHED = 30000;
#endif
struct DictObj : LObj { std::vector<Value> k, v; Value dflt; std::vector<DictIx> ix; DictIx ixN = 0; };
struct RangeObj : LObj { int32_t a = 0, b = 0, s = 1; };
// kind: 0 plain, 1 enumerate, 2 zip, 3 map, 4 filter (lazy forms, made when an argument is an iterator)
struct IterObj : LObj { Value src, fn; int32_t i = 0; uint8_t kind = 0; std::vector<Value> its; };
struct FileObj : LObj { String path; char mode = 'r'; uint32_t pos = 0; };
// attributes of classes and instances, keyed by name id
struct AttrMap {
  std::vector<uint16_t> k;
  std::vector<Value> v;
  Value* find(uint16_t id) { for (size_t i = 0; i < k.size(); i++) if (k[i] == id) return &v[i]; return nullptr; }
  void set(uint16_t id, const Value& x) { Value* p = find(id); if (p) *p = x; else { k.push_back(id); v.push_back(x); } }
};
struct ClassObj : LObj { uint16_t name = 0; bool dc = false, props = false, en = false; Value base; AttrMap a; std::vector<uint16_t> fields, ann; };
// native: 0 user object, 1 http response, 2 regex match, 3 compiled regex
struct InstObj : LObj { Value cls; AttrMap a; uint8_t native = 0; std::vector<int16_t> nat; String ns; };
struct BoundObj : LObj { Value self, fn, cls; };
struct ClosObj : LObj { uint16_t idx = 0; std::vector<uint16_t> ln; std::vector<Value> lv; };
struct WrapObj : LObj { uint8_t kind = 0; Value fn, fset; };  // 1 staticmethod 2 classmethod 3 property 4 dataclass factory 5 prop.setter
struct SuperObj : LObj { Value self, cls; };

#define SSTR(v) (((StrObj*)(v).u.o)->s)
#define LST(v) ((ListObj*)(v).u.o)
#define DCT(v) ((DictObj*)(v).u.o)
#define CLS(v) ((ClassObj*)(v).u.o)
#define INST(v) ((InstObj*)(v).u.o)

static Value mkObj(uint8_t t, LObj* o) { Value v; v.t = t; v.u.o = o; o->rc = 1; return v; }
static inline bool isFunc(const Value& v) { return v.t == T_FUNC || v.t == T_CLOS; }
static Value mkInt(int32_t i) { Value v; v.t = T_INT; v.u.i = i; return v; }
static Value mkFloat(float f) { Value v; v.t = T_FLOAT; v.u.f = f; return v; }
static Value mkBool(bool b) { Value v; v.t = T_BOOL; v.u.i = b; return v; }
static Value mkTag(uint8_t t, int32_t i) { Value v; v.t = t; v.u.i = i; return v; }
static Value mkStr(const String& s) { StrObj* o = new StrObj(); o->s = s; return mkObj(T_STR, o); }
static ListObj* newList(Value& out, bool tuple = false) {
  ListObj* l = new ListObj(); l->tuple = tuple; out = mkObj(T_LIST, l); return l;
}
static DictObj* newDict(Value& out) { DictObj* d = new DictObj(); out = mkObj(T_DICT, d); return d; }

// ============================================================ name tables (in flash)
#if LC_WITH_LINK
#define LPY_LINK_FUNCS(X) \
  X(F_uopen, "uart.open") X(F_uwrite, "uart.write") X(F_uread, "uart.read") X(F_uany, "uart.any") X(F_uclose, "uart.close") \
  X(F_nowon, "espnow.on") X(F_nowsend, "espnow.send") X(F_nowrecv, "espnow.recv") X(F_nowpeer, "espnow.peer") \
  X(F_wsconn, "ws.connect") X(F_wssend, "ws.send") X(F_wsrecv, "ws.recv") X(F_wsclose, "ws.close") \
  X(F_wsbcast, "ws.broadcast") X(F_wsnext, "ws.next") X(F_wsclients, "ws.clients")
#define LPY_LINK_MODS(X) X(MD_uart, "uart") X(MD_espnow, "espnow") X(MD_ws, "ws")
#else
#define LPY_LINK_FUNCS(X)
#define LPY_LINK_MODS(X)
#endif
#if LC_WITH_USB
#define LPY_USB_FUNCS(X) X(F_usbtype, "usb.type") X(F_usbkey, "usb.key") X(F_usbmove, "usb.move") X(F_usbclick, "usb.click") \
  X(F_usbscroll, "usb.scroll") X(F_usbmedia, "usb.media") X(F_usbready, "usb.ready")
#define LPY_USB_MODS(X) X(MD_usb, "usb")
#else
#define LPY_USB_FUNCS(X)
#define LPY_USB_MODS(X)
#endif
#if LC_WITH_BUS
#define LPY_BUS_FUNCS(X) X(F_mbread, "modbus.read") X(F_mbwrite, "modbus.write") X(F_mbget, "modbus.get") X(F_mbset, "modbus.set") \
  X(F_coget, "coap.get") X(F_coput, "coap.put") X(F_copost, "coap.post") X(F_covar, "coap.var") \
  X(F_canopen, "can.open") X(F_cansend, "can.send") X(F_canrecv, "can.recv") X(F_canclose, "can.close")
#define LPY_BUS_MODS(X) X(MD_modbus, "modbus") X(MD_coap, "coap") X(MD_can, "can")
#else
#define LPY_BUS_FUNCS(X)
#define LPY_BUS_MODS(X)
#endif
#if LC_WITH_BLE
#define LPY_BLE_FUNCS(X) X(F_blserve, "ble.serve") X(F_blsend, "ble.send") X(F_blrecv, "ble.recv") X(F_blset, "ble.set") X(F_blget, "ble.get")
#define LPY_BLE_MODS(X) X(MD_ble, "ble")
#else
#define LPY_BLE_FUNCS(X)
#define LPY_BLE_MODS(X)
#endif
#if LC_WITH_AUDIO
#define LPY_AUD_FUNCS(X) X(F_autone, "audio.tone") X(F_auplay, "audio.play") X(F_ausay, "audio.say") X(F_aubusy, "audio.busy") \
  X(F_austop, "audio.stop") X(F_auvol, "audio.volume")
#define LPY_AUD_MODS(X) X(MD_audio, "audio")
#else
#define LPY_AUD_FUNCS(X)
#define LPY_AUD_MODS(X)
#endif
#if LC_WITH_ENGINES
#define LPY_ENG_FUNCS(X) X(F_sqopen, "_sql.open") X(F_sqrun, "_sql.run") X(F_sqclose, "_sql.close")
#define LPY_ENG_MODS(X) X(MD__sql, "_sql")
#else
#define LPY_ENG_FUNCS(X)
#define LPY_ENG_MODS(X)
#endif
#define LPY_FUNCS(X) LPY_LINK_FUNCS(X) LPY_ENG_FUNCS(X) LPY_USB_FUNCS(X) LPY_BUS_FUNCS(X) LPY_BLE_FUNCS(X) LPY_AUD_FUNCS(X) \
  X(F_print, "print") X(F_len, "len") X(F_str, "str") X(F_int, "int") X(F_float, "float") \
  X(F_bool, "bool") X(F_range, "range") X(F_abs, "abs") X(F_min, "min") X(F_max, "max") \
  X(F_sum, "sum") X(F_input, "input") X(F_type, "type") X(F_list, "list") X(F_tuple, "tuple") \
  X(F_dict, "dict") X(F_ord, "ord") X(F_chr, "chr") X(F_round, "round") X(F_sorted, "sorted") \
  X(F_reversed, "reversed") X(F_enumerate, "enumerate") X(F_zip, "zip") X(F_repr, "repr") \
  X(F_hex, "hex") X(F_oct, "oct") X(F_bin, "bin") X(F_any, "any") X(F_all, "all") X(F_divmod, "divmod") \
  X(F_pow, "pow") X(F_open, "open") X(F_exit, "exit") X(F_sleep, "sleep") X(F_sleep_ms, "sleep_ms") \
  X(F_ticks_ms, "ticks_ms") \
  X(F_tsleep, "time.sleep") X(F_tsleep_ms, "time.sleep_ms") X(F_ttime, "time.time") \
  X(F_tticks, "time.ticks_ms") X(F_tdiff, "time.ticks_diff") X(F_tmono, "time.monotonic") \
  X(F_tlocal, "time.localtime") \
  X(F_sqrt, "math.sqrt") X(F_sin, "math.sin") X(F_cos, "math.cos") X(F_tan, "math.tan") \
  X(F_atan2, "math.atan2") X(F_floor, "math.floor") X(F_ceil, "math.ceil") X(F_log, "math.log") \
  X(F_exp, "math.exp") X(F_fabs, "math.fabs") X(F_mpow, "math.pow") \
  X(F_randint, "random.randint") X(F_random, "random.random") X(F_choice, "random.choice") \
  X(F_uniform, "random.uniform") \
  X(F_system, "os.system") X(F_popen, "os.popen") X(F_listdir, "os.listdir") X(F_getenv, "os.getenv") \
  X(F_remove, "os.remove") X(F_mkdir, "os.mkdir") X(F_getcwd, "os.getcwd") X(F_rename, "os.rename") \
  X(F_exists, "os.exists") X(F_sexit, "sys.exit") \
  X(F_gmode, "gpio.mode") X(F_gwrite, "gpio.write") X(F_gread, "gpio.read") X(F_gadc, "gpio.adc") \
  X(F_gpwm, "gpio.pwm") X(F_gled, "gpio.led") X(F_gtoggle, "gpio.toggle") X(F_gtone, "gpio.tone") \
  X(F_gservo, "gpio.servo") X(F_gpin, "gpio.pin") X(F_gi2cscan, "gpio.i2c_scan") X(F_gi2cread, "gpio.i2c_read") \
  X(F_gi2cwrite, "gpio.i2c_write") X(F_gedge, "gpio.edge") X(F_gcount, "gpio.count") X(F_gpulse, "gpio.pulse_in") \
  X(F_gshout, "gpio.shift_out") X(F_gshin, "gpio.shift_in") X(F_gdht, "gpio.dht") X(F_gds, "gpio.ds18b20") \
  X(F_gneo, "gpio.neopixel") X(F_gspi, "gpio.spi") X(F_grtc, "gpio.rtc_mem") X(F_gfread, "gpio.flash_read") \
  X(F_gsleep, "gpio.deepsleep") X(F_gisout, "gpio.is_output") \
  X(F_gmem8, "gpio.mem8") X(F_gmem16, "gpio.mem16") X(F_gmem32, "gpio.mem32") X(F_gfreq, "gpio.freq") \
  X(F_greset, "gpio.reset") X(F_guid, "gpio.unique_id") X(F_gticks, "gpio.ticks_cpu") X(F_gflashid, "gpio.flash_id") \
  X(F_isinstance, "isinstance") X(F_hasattr, "hasattr") X(F_getattr, "getattr") X(F_setattr, "setattr") \
  X(F_callable, "callable") X(F_map, "map") X(F_filter, "filter") X(F_set, "set") X(F_frozenset, "frozenset") \
  X(F_iter, "iter") X(F_next, "next") X(F_id, "id") X(F_format, "format") X(F_staticmethod, "staticmethod") \
  X(F_classmethod, "classmethod") X(F_property, "property") X(F_super, "super") X(F_hash, "hash") \
  X(F_object, "object") X(F_exception, "Exception") X(F_delattr, "delattr") \
  X(F_asin, "math.asin") X(F_acos, "math.acos") X(F_atan, "math.atan") X(F_log10, "math.log10") \
  X(F_log2, "math.log2") X(F_hypot, "math.hypot") X(F_degrees, "math.degrees") X(F_radians, "math.radians") \
  X(F_isnan, "math.isnan") X(F_isinf, "math.isinf") X(F_trunc, "math.trunc") X(F_gcd, "math.gcd") \
  X(F_factorial, "math.factorial") X(F_isclose, "math.isclose") X(F_fmod, "math.fmod") \
  X(F_shuffle, "random.shuffle") X(F_seed, "random.seed") X(F_randrange, "random.randrange") \
  X(F_sample, "random.sample") X(F_getrandbits, "random.getrandbits") \
  X(F_strftime, "time.strftime") X(F_mktime, "time.mktime") \
  X(F_pjoin, "os.path.join") X(F_pexists, "os.path.exists") X(F_pisdir, "os.path.isdir") \
  X(F_pisfile, "os.path.isfile") X(F_pbasename, "os.path.basename") X(F_pdirname, "os.path.dirname") \
  X(F_psplit, "os.path.split") X(F_psplitext, "os.path.splitext") X(F_pgetsize, "os.path.getsize") \
  X(F_rmdir, "os.rmdir") X(F_stat, "os.stat") X(F_uname, "os.uname") X(F_chdir, "os.chdir") \
  X(F_jdumps, "json.dumps") X(F_jloads, "json.loads") X(F_jdump, "json.dump") X(F_jload, "json.load") \
  X(F_rmatch, "re.match") X(F_rsearch, "re.search") X(F_rfullmatch, "re.fullmatch") X(F_rfindall, "re.findall") \
  X(F_rsub, "re.sub") X(F_rsplit, "re.split") X(F_rcompile, "re.compile") X(F_rescape, "re.escape") \
  X(F_defaultdict, "collections.defaultdict") X(F_counter, "collections.Counter") \
  X(F_odict, "collections.OrderedDict") X(F_deque, "collections.deque") X(F_namedtuple, "collections.namedtuple") \
  X(F_b64enc, "base64.b64encode") X(F_b64dec, "base64.b64decode") \
  X(F_rqget, "requests.get") X(F_rqpost, "requests.post") X(F_rqput, "requests.put") X(F_rqdelete, "requests.delete") \
  X(F_freemem, "gc.mem_free") X(F_gccollect, "gc.collect") \
  X(F_mqconnect, "mqtt.connect") X(F_mqpub, "mqtt.publish") X(F_mqsub, "mqtt.subscribe") \
  X(F_mqcheck, "mqtt.check") X(F_mqclose, "mqtt.disconnect") \
  X(F_arun, "asyncio.run") X(F_asleep, "asyncio.sleep") X(F_asleepms, "asyncio.sleep_ms") \
  X(F_atask, "asyncio.create_task") X(F_agather, "asyncio.gather") X(F_aevent, "asyncio.Event") \
  X(F_aqueue, "asyncio.Queue") X(F_awaitfor, "asyncio.wait_for") X(F_acurrent, "asyncio.current_task") \
  X(F_spack, "struct.pack") X(F_sunpack, "struct.unpack") X(F_sunpackf, "struct.unpack_from") \
  X(F_scalc, "struct.calcsize") X(F_choices, "random.choices") X(F_gauss, "random.gauss") \
  X(F_hexlify, "base64.hexlify") X(F_unhexlify, "base64.unhexlify") X(F_shopen, "shelve.open") \
  X(F_bs, "_b.s") X(F_bp, "_b.p") X(F_bnl, "_b.nl") X(F_btab, "_b.tab") X(F_bspc, "_b.spc") X(F_bzone, "_b.zone") \
  X(F_bval, "_b.val") X(F_basc, "_b.asc") X(F_bleft, "_b.left") X(F_bright, "_b.right") X(F_bmid, "_b.mid") \
  X(F_binstr, "_b.instr") X(F_bstrs, "_b.strs") X(F_bsgn, "_b.sgn") X(F_brnd, "_b.rnd") X(F_btimer, "_b.timer") \
  X(F_btm, "_b.tm") X(F_bidiv, "_b.idiv") X(F_bmod, "_b.mod") X(F_bpw, "_b.pw") X(F_bsplit, "_b.split") \
  X(F_brd, "_b.rd") X(F_brestore, "_b.restore") X(F_bpop, "_b.pop") X(F_bix, "_b.ix") X(F_bbye, "_b.bye") X(F_bchr, "_b.chr") X(F_bseed, "_b.seed") X(F_bcls, "_b.cls") \
  X(F_shx, "_sh.x") X(F_shc, "_sh.c") X(F_shw, "_sh.w") X(F_shv, "_sh.v") X(F_shend, "_sh.end") X(F_sha, "_sh.a") X(F_sht, "_sh.t") X(F_shy, "_sh.y") \
  X(F_dataclass, "dataclasses.dataclass") X(F_dcfield, "dataclasses.field") X(F_asdict, "dataclasses.asdict") X(F_fromkeys, "_d.fromkeys") \
  X(F_dinit, "display.init") X(F_dclear, "display.clear") X(F_dfill, "display.fill") X(F_dpixel, "display.pixel") \
  X(F_dline, "display.line") X(F_drect, "display.rect") X(F_dtext, "display.text") X(F_dshow, "display.show") \
  X(F_dprint, "display.print") X(F_dwidth, "display.width") X(F_dheight, "display.height") X(F_drgb, "display.rgb") \
  X(F_dpower, "display.power") \
  X(F_girrecv, "gpio.ir_recv") X(F_girsend, "gpio.ir_send") X(F_gstinit, "gpio.stepper_init") X(F_gstmove, "gpio.stepper_move") \
  X(F_gstleft, "gpio.stepper_left") X(F_gststop, "gpio.stepper_stop") X(F_genc, "gpio.encoder") X(F_gencreset, "gpio.encoder_reset") \
  X(F_gtouch, "gpio.touch") \
  X(F_owrite, "sys.stdout.write") X(F_oflush, "sys.stdout.flush") X(F_ewrite, "sys.stderr.write") X(F_eflush, "sys.stderr.flush")

#define LPY_CONSTS(X) \
  X(C_pi, "math.pi") X(C_e, "math.e") X(C_argv, "sys.argv") X(C_platform, "sys.platform") \
  X(C_osname, "os.name") X(C_out, "gpio.OUT") X(C_in, "gpio.IN") X(C_pullup, "gpio.PULLUP") \
  X(C_high, "gpio.HIGH") X(C_low, "gpio.LOW") X(C_led, "gpio.LED") \
  X(C_inf, "math.inf") X(C_nan, "math.nan") X(C_tau, "math.tau") X(C_version, "sys.version") \
  X(C_maxsize, "sys.maxsize") X(C_impl, "sys.implementation") X(C_sep, "os.sep") X(C_psep, "os.path.sep") \
  X(C_reI, "re.I") X(C_reIC, "re.IGNORECASE") X(C_reM, "re.M") X(C_reMULTI, "re.MULTILINE") \
  X(C_letters, "string.ascii_letters") X(C_lower, "string.ascii_lowercase") \
  X(C_upper, "string.ascii_uppercase") X(C_digits, "string.digits") X(C_hexdigits, "string.hexdigits") \
  X(C_punct, "string.punctuation") X(C_ws, "string.whitespace") X(C_printable, "string.printable") \
  X(C_versioninfo, "sys.version_info") X(C_environ, "os.environ")

#define LPY_MODULES(X) LPY_LINK_MODS(X) LPY_USB_MODS(X) LPY_BUS_MODS(X) LPY_BLE_MODS(X) LPY_AUD_MODS(X) LPY_ENG_MODS(X) X(MD_time, "time") X(MD_math, "math") X(MD_random, "random") \
  X(MD_os, "os") X(MD_sys, "sys") X(MD_gpio, "gpio") X(MD_path, "os.path") X(MD_json, "json") \
  X(MD_re, "re") X(MD_coll, "collections") X(MD_string, "string") X(MD_b64, "base64") \
  X(MD_requests, "requests") X(MD_gc, "gc") X(MD_mqtt, "mqtt") \
  X(MD_asyncio, "asyncio") X(MD_struct, "struct") X(MD_shelve, "shelve") X(MD_bas, "_b") X(MD_sh, "_sh") \
  X(MD_display, "display") X(MD_dc, "dataclasses") X(MD_typing, "typing") X(MD_stdout, "sys.stdout") X(MD_stderr, "sys.stderr")

#define LPY_METHODS(X) \
  X(M_append, "append") X(M_pop, "pop") X(M_insert, "insert") X(M_remove, "remove") \
  X(M_index, "index") X(M_count, "count") X(M_sort, "sort") X(M_reverse, "reverse") \
  X(M_extend, "extend") X(M_clear, "clear") X(M_copy, "copy") X(M_keys, "keys") \
  X(M_values, "values") X(M_items, "items") X(M_get, "get") X(M_update, "update") \
  X(M_upper, "upper") X(M_lower, "lower") X(M_casefold, "casefold") X(M_strip, "strip") X(M_lstrip, "lstrip") \
  X(M_rstrip, "rstrip") X(M_split, "split") X(M_join, "join") X(M_replace, "replace") \
  X(M_startswith, "startswith") X(M_endswith, "endswith") X(M_find, "find") X(M_format, "format") \
  X(M_isdigit, "isdigit") X(M_isalpha, "isalpha") X(M_read, "read") X(M_write, "write") \
  X(M_readlines, "readlines") X(M_close, "close") X(M_splitlines, "splitlines") \
  X(M_isupper, "isupper") X(M_islower, "islower") X(M_isspace, "isspace") X(M_isalnum, "isalnum") \
  X(M_title, "title") X(M_capitalize, "capitalize") X(M_center, "center") X(M_ljust, "ljust") \
  X(M_rjust, "rjust") X(M_zfill, "zfill") X(M_partition, "partition") X(M_rpartition, "rpartition") \
  X(M_rfind, "rfind") X(M_rsplit, "rsplit") X(M_swapcase, "swapcase") X(M_encode, "encode") \
  X(M_decode, "decode") X(M_isnumeric, "isnumeric") X(M_isdecimal, "isdecimal") X(M_rindex, "rindex") \
  X(M_setdefault, "setdefault") X(M_popitem, "popitem") X(M_most_common, "most_common") \
  X(M_appendleft, "appendleft") X(M_popleft, "popleft") X(M_add, "add") X(M_discard, "discard") \
  X(M_union, "union") X(M_intersection, "intersection") X(M_difference, "difference") \
  X(M_issubset, "issubset") X(M_issuperset, "issuperset") X(M_isdisjoint, "isdisjoint") \
  X(M_symdiff, "symmetric_difference") X(M_readline, "readline") X(M_json, "json") \
  X(M_group, "group") X(M_groups, "groups") X(M_start, "start") X(M_end, "end") X(M_span, "span") \
  X(M_groupdict, "groupdict") X(M_match, "match") X(M_search, "search") X(M_fullmatch, "fullmatch") \
  X(M_findall, "findall") X(M_sub, "sub") X(M_flush, "flush") X(M_writelines, "writelines") \
  X(M_fromkeys, "fromkeys") X(M_elements, "elements") X(M_extendleft, "extendleft") X(M_rotate, "rotate") \
  X(M_asdict, "_asdict") X(M_set, "set") X(M_isset, "is_set") X(M_wait, "wait") X(M_put, "put") \
  X(M_putnw, "put_nowait") X(M_getnw, "get_nowait") X(M_qsize, "qsize") X(M_empty, "empty") X(M_done, "done") \
  X(M_result, "result") X(M_cancel, "cancel") X(M_cancelled, "cancelled") X(M_sync, "sync")

#define X_ENUM(id, s) id,
#define X_STR(id, s) s "|"
enum FuncId { LPY_FUNCS(X_ENUM) F_COUNT };
enum ConstId { LPY_CONSTS(X_ENUM) C_COUNT };
enum ModId { LPY_MODULES(X_ENUM) MD_COUNT };
enum MethId { LPY_METHODS(X_ENUM) M_COUNT };
static const char T_FUNCS[] PROGMEM = LPY_FUNCS(X_STR);
static const char T_CONSTS[] PROGMEM = LPY_CONSTS(X_STR);
static const char T_MODS[] PROGMEM = LPY_MODULES(X_STR);
static const char T_METHS[] PROGMEM = LPY_METHODS(X_STR);

static int tblFind(PGM_P tbl, const char* name) {
  size_t n = strlen(name);
  int idx = 0;
  PGM_P p = tbl;
  for (;;) {
    if (!pgm_read_byte(p)) return -1;
    size_t i = 0;
    while (i < n && (char)pgm_read_byte(p + i) == name[i]) i++;
    char e = pgm_read_byte(p + i);
    if (i == n && e == '|') return idx;
    char c;
    while ((c = pgm_read_byte(p)) && c != '|') p++;
    if (!c) return -1;
    p++;
    idx++;
  }
}

static String tblName(PGM_P tbl, int idx) {
  PGM_P p = tbl;
  while (idx > 0) {
    char c;
    while ((c = pgm_read_byte(p)) && c != '|') p++;
    if (!c) return String();
    p++;
    idx--;
  }
  String s;
  char c;
  while ((c = pgm_read_byte(p)) && c != '|') { s += c; p++; }
  return s;
}

// ============================================================ VM state
enum Op : uint8_t {
  O_END, O_LINE, O_CONST, O_LOAD, O_STOREL, O_STOREG, O_POP, O_DUP2, O_BIN, O_NOT, O_NEG, O_INV,
  O_INDEX, O_STOREIDX, O_DELIDX, O_SLICE, O_LIST, O_DICT, O_LISTAPPEND, O_JMP, O_JF, O_JFK, O_JTK,
  O_ITER, O_FORITER, O_UNPACK, O_CALL, O_CALLM, O_ATTR, O_RET, O_MAKEFUNC, O_SETUPEXC, O_POPEXC,
  O_EXCMATCH, O_RAISE, O_RERAISE, O_TOSTR, O_FMT,
  O_DUP, O_SWAP, O_ROTUP3, O_ROTDN3, O_STOREATTR, O_MAKECLOS, O_MAKECLASS, O_CLSSET, O_LISTEXT,
  O_DICTSET, O_DICTUPD, O_CALLX, O_CALLXM, O_DICTADD, O_SETADD, O_YIELD, O_IMPORT, O_DELATTR, O_STORENL,
  O_AWAIT, O_TASKEND, O_ASCHED, O_SETUPFIN, O_ENDFIN, O_LEAVE, O_EXCARGS, O_WITHEND, O_REPR, O_CLSANN, O_RAISEX, O_CLSLOAD, O_CLSEND, O_MATCHSEQ, O_MATCHMAP, O_MATCHCLS, O_MATCHPOS, O_USERMOD
};
enum BinOp : uint8_t {
  A_ADD, A_SUB, A_MUL, A_DIV, A_FDIV, A_MOD, A_POW, A_LSH, A_RSH, A_AND, A_OR, A_XOR,
  A_EQ, A_NE, A_LT, A_LE, A_GT, A_GE, A_IN, A_NOTIN
};

static const uint16_t NO_NAME = 0xFFFF;
// longest list that range(), list() and generators build: a guard against filling the heap by mistake
static inline size_t lpyMaxItems() { return lcHasPsram() ? 100000 : 2000; }
#ifdef ESP8266
#define LPY_DEPTH 64   // nested calls (frames live on the heap, not the C stack)
#else
#define LPY_DEPTH 160
#endif
struct FuncInfo {
  uint16_t name = 0;
  uint32_t addr = 0;
  std::vector<uint16_t> params;
  std::vector<int16_t> defs;  // constant index of default value, -1 = required
  uint16_t varargs = NO_NAME, varkw = NO_NAME;
  bool gen = false;           // contains yield: returns the list of yielded values
  bool coro = false;          // async def: calling it makes a coroutine object
};
struct Frame {
  uint32_t ret = 0;
  uint16_t base = 0;
  std::vector<uint16_t> ln;   // local names
  std::vector<Value> lv;      // local values
  Value env;                  // closure: captured variables
  Value initSelf;             // __init__: the call returns this object
  Value defcls;               // class the running method was found on (for super())
  Value gen;                  // generator: collected values
};
struct Handler { uint32_t pc; uint16_t frames; uint16_t sp; uint8_t fin; };
// a finally block entered by return/break/continue: what to do when it ends
struct Pend { uint8_t ret; uint8_t n; uint32_t pc; Value v; };
// a generator: its frame, stack and try blocks while it is paused at a yield
struct GenObj : LObj {
  Frame fr;
  std::vector<Value> stk, from;  // from: rest of a `yield from`
  std::vector<Handler> hs;
  uint32_t pc = 0;
  uint16_t fi = 0;
  uint8_t state = 0;  // 0 paused, 1 running, 2 finished
};

// asyncio: coroutines, tasks and the things a task can wait for. A task is a green thread: when it
// waits, its frames/stack/handlers are moved out of the VM and another task's are moved in.
enum AKind : uint8_t { AK_CORO, AK_SLEEP, AK_TASK, AK_GATHER, AK_EVENT, AK_QUEUE, AK_QGET, AK_WAITFOR, AK_EVWAIT, AK_DONE };
struct AsyncObj : LObj {
  uint8_t kind = 0;
  bool done = false, blocked = false, started = false, root = false, cancelled = false, flag = false, hasDl = false;
  Value fn, defcls, a1, result;   // coro: fn (+ class for super); task: what to run (a1); waiters: what (a1)
  std::vector<Value> items;       // coro: arguments; gather: tasks; queue: items
  std::vector<uint16_t> kwIds;    // coro: names of the keyword arguments (their values end items)
  uint32_t deadline = 0, ms = 0;
  String etype, emsg;             // a task that failed
  std::vector<Frame> frames;      // saved context of a waiting task
  std::vector<Value> stack;
  std::vector<Handler> handlers;
  uint32_t pc = 0;
};
#define AS(v) ((AsyncObj*)(v).u.o)

// shelve: a dict that lives in a file on flash. Only a 32-bit hash and a file offset per key stay in
// RAM, so a program can keep far more data than fits in memory (the ESP8266 has no MMU, so this is
// the honest replacement for swap). The file is a log of records: 'S' key value / 'D' key, values
// as JSON; it is compacted when more than half of it is old records.
struct ShelfObj : LObj {
  String path;
  bool ro = false, closed = false;
  std::vector<uint32_t> h, off;  // index: key hash -> record offset
  uint32_t size = 0, waste = 0;
};
#define SH(v) ((ShelfObj*)(v).u.o)
struct LpyVM;
static bool shelfGet(LpyVM& vm, ShelfObj* sh, const Value& key, Value& r);
static void shelfSet(LpyVM& vm, ShelfObj* sh, const Value& key, const Value* v);
static void shelfKeys(LpyVM& vm, ShelfObj* sh, std::vector<Value>& keys, std::vector<Value>* vals);

class MqttClient;
struct LpyVM {
#if LC_WITH_ENGINES
  std::vector<int> sql;        // open databases (/lib/sqlite3.py)
#endif
#if LC_WITH_LINK
  WsConn* ws = nullptr;        // ws.connect() of this program
#endif
  MqttClient* mqtt = nullptr;  // mqtt.connect() of this program, closed when it ends
  std::vector<uint8_t> code;
  std::vector<Value> consts;
  std::vector<String> names;
  std::vector<int8_t> mcache;
  std::vector<uint32_t> acache;  // module attribute per name: (module+1) << 17 | kind << 15 | index
  std::vector<FuncInfo> funcs;
  std::vector<Value> globals;
  std::vector<Value> stack;
  std::vector<Frame> frames;
  std::vector<Handler> handlers;
  std::vector<Pend> pend;
  Value eobj;                   // the exception object being raised (raise X(...))
  std::vector<Value> clsStack;   // classes whose body is running
  std::vector<std::pair<uint16_t, Value>> modSelf;  // datetime.datetime: a module's member named like the module
  Value excCls;                 // class of Exception(...) objects
  uint32_t pc = 0;
  uint16_t line = 0;
  bool signal = false;          // one of the flags below is set
  bool err = false, exitReq = false, yieldReq = false, inputPending = false, waiting = false;
  uint32_t sleepMs = 0;
  int exitCode = 0;
  String etype, emsg;
  ShellCtx* ctx = nullptr;
  Print* out = nullptr;
  String* args = nullptr;
  int nargs = 0;
  bool sync = false;
  uint8_t nest = 0;             // nested runs (user code called from C++, e.g. sorted(key=...))
  std::vector<Value> tasks;     // asyncio tasks (the first one that waits is the main program)
  Value curTask;                // task whose context is loaded (None: none, or idle)
  uint32_t awaitPc = 0, taskEndPc = 0, schedPc = 0;  // stubs after the program code
  bool awaitNow = false, coroStart = false;
  // BASIC programs compiled to this VM (lc_basic.cpp): source line -> BASIC line number, print column, DATA pointer
  std::vector<uint16_t> bmap;
  uint8_t bcol = 0;
  bool lua = false;          // a Lua program: bmap maps lines, errors read "lua: line N: ..."
  uint32_t bdp = 0;
  bool bquit = false;
};
static LpyVM* gVM = nullptr;    // the running VM, for __str__ etc. called from helpers
static String gLpyDir;          // directory of the program, for importing user modules

static void lfail(LpyVM& vm, const __FlashStringHelper* type, const String& msg) {
  if (vm.err) return;
  vm.err = true;
  vm.signal = true;
  vm.eobj = Value();
  vm.etype = type;
  vm.emsg = msg;
}
static void lfail(LpyVM& vm, const char* type, const String& msg) {
  if (vm.err) return;
  vm.err = true;
  vm.signal = true;
  vm.eobj = Value();
  vm.etype = type;
  vm.emsg = msg;
}
#define TYPEERR(m) lfail(vm, F("TypeError"), m)
#define VALERR(m) lfail(vm, F("ValueError"), m)

// ============================================================ helpers
static uint16_t rtName(LpyVM& vm, const String& s);
static bool excClass(LpyVM& vm, uint16_t id, Value& g);
static bool excRoot(const Value& cls);
static String toStr(const Value& v);
static bool enumMembers(const Value& cv, std::vector<Value>& out);
static Value excNew(LpyVM& vm, const Value& cls, std::vector<Value>&& args);
static bool findAttr(LpyVM& vm, const Value& cls, uint16_t id, Value& r, Value* where = nullptr);
static bool callValue(LpyVM& vm, const Value& f, Value* a, int n, Value& r);
struct GenObj;
static bool genNext(LpyVM& vm, GenObj* g, Value& out);
static bool dunder(LpyVM& vm, const Value& o, const char* name, Value* a, int n, Value& r);
static int nameFind(LpyVM& vm, const char* s);
static int moduleByName(const char* nm);
static bool getAttr(LpyVM& vm, const Value& o, uint16_t nm, Value& r);
struct KwArgs;
static void callMethod(LpyVM& vm, Value& o, uint16_t nm, Value* a, int n, const KwArgs& kw, Value& r);

static const __FlashStringHelper* typeName(const Value& v) {
  switch (v.t) {
    case T_INST: return F("object");
    case T_CLASS: return F("type");
    case T_BOUND: return F("method");
    case T_CLOS: return F("function");
    case T_SUPER: return F("super");
    case T_WRAP: return F("descriptor");
    case T_NONE: return F("NoneType");
    case T_BOOL: return F("bool");
    case T_INT: return F("int");
    case T_FLOAT: return F("float");
    case T_STR: return F("str");
    case T_LIST: return LST(v)->set ? F("set") : LST(v)->tuple ? F("tuple") : F("list");
    case T_DICT: return F("dict");
    case T_RANGE: return F("range");
    case T_FUNC: return F("function");
    case T_BUILTIN: return F("builtin_function");
    case T_MODULE: return F("module");
    case T_FILE: return F("file");
    case T_ITER: return F("iterator");
    case T_SHELF: return F("Shelf");
    case T_GEN: return F("generator");
    case T_ASYNC: {
      uint8_t k = AS(v)->kind;
      return k == AK_CORO ? F("coroutine") : k == AK_TASK ? F("Task") : k == AK_EVENT ? F("Event") : k == AK_QUEUE ? F("Queue") : F("awaitable");
    }
  }
  return F("undefined");
}
static inline bool isNum(const Value& v) { return v.t == T_INT || v.t == T_FLOAT || v.t == T_BOOL; }
static inline bool isIntish(const Value& v) { return v.t == T_INT || v.t == T_BOOL; }
static inline float asF(const Value& v) { return v.t == T_FLOAT ? v.u.f : (float)v.u.i; }
static inline int32_t asI(const Value& v) { return v.t == T_FLOAT ? (int32_t)v.u.f : v.u.i; }

static bool truthy(const Value& v) {
  switch (v.t) {
    case T_NONE: case T_UNDEF: return false;
    case T_BOOL: case T_INT: return v.u.i != 0;
    case T_FLOAT: return v.u.f != 0;
    case T_STR: return SSTR(v).length() > 0;
    case T_LIST: return !LST(v)->v.empty();
    case T_DICT: return !DCT(v)->k.empty();
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      return r->s > 0 ? r->a < r->b : r->a > r->b;
    }
    case T_INST:
      if (gVM && !gVM->err) {
        Value r;
        if (dunder(*gVM, v, "__bool__", nullptr, 0, r) || dunder(*gVM, v, "__len__", nullptr, 0, r))
          return !gVM->err && truthy(r);
      }
      return true;
  }
  return true;
}

// UTF-8 aware string length / offsets, so len("你好") == 2
static int u8len(const String& s) {
  int n = 0;
  for (unsigned i = 0; i < s.length(); i++) if ((s[i] & 0xC0) != 0x80) n++;
  return n;
}
static int u8off(const String& s, int idx) {
  int n = 0;
  for (unsigned i = 0; i < s.length(); i++) {
    if ((s[i] & 0xC0) != 0x80) {
      if (n == idx) return i;
      n++;
    }
  }
  return s.length();
}

static String fmtFloat(float f) {
  if (isnan(f)) return F("nan");
  if (isinf(f)) return f < 0 ? F("-inf") : F("inf");
  float a = fabsf(f);
  if (a != 0 && (a >= 1e15f || a < 1e-4f)) {
    int e = (int)floorf(log10f(a));
    float m = f / powf(10, e);
    if (fabsf(m) >= 9.9999995f) { m /= 10; e++; }
    String s = String(m, 6);
    while (s.endsWith("0")) s.remove(s.length() - 1);
    if (s.endsWith(".")) s.remove(s.length() - 1);
    char buf[8];
    snprintf(buf, sizeof(buf), "e%c%02d", e < 0 ? '-' : '+', abs(e));
    return s + buf;
  }
  if (f == floorf(f) && a < 1e7f) return String((long)f) + F(".0");
  String s;
  for (int d = 1; d <= 8; d++) {
    s = String(f, d);
    if (strtof(s.c_str(), nullptr) == f) break;
  }
  while (s.endsWith("0") && s.indexOf('.') >= 0 && !s.endsWith(".0")) s.remove(s.length() - 1);
  return s;
}

static void reprTo(String& o, const Value& v, bool q);

static String quoteStr(const String& s) {
  char qc = (s.indexOf('\'') >= 0 && s.indexOf('"') < 0) ? '"' : '\'';
  String o;
  o.reserve(s.length() + 2);
  o += qc;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\n') o += F("\\n");
    else if (c == '\t') o += F("\\t");
    else if (c == '\r') o += F("\\r");
    else if (c == '\\') o += F("\\\\");
    else if (c == qc) { o += '\\'; o += c; }
    else o += c;
  }
  o += qc;
  return o;
}

static void reprTo(String& o, const Value& v, bool q) {
  switch (v.t) {
    case T_NONE: o += F("None"); return;
    case T_BOOL: o += v.u.i ? F("True") : F("False"); return;
    case T_INT: o += String(v.u.i); return;
    case T_FLOAT: o += fmtFloat(v.u.f); return;
    case T_STR: if (q) o += quoteStr(SSTR(v)); else o += SSTR(v); return;
    case T_LIST: {
      ListObj* l = LST(v);
      if (l->set && l->v.empty()) { o += F("set()"); return; }
      o += l->set ? '{' : l->tuple ? '(' : '[';
      for (size_t i = 0; i < l->v.size(); i++) {
        if (i) o += F(", ");
        if (l->v[i].t == T_LIST && l->v[i].u.o == v.u.o) o += F("[...]");
        else reprTo(o, l->v[i], true);
      }
      if (l->tuple && l->v.size() == 1) o += ',';
      o += l->set ? '}' : l->tuple ? ')' : ']';
      return;
    }
    case T_INST: {
      InstObj* in = INST(v);
      if (in->native == 2) {
        o += F("<re.Match object; span=(");
        o += String(in->nat[0]) + F(", ") + String(in->nat[1]) + F("), match=");
        o += quoteStr(in->ns.substring(in->nat[0], in->nat[1]));
        o += '>';
        return;
      }
      if (in->native == 1) { o += F("<Response ["); Value* c = in->a.k.empty() ? nullptr : &in->a.v[0]; if (c) reprTo(o, *c, false); o += F("]>"); return; }
      if (in->native == 3) { o += F("re.compile("); o += quoteStr(in->ns); o += ')'; return; }
      if (gVM && in->cls.t == T_CLASS) {
        Value r;
        if ((!q && dunder(*gVM, v, "__str__", nullptr, 0, r)) || dunder(*gVM, v, "__repr__", nullptr, 0, r)) {
          if (r.t == T_STR) o += SSTR(r);
          return;
        }
        ClassObj* c = CLS(in->cls);
        if (c->en) {  // Color.RED / <Color.RED: 1>
          Value* nm = in->a.find(rtName(*gVM, F("name")));
          Value* va = in->a.find(rtName(*gVM, F("value")));
          if (q) o += '<';
          o += gVM->names[c->name] + '.';
          if (nm) o += toStr(*nm);
          if (q && va) { o += F(": "); reprTo(o, *va, true); o += '>'; }
          return;
        }
        if (excRoot(in->cls)) {  // ValueError('x'): str() is the message
          Value* a = in->a.find(rtName(*gVM, F("args")));
          size_t n = a && a->t == T_LIST ? LST(*a)->v.size() : 0;
          if (q) { o += gVM->names[c->name]; if (!n) o += F("()"); }
          if (n == 1 && !q) reprTo(o, LST(*a)->v[0], false);
          else if (n == 1) { o += '('; reprTo(o, LST(*a)->v[0], true); o += ')'; }
          else if (n) reprTo(o, *a, true);
          return;
        }
        if (!c->fields.empty()) {  // namedtuple
          o += gVM->names[c->name] + '(';
          for (size_t i = 0; i < c->fields.size(); i++) {
            if (i) o += F(", ");
            o += gVM->names[c->fields[i]] + '=';
            Value* f = in->a.find(c->fields[i]);
            if (f) reprTo(o, *f, true);
          }
          o += ')';
          return;
        }
        o += '<' + gVM->names[c->name] + F(" object>");
        return;
      }
      o += F("<object>");
      return;
    }
    case T_CLASS: o += F("<class '"); if (gVM) o += gVM->names[CLS(v)->name]; o += F("'>"); return;
    case T_BOUND: o += F("<bound method>"); return;
    case T_CLOS: o += F("<function>"); return;
    case T_DICT: {
      DictObj* d = DCT(v);
      o += '{';
      for (size_t i = 0; i < d->k.size(); i++) {
        if (i) o += F(", ");
        reprTo(o, d->k[i], true);
        o += F(": ");
        reprTo(o, d->v[i], true);
      }
      o += '}';
      return;
    }
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      o += F("range(");
      o += String(r->a) + F(", ") + String(r->b);
      if (r->s != 1) o += String(F(", ")) + String(r->s);
      o += ')';
      return;
    }
    case T_BUILTIN:
      if (v.u.i == F_int || v.u.i == F_float || v.u.i == F_str || v.u.i == F_list || v.u.i == F_tuple ||
          v.u.i == F_dict || v.u.i == F_bool || v.u.i == F_set || v.u.i == F_object || v.u.i == F_exception) {
        o += F("<class '"); o += tblName(T_FUNCS, v.u.i); o += F("'>");
      } else { o += F("<built-in function "); o += tblName(T_FUNCS, v.u.i); o += '>'; }
      return;
    case T_MODULE: o += F("<module '"); o += v.u.i >= 1000 ? (gVM ? gVM->names[v.u.i - 1000] : String()) : tblName(T_MODS, v.u.i); o += F("'>"); return;
    case T_FUNC: o += F("<function>"); return;
    case T_FILE: o += F("<file '"); o += ((FileObj*)v.u.o)->path; o += F("'>"); return;
    default: o += '<'; o += typeName(v); o += '>'; return;
  }
}
static String toStr(const Value& v) { String s; reprTo(s, v, false); return s; }
// a pin given as 4, "D2", "GPIO4" or "LED"; raises ValueError for the flash pins 6-11
static int gpin(LpyVM& vm, const Value& v) {
  int p = v.t == T_STR ? hwPin(toStr(v)) : hwPinOk(asI(v)) ? asI(v) : -1;
  if (p < 0) lfail(vm, F("ValueError"), F("invalid pin (use 0-5, 12-16, D0-D8 or LED)"));
  return p;
}
static String toRepr(const Value& v) { String s; reprTo(s, v, true); return s; }

static bool eqv(const Value& a, const Value& b) {
  if (isNum(a) && isNum(b)) {
    if (isIntish(a) && isIntish(b)) return a.u.i == b.u.i;
    return asF(a) == asF(b);
  }
  if (a.t != b.t) return false;
  switch (a.t) {
    case T_NONE: return true;
    case T_STR: return SSTR(a) == SSTR(b);
    case T_LIST: {
      ListObj *x = LST(a), *y = LST(b);
      if (x == y) return true;
      if (x->v.size() != y->v.size() || x->set != y->set) return false;
      if (x->set) {
        for (auto& e : x->v) {
          bool f = false;
          for (auto& g : y->v) if (eqv(e, g)) { f = true; break; }
          if (!f) return false;
        }
        return true;
      }
      for (size_t i = 0; i < x->v.size(); i++) if (!eqv(x->v[i], y->v[i])) return false;
      return true;
    }
    case T_DICT: {
      DictObj *x = DCT(a), *y = DCT(b);
      if (x->k.size() != y->k.size()) return false;
      for (size_t i = 0; i < x->k.size(); i++) {
        bool found = false;
        for (size_t j = 0; j < y->k.size(); j++)
          if (eqv(x->k[i], y->k[j])) { found = eqv(x->v[i], y->v[j]); break; }
        if (!found) return false;
      }
      return true;
    }
    case T_FUNC: case T_BUILTIN: case T_MODULE: return a.u.i == b.u.i;
    case T_INST: {
      if (a.u.o == b.u.o) return true;
      Value r, bb = b;
      if (gVM && dunder(*gVM, a, "__eq__", &bb, 1, r)) return truthy(r);
      InstObj *x = INST(a), *y = INST(b);
      if (x->cls.t != T_CLASS || x->cls.u.o != y->cls.u.o || CLS(x->cls)->fields.empty()) return false;
      for (auto f : CLS(x->cls)->fields) {  // namedtuple / dataclass: equal fields
        Value *p = x->a.find(f), *q = y->a.find(f);
        if (!p || !q || !eqv(*p, *q)) return false;
      }
      return true;
    }
    default: return a.u.o == b.u.o;
  }
}

// returns -1/0/1; sets an error for unorderable types
static int cmpv(LpyVM& vm, const Value& a, const Value& b) {
  if (isNum(a) && isNum(b)) {
    if (isIntish(a) && isIntish(b)) return a.u.i < b.u.i ? -1 : a.u.i > b.u.i;
    float x = asF(a), y = asF(b);
    return x < y ? -1 : x > y;
  }
  if (a.t == T_STR && b.t == T_STR) {
    int c = SSTR(a).compareTo(SSTR(b));
    return c < 0 ? -1 : c > 0;
  }
  if (a.t == T_LIST && b.t == T_LIST) {
    ListObj *x = LST(a), *y = LST(b);
    for (size_t i = 0; i < x->v.size() && i < y->v.size(); i++) {
      int c = cmpv(vm, x->v[i], y->v[i]);
      if (c) return c;
    }
    return x->v.size() < y->v.size() ? -1 : x->v.size() > y->v.size();
  }
  if (a.t == T_INST || b.t == T_INST) {
    Value r, bb = b, aa = a;
    if (a.t == T_INST && dunder(vm, a, "__lt__", &bb, 1, r)) {
      if (truthy(r)) return -1;
      if (dunder(vm, b, "__lt__", &aa, 1, r) && truthy(r)) return 1;
      return 0;
    }
    if (b.t == T_INST && dunder(vm, b, "__lt__", &aa, 1, r)) return truthy(r) ? 1 : -1;
  }
  TYPEERR(String(F("'<' not supported between '")) + typeName(a) + F("' and '") + typeName(b) + "'");
  return 0;
}

// hash of a key that compares by value (numbers, strings, None, tuples of those);
// false for anything else, which is then found by a linear scan
static bool hashKey(const Value& v, uint32_t& h) {
  switch (v.t) {
    case T_INT: case T_BOOL: h = (uint32_t)v.u.i * 2654435761u; return true;
    case T_FLOAT: {
      float f = v.u.f;
      if (f == (float)(int32_t)f) { h = (uint32_t)(int32_t)f * 2654435761u; return true; }
      uint32_t b; memcpy(&b, &f, 4); h = b * 2246822519u; return true;
    }
    case T_NONE: h = 0x9e3779b9u; return true;
    case T_STR: {
      const String& s = SSTR(v);
      uint32_t x = 2166136261u;
      const char* c = s.c_str();
      for (unsigned i = 0, n = s.length(); i < n; i++) { x ^= (uint8_t)c[i]; x *= 16777619u; }
      h = x; return true;
    }
    case T_LIST: {
      ListObj* l = LST(v);
      if (!l->tuple) return false;
      uint32_t x = 0x345678u;
      for (auto& e : l->v) { uint32_t eh; if (!hashKey(e, eh)) return false; x = (x ^ eh) * 1000003u; }
      h = x; return true;
    }
    default: return false;
  }
}
static void dictIndexAdd(DictObj* d, size_t p) {
  uint32_t h;
  if (!hashKey(d->k[p], h)) return;
  size_t mask = d->ix.size() - 1, i = h & mask;
  while (d->ix[i]) i = (i + 1) & mask;
  d->ix[i] = p + 1;
}
static void dictDirty(DictObj* d) { d->ix.clear(); d->ixN = 0; }
static int dictFind(DictObj* d, const Value& k) {
  size_t n = d->k.size();
  uint32_t h;
  if (n < 8 || n > DICT_HASHED || !hashKey(k, h)) {
    for (size_t i = 0; i < n; i++) if (eqv(d->k[i], k)) return i;
    return -1;
  }
  if (d->ixN > n || d->ix.size() < n * 2) {  // keys removed, or table too full: rebuild
    size_t cap = 16;
    while (cap < n * 3) cap <<= 1;
    d->ix.assign(cap, 0);
    d->ixN = 0;
  }
  for (; d->ixN < n; d->ixN++) dictIndexAdd(d, d->ixN);
  size_t mask = d->ix.size() - 1, i = h & mask;
  while (d->ix[i]) {
    size_t p = d->ix[i] - 1;
    if (eqv(d->k[p], k)) return p;
    i = (i + 1) & mask;
  }
  return -1;
}
static void dictSet(DictObj* d, const Value& k, const Value& v) {
  int i = dictFind(d, k);
  if (i >= 0) d->v[i] = v;
  else { d->k.push_back(k); d->v.push_back(v); }
}

static bool setHas(ListObj* l, const Value& v) {
  for (auto& x : l->v) if (eqv(x, v)) return true;
  return false;
}
static bool setHas_vec(const std::vector<Value>& v, const Value& x) { for (auto& e : v) if (eqv(e, x)) return true; return false; }
static void setAdd(ListObj* l, const Value& v) { if (!setHas(l, v)) l->v.push_back(v); }

static int32_t rangeLen(RangeObj* r) {
  if (r->s > 0) return r->b > r->a ? (r->b - r->a + r->s - 1) / r->s : 0;
  return r->a > r->b ? (r->a - r->b - r->s - 1) / (-r->s) : 0;
}

static bool makeIter(LpyVM& vm, const Value& v, Value& out);
static bool iterNext(LpyVM& vm, IterObj* it, Value& next);

// every iterable as a plain vector
static bool toVec(LpyVM& vm, const Value& v, std::vector<Value>& out) {
  switch (v.t) {
    case T_ITER: case T_INST: case T_GEN: {
      Value it;
      if (!makeIter(vm, v, it)) return false;
      Value x;
      while (iterNext(vm, (IterObj*)it.u.o, x)) {
        out.push_back(x);
        if (out.size() > lpyMaxItems()) { lfail(vm, F("MemoryError"), F("too many items")); return false; }
      }
      return !vm.err;
    }
    case T_LIST: out = LST(v)->v; return true;
    case T_DICT: out = DCT(v)->k; return true;
    case T_CLASS: if (enumMembers(v, out)) return true; break;
    case T_SHELF: shelfKeys(vm, SH(v), out, nullptr); return !vm.err;
    case T_RANGE: {
      RangeObj* r = (RangeObj*)v.u.o;
      int32_t n = rangeLen(r);
      if (n > (long long)lpyMaxItems()) { lfail(vm, F("MemoryError"), F("range too large for a list")); return false; }
      out.reserve(n);
      for (int32_t i = 0; i < n; i++) out.push_back(mkInt(r->a + i * r->s));
      return true;
    }
    case T_STR: {
      const String& s = SSTR(v);
      unsigned i = 0;
      while (i < s.length()) {
        unsigned j = i + 1;
        while (j < s.length() && (s[j] & 0xC0) == 0x80) j++;
        out.push_back(mkStr(s.substring(i, j)));
        i = j;
      }
      return true;
    }
    case T_FILE: {
      String s = fsReadFile(((FileObj*)v.u.o)->path);
      int st = 0;
      while (st < (int)s.length()) {
        int nl = s.indexOf('\n', st);
        int e = nl < 0 ? s.length() : nl + 1;
        out.push_back(mkStr(s.substring(st, e)));
        st = e;
      }
      return true;
    }
  }
  TYPEERR(String("'") + typeName(v) + F("' object is not iterable"));
  return false;
}

static Value listFrom(std::vector<Value>&& items, bool tuple = false) {
  Value r;
  ListObj* l = newList(r, tuple);
  l->v = std::move(items);
  return r;
}

// ---- formatting: format(value, spec) with [[fill]align][+][0][width][.prec][type]
static String fmtSpec(LpyVM& vm, const Value& v, const String& spec) {
  char fill = ' ', align = 0, type = 0;
  bool zero = false, plus = false;
  int width = 0, prec = -1;
  unsigned i = 0, n = spec.length();
  if (n >= 2 && (spec[1] == '<' || spec[1] == '>' || spec[1] == '^')) { fill = spec[0]; align = spec[1]; i = 2; }
  else if (n >= 1 && (spec[0] == '<' || spec[0] == '>' || spec[0] == '^')) { align = spec[0]; i = 1; }
  if (i < n && spec[i] == '+') { plus = true; i++; }
  if (i < n && spec[i] == '0') { zero = true; i++; }
  while (i < n && isdigit(spec[i])) width = width * 10 + (spec[i++] - '0');
  char sep = 0;
  if (i < n && (spec[i] == ',' || spec[i] == '_')) sep = spec[i++];
  if (i < n && spec[i] == '.') {
    i++;
    prec = 0;
    while (i < n && isdigit(spec[i])) prec = prec * 10 + (spec[i++] - '0');
  }
  if (i < n) type = spec[i];
  String body;
  bool num = isNum(v);
  switch (type) {
    case 'f': case 'F': case 'e': case 'E': case 'g':
      if (!num) { VALERR(F("format code for a non-number")); return String(); }
      if (type == 'e' || type == 'E') {  // 1.234560e+04
        float x = asF(v);
        int ex = x == 0 ? 0 : (int)floorf(log10f(fabsf(x)));
        float m = x / powf(10, ex);
        if (fabsf(m) >= 9.9999995f) { m /= 10; ex++; }
        char eb[8];
        snprintf(eb, sizeof eb, "%c%c%02d", type, ex < 0 ? '-' : '+', abs(ex));
        body = String(m, prec < 0 ? 6 : prec) + eb;
      } else body = String(asF(v), prec < 0 ? 6 : prec);
      break;
    case '%':
      body = String(asF(v) * 100, prec < 0 ? 6 : prec) + '%';
      break;
    case 'd': case 'n': body = String(asI(v)); break;
    case 'x': body = String((uint32_t)asI(v), HEX); break;
    case 'X': body = String((uint32_t)asI(v), HEX); body.toUpperCase(); break;
    case 'b': body = String((uint32_t)asI(v), BIN); break;
    case 'o': body = String((uint32_t)asI(v), OCT); break;
    case 'c': body = String((char)asI(v)); break;
    default:
      if (v.t == T_FLOAT && prec >= 0) body = String(v.u.f, prec);
      else {
        body = toStr(v);
        if (prec >= 0 && v.t == T_STR && u8len(body) > prec) body = body.substring(0, u8off(body, prec));
      }
  }
  if (sep && num) {  // 1,234,567.5
    int dot = body.indexOf('.'), end = dot < 0 ? body.length() : dot, st = body[0] == '-' ? 1 : 0;
    for (int k = end - 3; k > st; k -= 3) body = body.substring(0, k) + sep + body.substring(k);
  }
  if (plus && num && asF(v) >= 0) body = "+" + body;
  int len = u8len(body);
  if (width > len) {
    int pad = width - len;
    if (zero && !align && num) {
      int at = (body.startsWith("-") || body.startsWith("+")) ? 1 : 0;
      String z;
      for (int k = 0; k < pad; k++) z += '0';
      body = body.substring(0, at) + z + body.substring(at);
    } else {
      if (!align) align = num ? '>' : '<';
      int left = align == '>' ? pad : align == '^' ? pad / 2 : 0;
      String a, b;
      for (int k = 0; k < left; k++) a += fill;
      for (int k = 0; k < pad - left; k++) b += fill;
      body = a + body + b;
    }
  }
  return body;
}

// "..." % args
static String fmtPercent(LpyVM& vm, const String& f, const Value& args) {
  std::vector<Value> av;
  if (args.t == T_LIST && LST(args)->tuple) av = LST(args)->v;
  else av.push_back(args);
  size_t ai = 0;
  String o;
  for (unsigned i = 0; i < f.length(); i++) {
    char c = f[i];
    if (c != '%') { o += c; continue; }
    if (++i >= f.length()) break;
    if (f[i] == '%') { o += '%'; continue; }
    String spec;
    while (i < f.length() && strchr("-+0 ", f[i])) {
      if (f[i] == '-') spec = "<" + spec;
      else if (f[i] == '+') spec += '+';
      else if (f[i] == '0') spec += '0';
      i++;
    }
    while (i < f.length() && (isdigit(f[i]) || f[i] == '.')) spec += f[i++];
    if (i >= f.length()) break;
    char t = f[i];
    if (ai >= av.size()) { TYPEERR(F("not enough arguments for format string")); return o; }
    const Value& a = av[ai++];
    if (t == 'r') o += toRepr(a);
    else {
      if (t == 'i' || t == 'u') t = 'd';
      if (t != 's') spec += t;
      o += fmtSpec(vm, a, spec);
    }
  }
  return o;
}

// ============================================================ lexer
enum TK : uint8_t { K_END, K_NL, K_INDENT, K_DEDENT, K_NAME, K_NUM, K_STR, K_FSTR, K_OP };
struct Tok {
  uint8_t k = K_END;
  String s;
  int32_t iv = 0;
  float fv = 0;
  bool isf = false;
  uint16_t line = 1;
};

struct Lexer {
  const char* p;
  const char* end;
  uint16_t line = 1;
  int depth = 0;
  bool bol = true, sub = false;
  int16_t ind[16];
  int nind = 1, pend = 0;
  String err;
  Lexer(const char* s, size_t n, bool subMode = false) : p(s), end(s + n), sub(subMode) {
    ind[0] = 0;
    if (sub) bol = false;
  }
  void str(Tok& t, bool raw);
  void num(Tok& t);
  void next(Tok& t);
};

void Lexer::str(Tok& t, bool raw) {
  char q = *p;
  bool triple = (p + 2 < end && p[1] == q && p[2] == q);
  p += triple ? 3 : 1;
  String s;
  for (;;) {
    if (p >= end) { err = F("unterminated string"); break; }
    char c = *p;
    if (triple) {
      if (c == q && p + 2 < end && p[1] == q && p[2] == q) { p += 3; break; }
    } else {
      if (c == q) { p++; break; }
      if (c == '\n') { err = F("unterminated string"); break; }
    }
    if (c == '\n') line++;
    if (c == '\\' && !raw && p + 1 < end) {
      char e = p[1];
      p += 2;
      switch (e) {
        case 'n': s += '\n'; break;
        case 't': s += '\t'; break;
        case 'r': s += '\r'; break;
        case 'a': s += '\a'; break;
        case 'b': s += '\b'; break;
        case '0': break;
        case '\n': line++; break;
        case '\\': case '\'': case '"': s += e; break;
        case 'x':
          if (p + 1 < end) {
            char h[3] = {p[0], p[1], 0};
            s += (char)strtol(h, nullptr, 16);
            p += 2;
          }
          break;
        default: s += '\\'; s += e;
      }
      continue;
    }
    s += c;
    p++;
  }
  t.s = s;
}

void Lexer::num(Tok& t) {
  char buf[40];
  int n = 0;
  t.isf = false;
  if (*p == '0' && p + 1 < end && strchr("xXbBoO", p[1])) {
    int base = (p[1] == 'x' || p[1] == 'X') ? 16 : (p[1] == 'b' || p[1] == 'B') ? 2 : 8;
    p += 2;
    while (p < end && (isalnum(*p) || *p == '_') && n < 38) { if (*p != '_') buf[n++] = *p; p++; }
    buf[n] = 0;
    t.iv = (int32_t)strtoul(buf, nullptr, base);
    return;
  }
  while (p < end && n < 38) {
    char c = *p;
    if (isdigit(c) || c == '_') { if (c != '_') buf[n++] = c; p++; }
    else if (c == '.' && !t.isf) { t.isf = true; buf[n++] = c; p++; }
    else if ((c == 'e' || c == 'E') && n > 0) {
      t.isf = true;
      buf[n++] = c;
      p++;
      if (p < end && (*p == '+' || *p == '-')) buf[n++] = *p++;
    } else break;
  }
  buf[n] = 0;
  if (t.isf) { t.fv = strtof(buf, nullptr); return; }
  long long v = strtoll(buf, nullptr, 10);
  if (v > 2147483647LL) { t.isf = true; t.fv = (float)v; }
  else t.iv = (int32_t)v;
}

void Lexer::next(Tok& t) {
  t.s = String();
  if (pend) { pend--; t.k = K_DEDENT; t.line = line; return; }
  if (bol && depth == 0 && !sub) {
    for (;;) {
      int col = 0;
      const char* q = p;
      while (q < end && (*q == ' ' || *q == '\t')) { col = *q == '\t' ? (col / 8 + 1) * 8 : col + 1; q++; }
      if (q >= end) { p = q; break; }
      if (*q == '#' || *q == '\n' || *q == '\r') {
        while (q < end && *q != '\n') q++;
        if (q < end) { q++; line++; }
        p = q;
        continue;
      }
      p = q;
      bol = false;
      t.line = line;
      if (col > ind[nind - 1]) {
        if (nind >= 16) { err = F("too deeply nested"); t.k = K_END; return; }
        ind[nind++] = col;
        t.k = K_INDENT;
        return;
      }
      if (col < ind[nind - 1]) {
        while (nind > 1 && col < ind[nind - 1]) { nind--; pend++; }
        if (col != ind[nind - 1]) err = F("unindent does not match any outer indentation level");
        pend--;
        t.k = K_DEDENT;
        return;
      }
      break;
    }
  }
  for (;;) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
    if (p < end && *p == '#') while (p < end && *p != '\n') p++;
    if (p + 1 < end && *p == '\\' && (p[1] == '\n' || p[1] == '\r')) {
      p++;
      if (*p == '\r') p++;
      if (p < end && *p == '\n') { p++; line++; }
      continue;
    }
    if (p < end && *p == '\n' && (depth > 0 || sub)) { p++; line++; continue; }
    break;
  }
  t.line = line;
  if (p >= end) {
    if (!bol && !sub) { bol = true; t.k = K_NL; return; }
    if (nind > 1) { nind--; t.k = K_DEDENT; return; }
    t.k = K_END;
    return;
  }
  char c = *p;
  if (c == '\n') { p++; line++; bol = true; t.k = K_NL; return; }
  if (isalpha((unsigned char)c) || c == '_' || (c & 0x80)) {
    const char* s = p;
    while (p < end && (isalnum((unsigned char)*p) || *p == '_' || (*p & 0x80))) p++;
    if (p < end && (*p == '\'' || *p == '"') && p - s <= 2) {  // string prefix f r b
      bool f = false, r = false, ok = true;
      for (const char* x = s; x < p; x++) {
        char l = tolower(*x);
        if (l == 'f') f = true; else if (l == 'r') r = true; else if (l != 'b' && l != 'u') ok = false;
      }
      if (ok) { str(t, r); t.k = f ? K_FSTR : K_STR; return; }
    }
    t.k = K_NAME;
    t.s = String();
    t.s.concat(s, p - s);
    return;
  }
  if (isdigit((unsigned char)c) || (c == '.' && p + 1 < end && isdigit((unsigned char)p[1]))) {
    num(t);
    t.k = K_NUM;
    return;
  }
  if (c == '\'' || c == '"') { str(t, false); t.k = K_STR; return; }
  static const char* const OP3[] = {"**=", "//=", ">>=", "<<="};
  static const char* const OP2[] = {"==", "!=", "<=", ">=", "**", "//", "+=", "-=", "*=", "/=", "%=",
                                    "<<", ">>", "&=", "|=", "^=", "->", ":="};
  t.k = K_OP;
  if (p + 2 < end)
    for (auto o : OP3) if (p[0] == o[0] && p[1] == o[1] && p[2] == o[2]) { t.s = o; p += 3; return; }
  if (p + 1 < end)
    for (auto o : OP2) if (p[0] == o[0] && p[1] == o[1]) { t.s = o; p += 2; return; }
  if (strchr("([{", c)) depth++;
  if (strchr(")]}", c) && depth > 0) depth--;
  if (!strchr("+-*/%<>=()[]{},:.;&|^~@", c)) { err = String(F("invalid character '")) + c + "'"; }
  t.s = String(c);
  p++;
}

// ============================================================ compiler
#define KW(x) (tok.k == K_NAME && tok.s.equals(F(x)))

struct Comp {
  LpyVM& vm;
  Lexer* lx;
  Tok tok, ahead;
  bool hasAhead = false, bad = false;
  String err;
  uint16_t errLine = 0;
  int fn = -1;
  std::vector<uint16_t> gdecl;
  struct Loop { bool isFor; uint32_t top; uint8_t tries; std::vector<uint32_t> brk; };
  std::vector<Loop> loops;
  uint8_t tries = 0;
  struct LV { uint8_t kind = 0; bool star = false; uint16_t name = 0; uint32_t pos = 0, start = 0; } lv;  // 1 name 2 index 3 attr
  bool inCls = false;
  int clsFn = -2;
  std::vector<uint16_t> included;   // user modules already compiled in
  uint8_t incDepth = 0;
  std::vector<uint8_t>& code;
  // hidden __label N / __goto N / __jf N expr statements, used by compiled BASIC
  std::vector<std::pair<int32_t, uint32_t>> labels, gotos;

  Comp(LpyVM& v, Lexer* l) : vm(v), lx(l), code(v.code) {}

  void fail(const String& m) {
    if (!bad) { err = m; errLine = tok.line; }
    bad = true;
  }
  void advance() {
    if (bad) { tok.k = K_END; return; }
    if (hasAhead) { tok = ahead; hasAhead = false; }
    else lx->next(tok);
    if (lx->err.length()) { fail(lx->err); tok.k = K_END; }
  }
  Tok& peek() {
    if (!hasAhead) { lx->next(ahead); hasAhead = true; }
    return ahead;
  }
  bool isOp(const char* o) { return tok.k == K_OP && tok.s == o; }
  bool accept(const char* o) { if (isOp(o)) { advance(); return true; } return false; }
  void expect(const char* o) { if (!accept(o)) fail(String(F("expected '")) + o + "'"); }

  void e8(uint8_t b) { code.push_back(b); }
  void e16(uint16_t v) { code.push_back(v & 0xFF); code.push_back(v >> 8); }
  uint32_t ej(uint8_t op) { e8(op); e16(0); return code.size() - 2; }
  void patch(uint32_t at) {
    int32_t off = (int32_t)code.size() - (int32_t)(at + 2);
    code[at] = off & 0xFF;
    code[at + 1] = (off >> 8) & 0xFF;
  }
  void jumpTo(uint8_t op, uint32_t target) {
    e8(op);
    int32_t off = (int32_t)target - (int32_t)(code.size() + 2);
    e16((uint16_t)(int16_t)off);
  }
  void bin(uint8_t op) { e8(O_BIN); e8(op); lv.kind = 0; }

  uint16_t nameId(const String& s) {
    for (size_t i = 0; i < vm.names.size(); i++) if (vm.names[i] == s) return i;
    vm.names.push_back(s);
    return vm.names.size() - 1;
  }
  uint16_t addConst(const Value& v) {
    for (size_t i = 0; i < vm.consts.size(); i++) {
      const Value& c = vm.consts[i];
      if (c.t == v.t && ((v.t == T_STR && SSTR(c) == SSTR(v)) || ((v.t == T_INT || v.t == T_BOOL || v.t == T_NONE) && c.u.i == v.u.i)))
        return i;
    }
    vm.consts.push_back(v);
    return vm.consts.size() - 1;
  }
  void econst(const Value& v) { e8(O_CONST); e16(addConst(v)); }
  void storeName(uint16_t id) {
    if (inCls && fn == clsFn) { e8(O_CLSSET); e16(id); return; }
    bool global = fn < 0;
    for (auto g : gdecl) {
      if (g == id) global = true;
      if (g == (0x8000 | id) && fn >= 0) { e8(O_STORENL); e16(id); return; }
    }
    e8(global ? O_STOREG : O_STOREL);
    e16(id);
  }
  bool endStmt() {
    return tok.k == K_NL || tok.k == K_END || tok.k == K_DEDENT || isOp(";");
  }
  bool endExpr() {
    if (endStmt()) return true;
    if (tok.k != K_OP) return tok.k == K_NAME && (KW("in") || KW("for"));
    if (tok.s.length() >= 2 && tok.s.endsWith("=") && tok.s != "==" && tok.s != "!=" && tok.s != "<=" && tok.s != ">=")
      return true;
    return tok.s == "=" || tok.s == ")" || tok.s == "]" || tok.s == "}" || tok.s == ":";
  }

  // ---------------- expressions
  int testlist(std::vector<LV>* tg) {
    int n = 0;
    bool trailing = false;
    for (;;) {
      uint32_t st = code.size();
      bool star = tg && isOp("*");
      if (star) advance();
      test();
      n++;
      lv.start = st;
      lv.star = star;
      if (tg) tg->push_back(lv);
      if (!isOp(",")) break;
      advance();
      if (endExpr()) { trailing = true; break; }
    }
    if (n > 1 || trailing) { e8(O_LIST); e16(0x8000 | n); lv.kind = 0; }
    return n;
  }

  void test() {
    if (KW("lambda")) { lambdaExpr(); return; }
    uint32_t p0 = code.size();
    orTest();
    if (isOp(":=")) {  // (n := len(a))
      if (lv.kind != 1) { fail(F("cannot use assignment expressions here")); return; }
      uint16_t nm = lv.name;
      code.resize(p0);
      advance();
      test();
      e8(O_DUP);
      storeName(nm);
      lv.kind = 0;
      return;
    }
    if (KW("if")) {
      std::vector<uint8_t> a(code.begin() + p0, code.end());
      code.resize(p0);
      advance();
      orTest();
      uint32_t jf = ej(O_JF);
      code.insert(code.end(), a.begin(), a.end());
      uint32_t je = ej(O_JMP);
      patch(jf);
      if (!KW("else")) { fail(F("expected 'else'")); return; }
      advance();
      test();
      patch(je);
      lv.kind = 0;
    }
  }
  void lambdaExpr() {
    advance();
    FuncInfo f;
    f.name = nameId(F("<lambda>"));
    params(f, ":");
    expect(":");
    funcBody(f, true, 0);
    lv.kind = 0;
  }
  // parameter list up to `close`
  void params(FuncInfo& f, const char* close) {
    while (!isOp(close) && !bad) {
      if (accept("**")) {
        if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
        f.varkw = nameId(tok.s);
        advance();
        if (*close == ')' && accept(":")) { uint32_t p0 = code.size(); test(); code.resize(p0); }
      } else if (accept("*")) {
        if (tok.k == K_NAME) {
          f.varargs = nameId(tok.s);
          advance();
          if (*close == ')' && accept(":")) { uint32_t p0 = code.size(); test(); code.resize(p0); }
        }
      } else if (accept("/")) {
      } else {
        if (tok.k != K_NAME) { fail(F("invalid parameter")); return; }
        f.params.push_back(nameId(tok.s));
        advance();
        if (*close == ')' && accept(":")) { uint32_t p0 = code.size(); test(); code.resize(p0); }  // annotation
        if (accept("=")) f.defs.push_back(constLiteral());
        else {
          if (!f.defs.empty() && f.defs.back() >= 0) { fail(F("non-default argument follows default argument")); return; }
          f.defs.push_back(-1);
        }
      }
      if (!accept(",")) break;
    }
  }
  // compiles a function body (block, or one expression for lambda) and pushes the function
  void funcBody(FuncInfo& f, bool isLambda, int ndec) {
    uint32_t skip = ej(O_JMP);
    f.addr = code.size();
    int idx = vm.funcs.size();
    vm.funcs.push_back(f);
    int sfn = fn;
    std::vector<uint16_t> sg = gdecl;
    std::vector<Loop> sl = loops;
    uint8_t st = tries;
    bool sc = inCls;
    fn = idx;
    gdecl.clear();
    loops.clear();
    tries = 0;
    inCls = false;
    if (isLambda) test(); else { block(); econst(Value()); }
    e8(O_RET);
    fn = sfn;
    gdecl = sg;
    loops = sl;
    tries = st;
    inCls = sc;
    patch(skip);
    e8(fn >= 0 ? O_MAKECLOS : O_MAKEFUNC);
    e16(idx);
    for (int i = 0; i < ndec; i++) { e8(O_CALL); e8(1); e8(0); }
  }
  void orTest() {
    andTest();
    while (KW("or")) {
      advance();
      uint32_t j = ej(O_JTK);
      andTest();
      patch(j);
      lv.kind = 0;
    }
  }
  void andTest() {
    notTest();
    while (KW("and")) {
      advance();
      uint32_t j = ej(O_JFK);
      notTest();
      patch(j);
      lv.kind = 0;
    }
  }
  void notTest() {
    if (KW("not")) { advance(); notTest(); e8(O_NOT); lv.kind = 0; return; }
    comparison();
  }
  // reads a comparison operator; 0xFF if none
  uint8_t cmpOp() {
    if (isOp("==")) { advance(); return A_EQ; }
    if (isOp("!=")) { advance(); return A_NE; }
    if (isOp("<")) { advance(); return A_LT; }
    if (isOp("<=")) { advance(); return A_LE; }
    if (isOp(">")) { advance(); return A_GT; }
    if (isOp(">=")) { advance(); return A_GE; }
    if (KW("in")) { advance(); return A_IN; }
    if (KW("is")) {
      advance();
      if (KW("not")) { advance(); return A_NE; }
      return A_EQ;
    }
    if (KW("not") && peek().k == K_NAME && ahead.s.equals(F("in"))) { advance(); advance(); return A_NOTIN; }
    return 0xFF;
  }
  bool atCmp() {
    return isOp("==") || isOp("!=") || isOp("<") || isOp("<=") || isOp(">") || isOp(">=") || KW("in") || KW("is") ||
           (KW("not") && peek().k == K_NAME && ahead.s.equals(F("in")));
  }
  void comparison() {
    bitOr();
    std::vector<uint32_t> fails;
    for (;;) {
      uint8_t op = cmpOp();
      if (op == 0xFF) break;
      bitOr();
      if (atCmp()) {  // a < b < c: keep b for the next comparison
        e8(O_DUP);
        e8(O_ROTDN3);
        bin(op);
        fails.push_back(ej(O_JFK));
      } else { bin(op); break; }
    }
    if (!fails.empty()) {
      uint32_t je = ej(O_JMP);
      for (auto f : fails) patch(f);
      e8(O_SWAP);
      e8(O_POP);
      patch(je);
    }
  }
  void bitOr() { bitXor(); while (isOp("|")) { advance(); bitXor(); bin(A_OR); } }
  void bitXor() { bitAnd(); while (isOp("^")) { advance(); bitAnd(); bin(A_XOR); } }
  void bitAnd() { shiftExpr(); while (isOp("&")) { advance(); shiftExpr(); bin(A_AND); } }
  void shiftExpr() {
    arith();
    for (;;) {
      if (isOp("<<")) { advance(); arith(); bin(A_LSH); }
      else if (isOp(">>")) { advance(); arith(); bin(A_RSH); }
      else return;
    }
  }
  void arith() {
    term();
    for (;;) {
      if (isOp("+")) { advance(); term(); bin(A_ADD); }
      else if (isOp("-")) { advance(); term(); bin(A_SUB); }
      else return;
    }
  }
  void term() {
    factor();
    for (;;) {
      uint8_t op;
      if (isOp("*")) op = A_MUL;
      else if (isOp("/")) op = A_DIV;
      else if (isOp("//")) op = A_FDIV;
      else if (isOp("%")) op = A_MOD;
      else return;
      advance();
      factor();
      bin(op);
    }
  }
  void factor() {
    if (isOp("-")) {
      advance();
      if (tok.k == K_NUM) {  // fold negative literals (but -2**2 == -(2**2))
        Value lit = tok.isf ? mkFloat(tok.fv) : mkInt(tok.iv);
        advance();
        if (isOp("**")) { econst(lit); advance(); factor(); bin(A_POW); e8(O_NEG); }
        else econst(lit.t == T_FLOAT ? mkFloat(-lit.u.f) : mkInt(-lit.u.i));
        lv.kind = 0;
        return;
      }
      factor();
      e8(O_NEG);
      lv.kind = 0;
      return;
    }
    if (isOp("+")) { advance(); factor(); return; }
    if (isOp("~")) { advance(); factor(); e8(O_INV); lv.kind = 0; return; }
    if (tok.k == K_NAME && KW("await")) {
      advance();
      if (fn < 0 || !vm.funcs[fn].coro) { fail(F("'await' outside async function")); return; }
      factor();
      e8(O_AWAIT);
      lv.kind = 0;
      return;
    }
    power();
  }
  void power() {
    postfix();
    if (isOp("**")) { advance(); factor(); bin(A_POW); }
  }
  void postfix() {
    atom();
    for (;;) {
      if (isOp("(")) {
        advance();
        callArgs(O_CALL, 0);
        lv.kind = 0;
      } else if (isOp("[")) {
        advance();
        subscript();
      } else if (isOp(".")) {
        advance();
        if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
        uint16_t n = nameId(tok.s);
        advance();
        if (isOp("(")) { advance(); callArgs(O_CALLM, n); lv.kind = 0; }
        else { uint32_t at = code.size(); e8(O_ATTR); e16(n); lv.kind = 3; lv.name = n; lv.pos = at; }
      } else return;
    }
  }
  void callArgs(uint8_t op, uint16_t name) {
    uint8_t np = 0;
    std::vector<uint16_t> kws;
    bool dyn = false, dict = false;
    auto goDyn = [&]() {
      if (dyn) return true;
      if (!kws.empty()) { fail(F("keyword argument before *args/**kwargs is not supported")); return false; }
      e8(O_LIST); e16(np);
      dyn = true;
      return true;
    };
    auto needDict = [&]() { if (!dict) { e8(O_DICT); e16(0); dict = true; } };
    while (!isOp(")") && !bad) {
      if (accept("**")) {
        if (!goDyn()) return;
        needDict();
        test();
        e8(O_DICTUPD);
      } else if (accept("*")) {
        if (!goDyn()) return;
        if (dict) { fail(F("*args after **kwargs")); return; }
        test();
        e8(O_LISTEXT);
      } else if (tok.k == K_NAME && peek().k == K_OP && ahead.s == "=") {
        uint16_t k = nameId(tok.s);
        advance();
        advance();
        if (dyn) { needDict(); econst(mkStr(vm.names[k])); test(); e8(O_DICTSET); }
        else { kws.push_back(k); test(); }
      } else {
        if (!kws.empty() || dict) { fail(F("positional argument follows keyword argument")); return; }
        uint32_t p0 = code.size();
        test();
        if (KW("for")) comprehension(p0, 0);
        if (dyn) { e8(O_LISTAPPEND); e8(0); } else np++;
      }
      if (!accept(",")) break;
    }
    expect(")");
    if (dyn) {
      needDict();
      e8(op == O_CALLM ? O_CALLXM : O_CALLX);
      if (op == O_CALLM) e16(name);
      return;
    }
    if (kws.size() > 24) { fail(F("too many keyword arguments")); return; }
    e8(op);
    if (op == O_CALLM) e16(name);
    e8(np);
    e8(kws.size());
    for (auto k : kws) e16(k);
  }
  void subscript() {
    uint8_t fl = 0;
    if (!isOp(":")) {
      test();
      fl |= 1;
      if (isOp(",")) {  // d[a, b]: a tuple key
        int k = 1;
        while (accept(",") && !isOp("]")) { test(); k++; }
        e8(O_LIST);
        e16(0x8000 | k);
      }
    }
    if (accept(":")) {
      fl |= 4;
      if (!isOp("]") && !isOp(":")) { test(); fl |= 2; }
      if (accept(":")) { if (!isOp("]")) { test(); fl |= 8; } }
    }
    expect("]");
    if (fl & 4) { e8(O_SLICE); e8(fl); lv.kind = 0; }
    else { lv.kind = 2; lv.pos = code.size(); e8(O_INDEX); }
  }
  void subExpr(const String& expr) {
    Lexer sub(expr.c_str(), expr.length(), true);
    sub.line = tok.line;
    Lexer* sl = lx;
    Tok st = tok, sa = ahead;
    bool sh = hasAhead;
    lx = &sub;
    hasAhead = false;
    advance();
    test();
    if (tok.k != K_END) fail(F("f-string: invalid expression"));
    lx = sl;
    tok = st;
    ahead = sa;
    hasAhead = sh;
  }
  void fstring(const String& s) {
    int parts = 0;
    String lit;
    unsigned i = 0, n = s.length();
    auto flushLit = [&]() {
      if (!lit.length()) return;
      econst(mkStr(lit));
      lit = String();
      if (++parts > 1) bin(A_ADD);
    };
    while (i < n && !bad) {
      char c = s[i];
      if (c == '{') {
        if (i + 1 < n && s[i + 1] == '{') { lit += '{'; i += 2; continue; }
        unsigned j = i + 1;
        int d = 0, colon = -1;
        char q = 0;
        for (; j < n; j++) {
          char ch = s[j];
          if (q) { if (ch == q) q = 0; continue; }
          if (ch == '\'' || ch == '"') q = ch;
          else if (ch == '(' || ch == '[' || ch == '{') d++;
          else if (ch == ')' || ch == ']' || (ch == '}' && d > 0)) d--;
          else if (ch == '}') break;
          else if (ch == ':' && d == 0 && colon < 0) colon = j;
        }
        if (j >= n) { fail(F("f-string: expecting '}'")); return; }
        flushLit();
        String expr = s.substring(i + 1, colon >= 0 ? colon : j);
        int el = expr.length();
        char conv = 0;
        if (el >= 2 && expr[el - 2] == '!') { conv = expr[el - 1]; expr.remove(el - 2); el -= 2; }
        String spec = colon >= 0 ? s.substring(colon + 1, j) : String();
        if (el >= 1 && expr[el - 1] == '=' && (el < 2 || !strchr("=!<>", expr[el - 2]))) {  // f"{x=}"
          lit = expr;
          flushLit();
          expr.remove(el - 1);
          if (!conv && !spec.length()) conv = 'r';
        }
        subExpr(expr);
        if (conv == 'r' || conv == 'a') e8(O_REPR);
        if (spec.length()) { econst(mkStr(spec)); e8(O_FMT); } else e8(O_TOSTR);
        if (++parts > 1) bin(A_ADD);
        i = j + 1;
        continue;
      }
      if (c == '}' && i + 1 < n && s[i + 1] == '}') { lit += '}'; i += 2; continue; }
      lit += c;
      i++;
    }
    flushLit();
    if (!parts) econst(mkStr(String()));
    lv.kind = 0;
  }
  void targets(std::vector<uint16_t>& tg) {
    bool paren = accept("(");
    for (;;) {
      if (tok.k != K_NAME) { fail(F("invalid loop variable")); return; }
      tg.push_back(nameId(tok.s));
      advance();
      if (!accept(",")) break;
      if (KW("in") || isOp(")")) break;
    }
    if (paren) expect(")");
  }
  void storeTargets(const std::vector<uint16_t>& tg) {
    if (tg.size() > 1) { e8(O_UNPACK); e8(tg.size()); }
    for (auto t : tg) storeName(t);
  }
  void atom() {
    lv.kind = 0;
    switch (tok.k) {
      case K_NUM:
        econst(tok.isf ? mkFloat(tok.fv) : mkInt(tok.iv));
        advance();
        return;
      case K_STR: {
        String s = tok.s;
        advance();
        while (tok.k == K_STR) { s += tok.s; advance(); }
        econst(mkStr(s));
        return;
      }
      case K_FSTR: {
        String s = tok.s;
        fstring(s);
        advance();
        while (tok.k == K_STR || tok.k == K_FSTR) {
          String s2 = tok.s;
          if (tok.k == K_STR) econst(mkStr(s2)); else fstring(s2);
          bin(A_ADD);
          advance();
        }
        return;
      }
      case K_NAME: {
        if (KW("True")) { econst(mkBool(true)); advance(); return; }
        if (KW("False")) { econst(mkBool(false)); advance(); return; }
        if (KW("None")) { econst(Value()); advance(); return; }
        static const char* const RES[] = {"if", "else", "elif", "for", "while", "def", "return", "in",
                                          "and", "or", "import", "pass", "break", "continue"};
        for (auto r : RES) if (tok.s == r) { fail(F("invalid syntax")); return; }
        uint16_t id = nameId(tok.s);
        e8(inCls && fn == clsFn ? O_CLSLOAD : O_LOAD);
        e16(id);
        lv.kind = 1;
        lv.name = id;
        advance();
        return;
      }
      case K_OP:
        if (isOp(".") && peek().k == K_OP && ahead.s == ".") {  // ... (Ellipsis)
          advance(); advance(); expect(".");
          econst(Value());
          return;
        }
        if (isOp("(")) {
          advance();
          if (accept(")")) { e8(O_LIST); e16(0x8000); return; }
          uint32_t p0 = code.size();
          test();
          if (KW("for")) { comprehension(p0, 0); expect(")"); lv.kind = 0; return; }
          if (isOp(",")) {
            int n = 1;
            while (accept(",")) { if (isOp(")")) break; test(); n++; }
            e8(O_LIST);
            e16(0x8000 | n);
            lv.kind = 0;
          }
          expect(")");
          return;
        }
        if (isOp("[")) {
          advance();
          if (accept("]")) { e8(O_LIST); e16(0); return; }
          uint32_t p0 = code.size();
          int n = 0;
          bool dyn = false;  // [*a, *b]: built item by item
          for (;;) {
            bool st = accept("*");
            if (st && !dyn) { e8(O_LIST); e16(n); dyn = true; }
            test();
            if (!n && !st && KW("for")) { comprehension(p0, 0); expect("]"); lv.kind = 0; return; }
            if (dyn) { e8(st ? O_LISTEXT : O_LISTAPPEND); if (!st) e8(0); }
            n++;
            if (!accept(",") || isOp("]")) break;
          }
          expect("]");
          if (!dyn) { e8(O_LIST); e16(n); }
          lv.kind = 0;
          return;
        }
        if (isOp("{")) {
          advance();
          lv.kind = 0;
          if (accept("}")) { e8(O_DICT); e16(0); return; }
          if (isOp("**")) {  // {**a, 'k': v}
            e8(O_DICT);
            e16(0);
            do {
              if (isOp("}")) break;
              if (accept("**")) { test(); e8(O_DICTUPD); }
              else { test(); expect(":"); test(); e8(O_DICTSET); }
            } while (accept(",") && !bad);
            expect("}");
            return;
          }
          uint32_t p0 = code.size();
          test();
          if (accept(":")) {
            test();
            if (KW("for")) { comprehension(p0, 2); expect("}"); return; }
            int n = 1;
            bool dyn = false;
            while (accept(",") && !isOp("}") && !bad) {
              if (accept("**")) {
                if (!dyn) { e8(O_DICT); e16(n); dyn = true; }
                test();
                e8(O_DICTUPD);
                continue;
              }
              test(); expect(":"); test(); n++;
              if (dyn) e8(O_DICTSET);
            }
            expect("}");
            if (!dyn) { e8(O_DICT); e16(n); }
            return;
          }
          if (KW("for")) { comprehension(p0, 1); expect("}"); return; }
          int n = 1;
          while (accept(",") && !isOp("}") && !bad) { test(); n++; }
          expect("}");
          e8(O_LIST);
          e16(0x4000 | n);
          return;
        }
        break;
      default: break;
    }
    if (tok.k == K_INDENT) fail(F("unexpected indent"));
    else fail(F("invalid syntax"));
  }
  // [expr for ... in ... if ...] (kind 0 list, 1 set, 2 dict); the element code starts at p0
  void comprehension(uint32_t p0, uint8_t kind) {
    std::vector<uint8_t> ex(code.begin() + p0, code.end());
    code.resize(p0);
    if (kind == 2) { e8(O_DICT); e16(0); }
    else { e8(O_LIST); e16(kind == 1 ? 0x4000 : 0); }
    std::vector<uint32_t> tops, exits;
    while (KW("for") && !bad) {
      advance();
      std::vector<uint16_t> tg;
      targets(tg);
      if (!KW("in")) { fail(F("expected 'in'")); return; }
      advance();
      orTest();
      e8(O_ITER);
      uint32_t top = code.size();
      exits.push_back(ej(O_FORITER));
      tops.push_back(top);
      storeTargets(tg);
      while (KW("if")) { advance(); orTest(); jumpTo(O_JF, top); }
    }
    code.insert(code.end(), ex.begin(), ex.end());
    e8(kind == 2 ? O_DICTADD : kind == 1 ? O_SETADD : O_LISTAPPEND);
    e8(tops.size());
    jumpTo(O_JMP, tops.back());
    for (int i = exits.size() - 1; i >= 0; i--) {
      patch(exits[i]);
      if (i > 0) jumpTo(O_JMP, tops[i - 1]);
    }
    lv.kind = 0;
  }

  // ---------------- statements
  void block() {
    expect(":");
    if (tok.k == K_NL) {
      advance();
      if (tok.k != K_INDENT) { fail(F("expected an indented block")); return; }
      advance();
      while (tok.k != K_DEDENT && tok.k != K_END && !bad) stmt();
      if (tok.k == K_DEDENT) advance();
    } else simpleStmts();
  }
  void stmt() {
    if (tok.k == K_NL) { advance(); return; }
    if (tok.k == K_INDENT) { fail(F("unexpected indent")); return; }
    e8(O_LINE);
    e16(incDepth ? (tok.line | 0x8000) : tok.line);
    if (tok.k == K_NAME) {
      if (KW("if")) return ifStmt();
      if (KW("while")) return whileStmt();
      if (KW("match")) {  // soft keyword: `match x:` is a statement, match(...) / match = ... are not
        Tok& a = peek();
        if (a.k == K_NAME || a.k == K_NUM || a.k == K_STR || (a.k == K_OP && (a.s == "[" || a.s == "{" || a.s == "-"))) return matchStmt();
      }
      if (KW("for")) return forStmt();
      if (KW("def")) return defStmt();
      if (KW("async")) {
        advance();
        if (KW("def")) return defStmt(0, true);
        return fail(F("only 'async def' is supported (no async for / async with)"));
      }
      if (KW("try")) return tryStmt();
      if (KW("with")) return withStmt();
      if (KW("class")) return classStmt(0);
    }
    if (isOp("@")) {
      int n = 0;
      while (accept("@") && !bad) {
        test();
        n++;
        if (tok.k == K_NL) advance();
      }
      if (KW("def")) return defStmt(n);
      if (KW("async")) { advance(); if (KW("def")) return defStmt(n, true); }
      if (KW("class")) return classStmt(n);
      return fail(F("decorator must be followed by def or class"));
    }
    simpleStmts();
  }
  void classStmt(int ndec) {
    advance();
    if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
    uint16_t nm = nameId(tok.s);
    advance();
    if (accept("(")) {
      if (isOp(")")) econst(Value());
      else {
        test();
        while (accept(",") && !isOp(")")) { test(); e8(O_POP); }  // only the first base class is used
      }
      expect(")");
    } else econst(Value());
    e8(O_MAKECLASS);
    e16(nm);
    bool sc = inCls;
    int sf = clsFn;
    inCls = true;
    clsFn = fn;
    block();
    e8(O_CLSEND);
    inCls = sc;
    clsFn = sf;
    for (int i = 0; i < ndec; i++) { e8(O_CALL); e8(1); e8(0); }
    storeName(nm);
  }
  void simpleStmts() {
    for (;;) {
      smallStmt();
      if (bad || !accept(";")) break;
      if (tok.k == K_NL || tok.k == K_END) break;
    }
    if (tok.k == K_NL) advance();
    else if (tok.k != K_END && tok.k != K_DEDENT) fail(F("invalid syntax"));
  }
  bool hiddenStmt() {
    if (tok.k != K_NAME || tok.s[0] != '_' || tok.s[1] != '_') return false;
    int kind = KW("__goto") ? 1 : KW("__label") ? 2 : KW("__jf") ? 3 : 0;
    if (!kind) return false;
    advance();
    if (tok.k != K_NUM) { fail(F("label number expected")); return true; }
    int32_t id = tok.iv;
    advance();
    if (kind == 2) { labels.push_back({id, (uint32_t)code.size()}); return true; }
    if (kind == 3) test();
    gotos.push_back({id, ej(kind == 1 ? O_JMP : O_JF)});
    return true;
  }
  bool resolveGotos() {
    for (auto& g : gotos) {
      int32_t target = -1;
      for (auto& l : labels) if (l.first == g.first) { target = l.second; break; }
      if (target < 0) { err = String(F("undefined line ")) + g.first; bad = true; return false; }
      int32_t off = target - (int32_t)(g.second + 2);
      if (off < -32768 || off > 32767) { err = F("program too large"); bad = true; return false; }
      code[g.second] = off & 0xFF;
      code[g.second + 1] = (off >> 8) & 0xFF;
    }
    return true;
  }
  void smallStmt() {
    if (hiddenStmt()) return;
    if (KW("pass")) { advance(); return; }
    if (KW("break") || KW("continue")) {
      bool br = KW("break");
      advance();
      if (loops.empty()) { fail(br ? F("'break' outside loop") : F("'continue' not properly in loop")); return; }
      Loop& L = loops.back();
      if (tries > L.tries) { e8(O_LEAVE); e8(tries - L.tries); }
      if (br) {
        if (L.isFor) e8(O_POP);
        L.brk.push_back(ej(O_JMP));
      } else jumpTo(O_JMP, L.top);
      return;
    }
    if (KW("return")) {
      advance();
      if (fn < 0) { fail(F("'return' outside function")); return; }
      if (endStmt()) econst(Value()); else testlist(nullptr);
      e8(O_RET);
      return;
    }
    if (KW("global") || KW("nonlocal")) {
      uint16_t nl = KW("nonlocal") ? 0x8000 : 0;
      advance();
      while (tok.k == K_NAME) {
        gdecl.push_back(nl | nameId(tok.s));
        advance();
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("import")) {
      advance();
      for (;;) {
        if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
        String full = tok.s;
        uint16_t m = nameId(tok.s);
        advance();
        while (accept(".")) { if (tok.k == K_NAME) { full += '.'; full += tok.s; } advance(); }
        uint16_t as = m;
        if (KW("as")) {
          advance();
          as = nameId(tok.s);
          advance();
          if (full.indexOf('.') >= 0 && moduleByName(full.c_str()) >= 0) m = nameId(full);
        }
        importModule(m);
        storeName(as);
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("from")) {
      advance();
      String full = tok.s;
      advance();
      while (accept(".")) { if (tok.k == K_NAME) { full += '.'; full += tok.s; } advance(); }
      uint16_t m = nameId(full);
      if (!KW("import")) { fail(F("expected 'import'")); return; }
      advance();
      if (accept("*")) { importModule(m); e8(O_POP); return; }
      bool paren = accept("(");
      importModule(m);
      while (tok.k == K_NAME) {
        uint16_t a = nameId(tok.s);
        advance();
        uint16_t as = a;
        if (KW("as")) { advance(); as = nameId(tok.s); advance(); }
        e8(O_DUP);
        e8(O_ATTR); e16(a);
        storeName(as);
        if (!accept(",")) break;
      }
      e8(O_POP);
      if (paren) expect(")");
      return;
    }
    if (KW("yield")) {
      advance();
      if (fn < 0) { fail(F("'yield' outside function")); return; }
      vm.funcs[fn].gen = true;
      uint8_t ext = 0;
      if (KW("from")) { advance(); ext = 1; }
      if (endStmt()) econst(Value()); else testlist(nullptr);
      e8(O_YIELD);
      e8(ext);
      return;
    }
    if (KW("del")) {
      advance();
      for (;;) {
        uint32_t p0 = code.size();
        postfix();
        if (lv.kind == 2) { code.resize(lv.pos); e8(O_DELIDX); }
        else if (lv.kind == 3) { code.resize(lv.pos); e8(O_DELATTR); e16(lv.name); }
        else if (lv.kind == 1) { code.resize(p0); econst(Value()); storeName(lv.name); }
        else { fail(F("cannot delete expression")); return; }
        if (!accept(",")) break;
      }
      return;
    }
    if (KW("assert")) {
      advance();
      test();
      e8(O_NOT);
      uint32_t jf = ej(O_JF);
      econst(mkStr(F("AssertionError")));
      if (accept(",")) test(); else econst(mkStr(String()));
      e8(O_RAISE);
      patch(jf);
      return;
    }
    if (KW("raise")) {
      advance();
      if (endStmt()) { e8(O_RERAISE); return; }
      test();  // raise ValueError("x") / raise MyError / raise err
      if (KW("from")) { advance(); test(); e8(O_POP); }
      e8(O_RAISEX);
      return;
    }
    exprStmt();
  }
  void rhs() { testlist(nullptr); }
  struct Target { std::vector<LV> t; std::vector<uint8_t> code; uint32_t p0; int n; };
  // stores the value on top of the stack into one target (code: the target's own expression)
  void storeOne(const LV& t, const Target& g) {
    if (t.kind == 1) { storeName(t.name); return; }
    if (t.kind == 2) {  // obj[idx]: re-evaluate obj and idx, then [val obj idx] -> [obj idx val]
      code.insert(code.end(), g.code.begin() + (t.start - g.p0), g.code.begin() + (t.pos - g.p0));
      e8(O_ROTUP3);
      e8(O_STOREIDX);
      return;
    }
    if (t.kind == 3) {
      code.insert(code.end(), g.code.begin() + (t.start - g.p0), g.code.begin() + (t.pos - g.p0));
      e8(O_SWAP);
      e8(O_STOREATTR);
      e16(t.name);
      return;
    }
    fail(F("cannot assign to expression"));
  }
  void storeGroup(const Target& g) {
    int star = -1;
    for (size_t i = 0; i < g.t.size(); i++)
      if (g.t[i].star) { if (star >= 0) { fail(F("multiple starred expressions in assignment")); return; } star = i; }
    if (star >= 0) { e8(O_UNPACK); e8(0x80 | g.t.size()); e8(star); }
    else if (g.n > 1 || g.t.size() > 1) { e8(O_UNPACK); e8(g.t.size()); }
    for (auto& t : g.t) storeOne(t, g);
  }
  void exprStmt() {
    uint32_t p0 = code.size();
    std::vector<LV> tg;
    int n = testlist(&tg);
    if (n == 1 && isOp(":")) {  // annotation: x: int [= v]. Not evaluated; class bodies note the name
      advance();
      uint32_t pa = code.size();
      test();
      code.resize(pa);
      if (inCls && fn == clsFn && tg[0].kind == 1) {
        std::vector<uint8_t> tc(code.begin() + p0, code.end());
        code.resize(p0);
        e8(O_CLSANN);
        e16(tg[0].name);
        uint32_t sh = code.size() - p0;
        p0 = code.size();
        code.insert(code.end(), tc.begin(), tc.end());
        tg[0].pos += sh;
        tg[0].start += sh;
      }
      if (!isOp("=")) { code.resize(p0); return; }
    }
    if (isOp("=")) {
      advance();
      // tuple targets and chains: a, b = ..   a = b = ..
      std::vector<Target> groups;
      Target g0;
      g0.t = tg; g0.n = n; g0.p0 = p0;
      g0.code.assign(code.begin() + p0, code.end());
      code.resize(p0);
      groups.push_back(g0);
      for (;;) {
        uint32_t p1 = code.size();
        std::vector<LV> t2;
        int n2 = testlist(&t2);
        if (!isOp("=")) break;
        advance();
        Target g;
        g.t = t2; g.n = n2; g.p0 = p1;
        g.code.assign(code.begin() + p1, code.end());
        code.resize(p1);
        groups.push_back(g);
      }
      if (groups.size() == 1 && n == 1 && tg[0].kind >= 2) {  // a[i] = v / o.x = v: evaluate the target first
        uint32_t p1 = p0;
        std::vector<uint8_t> val(code.begin() + p1, code.end());
        code.resize(p1);
        code.insert(code.end(), g0.code.begin(), g0.code.begin() + (tg[0].pos - p0));
        code.insert(code.end(), val.begin(), val.end());
        if (tg[0].kind == 2) e8(O_STOREIDX); else { e8(O_STOREATTR); e16(tg[0].name); }
        return;
      }
      for (size_t i = 0; i < groups.size(); i++) {
        if (i + 1 < groups.size()) e8(O_DUP);
        storeGroup(groups[i]);
      }
      return;
    }
    if (tok.k == K_OP && tok.s.length() >= 2 && tok.s.endsWith("=") && tok.s != "==" && tok.s != "!=" &&
        tok.s != "<=" && tok.s != ">=") {
      String o = tok.s.substring(0, tok.s.length() - 1);
      uint8_t op;
      if (o == "+") op = A_ADD; else if (o == "-") op = A_SUB; else if (o == "*") op = A_MUL;
      else if (o == "/") op = A_DIV; else if (o == "//") op = A_FDIV; else if (o == "%") op = A_MOD;
      else if (o == "**") op = A_POW; else if (o == "&") op = A_AND; else if (o == "|") op = A_OR;
      else if (o == "^") op = A_XOR; else if (o == ">>") op = A_RSH; else if (o == "<<") op = A_LSH;
      else { fail(F("invalid syntax")); return; }
      advance();
      if (n != 1) { fail(F("illegal expression for augmented assignment")); return; }
      if (tg[0].kind == 1) { test(); bin(op); storeName(tg[0].name); }
      else if (tg[0].kind == 2) {
        code.resize(tg[0].pos);
        e8(O_DUP2);
        e8(O_INDEX);
        test();
        bin(op);
        e8(O_STOREIDX);
      } else if (tg[0].kind == 3) {
        code.resize(tg[0].pos);
        e8(O_DUP);
        e8(O_ATTR); e16(tg[0].name);
        test();
        bin(op);
        e8(O_STOREATTR); e16(tg[0].name);
      } else fail(F("illegal expression for augmented assignment"));
      return;
    }
    e8(O_POP);
  }
  void ifStmt() {
    advance();
    test();
    uint32_t jf = ej(O_JF);
    block();
    std::vector<uint32_t> ends;
    bool done = false;
    while (!bad) {
      if (KW("elif")) {
        ends.push_back(ej(O_JMP));
        patch(jf);
        advance();
        test();
        jf = ej(O_JF);
        block();
      } else if (KW("else")) {
        ends.push_back(ej(O_JMP));
        patch(jf);
        done = true;
        advance();
        block();
        break;
      } else break;
    }
    if (!done) patch(jf);
    for (auto e : ends) patch(e);
  }
  void endLoop() {
    Loop L = loops.back();
    loops.pop_back();
    if (KW("else")) { advance(); block(); }  // runs when the loop was not left by break
    for (auto b : L.brk) patch(b);
  }
  void whileStmt() {
    advance();
    uint32_t top = code.size();
    test();
    uint32_t jf = ej(O_JF);
    loops.push_back({false, top, tries, {}});
    block();
    jumpTo(O_JMP, top);
    patch(jf);
    endLoop();
  }
  void forStmt() {
    advance();
    std::vector<uint16_t> tg;
    targets(tg);
    if (!KW("in")) { fail(F("expected 'in'")); return; }
    advance();
    testlist(nullptr);
    e8(O_ITER);
    uint32_t top = code.size();
    uint32_t ex = ej(O_FORITER);
    storeTargets(tg);
    loops.push_back({true, top, tries, {}});
    block();
    jumpTo(O_JMP, top);
    patch(ex);
    endLoop();
  }
  int16_t constLiteral() {
    bool neg = accept("-");
    Value v;
    if (tok.k == K_NUM) v = tok.isf ? mkFloat(neg ? -tok.fv : tok.fv) : mkInt(neg ? -tok.iv : tok.iv);
    else if (tok.k == K_STR) v = mkStr(tok.s);
    else if (KW("True")) v = mkBool(true);
    else if (KW("False")) v = mkBool(false);
    else if (KW("None")) v = Value();
    else if (isOp("[")) { advance(); if (!isOp("]")) { fail(F("default value must be a constant")); return -1; } newList(v); }
    else if (isOp("{")) { advance(); if (!isOp("}")) { fail(F("default value must be a constant")); return -1; } newDict(v); }
    else if (isOp("(")) { advance(); if (!isOp(")")) { fail(F("default value must be a constant")); return -1; } newList(v, true); }
    else { fail(F("default value must be a constant")); return -1; }
    advance();
    vm.consts.push_back(v);
    return vm.consts.size() - 1;
  }
  void defStmt(int ndec = 0, bool isAsync = false) {
    advance();
    if (tok.k != K_NAME) { fail(F("invalid syntax")); return; }
    uint16_t nm = nameId(tok.s);
    advance();
    expect("(");
    FuncInfo f;
    f.name = nm;
    f.coro = isAsync;
    params(f, ")");
    expect(")");
    if (accept("->")) { uint32_t p0 = code.size(); test(); code.resize(p0); }
    funcBody(f, false, ndec);
    storeName(nm);
  }
  // import of a builtin module, or compiles /lib/<name>.py or <dir>/<name>.py into the program
  void importModule(uint16_t m) {
    String name = vm.names[m];
    // a real built-in module wins; a MicroPython alias (machine -> gpio) only when there is no /lib file
    bool alias = moduleByName(name.c_str()) >= 0;
    if (alias && tblFind(T_MODS, name.c_str()) >= 0) { e8(O_IMPORT); e16(m); return; }
    String rel = name;
    rel.replace(".", "/");
    String path;
    if (gLpyDir.length() && LittleFS.exists(fsJoin(gLpyDir, rel + ".py"))) path = fsJoin(gLpyDir, rel + ".py");
    else if (LittleFS.exists("/lib/" + rel + ".py")) path = "/lib/" + rel + ".py";
    const __FlashStringHelper* rom = path.length() ? nullptr : fsRomLib("/lib/" + rel + ".py");
    if (!path.length() && !rom) { e8(O_IMPORT); e16(m); return; }  // alias, or fails at run time with ImportError
    bool done = false;
    for (auto x : included) if (x == m) done = true;
    if (!done) {
      if (incDepth >= 4) { fail(F("modules nested too deeply")); return; }
      included.push_back(m);
      String src = rom ? String(rom) : fsReadFile(path);
      Lexer sub(src.c_str(), src.length());
      Lexer* sl = lx;
      Tok st = tok, sa = ahead;
      bool sh = hasAhead;
      int sfn = fn;
      bool sc = inCls;
      std::vector<Loop> sloops = loops;
      std::vector<uint16_t> sg = gdecl;
      uint8_t stries = tries;
      lx = &sub;
      hasAhead = false;
      fn = -1;
      inCls = false;
      loops.clear();
      gdecl.clear();
      tries = 0;
      incDepth++;
      advance();
      while (tok.k != K_END && !bad) {
        if (tok.k == K_DEDENT) { advance(); continue; }
        stmt();
      }
      incDepth--;
      if (bad && err.indexOf(F(" in module ")) < 0) err += String(F(" in module ")) + name;
      lx = sl;
      tok = st;
      ahead = sa;
      hasAhead = sh;
      fn = sfn;
      inCls = sc;
      loops = sloops;
      gdecl = sg;
      tries = stries;
    }
    e8(O_USERMOD);
    e16(m);
  }
  void tryStmt() {
    advance();
    // try: A except E: B else: C finally: D
    std::vector<uint8_t> fin;
    uint32_t hf = 0;
    // the finally block is compiled later; reserve a handler for it first
    hf = ej(O_SETUPEXC);
    tries++;
    uint32_t h = ej(O_SETUPEXC);
    tries++;
    block();
    tries--;
    e8(O_POPEXC);
    uint32_t je = ej(O_JMP);
    patch(h);
    std::vector<uint32_t> ends;
    bool any = false;
    while (KW("except") && !bad) {
      advance();
      any = true;
      uint32_t jn = 0xFFFFFFFF;
      if (tok.k == K_NAME && !KW("as")) {
        String en = tok.s;
        advance();
        while (accept(".")) { if (tok.k == K_NAME) en = tok.s; advance(); }
        e8(O_EXCMATCH);
        e16(nameId(en));
        jn = ej(O_JF);
      } else if (isOp("(")) {
        advance();
        int c = 0;
        while (tok.k == K_NAME) {
          String en = tok.s;
          advance();
          while (accept(".")) { if (tok.k == K_NAME) en = tok.s; advance(); }
          e8(O_EXCMATCH);
          e16(nameId(en));
          if (c++) bin(A_OR);
          if (!accept(",")) break;
        }
        expect(")");
        jn = ej(O_JF);
      }
      if (KW("as")) {
        advance();
        storeName(nameId(tok.s));
        advance();
      } else e8(O_POP);
      block();
      ends.push_back(ej(O_JMP));
      if (jn != 0xFFFFFFFF) patch(jn);
    }
    e8(O_RERAISE);  // no except clause matched
    patch(je);
    if (KW("else")) { advance(); block(); }
    for (auto e : ends) patch(e);
    tries--;
    if (KW("finally")) {
      advance();
      e8(O_POPEXC);
      uint32_t fs = code.size();
      block();
      fin.assign(code.begin() + fs, code.end());
      uint32_t jend = ej(O_JMP);
      code[hf - 1] = O_SETUPFIN;
      patch(hf);         // an exception, return, break or continue: run the finally block, then go on
      code.insert(code.end(), fin.begin(), fin.end());
      e8(O_ENDFIN);
      patch(jend);
    } else {
      if (!any) { fail(F("expected 'except' or 'finally'")); return; }
      e8(O_POPEXC);
      uint32_t jend = ej(O_JMP);
      patch(hf);
      e8(O_RERAISE);
      patch(jend);
    }
  }
  void callm(const __FlashStringHelper* m, uint8_t np) { e8(O_CALLM); e16(nameId(String(m))); e8(np); e8(0); }
  // ---------------- match / case. The subject and its parts go into hidden variables __m0, __m1 ..
  // so a failed test just jumps on, with nothing left on the stack.
  uint16_t mtmp(int d) { return nameId(String(F("__m")) + d); }
  void loadT(uint16_t t) { e8(O_LOAD); e16(t); }
  void matchStmt() {
    advance();
    int n = testlist(nullptr);
    (void)n;
    uint16_t t = mtmp(0);
    storeName(t);
    expect(":");
    if (tok.k != K_NL) { fail(F("expected a newline after match")); return; }
    advance();
    if (tok.k != K_INDENT) { fail(F("expected an indented block")); return; }
    advance();
    std::vector<uint32_t> ends;
    while (!bad) {
      while (tok.k == K_NL) advance();
      if (!KW("case")) break;
      advance();
      std::vector<uint32_t> fails;
      pattern(t, 1, fails);
      if (KW("if")) { advance(); test(); fails.push_back(ej(O_JF)); }
      block();
      ends.push_back(ej(O_JMP));
      for (auto f : fails) patch(f);
    }
    if (tok.k == K_DEDENT) advance(); else if (!bad) fail(F("expected 'case'"));
    for (auto e : ends) patch(e);
  }
  // pattern [as name], alternatives with |
  void pattern(uint16_t t, int d, std::vector<uint32_t>& fails) {
    std::vector<uint32_t> oks;
    for (;;) {
      std::vector<uint32_t> f1;
      closedPattern(t, d, f1);
      if (!isOp("|")) { fails.insert(fails.end(), f1.begin(), f1.end()); break; }
      advance();
      oks.push_back(ej(O_JMP));
      for (auto f : f1) patch(f);
    }
    for (auto o : oks) patch(o);
    if (KW("as")) { advance(); loadT(t); storeName(nameId(tok.s)); advance(); }
  }
  void subPattern(uint16_t t, int d, std::vector<uint32_t>& fails) {  // the value on the stack is the subject
    uint16_t t2 = mtmp(d);
    storeName(t2);
    pattern(t2, d + 1, fails);
  }
  void closedPattern(uint16_t t, int d, std::vector<uint32_t>& fails) {
    if (tok.k == K_NUM || tok.k == K_STR || isOp("-") || KW("None") || KW("True") || KW("False")) {
      loadT(t);
      e8(O_CONST);
      e16(constLiteral());
      bin(A_EQ);
      fails.push_back(ej(O_JF));
      return;
    }
    if (isOp("[") || isOp("(")) {  // sequence
      const char* close = isOp("[") ? "]" : ")";
      bool paren = isOp("(");
      advance();
      // first pass: count the items by parsing them into separate code, then emit in order
      std::vector<std::vector<uint8_t>> bodies;
      std::vector<std::vector<uint32_t>> bfails;
      std::vector<int> stars;
      int star = -1, cnt = 0;
      bool comma = false;
      while (!isOp(close) && !bad) {
        if (accept("*")) {
          star = cnt;
          stars.push_back(tok.s == "_" ? -1 : nameId(tok.s));
          advance();
          bodies.emplace_back();
          bfails.emplace_back();
        } else {
          uint32_t p0 = code.size();
          std::vector<uint32_t> f;
          e8(O_NOT);  // placeholder: replaced by the item load below
          pattern(mtmp(d), d + 1, f);
          bodies.emplace_back(code.begin() + p0 + 1, code.end());
          for (auto& x : f) x -= p0 + 1;
          bfails.push_back(f);
          code.resize(p0);
        }
        cnt++;
        if (!accept(",")) break;
        comma = true;
      }
      expect(close);
      if (paren && cnt == 1 && !comma && star < 0) {  // (p): just grouping
        loadT(t);
        storeName(mtmp(d));
        uint32_t base = code.size();
        code.insert(code.end(), bodies[0].begin(), bodies[0].end());
        for (auto f : bfails[0]) fails.push_back(base + f);
        return;
      }
      loadT(t);
      e8(O_MATCHSEQ);
      e8(cnt);
      e8(star < 0 ? 0xFF : star);
      fails.push_back(ej(O_JF));
      int si = 0;
      for (int i = 0; i < cnt; i++) {
        if (i == star) {
          int nm = stars[si++];
          if (nm < 0) continue;
          loadT(t);
          econst(mkInt(i));
          int after = cnt - i - 1;
          if (after) { econst(mkInt(-after)); e8(O_SLICE); e8(4 | 1 | 2); }
          else { e8(O_SLICE); e8(4 | 1); }
          storeName(nm);
          continue;
        }
        loadT(t);
        econst(mkInt(star >= 0 && i > star ? i - cnt : i));
        e8(O_INDEX);
        storeName(mtmp(d));
        uint32_t base = code.size();
        code.insert(code.end(), bodies[i].begin(), bodies[i].end());
        for (auto f : bfails[i]) fails.push_back(base + f);
      }
      return;
    }
    if (isOp("{")) {  // mapping
      advance();
      loadT(t);
      e8(O_MATCHMAP);
      fails.push_back(ej(O_JF));
      while (!isOp("}") && !bad) {
        int16_t k = constLiteral();
        expect(":");
        e8(O_CONST); e16(k);
        loadT(t);
        bin(A_IN);
        fails.push_back(ej(O_JF));
        loadT(t);
        e8(O_CONST); e16(k);
        e8(O_INDEX);
        subPattern(t, d, fails);
        if (!accept(",")) break;
      }
      expect("}");
      return;
    }
    if (tok.k != K_NAME) { fail(F("invalid pattern")); return; }
    String nm = tok.s;
    advance();
    if (!isOp(".") && !isOp("(")) {  // capture (or _ : anything)
      if (nm != "_") { loadT(t); storeName(nameId(nm)); }
      return;
    }
    // a value (Color.RED) or a class (Point(...), str())
    uint32_t c0 = code.size();
    loadT(nameId(nm));
    while (accept(".")) { e8(O_ATTR); e16(nameId(tok.s)); advance(); }
    std::vector<uint8_t> cls(code.begin() + c0, code.end());
    if (!accept("(")) {
      code.resize(c0);
      loadT(t);
      code.insert(code.end(), cls.begin(), cls.end());
      bin(A_EQ);
      fails.push_back(ej(O_JF));
      return;
    }
    code.resize(c0);
    loadT(t);
    code.insert(code.end(), cls.begin(), cls.end());
    e8(O_MATCHCLS);
    fails.push_back(ej(O_JF));
    int pos = 0;
    while (!isOp(")") && !bad) {
      if (tok.k == K_NAME && peek().k == K_OP && ahead.s == "=") {  // x=pattern
        uint16_t an = nameId(tok.s);
        advance();
        advance();
        loadT(t);
        e8(O_ATTR);
        e16(an);
      } else {
        loadT(t);
        code.insert(code.end(), cls.begin(), cls.end());
        econst(mkInt(pos++));
        e8(O_MATCHPOS);
      }
      subPattern(t, d, fails);
      if (!accept(",")) break;
    }
    expect(")");
  }
  void withStmt() {
    advance();
    test();  // ctx
    e8(O_DUP);
    callm(F("__enter__"), 0);
    if (KW("as")) {
      advance();
      storeName(nameId(tok.s));
      advance();
    } else e8(O_POP);
    uint32_t hf = ej(O_SETUPFIN);
    tries++;
    block();
    tries--;
    e8(O_POPEXC);
    for (int i = 0; i < 3; i++) econst(Value());
    callm(F("__exit__"), 3);
    e8(O_POP);
    uint32_t je = ej(O_JMP);
    patch(hf);  // ctx X
    e8(O_SWAP);
    e8(O_EXCARGS);
    callm(F("__exit__"), 3);
    e8(O_WITHEND);
    uint32_t jn = ej(O_JF);
    e8(O_POP);  // __exit__ returned true: the exception is swallowed
    uint32_t je2 = ej(O_JMP);
    patch(jn);
    e8(O_ENDFIN);
    patch(je);
    patch(je2);
  }
};

static String gCompErr;
static uint16_t gCompErrLine;
static bool compileProg(LpyVM& vm, const String& src, String& err) {
  Lexer L(src.c_str(), src.length());
  Comp c(vm, &L);
  c.advance();
  while (c.tok.k != K_END && !c.bad) {
    if (c.tok.k == K_DEDENT) { c.advance(); continue; }
    c.stmt();
  }
  if (!c.bad && !c.gotos.empty() && !c.resolveGotos()) c.errLine = 0;
  c.e8(O_END);
  vm.awaitPc = vm.code.size();  // a task that runs a plain awaitable: await it, then end
  c.e8(O_AWAIT);
  vm.taskEndPc = vm.code.size();
  c.e8(O_TASKEND);
  vm.schedPc = vm.code.size();  // nothing to run: the scheduler waits here
  c.e8(O_ASCHED);
  if (c.bad) {
    err = String(F("SyntaxError: ")) + c.err + F(" (line ") + String(c.errLine) + ")";
    gCompErr = c.err;
    gCompErrLine = c.errLine;
    return false;
  }
  if (vm.code.size() > 60000) { err = F("program too large"); return false; }
  Value undef;
  undef.t = T_UNDEF;
  vm.globals.assign(vm.names.size(), undef);
  vm.mcache.assign(vm.names.size(), -2);
  vm.code.shrink_to_fit();
  vm.consts.shrink_to_fit();
  return true;
}

// ============================================================ runtime
static inline uint16_t rd16(LpyVM& vm) {
  uint16_t v = vm.code[vm.pc] | (vm.code[vm.pc + 1] << 8);
  vm.pc += 2;
  return v;
}

static const size_t STACK_MAX = 300;  // vm.stack has this much reserved, so pointers into it stay valid
static void push(LpyVM& vm, const Value& v) {
  if (vm.stack.size() >= STACK_MAX) { lfail(vm, F("MemoryError"), F("stack overflow")); return; }
  vm.stack.push_back(v);
}
static void pushm(LpyVM& vm, Value&& v) {
  if (vm.stack.size() >= STACK_MAX) { lfail(vm, F("MemoryError"), F("stack overflow")); return; }
  vm.stack.push_back(std::move(v));
}
static Value pop(LpyVM& vm) {
  Value v = std::move(vm.stack.back());
  vm.stack.pop_back();
  return v;
}

static String resolvePath(LpyVM& vm, const Value& p) {
  return fsResolve(vm.ctx->cwd, homeOf(vm.ctx->user), toStr(p));
}

static bool arith(LpyVM& vm, uint8_t op, const Value& a, const Value& b, Value& r) {
  if ((a.t == T_INST || b.t == T_INST) && op != A_EQ && op != A_NE && op < A_IN) {
    static const char* const DN[] = {"__add__", "__sub__", "__mul__", "__truediv__", "__floordiv__", "__mod__",
                                     "__pow__", "__lshift__", "__rshift__", "__and__", "__or__", "__xor__",
                                     "", "", "__lt__", "__le__", "__gt__", "__ge__"};
    Value bb = b, aa = a;
    if (a.t == T_INST && DN[op][0] && dunder(vm, a, DN[op], &bb, 1, r)) return !vm.err;
    if (b.t == T_INST && op <= A_XOR) {  // reflected: __radd__ ...
      String rn = String("__r") + (DN[op] + 2);
      if (dunder(vm, b, rn.c_str(), &aa, 1, r)) return !vm.err;
    }
    if (op == A_GT && b.t == T_INST && dunder(vm, b, "__lt__", &aa, 1, r)) return !vm.err;
  }
  if (a.t == T_LIST && b.t == T_LIST && (LST(a)->set || LST(b)->set) &&
      (op == A_OR || op == A_AND || op == A_SUB || op == A_XOR || op == A_LE || op == A_GE || op == A_LT || op == A_GT)) {
    ListObj *x = LST(a), *y = LST(b);
    if (op == A_LE || op == A_LT || op == A_GE || op == A_GT) {
      ListObj *small = (op == A_LE || op == A_LT) ? x : y, *big = small == x ? y : x;
      bool sub = true;
      for (auto& e : small->v) if (!setHas(big, e)) { sub = false; break; }
      if (op == A_LT || op == A_GT) sub = sub && small->v.size() < big->v.size();
      r = mkBool(sub);
      return true;
    }
    Value out;
    ListObj* o = newList(out);
    o->set = true;
    if (op == A_OR) { o->v = x->v; for (auto& e : y->v) setAdd(o, e); }
    else if (op == A_AND) { for (auto& e : x->v) if (setHas(y, e)) o->v.push_back(e); }
    else if (op == A_SUB) { for (auto& e : x->v) if (!setHas(y, e)) o->v.push_back(e); }
    else { for (auto& e : x->v) if (!setHas(y, e)) o->v.push_back(e); for (auto& e : y->v) if (!setHas(x, e)) o->v.push_back(e); }
    r = out;
    return true;
  }
  if (op == A_OR && a.t == T_DICT && b.t == T_DICT) {
    DictObj* d = newDict(r);
    d->k = DCT(a)->k; d->v = DCT(a)->v;
    for (size_t i = 0; i < DCT(b)->k.size(); i++) dictSet(d, DCT(b)->k[i], DCT(b)->v[i]);
    return true;
  }
  switch (op) {
    case A_EQ: r = mkBool(eqv(a, b)); return true;
    case A_NE: r = mkBool(!eqv(a, b)); return true;
    case A_LT: r = mkBool(cmpv(vm, a, b) < 0); return true;
    case A_LE: r = mkBool(cmpv(vm, a, b) <= 0); return true;
    case A_GT: r = mkBool(cmpv(vm, a, b) > 0); return true;
    case A_GE: r = mkBool(cmpv(vm, a, b) >= 0); return true;
    case A_IN: case A_NOTIN: {
      bool f = false;
      if (b.t == T_STR) {
        if (a.t != T_STR) { TYPEERR(F("'in <string>' requires string as left operand")); return false; }
        f = SSTR(b).indexOf(SSTR(a)) >= 0;
      } else if (b.t == T_LIST) {
        for (auto& x : LST(b)->v) if (eqv(x, a)) { f = true; break; }
      } else if (b.t == T_DICT) {
        f = dictFind(DCT(b), a) >= 0;
      } else if (b.t == T_SHELF) {
        Value tmp;
        f = shelfGet(vm, SH(b), a, tmp);
        if (vm.err) return false;
      } else if (b.t == T_INST) {
        Value rr, aa = a;
        if (dunder(vm, b, "__contains__", &aa, 1, rr)) f = truthy(rr);
        else { std::vector<Value> v; if (!toVec(vm, b, v)) return false; for (auto& x : v) if (eqv(x, a)) { f = true; break; } }
      } else if (b.t == T_RANGE && isNum(a)) {
        RangeObj* rg = (RangeObj*)b.u.o;
        int32_t v = asI(a);
        f = (rg->s > 0 ? (v >= rg->a && v < rg->b) : (v <= rg->a && v > rg->b)) && ((v - rg->a) % rg->s == 0);
      } else { TYPEERR(String(F("argument of type '")) + typeName(b) + F("' is not iterable")); return false; }
      r = mkBool(op == A_IN ? f : !f);
      return true;
    }
  }
  if (isIntish(a) && isIntish(b)) {
    int64_t x = a.u.i, y = b.u.i, z;
    switch (op) {
      case A_ADD: z = x + y; break;
      case A_SUB: z = x - y; break;
      case A_MUL: z = x * y; break;
      case A_DIV:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("division by zero")); return false; }
        r = mkFloat((float)x / (float)y);
        return true;
      case A_FDIV:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("integer division by zero")); return false; }
        z = x / y;
        if ((x % y != 0) && ((x < 0) != (y < 0))) z--;
        break;
      case A_MOD:
        if (!y) { lfail(vm, F("ZeroDivisionError"), F("integer modulo by zero")); return false; }
        z = x % y;
        if (z != 0 && ((z < 0) != (y < 0))) z += y;
        break;
      case A_POW:
        if (y < 0) { r = mkFloat(powf(x, y)); return true; }
        z = 1;
        while (y-- > 0) {
          z *= x;
          if (z > 2147483647LL || z < -2147483648LL) { r = mkFloat(powf(a.u.i, b.u.i)); return true; }
        }
        break;
      case A_LSH: z = (int32_t)((uint32_t)x << (y & 31)); break;
      case A_RSH: z = x >> (y & 31); break;
      case A_AND: z = x & y; break;
      case A_OR: z = x | y; break;
      case A_XOR: z = x ^ y; break;
      default: z = 0;
    }
    if (z > 2147483647LL || z < -2147483648LL) r = mkFloat((float)z);
    else r = mkInt((int32_t)z);
    return true;
  }
  if (isNum(a) && isNum(b)) {
    float x = asF(a), y = asF(b);
    switch (op) {
      case A_ADD: r = mkFloat(x + y); return true;
      case A_SUB: r = mkFloat(x - y); return true;
      case A_MUL: r = mkFloat(x * y); return true;
      case A_DIV: case A_FDIV: case A_MOD:
        if (y == 0) { lfail(vm, F("ZeroDivisionError"), F("float division by zero")); return false; }
        if (op == A_DIV) r = mkFloat(x / y);
        else if (op == A_FDIV) r = mkFloat(floorf(x / y));
        else { float m = fmodf(x, y); if (m != 0 && ((m < 0) != (y < 0))) m += y; r = mkFloat(m); }
        return true;
      case A_POW: r = mkFloat(powf(x, y)); return true;
    }
  }
  if (op == A_ADD && a.t == T_STR && b.t == T_STR) { r = mkStr(SSTR(a) + SSTR(b)); return true; }
  if (op == A_ADD && a.t == T_LIST && b.t == T_LIST) {
    std::vector<Value> v = LST(a)->v;
    v.insert(v.end(), LST(b)->v.begin(), LST(b)->v.end());
    r = listFrom(std::move(v), LST(a)->tuple);
    return true;
  }
  if (op == A_MUL && (a.t == T_STR || a.t == T_LIST) && isIntish(b)) return arith(vm, op, b, a, r);
  if (op == A_MUL && isIntish(a) && b.t == T_STR) {
    String s;
    for (int i = 0; i < a.u.i && s.length() < 8192; i++) s += SSTR(b);
    r = mkStr(s);
    return true;
  }
  if (op == A_MUL && isIntish(a) && b.t == T_LIST) {
    std::vector<Value> v;
    for (int i = 0; i < a.u.i && v.size() < lpyMaxItems(); i++) v.insert(v.end(), LST(b)->v.begin(), LST(b)->v.end());
    r = listFrom(std::move(v), LST(b)->tuple);
    return true;
  }
  if (op == A_MOD && a.t == T_STR) { r = mkStr(fmtPercent(vm, SSTR(a), b)); return !vm.err; }
  static const char* const OPN[] = {"+", "-", "*", "/", "//", "%", "**", "<<", ">>", "&", "|", "^"};
  TYPEERR(String(F("unsupported operand type(s) for ")) + (op < 12 ? OPN[op] : "?") + F(": '") + typeName(a) +
          F("' and '") + typeName(b) + "'");
  return false;
}

static bool normIndex(LpyVM& vm, const Value& idx, int32_t len, int32_t& i, const __FlashStringHelper* what) {
  if (!isIntish(idx)) { TYPEERR(String(what) + F(" indices must be integers")); return false; }
  i = idx.u.i;
  if (i < 0) i += len;
  if (i < 0 || i >= len) { lfail(vm, F("IndexError"), String(what) + F(" index out of range")); return false; }
  return true;
}

// class Color(Enum): its plain attributes become members with .name and .value (ann: their order)
static void enumClass(LpyVM& vm, const Value& cv) {
  ClassObj* c = CLS(cv);
  bool isEnum = false;
  for (Value b = c->base; b.t == T_CLASS && !isEnum; b = CLS(b)->base) isEnum = vm.names[CLS(b)->name] == F("Enum");
  if (!isEnum) return;
  c->en = true;
  c->ann.clear();
  int32_t next = 1;
  uint16_t nName = rtName(vm, F("name")), nValue = rtName(vm, F("value"));
  for (size_t i = 0; i < c->a.k.size(); i++) {
    Value& v = c->a.v[i];
    if (vm.names[c->a.k[i]][0] == '_' || isFunc(v) || v.t == T_WRAP || v.t == T_CLASS) continue;
    if (v.t == T_INST && INST(v)->cls.t == T_CLASS && vm.names[CLS(INST(v)->cls)->name] == F("auto")) v = mkInt(next);
    if (v.t == T_INT) next = v.u.i + 1;
    InstObj* in = new InstObj();
    Value m = mkObj(T_INST, in);
    in->cls = cv;
    in->a.set(nName, mkStr(vm.names[c->a.k[i]]));
    in->a.set(nValue, v);
    v = m;
    c->ann.push_back(c->a.k[i]);
  }
}
static bool enumMembers(const Value& cv, std::vector<Value>& out) {
  if (cv.t != T_CLASS || !CLS(cv)->en) return false;
  for (auto k : CLS(cv)->ann) { Value* m = CLS(cv)->a.find(k); if (m) out.push_back(*m); }
  return true;
}

static void getIndex(LpyVM& vm, const Value& o, const Value& idx, Value& r) {
  int32_t i;
  if (o.t == T_CLASS && CLS(o)->en) {  // Color['RED']
    Value* m = CLS(o)->a.find(rtName(vm, toStr(idx)));
    if (m) r = *m; else lfail(vm, F("KeyError"), toStr(idx));
    return;
  }
  switch (o.t) {
    case T_LIST:
      if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) r = LST(o)->v[i];
      return;
    case T_STR: {
      const String& s = SSTR(o);
      if (normIndex(vm, idx, u8len(s), i, F("string"))) r = mkStr(s.substring(u8off(s, i), u8off(s, i + 1)));
      return;
    }
    case T_DICT: {
      int k = dictFind(DCT(o), idx);
      if (k >= 0) { r = DCT(o)->v[k]; return; }
      if (DCT(o)->dflt.t != T_NONE) {  // defaultdict / Counter
        Value d;
        if (DCT(o)->dflt.t == T_INT) d = DCT(o)->dflt;
        else if (!callValue(vm, DCT(o)->dflt, nullptr, 0, d)) return;
        dictSet(DCT(o), idx, d);
        r = d;
        return;
      }
      lfail(vm, F("KeyError"), toRepr(idx));
      return;
    }
    case T_SHELF:
      if (!shelfGet(vm, SH(o), idx, r) && !vm.err) lfail(vm, F("KeyError"), toRepr(idx));
      return;
    case T_INST: {
      Value ii = idx;
      if (dunder(vm, o, "__getitem__", &ii, 1, r)) return;
      std::vector<Value> v;
      if (!vm.err && toVec(vm, o, v)) { if (normIndex(vm, idx, v.size(), i, F("tuple"))) r = v[i]; }
      return;
    }
    case T_RANGE: {
      RangeObj* rg = (RangeObj*)o.u.o;
      if (normIndex(vm, idx, rangeLen(rg), i, F("range"))) r = mkInt(rg->a + i * rg->s);
      return;
    }
  }
  TYPEERR(String("'") + typeName(o) + F("' object is not subscriptable"));
}

static void setIndex(LpyVM& vm, const Value& o, const Value& idx, const Value& v) {
  int32_t i;
  if (o.t == T_LIST && !LST(o)->tuple) {
    if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) LST(o)->v[i] = v;
    return;
  }
  if (o.t == T_DICT) { dictSet(DCT(o), idx, v); return; }
  if (o.t == T_SHELF) { shelfSet(vm, SH(o), idx, &v); return; }
  if (o.t == T_INST) {
    Value a2[2] = {idx, v}, r;
    if (dunder(vm, o, "__setitem__", a2, 2, r)) return;
  }
  TYPEERR(String("'") + typeName(o) + F("' object does not support item assignment"));
}

static void delIndex(LpyVM& vm, const Value& o, const Value& idx) {
  int32_t i;
  if (o.t == T_SHELF) { shelfSet(vm, SH(o), idx, nullptr); return; }
  if (o.t == T_LIST && !LST(o)->tuple) {
    if (normIndex(vm, idx, LST(o)->v.size(), i, F("list"))) LST(o)->v.erase(LST(o)->v.begin() + i);
    return;
  }
  if (o.t == T_DICT) {
    int k = dictFind(DCT(o), idx);
    if (k < 0) { lfail(vm, F("KeyError"), toRepr(idx)); return; }
    DCT(o)->k.erase(DCT(o)->k.begin() + k);
    DCT(o)->v.erase(DCT(o)->v.begin() + k);
    dictDirty(DCT(o));
    return;
  }
  TYPEERR(String("'") + typeName(o) + F("' object does not support item deletion"));
}

static void sliceOf(LpyVM& vm, const Value& o, const Value& lo, const Value& hi, const Value& stp, Value& r) {
  int32_t n;
  if (o.t == T_LIST) n = LST(o)->v.size();
  else if (o.t == T_STR) n = u8len(SSTR(o));
  else { TYPEERR(String("'") + typeName(o) + F("' object is not subscriptable")); return; }
  int32_t st = stp.t == T_NONE ? 1 : asI(stp);
  if (!st) { VALERR(F("slice step cannot be zero")); return; }
  int32_t a, b;
  if (st > 0) {
    a = lo.t == T_NONE ? 0 : asI(lo);
    b = hi.t == T_NONE ? n : asI(hi);
    if (a < 0) a += n;
    if (b < 0) b += n;
    a = constrain(a, 0, n);
    b = constrain(b, 0, n);
  } else {
    a = lo.t == T_NONE ? n - 1 : asI(lo);
    b = hi.t == T_NONE ? -1 : asI(hi);
    if (lo.t != T_NONE && a < 0) a += n;
    if (hi.t != T_NONE && b < 0) b += n;
    a = constrain(a, -1, n - 1);
    b = constrain(b, -1, n - 1);
  }
  if (o.t == T_STR && st == 1) {
    const String& s = SSTR(o);
    r = mkStr(b > a ? s.substring(u8off(s, a), u8off(s, b)) : String());
    return;
  }
  std::vector<Value> items;
  if (o.t == T_STR) { if (!toVec(vm, o, items)) return; }
  const std::vector<Value>& src = o.t == T_STR ? items : LST(o)->v;
  std::vector<Value> v;
  for (int32_t i = a; st > 0 ? i < b : i > b; i += st) v.push_back(src[i]);
  if (o.t == T_STR) {
    String t;
    for (auto& x : v) t += SSTR(x);
    r = mkStr(t);
  } else r = listFrom(std::move(v), LST(o)->tuple);
}

// keyword arguments of the current call
struct KwArgs {
  LpyVM& vm;
  uint8_t n;
  const uint16_t* ids;
  Value* vals;
  const Value* get(const char* name) const {
    for (int i = 0; i < n; i++)
      if (vm.names[ids[i]] == name) return &vals[i];
    return nullptr;
  }
};

// enumerate / zip / map / filter over a generator or iterator: a lazy iterator (it may never end)
static bool lazyIter(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  int a0 = id == F_map || id == F_filter ? 1 : 0, e = id == F_enumerate ? 1 : n;
  bool lazy = false;
  for (int i = a0; i < e && i < n; i++) lazy |= a[i].t == T_GEN || a[i].t == T_ITER;
  if (!lazy) return false;
  IterObj* it = new IterObj();
  r = mkObj(T_ITER, it);
  it->kind = id == F_enumerate ? 1 : id == F_zip ? 2 : id == F_map ? 3 : 4;
  if (a0) it->fn = a[0];
  if (id == F_enumerate) { const Value* st = kw.get("start"); it->i = n > 1 ? asI(a[1]) : st ? asI(*st) : 0; }
  for (int i = a0; i < e && i < n; i++) { Value x; if (!makeIter(vm, a[i], x)) return true; it->its.push_back(x); }
  return true;
}

static void insertionSort(LpyVM& vm, std::vector<Value>& v, bool rev) {
  for (size_t i = 1; i < v.size() && !vm.err; i++) {
    Value x = v[i];
    size_t j = i;
    while (j > 0) {
      int c = cmpv(vm, v[j - 1], x);
      if (vm.err) return;
      if (rev ? c >= 0 : c <= 0) break;
      v[j] = v[j - 1];
      j--;
    }
    v[j] = x;
  }
}

static String strFormat(LpyVM& vm, const String& f, Value* a, int n, const KwArgs& kw) {
  String o;
  int auto_i = 0;
  for (unsigned i = 0; i < f.length(); i++) {
    char c = f[i];
    if (c == '{' && i + 1 < f.length() && f[i + 1] == '{') { o += '{'; i++; continue; }
    if (c == '}' && i + 1 < f.length() && f[i + 1] == '}') { o += '}'; i++; continue; }
    if (c != '{') { o += c; continue; }
    int e = f.indexOf('}', i);
    if (e < 0) { VALERR(F("single '{' encountered in format string")); return o; }
    String field = f.substring(i + 1, e), spec;
    int colon = field.indexOf(':');
    if (colon >= 0) { spec = field.substring(colon + 1); field.remove(colon); }
    const Value* v = nullptr;
    if (field.length() == 0) { if (auto_i < n) v = &a[auto_i++]; }
    else if (isdigit(field[0])) { int k = field.toInt(); if (k < n) v = &a[k]; }
    else v = kw.get(field.c_str());
    if (!v) { lfail(vm, F("IndexError"), F("format argument missing")); return o; }
    o += fmtSpec(vm, *v, spec);
    i = e;
  }
  return o;
}

static String stripChars(const String& s, const Value* chars, bool left, bool right) {
  const char* set = (chars && chars->t == T_STR) ? SSTR(*chars).c_str() : " \t\r\n\f\v";
  int a = 0, b = s.length();
  if (left) while (a < b && strchr(set, s[a])) a++;
  if (right) while (b > a && strchr(set, s[b - 1])) b--;
  return s.substring(a, b);
}

static int32_t utf8Decode(const String& s) {
  if (!s.length()) return 0;
  uint8_t c = s[0];
  if (c < 0x80) return c;
  int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
  int32_t cp = c & (0x3F >> n);
  for (int i = 1; i <= n && i < (int)s.length(); i++) cp = (cp << 6) | (s[i] & 0x3F);
  return cp;
}
static String utf8Encode(int32_t cp) {
  String s;
  if (cp < 0x80) s += (char)cp;
  else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) {
    s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
  } else {
    s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F));
    s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F));
  }
  return s;
}

static void doSleep(LpyVM& vm, float ms) {
  if (ms < 0) ms = 0;
  vm.sleepMs = (uint32_t)ms;
  vm.yieldReq = true;
  vm.signal = true;
}


// ============================================================ json
static void jsonStr(String& o, const String& s) {
  o += '"';
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '"': o += F("\\\""); break;
      case '\\': o += F("\\\\"); break;
      case '\n': o += F("\\n"); break;
      case '\r': o += F("\\r"); break;
      case '\t': o += F("\\t"); break;
      default:
        if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += c;
    }
  }
  o += '"';
}
static void jsonDump(LpyVM& vm, String& o, const Value& v, int indent, int level) {
  if (o.length() > (lcHasPsram() ? 200000u : 16000u)) { lfail(vm, F("MemoryError"), F("JSON too large")); return; }
  auto newl = [&](int lv) {
    if (indent < 0) return;
    o += '\n';
    for (int i = 0; i < indent * lv; i++) o += ' ';
  };
  switch (v.t) {
    case T_NONE: o += F("null"); return;
    case T_BOOL: o += v.u.i ? F("true") : F("false"); return;
    case T_INT: case T_FLOAT: reprTo(o, v, false); return;
    case T_STR: jsonStr(o, SSTR(v)); return;
    case T_LIST: {
      ListObj* l = LST(v);
      o += '[';
      for (size_t i = 0; i < l->v.size() && !vm.err; i++) {
        if (i) o += indent < 0 ? F(", ") : F(",");
        newl(level + 1);
        jsonDump(vm, o, l->v[i], indent, level + 1);
      }
      if (!l->v.empty()) newl(level);
      o += ']';
      return;
    }
    case T_DICT: {
      DictObj* d = DCT(v);
      o += '{';
      for (size_t i = 0; i < d->k.size() && !vm.err; i++) {
        if (i) o += indent < 0 ? F(", ") : F(",");
        newl(level + 1);
        jsonStr(o, toStr(d->k[i]));
        o += F(": ");
        jsonDump(vm, o, d->v[i], indent, level + 1);
      }
      if (!d->k.empty()) newl(level);
      o += '}';
      return;
    }
    case T_INST: {
      ClassObj* c = INST(v)->cls.t == T_CLASS ? CLS(INST(v)->cls) : nullptr;
      if (c && !c->fields.empty()) {
        std::vector<Value> vals;
        toVec(vm, v, vals);
        jsonDump(vm, o, listFrom(std::move(vals)), indent, level);
        return;
      }
    }  // fall through
    default:
      TYPEERR(String(F("Object of type ")) + typeName(v) + F(" is not JSON serializable"));
  }
}
struct JsonP {
  LpyVM& vm;
  const char* p;
  const char* e;
  int depth = 0;
  void ws() { while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++; }
  bool bad(const char* m) { if (!vm.err) lfail(vm, F("ValueError"), String(F("JSON: ")) + m); return false; }
  bool str(String& out) {
    p++;
    while (p < e && *p != '"') {
      if (*p == '\\' && p + 1 < e) {
        p++;
        switch (*p) {
          case 'n': out += '\n'; break;
          case 't': out += '\t'; break;
          case 'r': out += '\r'; break;
          case 'b': out += '\b'; break;
          case 'f': out += '\f'; break;
          case 'u': {
            if (e - p < 5) return bad("bad \\u escape");
            char h[5] = {p[1], p[2], p[3], p[4], 0};
            int32_t cp = strtol(h, nullptr, 16);
            p += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && e - p > 6 && p[1] == '\\' && p[2] == 'u') {
              char h2[5] = {p[3], p[4], p[5], p[6], 0};
              int32_t lo = strtol(h2, nullptr, 16);
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              p += 6;
            }
            out += utf8Encode(cp);
            break;
          }
          default: out += *p;
        }
        p++;
      } else out += *p++;
    }
    if (p >= e) return bad("unterminated string");
    p++;
    return true;
  }
  bool val(Value& r) {
    if (++depth > 20) return bad("nested too deeply");
    ws();
    if (p >= e) return bad("unexpected end");
    bool ok = true;
    if (*p == '{') {
      p++;
      DictObj* d = newDict(r);
      ws();
      if (p < e && *p == '}') p++;
      else for (;;) {
        ws();
        if (p >= e || *p != '"') { ok = bad("expected a key"); break; }
        String k;
        if (!str(k)) { ok = false; break; }
        ws();
        if (p >= e || *p != ':') { ok = bad("expected ':'"); break; }
        p++;
        Value v;
        if (!val(v)) { ok = false; break; }
        dictSet(d, mkStr(k), v);
        ws();
        if (p < e && *p == ',') { p++; continue; }
        if (p < e && *p == '}') { p++; break; }
        ok = bad("expected ',' or '}'");
        break;
      }
    } else if (*p == '[') {
      p++;
      ListObj* l = newList(r);
      ws();
      if (p < e && *p == ']') p++;
      else for (;;) {
        Value v;
        if (!val(v)) { ok = false; break; }
        l->v.push_back(v);
        ws();
        if (p < e && *p == ',') { p++; continue; }
        if (p < e && *p == ']') { p++; break; }
        ok = bad("expected ',' or ']'");
        break;
      }
    } else if (*p == '"') {
      String s;
      ok = str(s);
      r = mkStr(s);
    } else if (!strncmp(p, "true", 4)) { p += 4; r = mkBool(true); }
    else if (!strncmp(p, "false", 5)) { p += 5; r = mkBool(false); }
    else if (!strncmp(p, "null", 4)) { p += 4; r = Value(); }
    else if (*p == '-' || isdigit((unsigned char)*p)) {
      const char* st = p;
      bool fl = false;
      if (*p == '-') p++;
      while (p < e && (isdigit((unsigned char)*p) || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) {
        if (*p == '.' || *p == 'e' || *p == 'E') fl = true;
        p++;
      }
      String num;
      num.concat(st, p - st);
      if (!fl) {
        long long v = strtoll(num.c_str(), nullptr, 10);
        if (v > 2147483647LL || v < -2147483648LL) r = mkFloat((float)v); else r = mkInt((int32_t)v);
      } else r = mkFloat(strtof(num.c_str(), nullptr));
    } else ok = bad("unexpected character");
    depth--;
    return ok;
  }
};
static bool jsonLoads(LpyVM& vm, const String& s, Value& r) {
  JsonP jp{vm, s.c_str(), s.c_str() + s.length()};
  if (!jp.val(r)) return false;
  jp.ws();
  if (jp.p != jp.e) return jp.bad("extra data");
  return true;
}

// ============================================================ re (backtracking regex)
// Supports . ^ $ * + ? {m,n} lazy ?, [...] [^...], \d \w \s \D \W \S \b \B, (...) (?:...) (?P<name>...),
// alternation |, flags re.I and re.M.
struct RNode {
  uint8_t t;          // 0 char 1 any 2 class 3 bol 4 eol 5 wordb 6 nwordb 7 group
  bool neg = false, lazy = false;
  char c = 0;
  int16_t min = 1, max = 1;
  int8_t grp = -1;    // capture index for groups
  String cls;         // class: pairs of range bounds, plus escape letters prefixed by '\\'
  std::vector<std::vector<int16_t>> alts;
};
struct Regex {
  std::vector<RNode> n;
  std::vector<int16_t> top;
  int ngroups = 0;
  std::vector<String> names;
  bool icase = false, multi = false;
  String err;
  const char* p;
  const char* e;
  void seq(std::vector<int16_t>& out) {
    while (p < e && *p != '|' && *p != ')') {
      RNode nd;
      char c = *p++;
      if (c == '.') nd.t = 1;
      else if (c == '^') { nd.t = 3; }
      else if (c == '$') { nd.t = 4; }
      else if (c == '[') {
        nd.t = 2;
        if (p < e && *p == '^') { nd.neg = true; p++; }
        bool first = true;
        while (p < e && (*p != ']' || first)) {
          first = false;
          char a = *p++;
          if (a == '\\' && p < e) {
            char x = *p++;
            if (strchr("dwsDWS", x)) { nd.cls += '\\'; nd.cls += x; continue; }
            a = x == 'n' ? '\n' : x == 't' ? '\t' : x == 'r' ? '\r' : x;
          }
          char b = a;
          if (p + 1 < e && *p == '-' && p[1] != ']') {
            p++;
            b = *p++;
            if (b == '\\' && p < e) b = *p++;
          }
          nd.cls += a;
          nd.cls += b;
        }
        if (p >= e) { err = F("unterminated character set"); return; }
        p++;
      } else if (c == '(') {
        nd.t = 7;
        if (p + 1 < e && *p == '?' && p[1] == ':') p += 2;
        else if (p + 2 < e && *p == '?' && p[1] == 'P' && p[2] == '<') {
          p += 3;
          String nm;
          while (p < e && *p != '>') nm += *p++;
          p++;
          nd.grp = ++ngroups;
          while ((int)names.size() < ngroups) names.push_back(String());
          names[ngroups - 1] = nm;
        } else nd.grp = ++ngroups;
        for (;;) {
          std::vector<int16_t> s;
          seq(s);
          nd.alts.push_back(s);
          if (p < e && *p == '|') { p++; continue; }
          break;
        }
        if (p >= e || *p != ')') { err = F("missing )"); return; }
        p++;
      } else if (c == '\\' && p < e) {
        char x = *p++;
        if (x == 'b') nd.t = 5;
        else if (x == 'B') nd.t = 6;
        else if (strchr("dwsDWS", x)) { nd.t = 2; nd.cls += '\\'; nd.cls += x; }
        else { nd.t = 0; nd.c = x == 'n' ? '\n' : x == 't' ? '\t' : x == 'r' ? '\r' : x; }
      } else if (c == '*' || c == '+' || c == '?') { err = F("nothing to repeat"); return; }
      else { nd.t = 0; nd.c = c; }
      // quantifier
      if (p < e && (*p == '*' || *p == '+' || *p == '?' || *p == '{')) {
        if (nd.t >= 3 && nd.t <= 6) { err = F("nothing to repeat"); return; }
        char q = *p;
        if (q == '{') {
          const char* s = p + 1;
          int a = 0, b = -1;
          bool ok = isdigit((unsigned char)*s);
          while (s < e && isdigit((unsigned char)*s)) a = a * 10 + (*s++ - '0');
          if (s < e && *s == ',') { s++; if (s < e && isdigit((unsigned char)*s)) { b = 0; while (s < e && isdigit((unsigned char)*s)) b = b * 10 + (*s++ - '0'); } else b = 30000; }
          else b = a;
          if (ok && s < e && *s == '}') { nd.min = a; nd.max = b; p = s + 1; }
          else q = 0;  // literal '{'
        } else {
          p++;
          nd.min = q == '+' ? 1 : 0;
          nd.max = q == '?' ? 1 : 30000;
        }
        if (q && p < e && *p == '?') { nd.lazy = true; p++; }
      }
      n.push_back(nd);
      out.push_back(n.size() - 1);
    }
  }
  bool compile(const String& pat, int flags) {
    icase = flags & 2;
    multi = flags & 8;
    p = pat.c_str();
    e = p + pat.length();
    RNode root;
    root.t = 7;
    root.grp = 0;
    for (;;) {
      std::vector<int16_t> s;
      seq(s);
      root.alts.push_back(s);
      if (err.length()) return false;
      if (p < e && *p == '|') { p++; continue; }
      break;
    }
    if (p < e) { err = F("unbalanced parenthesis"); return false; }
    n.push_back(root);
    top.push_back(n.size() - 1);
    return true;
  }
};
struct RCont {  // what to match after the current node
  uint8_t kind;   // 0 seq 1 group end 2 group repeat
  const std::vector<int16_t>* seq;
  int idx;
  int node;
  int count;
  int start;
  const RCont* next;
};
struct RMatch {
  const Regex& re;
  const char* s;
  int len;
  int caps[2 * 20];
  int steps = 0, depth = 0;
  bool fail = false;
  RMatch(const Regex& r, const char* str, int l) : re(r), s(str), len(l) {}
  static bool isWord(char c) { return isalnum((unsigned char)c) || c == '_' || (c & 0x80); }
  int one(const RNode& nd, int pos) {  // length matched by a single-char node, or -1
    if (pos >= len) return -1;
    char c = s[pos];
    int w = 1;
    if ((uint8_t)c >= 0xC0) { while (pos + w < len && (s[pos + w] & 0xC0) == 0x80) w++; }
    if (nd.t == 1) return (c == '\n' && !re.multi) ? -1 : w;
    if (nd.t == 0) {
      if (c == nd.c || (re.icase && tolower((unsigned char)c) == tolower((unsigned char)nd.c))) return 1;
      return -1;
    }
    bool in = false;
    const String& k = nd.cls;
    for (unsigned i = 0; i + 1 < k.length() && !in; i += 2) {
      if (k[i] == '\\') {
        char x = k[i + 1];
        bool m = (x == 'd' || x == 'D') ? isdigit((unsigned char)c) : (x == 'w' || x == 'W') ? isWord(c) : isspace((unsigned char)c);
        if (x == 'D' || x == 'W' || x == 'S') m = !m;
        in = m;
      } else {
        unsigned char a = k[i], b = k[i + 1], cc = c;
        in = cc >= a && cc <= b;
        if (!in && re.icase) { cc = tolower(cc); in = cc >= tolower(a) && cc <= tolower(b); if (!in) { cc = toupper(cc); in = cc >= toupper(a) && cc <= toupper(b); } }
      }
    }
    if (nd.neg) in = !in;
    return in ? w : -1;
  }
  bool cont(const RCont* k, int pos) {
    if (!k) { caps[1] = pos; return true; }
    if (k->kind == 0) return seqm(*k->seq, k->idx, pos, k->next);
    if (k->kind == 1) {
      const RNode& g = re.n[k->node];
      int sv = caps[2 * g.grp + 1];
      caps[2 * g.grp + 1] = pos;
      if (cont(k->next, pos)) return true;
      caps[2 * g.grp + 1] = sv;
      return false;
    }
    // group repeat: one more iteration done
    if (pos == k->start && k->count > re.n[k->node].min) return false;  // empty loop
    return grp(k->node, k->count, pos, k->next);
  }
  bool grp(int ni, int count, int pos, const RCont* next) {  // count iterations done so far
    const RNode& g = re.n[ni];
    if (++steps > 20000 || ++depth > 60) { fail = true; depth--; return false; }
    bool r = false;
    auto tryMore = [&]() {
      if (count >= g.max) return false;
      RCont rep{2, nullptr, 0, ni, count + 1, pos, next};
      RCont end{1, nullptr, 0, ni, 0, 0, &rep};
      int ss = g.grp >= 0 ? caps[2 * g.grp] : 0;
      if (g.grp >= 0) caps[2 * g.grp] = pos;
      for (auto& a : g.alts) {
        if (seqm(a, 0, pos, g.grp >= 0 ? &end : &rep)) return true;
        if (fail) break;
      }
      if (g.grp >= 0) caps[2 * g.grp] = ss;
      return false;
    };
    if (g.lazy) {
      r = (count >= g.min && cont(next, pos)) || (!fail && tryMore());
    } else {
      r = tryMore() || (!fail && count >= g.min && cont(next, pos));
    }
    depth--;
    return r;
  }
  bool seqm(const std::vector<int16_t>& sq, int i, int pos, const RCont* next) {
    if (fail) return false;
    if (i >= (int)sq.size()) return cont(next, pos);
    const RNode& nd = re.n[sq[i]];
    RCont after{0, &sq, i + 1, 0, 0, 0, next};
    switch (nd.t) {
      case 3: if (pos == 0 || (re.multi && s[pos - 1] == '\n')) return seqm(sq, i + 1, pos, next); return false;
      case 4: if (pos == len || (re.multi && s[pos] == '\n') || (pos == len - 1 && s[pos] == '\n')) return seqm(sq, i + 1, pos, next); return false;
      case 5: case 6: {
        bool a = pos > 0 && isWord(s[pos - 1]), b = pos < len && isWord(s[pos]);
        if ((a != b) == (nd.t == 5)) return seqm(sq, i + 1, pos, next);
        return false;
      }
      case 7: return grp(sq[i], 0, pos, &after);
    }
    // single character nodes: count greedily, then back off
    if (++steps > 20000) { fail = true; return false; }
    int ends[64];
    int cnt = 0, p = pos;
    ends[0] = pos;
    std::vector<int> more;
    while (cnt < nd.max) {
      int w = one(nd, p);
      if (w < 0) break;
      p += w;
      cnt++;
      if (cnt < 64) ends[cnt] = p; else more.push_back(p);
      if (nd.lazy && cnt >= nd.min) break;
    }
    if (cnt < nd.min) return false;
    auto at = [&](int c) { return c < 64 ? ends[c] : more[c - 64]; };
    if (nd.lazy) {
      int c = cnt;
      for (;;) {
        if (seqm(sq, i + 1, at(c), next)) return true;
        if (fail || c >= nd.max) return false;
        int w = one(nd, at(c));
        if (w < 0) return false;
        c++;
        if (c < 64) ends[c] = at(c - 1) + w; else more.push_back(at(c - 1) + w);
      }
    }
    for (int c = cnt; c >= nd.min; c--) {
      if (seqm(sq, i + 1, at(c), next)) return true;
      if (fail) return false;
    }
    return false;
  }
  bool at(int pos) {
    for (int i = 0; i < 2 * 20; i++) caps[i] = -1;
    caps[0] = pos;
    steps = 0;
    depth = 0;
    const RNode& root = re.n[re.top[0]];
    RCont end{1, nullptr, 0, re.top[0], 0, 0, nullptr};
    (void)end;
    for (auto& a : root.alts) {
      if (seqm(a, 0, pos, nullptr)) return true;
      if (fail) return false;
    }
    return false;
  }
};

static int reFlags(const Value* a) { return a && isNum(*a) ? asI(*a) : 0; }
// mode: 0 match 1 search 2 fullmatch. Returns a match object or None.
static bool reCompile(LpyVM& vm, const String& pat, int flags, Regex& re) {
  if (!re.compile(pat, flags)) { lfail(vm, F("re.error"), re.err); return false; }
  if (re.ngroups >= 19) { lfail(vm, F("re.error"), F("too many groups")); return false; }
  return true;
}
static Value mkMatch(const RMatch& m, const String& s, const Regex& re) {
  InstObj* in = new InstObj();
  Value v = mkObj(T_INST, in);
  in->native = 2;
  in->ns = s;
  for (int i = 0; i <= re.ngroups; i++) { in->nat.push_back(m.caps[2 * i]); in->nat.push_back(m.caps[2 * i + 1]); }
  for (int i = 0; i < re.ngroups && i < (int)re.names.size(); i++)
    if (re.names[i].length() && gVM) in->a.set(rtName(*gVM, re.names[i]), mkInt(i + 1));
  return v;
}
static Value reFind(LpyVM& vm, const Regex& re, const String& s, int mode, int from = 0) {
  RMatch m(re, s.c_str(), s.length());
  for (int pos = from; pos <= (int)s.length(); pos++) {
    if (m.at(pos) && (mode != 2 || m.caps[1] == (int)s.length())) return mkMatch(m, s, re);
    if (m.fail) { lfail(vm, F("re.error"), F("pattern too complex")); return Value(); }
    if (mode != 1) break;
    while (pos + 1 < (int)s.length() && (s[pos + 1] & 0xC0) == 0x80) pos++;
  }
  return Value();
}
static Value matchGroup(LpyVM& vm, InstObj* m, const Value& g) {
  int i = 0;
  if (g.t == T_STR) {
    int id = nameFind(vm, SSTR(g).c_str());
    Value* p = id >= 0 ? m->a.find(id) : nullptr;
    if (!p) { lfail(vm, F("IndexError"), F("no such group")); return Value(); }
    i = p->u.i;
  } else i = asI(g);
  if (i < 0 || 2 * i + 1 >= (int)m->nat.size()) { lfail(vm, F("IndexError"), F("no such group")); return Value(); }
  if (m->nat[2 * i] < 0) return Value();
  return mkStr(m->ns.substring(m->nat[2 * i], m->nat[2 * i + 1]));
}
// re.sub replacement: \1 \g<1> \g<name>, or a function of the match
static bool reExpand(LpyVM& vm, const Value& repl, const Value& mv, String& out) {
  if (repl.t != T_STR) {
    Value r, m = mv;
    if (!callValue(vm, repl, &m, 1, r)) return false;
    out += toStr(r);
    return true;
  }
  const String& t = SSTR(repl);
  InstObj* m = INST(mv);
  for (unsigned i = 0; i < t.length(); i++) {
    char c = t[i];
    if (c == '\\' && i + 1 < t.length()) {
      char x = t[++i];
      if (isdigit((unsigned char)x)) { out += toStr(matchGroup(vm, m, mkInt(x - '0'))); continue; }
      if (x == 'g' && i + 1 < t.length() && t[i + 1] == '<') {
        int e = t.indexOf('>', i);
        String nm = t.substring(i + 2, e);
        i = e;
        out += toStr(matchGroup(vm, m, isdigit((unsigned char)nm[0]) ? mkInt(nm.toInt()) : mkStr(nm)));
        continue;
      }
      out += x == 'n' ? '\n' : x == 't' ? '\t' : x;
      continue;
    }
    out += c;
  }
  return !vm.err;
}
// shared by re.* functions and compiled pattern methods
static void reCall(LpyVM& vm, int which, const String& pat, int flags, Value* a, int n, const KwArgs& kw, Value& r) {
  Regex re;
  if (!reCompile(vm, pat, flags, re)) return;
  if (which == M_match || which == M_search || which == M_fullmatch) {
    if (n < 1) { TYPEERR(F("missing string")); return; }
    r = reFind(vm, re, toStr(a[0]), which == M_match ? 0 : which == M_search ? 1 : 2);
    return;
  }
  if (which == M_findall) {
    if (n < 1) { TYPEERR(F("missing string")); return; }
    String s = toStr(a[0]);
    std::vector<Value> out;
    int pos = 0;
    while (pos <= (int)s.length() && out.size() < 1000) {
      Value m = reFind(vm, re, s, 1, pos);
      if (m.t != T_INST) break;
      InstObj* mi = INST(m);
      if (re.ngroups == 0) out.push_back(mkStr(s.substring(mi->nat[0], mi->nat[1])));
      else if (re.ngroups == 1) out.push_back(matchGroup(vm, mi, mkInt(1)));
      else {
        std::vector<Value> g;
        for (int i = 1; i <= re.ngroups; i++) { Value x = matchGroup(vm, mi, mkInt(i)); g.push_back(x.t == T_NONE ? mkStr(String()) : x); }
        out.push_back(listFrom(std::move(g), true));
      }
      pos = mi->nat[1] > mi->nat[0] ? mi->nat[1] : mi->nat[1] + 1;
    }
    r = listFrom(std::move(out));
    return;
  }
  if (which == M_sub) {
    if (n < 2) { TYPEERR(F("sub() needs repl and string")); return; }
    String s = toStr(a[1]), out;
    const Value* cv = kw.get("count");
    int count = n > 2 ? asI(a[2]) : cv ? asI(*cv) : 0, done = 0, pos = 0, last = 0;
    while (pos <= (int)s.length() && (!count || done < count)) {
      Value m = reFind(vm, re, s, 1, pos);
      if (m.t != T_INST) break;
      InstObj* mi = INST(m);
      out += s.substring(last, mi->nat[0]);
      if (!reExpand(vm, a[0], m, out)) return;
      last = mi->nat[1];
      pos = mi->nat[1] > mi->nat[0] ? mi->nat[1] : mi->nat[1] + 1;
      if (mi->nat[1] == mi->nat[0] && mi->nat[0] < (int)s.length()) { out += s[mi->nat[0]]; last++; }
      done++;
    }
    if (last < (int)s.length()) out += s.substring(last);
    r = mkStr(out);
    return;
  }
  if (which == M_split) {
    if (n < 1) { TYPEERR(F("missing string")); return; }
    String s = toStr(a[0]);
    const Value* mv = kw.get("maxsplit");
    int maxs = n > 1 ? asI(a[1]) : mv ? asI(*mv) : 0, done = 0, pos = 0, last = 0;
    std::vector<Value> out;
    while (pos < (int)s.length() && (!maxs || done < maxs)) {
      Value m = reFind(vm, re, s, 1, pos);
      if (m.t != T_INST) break;
      InstObj* mi = INST(m);
      if (mi->nat[1] == mi->nat[0]) { pos = mi->nat[0] + 1; continue; }
      out.push_back(mkStr(s.substring(last, mi->nat[0])));
      for (int i = 1; i <= re.ngroups; i++) out.push_back(matchGroup(vm, mi, mkInt(i)));
      last = pos = mi->nat[1];
      done++;
    }
    out.push_back(mkStr(s.substring(last)));
    r = listFrom(std::move(out));
    return;
  }
  lfail(vm, F("AttributeError"), F("unknown regex method"));
}

// ============================================================ base64
static const char B64[] PROGMEM = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static String b64enc(const String& in) {
  String o;
  unsigned i = 0;
  while (i < in.length()) {
    uint32_t v = (uint8_t)in[i] << 16;
    int n = 1;
    if (i + 1 < in.length()) { v |= (uint8_t)in[i + 1] << 8; n++; }
    if (i + 2 < in.length()) { v |= (uint8_t)in[i + 2]; n++; }
    for (int k = 0; k < 4; k++) o += k <= n ? (char)pgm_read_byte(B64 + ((v >> (18 - 6 * k)) & 63)) : '=';
    i += 3;
  }
  return o;
}
static String b64dec(const String& in) {
  String o;
  uint32_t v = 0;
  int bits = 0;
  for (unsigned i = 0; i < in.length(); i++) {
    char c = in[i];
    int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
          : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
    if (d < 0) continue;
    v = (v << 6) | d;
    bits += 6;
    if (bits >= 8) { bits -= 8; o += (char)((v >> bits) & 0xFF); }
  }
  return o;
}

// ============================================================ mqtt
// One connection per Python program: mqtt.connect(host, port=1883, user=, password=),
// mqtt.publish(topic, msg, retain=False), mqtt.subscribe(topic),
// mqtt.check() -> (topic, msg) or None (never blocks), mqtt.disconnect().
static void lpyMqttCleanup(LpyVM& vm) {
  if (vm.mqtt) { vm.mqtt->close(); delete vm.mqtt; vm.mqtt = nullptr; }
}

static void lpyNetCleanup(LpyVM& vm) {   // the program ended: close its connections
  lpyMqttCleanup(vm);
#if LC_WITH_LINK
  if (vm.ws) { vm.ws->close(); delete vm.ws; vm.ws = nullptr; }
#endif
#if LC_WITH_ENGINES
  for (int h : vm.sql) sqlClose(h);
  vm.sql.clear();
#endif
}

#if LC_WITH_LINK || LC_WITH_BLE
// bytes for a port or a message: a string as it is, or a list of numbers 0-255
static String linkBytes(const Value& v) {
  if (v.t != T_LIST) return toStr(v);
  String s;
  for (auto& x : LST(v)->v) s += (char)asI(x);
  return s;
}
#endif

// ============================================================ uart, espnow, ws, usb
#if LC_WITH_LINK
static void linkCall(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  auto need = [&](int k) { if (n < k) lfail(vm, F("TypeError"), F("missing arguments")); return n >= k; };
  auto arg = [&](int i, const char* k) { return i < n ? &a[i] : kw.get(k); };
  auto pair = [&](const Value& x, const Value& y) { std::vector<Value> v; v.push_back(x); v.push_back(y); r = listFrom(std::move(v), true); };
  const Value* v;
  String err;
  bool ok = true;
  int port = 1;
  switch (id) {
    // uart.open(tx, rx, baud=115200, fmt="8N1", port=1); the others take the port last
    case F_uopen: {
      if (!need(2)) return;
      int tx = hwPin(toStr(a[0])), rx = hwPin(toStr(a[1]));
      int baud = (v = arg(2, "baud")) ? asI(*v) : 115200;
      String fmt = (v = arg(3, "fmt")) ? toStr(*v) : String("8N1");
      if ((v = arg(4, "port"))) port = asI(*v);
      ok = uartOpen(port, tx, rx, baud, fmt, err);
      break;
    }
    case F_uwrite:
      if (!need(1)) return;
      if ((v = arg(1, "port"))) port = asI(*v);
      if (!(ok = uartReady(port))) err = F("uart is not open");
      else r = mkInt(uartWrite(port, linkBytes(a[0])));
      break;
    case F_uread:   // up to n bytes that are already here; "" when there are none
      if ((v = arg(1, "port"))) port = asI(*v);
      if (!(ok = uartReady(port))) err = F("uart is not open");
      else r = mkStr(uartRead(port, n > 0 && a[0].t != T_NONE ? asI(a[0]) : 4096));
      break;
    case F_uany: r = mkInt(uartAny(n > 0 ? asI(a[0]) : 1)); return;
    case F_uclose: uartClose(n > 0 ? asI(a[0]) : 1); return;
    case F_nowon: ok = espnowOn(n > 0 ? asI(a[0]) : 0, err); break;
    case F_nowpeer: if (!need(1)) return; ok = espnowPeer(toStr(a[0]), n > 1 ? toStr(a[1]) : String(), err); break;
    case F_nowsend: if (!need(2)) return; ok = espnowSend(toStr(a[0]), linkBytes(a[1]), err); break;
    case F_nowrecv: {   // (mac, text) or None
      String m, d;
      int rssi;
      if (!(ok = espnowOn(0, err))) break;
      if (espnowRecv(m, d, rssi)) pair(mkStr(m), mkStr(d));
      return;
    }
    case F_wsconn: {
      if (!need(1)) return;
      if (vm.ws) { vm.ws->close(); delete vm.ws; }
      vm.ws = new WsConn;
      v = kw.get("insecure");
      ok = vm.ws->connect(toStr(a[0]), v && truthy(*v), *vm.out);
      int up = 0;                    // so that send() really sends, even when the program never calls recv()
      while (ok && !(up = vm.ws->ready())) if (!lcSleep(5)) { up = -1; vm.ws->err = F("stopped"); }
      ok = ok && up > 0;
      if (!ok) { err = vm.ws->err; delete vm.ws; vm.ws = nullptr; }
      break;
    }
    case F_wssend: if (!need(1)) return; ok = vm.ws && vm.ws->send(toStr(a[0])); err = F("not connected"); break;
    case F_wsrecv: {    // a message, or None when there is none yet
      String m;
      int got = vm.ws ? vm.ws->poll(m) : -1;
      if (got > 0) r = mkStr(m);
      ok = got >= 0;
      err = vm.ws && vm.ws->err.length() ? vm.ws->err : String(F("connection closed"));
      break;
    }
    case F_wsclose: if (vm.ws) { vm.ws->close(); delete vm.ws; vm.ws = nullptr; } return;
    case F_wsbcast: if (!need(1)) return; r = mkInt(wsBroadcast(toStr(a[0]))); return;
    case F_wsclients: r = mkInt(wsClients()); return;
    case F_wsnext: {    // (client number, text) from the server's queue, or None
      int c;
      String m;
      if (wsNext(c, m)) pair(mkInt(c), mkStr(m));
      return;
    }
#if LC_WITH_USB
    default: {
      if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("usb: only root can use the keyboard")); return; }
      ok = usbReady(err);
      if (id == F_usbready) { r = mkBool(ok); return; }
      if (!ok) break;
      if (id != F_usbclick && !need(id == F_usbmove ? 2 : 1)) return;
      if (id == F_usbtype) { String t = toStr(a[0]); for (unsigned i = 0; i < t.length(); i++) usbTypeChar(t[i]); }
      else if (id == F_usbkey) ok = usbKey(toStr(a[0]), err);
      else if (id == F_usbmove) usbMouse(asI(a[0]), asI(a[1]), 0);
      else if (id == F_usbscroll) usbMouse(0, 0, asI(a[0]));
      else if (id == F_usbclick) { ok = usbClick(n ? toStr(a[0]) : String()); err = F("left, right or middle"); }
      else { ok = usbMedia(toStr(a[0])); err = F("play next prev mute volup voldown"); }
    }
#endif
  }
  if (!ok) lfail(vm, F("OSError"), err);
}
#endif

// ============================================================ modbus, coap, can, ble, audio
#if LC_WITH_BUS || LC_WITH_BLE || LC_WITH_AUDIO
static void busCall(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  auto need = [&](int k) { if (n < k) lfail(vm, F("TypeError"), F("missing arguments")); return n >= k; };
  auto arg = [&](int i, const char* k) { return i < n ? &a[i] : kw.get(k); };
  auto pair = [&](const Value& x, const Value& y) { std::vector<Value> v; v.push_back(x); v.push_back(y); r = listFrom(std::move(v), true); };
  const Value* v;
  String err;
  bool ok = true;
  switch (id) {
#if LC_WITH_BUS
    case F_mbread: {     // modbus.read(target, addr, count=1, type="hr", unit=1) -> list of 0-65535
      if (!need(2)) return;
      int cnt = (v = arg(2, "count")) ? asI(*v) : 1;
      String kind = (v = arg(3, "type")) ? toStr(*v) : String("hr");
      int unit = (v = arg(4, "unit")) ? asI(*v) : 1;
      std::vector<uint16_t> w;
      if (!(ok = modbusRead(toStr(a[0]), unit, kind, asI(a[1]), cnt, w, err))) break;
      std::vector<Value> l;
      for (uint16_t x : w) l.push_back(mkInt(x));
      r = listFrom(std::move(l), false);
      return;
    }
    case F_mbwrite: {    // modbus.write(target, addr, value or list, type="hr", unit=1)
      if (!need(3)) return;
      String kind = (v = arg(3, "type")) ? toStr(*v) : String("hr");
      int unit = (v = arg(4, "unit")) ? asI(*v) : 1;
      std::vector<uint16_t> w;
      if (a[2].t == T_LIST) for (auto& x : LST(a[2])->v) w.push_back(asI(x)); else w.push_back(asI(a[2]));
      ok = modbusWrite(toStr(a[0]), unit, kind, asI(a[1]), w, err);
      break;
    }
    case F_mbget: case F_mbset: {   // the registers of this board's server
      if (!need(id == F_mbget ? 2 : 3)) return;
      uint16_t* p = modbusReg(toStr(a[0]), asI(a[1]));
      if (!(ok = p != nullptr)) { err = F("hr, ir, co or di, 0-255"); break; }
      if (id == F_mbget) r = mkInt(*p); else *p = asI(a[2]);
      return;
    }
    case F_coget: case F_coput: case F_copost: {
      if (!need(id == F_coget ? 1 : 2)) return;
      String ans;
      ok = coapCall(id == F_coget ? 1 : id == F_copost ? 2 : 3, toStr(a[0]), id == F_coget ? String() : toStr(a[1]), ans, err);
      if (ok) r = mkStr(ans);
      break;
    }
    case F_covar: {      // coap.var(name) -> text or None, coap.var(name, value)
      if (!need(1)) return;
      String t;
      if (n > 1) { ok = coapVarSet(toStr(a[0]), toStr(a[1])); err = F("bad name, value too long or too many values"); }
      else if (coapVarGet(toStr(a[0]), t)) r = mkStr(t);
      break;
    }
    case F_canopen: {    // can.open(tx, rx, speed=500, mode="")  "l" listen only, "t" self test
      if (!need(2)) return;
      int k = (v = arg(2, "speed")) ? asI(*v) : 500;
      String m = (v = arg(3, "mode")) ? toStr(*v) : String();
      ok = canOpen(hwPin(toStr(a[0])), hwPin(toStr(a[1])), k, m.length() ? m[0] : 0, err);
      break;
    }
    case F_cansend: {    // can.send(id, data, ext=False)
      if (!need(1)) return;
      CanFrame f = {};
      f.id = asI(a[0]);
      f.ext = f.id > 0x7FF || ((v = arg(2, "ext")) && truthy(*v));
      String d = n > 1 ? linkBytes(a[1]) : String();
      if (!(ok = d.length() <= 8 && f.id <= 0x1FFFFFFF)) { err = F("at most 8 bytes, 29-bit id"); break; }
      f.len = d.length();
      memcpy(f.data, d.c_str(), f.len);
      ok = canSend(f, err);
      break;
    }
    case F_canrecv: {    // (id, [bytes]) or None
      CanFrame f;
      if (!canRecv(f)) return;
      std::vector<Value> l;
      for (int i = 0; i < f.len && !f.rtr; i++) l.push_back(mkInt(f.data[i]));
      pair(mkInt(f.id), listFrom(std::move(l), false));
      return;
    }
    case F_canclose: canClose(); return;
#endif
#if LC_WITH_BLE
    case F_blserve: ok = bleServe(n ? toStr(a[0]) : String(), err); break;
    case F_blsend: if (!need(1)) return; ok = bleSend(linkBytes(a[0]), err); break;
    case F_blrecv: {     // (characteristic or "uart", text) or None
      String c, d;
      if (bleNext(c, d)) pair(mkStr(c), mkStr(d));
      return;
    }
    case F_blset: if (!need(2)) return; ok = bleSet(toStr(a[0]), linkBytes(a[1]), err); break;
    case F_blget: {
      String t;
      if (!need(1)) return;
      if (bleGet(toStr(a[0]), t)) r = mkStr(t);
      return;
    }
#endif
#if LC_WITH_AUDIO
    case F_autone: if (!need(1)) return; ok = audioTone(asF(a[0]), (v = arg(1, "ms")) ? asI(*v) : 300, err); break;
    case F_auplay: {
      if (!need(1)) return;
      String p = fsResolve(vm.ctx->cwd, homeOf(vm.ctx->user), toStr(a[0]));
      if (!permCanRead(vm.ctx->user, p)) { lfail(vm, F("PermissionError"), p); return; }
      ok = audioPlay(p, err);
      break;
    }
    case F_ausay: if (!need(1)) return; ok = audioSay(toStr(a[0]), err); break;
    case F_aubusy: r = mkBool(audioBusy()); return;
    case F_austop: audioStop(); return;
    case F_auvol: r = mkInt(audioVolume(n ? constrain(asI(a[0]), 0, 100) : -1)); return;
#endif
  }
  if (!ok) lfail(vm, F("OSError"), err);
}
#endif

#if LC_WITH_ENGINES
// _sql: what /lib/sqlite3.py is made of. run() -> [columns or None, rows, changes, last row id]
static void sqlCall(LpyVM& vm, int id, Value* a, int n, Value& r) {
  String err;
  if (n < (id == F_sqrun ? 4 : 1)) { lfail(vm, F("TypeError"), F("missing arguments")); return; }
  if (id == F_sqclose) { int h = asI(a[0]); sqlClose(h); for (size_t i = 0; i < vm.sql.size(); i++) if (vm.sql[i] == h) vm.sql.erase(vm.sql.begin() + i--); return; }
  if (id == F_sqopen) {
    int h = sqlOpen(*vm.ctx, toStr(a[0]), err);
    if (h < 0) { lfail(vm, F("OSError"), err); return; }
    vm.sql.push_back(h);
    r = mkInt(h);
    return;
  }
  bool mine = false;
  for (int h : vm.sql) mine |= h == asI(a[0]);
  std::vector<Value> p;
  if (!toVec(vm, a[2], p)) return;
  std::vector<SqlVal> v;
  for (auto& x : p) {
    if (x.t == T_NONE) v.push_back({'n', 0, 0, String()});
    else if (x.t == T_INT || x.t == T_BOOL) v.push_back({'i', asI(x), 0, String()});
    else if (x.t == T_FLOAT) { char b[24]; snprintf(b, sizeof b, "%.7g", asF(x)); v.push_back({'f', 0, atof(b), String()}); }   // 0.1 stays 0.1
    else v.push_back({'s', 0, 0, toStr(x)});
  }
  SqlResult q;
  if (!mine) err = F("Cannot operate on a closed database.");
  if (!mine || !sqlRun(asI(a[0]), toStr(a[1]), v, truthy(a[3]), q, err)) { lfail(vm, F("OSError"), err); return; }
  std::vector<Value> cols, rows, out;
  for (auto& c : q.cols) cols.push_back(mkStr(c));
  for (auto& row : q.rows) {
    std::vector<Value> l;
    for (auto& x : row) {
      if (x.t == 'n') l.push_back(Value());
      else if (x.t == 'i' && x.i == (int32_t)x.i) l.push_back(mkInt(x.i));
      else if (x.t == 'i') l.push_back(mkStr(String((long long)x.i)));     // does not fit Python's 32 bits here
      else if (x.t == 'f') l.push_back(mkFloat(x.f));
      else l.push_back(mkStr(x.s));
    }
    rows.push_back(listFrom(std::move(l), true));
  }
  out.push_back(q.isQuery ? listFrom(std::move(cols), false) : Value());
  out.push_back(listFrom(std::move(rows), false));
  out.push_back(mkInt(q.changes));
  out.push_back(mkInt(q.lastId));
  r = listFrom(std::move(out), false);
}
#endif

static void mqttCall(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  if (id == F_mqconnect) {
    MqttConf c = mqttLoadConf();
    const Value* v;
    if (n > 0 && a[0].t != T_NONE) c.host = toStr(a[0]);
    if ((v = n > 1 ? &a[1] : kw.get("port"))) c.port = asI(*v);
    if ((v = kw.get("user"))) c.user = toStr(*v);
    if ((v = kw.get("password"))) c.pass = toStr(*v);
    if ((v = kw.get("client_id"))) c.clientId = toStr(*v);
    lpyMqttCleanup(vm);
    vm.mqtt = new MqttClient();
    String err;
    if (!vm.mqtt->connect(c, err)) { lpyMqttCleanup(vm); lfail(vm, F("OSError"), "mqtt: " + err); }
    return;
  }
  if (id == F_mqclose) { lpyMqttCleanup(vm); return; }
  if (!vm.mqtt) { lfail(vm, F("OSError"), F("mqtt: not connected, call mqtt.connect() first")); return; }
  if (id == F_mqpub) {
    if (n < 2) { lfail(vm, F("TypeError"), F("publish(topic, msg)")); return; }
    const Value* rv = n > 2 ? &a[2] : kw.get("retain");
    if (!vm.mqtt->publish(toStr(a[0]), toStr(a[1]), rv && truthy(*rv))) lfail(vm, F("OSError"), F("mqtt: publish failed"));
    return;
  }
  if (id == F_mqsub) {
    if (n < 1) { lfail(vm, F("TypeError"), F("subscribe(topic)")); return; }
    if (!vm.mqtt->subscribe(toStr(a[0]))) lfail(vm, F("OSError"), F("mqtt: subscribe failed"));
    return;
  }
  // check
  String t, p;
  int got = vm.mqtt->poll(t, p);
  if (got < 0) { lfail(vm, F("OSError"), F("mqtt: connection lost")); return; }
  if (got == 0) return;  // None
  std::vector<Value> v;
  v.push_back(mkStr(t));
  v.push_back(mkStr(p));
  r = listFrom(std::move(v), true);
}

// ============================================================ requests
#if LC_WITH_WGET
int netHttp(const String& method, const String& url, const String& body, const String& headers, int& code, String& resp, String& err);
#endif
static void httpCall(LpyVM& vm, const char* method, Value* a, int n, const KwArgs& kw, Value& r) {
#if LC_WITH_WGET
  if (n < 1) { TYPEERR(F("missing url")); return; }
  String body, hdr;
  const Value* d = n > 1 ? &a[1] : kw.get("data");
  const Value* j = kw.get("json");
  const Value* h = kw.get("headers");
  if (j) { jsonDump(vm, body, *j, -1, 0); hdr += F("Content-Type: application/json\n"); }
  else if (d && d->t == T_DICT) {
    for (size_t i = 0; i < DCT(*d)->k.size(); i++) {
      if (i) body += '&';
      body += toStr(DCT(*d)->k[i]) + '=' + toStr(DCT(*d)->v[i]);
    }
    hdr += F("Content-Type: application/x-www-form-urlencoded\n");
  } else if (d && d->t != T_NONE) body = toStr(*d);
  if (h && h->t == T_DICT)
    for (size_t i = 0; i < DCT(*h)->k.size(); i++) hdr += toStr(DCT(*h)->k[i]) + ": " + toStr(DCT(*h)->v[i]) + '\n';
  if (vm.err) return;
  int code = 0;
  String resp, err;
  if (netHttp(method, toStr(a[0]), body, hdr, code, resp, err) != 0) { lfail(vm, F("OSError"), err); return; }
  InstObj* in = new InstObj();
  r = mkObj(T_INST, in);
  in->native = 1;
  in->a.set(rtName(vm, F("status_code")), mkInt(code));
  in->a.set(rtName(vm, F("text")), mkStr(resp));
  in->a.set(rtName(vm, F("ok")), mkBool(code >= 200 && code < 400));
  in->a.set(rtName(vm, F("content")), mkStr(resp));
#else
  (void)method; (void)a; (void)n; (void)kw; (void)r;
  lfail(vm, F("OSError"), F("http is disabled in this build"));
#endif
}

static void sortValues(LpyVM& vm, std::vector<Value>& v, const Value* key, bool rev) {
  if (!key || key->t == T_NONE) { insertionSort(vm, v, rev); return; }
  std::vector<Value> pairs;  // (key, value) tuples
  for (auto& x : v) {
    Value k, xx = x;
    if (!callValue(vm, *key, &xx, 1, k)) return;
    std::vector<Value> pr;
    pr.push_back(k);
    pr.push_back(x);
    pairs.push_back(listFrom(std::move(pr), true));
  }
  // compare only the keys (stable)
  for (size_t i = 1; i < pairs.size() && !vm.err; i++) {
    Value x = pairs[i];
    size_t j = i;
    while (j > 0) {
      int c = cmpv(vm, LST(pairs[j - 1])->v[0], LST(x)->v[0]);
      if (vm.err) return;
      if (rev ? c >= 0 : c <= 0) break;
      pairs[j] = pairs[j - 1];
      j--;
    }
    pairs[j] = x;
  }
  for (size_t i = 0; i < v.size(); i++) v[i] = LST(pairs[i])->v[1];
}

static bool typeMatches(LpyVM& vm, const Value& x, const Value& t) {
  if (t.t == T_LIST) { for (auto& e : LST(t)->v) if (typeMatches(vm, x, e)) return true; return false; }
  if (t.t == T_CLASS) {
    if (x.t != T_INST) return false;
    Value c = INST(x)->cls;
    for (int g = 0; c.t == T_CLASS && g < 16; g++) { if (c.u.o == t.u.o) return true; c = CLS(c)->base; }
    return false;
  }
  if (t.t != T_BUILTIN) return false;
  switch (t.u.i) {
    case F_int: return x.t == T_INT || x.t == T_BOOL;
    case F_float: return x.t == T_FLOAT;
    case F_bool: return x.t == T_BOOL;
    case F_str: return x.t == T_STR;
    case F_list: return x.t == T_LIST && !LST(x)->tuple && !LST(x)->set;
    case F_tuple: return x.t == T_LIST && LST(x)->tuple;
    case F_set: case F_frozenset: return x.t == T_LIST && LST(x)->set;
    case F_dict: case F_defaultdict: case F_counter: case F_odict: return x.t == T_DICT;
    case F_object: return true;
    case F_exception: {
      if (x.t != T_INST) return false;
      Value c = INST(x)->cls;
      for (int g = 0; c.t == T_CLASS && g < 16; g++) c = CLS(c)->base;
      return c.t == T_BUILTIN && c.u.i == F_exception;
    }
  }
  return false;
}
static Value typeOf(const Value& x) {
  switch (x.t) {
    case T_INT: return mkTag(T_BUILTIN, F_int);
    case T_FLOAT: return mkTag(T_BUILTIN, F_float);
    case T_BOOL: return mkTag(T_BUILTIN, F_bool);
    case T_STR: return mkTag(T_BUILTIN, F_str);
    case T_LIST: return mkTag(T_BUILTIN, LST(x)->set ? F_set : LST(x)->tuple ? F_tuple : F_list);
    case T_DICT: return mkTag(T_BUILTIN, F_dict);
    case T_INST: if (INST(x)->cls.t == T_CLASS) return INST(x)->cls; break;
  }
  if (!gVM) return mkStr(typeName(x));
  ClassObj* c = new ClassObj();  // a stand-in class, so type(x).__name__ works
  c->name = rtName(*gVM, typeName(x));
  return mkObj(T_CLASS, c);
}

#define NEED(k) do { if (n < (k)) { TYPEERR(String(F("missing argument (")) + tblName(T_FUNCS, id) + ")"); return; } } while (0)

// ---- asyncio objects
static Value newAsync(uint8_t kind, AsyncObj** out = nullptr) {
  AsyncObj* a = new AsyncObj();
  a->kind = kind;
  if (out) *out = a;
  return mkObj(T_ASYNC, a);
}
static bool awaitable(const Value& v) {
  return v.t == T_ASYNC && AS(v)->kind != AK_EVENT && AS(v)->kind != AK_QUEUE;
}
// wraps an awaitable in a task that the scheduler will run
static Value makeTask(LpyVM& vm, const Value& aw) {
  if (aw.t == T_ASYNC && AS(aw)->kind == AK_TASK) return aw;
  AsyncObj* t;
  Value tv = newAsync(AK_TASK, &t);
  t->a1 = aw;
  for (size_t i = 0; i < vm.tasks.size(); i++)  // forget finished tasks
    if (AS(vm.tasks[i])->done && !AS(vm.tasks[i])->root) { vm.tasks.erase(vm.tasks.begin() + i); i--; }
  if (vm.tasks.size() >= 24) { lfail(vm, F("RuntimeError"), F("too many asyncio tasks")); return tv; }
  vm.tasks.push_back(tv);
  return tv;
}
static void taskCancel(AsyncObj* t) {
  t->done = t->cancelled = true;
  t->etype = F("CancelledError");
  t->emsg = String();
  t->frames.clear(); t->stack.clear(); t->handlers.clear();
  t->frames.shrink_to_fit(); t->stack.shrink_to_fit();
}
static void asyncioCall(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r);
static void shelfOpen(LpyVM& vm, Value* a, int n, Value& r);
static void structCall(LpyVM& vm, int id, Value* a, int n, Value& r);

// a value as BASIC prints it: numbers with up to 7 significant digits, no ".0"
static String basStr(const Value& v) {
  if (v.t == T_STR) return SSTR(v);
  if (v.t == T_INT || v.t == T_BOOL) return String(v.u.i);
  if (v.t == T_FLOAT) {
    if (v.u.f == (int32_t)v.u.f && fabsf(v.u.f) < 1e9f) return String((int32_t)v.u.f);
    char b[20];
    snprintf(b, sizeof b, "%.7g", v.u.f);
    return String(b);
  }
  return toStr(v);
}
static void callBuiltin(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  switch (id) {
    case F_owrite: case F_ewrite: { NEED(1); String t = toStr(a[0]); vm.out->print(t); r = mkInt(u8len(t)); return; }
    case F_oflush: case F_eflush: return;
    case F_print: {
      const Value* sep = kw.get("sep");
      const Value* end = kw.get("end");
      String sp = (sep && sep->t == T_STR) ? SSTR(*sep) : String(' ');
      String s;
      for (int i = 0; i < n; i++) {
        if (i) s += sp;
        reprTo(s, a[i], false);
      }
      if (end && end->t == T_STR) s += SSTR(*end); else s += '\n';
      vm.out->print(s);
      return;
    }
    case F_len:
      NEED(1);
      if (a[0].t == T_STR) r = mkInt(u8len(SSTR(a[0])));
      else if (a[0].t == T_LIST) r = mkInt(LST(a[0])->v.size());
      else if (a[0].t == T_DICT) r = mkInt(DCT(a[0])->k.size());
      else if (a[0].t == T_CLASS && CLS(a[0])->en) r = mkInt(CLS(a[0])->ann.size());
      else if (a[0].t == T_SHELF) r = mkInt(SH(a[0])->off.size());
      else if (a[0].t == T_RANGE) r = mkInt(rangeLen((RangeObj*)a[0].u.o));
      else if (a[0].t == T_INST && dunder(vm, a[0], "__len__", nullptr, 0, r)) return;
      else if (a[0].t == T_INST && INST(a[0])->cls.t == T_CLASS && !CLS(INST(a[0])->cls)->fields.empty()) r = mkInt(CLS(INST(a[0])->cls)->fields.size());
      else TYPEERR(String(F("object of type '")) + typeName(a[0]) + F("' has no len()"));
      return;
    case F_str: r = mkStr(n ? toStr(a[0]) : String()); return;
    case F_repr: NEED(1); r = mkStr(toRepr(a[0])); return;
    case F_int:
      if (!n) { r = mkInt(0); return; }
      if (a[0].t == T_STR) {
        String s = SSTR(a[0]);
        s.trim();
        int base = n > 1 ? asI(a[1]) : 10;
        char* e;
        long v = strtol(s.c_str(), &e, base);
        if (!s.length() || *e) { VALERR(String(F("invalid literal for int(): ")) + quoteStr(SSTR(a[0]))); return; }
        r = mkInt(v);
      } else if (isNum(a[0])) r = mkInt(asI(a[0]));
      else TYPEERR(String(F("int() can't convert ")) + typeName(a[0]));
      return;
    case F_float:
      if (!n) { r = mkFloat(0); return; }
      if (a[0].t == T_STR) {
        String s = SSTR(a[0]);
        s.trim();
        char* e;
        float v = strtof(s.c_str(), &e);
        if (!s.length() || *e) { VALERR(String(F("could not convert string to float: ")) + quoteStr(SSTR(a[0]))); return; }
        r = mkFloat(v);
      } else if (isNum(a[0])) r = mkFloat(asF(a[0]));
      else TYPEERR(String(F("float() can't convert ")) + typeName(a[0]));
      return;
    case F_bool: r = mkBool(n && truthy(a[0])); return;
    case F_range: {
      NEED(1);
      for (int i = 0; i < n; i++) if (!isIntish(a[i])) { TYPEERR(F("range() arguments must be integers")); return; }
      RangeObj* rg = new RangeObj();
      if (n == 1) { rg->a = 0; rg->b = a[0].u.i; }
      else { rg->a = a[0].u.i; rg->b = a[1].u.i; if (n > 2) rg->s = a[2].u.i; }
      r = mkObj(T_RANGE, rg);
      if (!rg->s) VALERR(F("range() arg 3 must not be zero"));
      return;
    }
    case F_abs:
      NEED(1);
      if (isIntish(a[0])) r = mkInt(abs(a[0].u.i));
      else if (a[0].t == T_FLOAT) r = mkFloat(fabsf(a[0].u.f));
      else TYPEERR(F("bad operand type for abs()"));
      return;
    case F_min: case F_max: {
      NEED(1);
      std::vector<Value> v;
      if (n == 1) { if (!toVec(vm, a[0], v)) return; }
      else v.assign(a, a + n);
      const Value* key = kw.get("key");
      if (v.empty()) {
        const Value* d = kw.get("default");
        if (d) r = *d; else VALERR(F("min()/max() arg is an empty sequence"));
        return;
      }
      std::vector<Value> keys;
      if (key && key->t != T_NONE)
        for (auto& x : v) { Value k, xx = x; if (!callValue(vm, *key, &xx, 1, k)) return; keys.push_back(k); }
      std::vector<Value>& kv = keys.empty() ? v : keys;
      size_t best = 0;
      for (size_t i = 1; i < v.size(); i++) {
        int c = cmpv(vm, kv[i], kv[best]);
        if (vm.err) return;
        if (id == F_min ? c < 0 : c > 0) best = i;
      }
      r = v[best];
      return;
    }
    case F_sum: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      Value acc = n > 1 ? a[1] : mkInt(0);
      for (auto& x : v) { Value t; if (!arith(vm, A_ADD, acc, x, t)) return; acc = t; }
      r = acc;
      return;
    }
    case F_input:
      if (n) vm.out->print(toStr(a[0]));
      r = mkStr(String());
      vm.inputPending = true;
      vm.signal = true;
      return;
    case F_type: NEED(1); r = typeOf(a[0]); return;
    case F_list: case F_tuple: case F_deque: {
      std::vector<Value> v;
      if (n && !toVec(vm, a[0], v)) return;
      r = listFrom(std::move(v), id == F_tuple);
      return;
    }
    case F_dict: case F_odict: {
      DictObj* d = newDict(r);
      if (n && a[0].t == T_DICT) { d->k = DCT(a[0])->k; d->v = DCT(a[0])->v; }
      else if (n) {
        std::vector<Value> ps;
        if (!toVec(vm, a[0], ps)) return;
        for (auto& p : ps)
          if (p.t == T_LIST && LST(p)->v.size() == 2) dictSet(d, LST(p)->v[0], LST(p)->v[1]);
      }
      for (int i = 0; i < kw.n; i++) dictSet(d, mkStr(vm.names[kw.ids[i]]), kw.vals[i]);
      return;
    }
    case F_ord: NEED(1); if (a[0].t != T_STR) { TYPEERR(F("ord() expected a character")); return; } r = mkInt(utf8Decode(SSTR(a[0]))); return;
    case F_chr: NEED(1); r = mkStr(utf8Encode(asI(a[0]))); return;
    case F_round:
      NEED(1);
      if (n > 1 && a[1].t != T_NONE) {
        float m = powf(10, asI(a[1]));
        r = mkFloat(rintf(asF(a[0]) * m) / m);
      } else r = mkInt((int32_t)rintf(asF(a[0])));
      return;
    case F_sorted: case F_reversed: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      if (id == F_sorted) {
        const Value* rev = kw.get("reverse");
        sortValues(vm, v, kw.get("key"), rev && truthy(*rev));
      } else std::reverse(v.begin(), v.end());
      r = listFrom(std::move(v));
      return;
    }
    case F_enumerate: {
      if (lazyIter(vm, id, a, n, kw, r)) return;
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      const Value* st = kw.get("start");
      int32_t s = n > 1 ? asI(a[1]) : st ? asI(*st) : 0;
      std::vector<Value> out;
      out.reserve(v.size());
      for (size_t i = 0; i < v.size(); i++) {
        std::vector<Value> pr;
        pr.push_back(mkInt(s + i));
        pr.push_back(v[i]);
        out.push_back(listFrom(std::move(pr), true));
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_zip: {
      if (lazyIter(vm, id, a, n, kw, r)) return;
      std::vector<std::vector<Value>> cols(n);
      size_t m = n ? 0xFFFF : 0;
      for (int i = 0; i < n; i++) {
        if (!toVec(vm, a[i], cols[i])) return;
        if (cols[i].size() < m) m = cols[i].size();
      }
      std::vector<Value> out;
      for (size_t k = 0; k < m; k++) {
        std::vector<Value> row;
        for (int i = 0; i < n; i++) row.push_back(cols[i][k]);
        out.push_back(listFrom(std::move(row), true));
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_oct: NEED(1); r = mkStr((asI(a[0]) < 0 ? String(F("-0o")) : String(F("0o"))) + String((uint32_t)abs(asI(a[0])), OCT)); return;
    case F_hex: NEED(1); r = mkStr((asI(a[0]) < 0 ? String(F("-0x")) : String(F("0x"))) + String((uint32_t)abs(asI(a[0])), HEX)); return;
    case F_bin: NEED(1); r = mkStr((asI(a[0]) < 0 ? String(F("-0b")) : String(F("0b"))) + String((uint32_t)abs(asI(a[0])), BIN)); return;
    case F_any: case F_all: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      bool res = id == F_all;
      for (auto& x : v) if (truthy(x) != (id == F_all)) { res = !res; break; }
      r = mkBool(res);
      return;
    }
    case F_divmod: {
      NEED(2);
      Value q, m;
      if (!arith(vm, A_FDIV, a[0], a[1], q) || !arith(vm, A_MOD, a[0], a[1], m)) return;
      std::vector<Value> v;
      v.push_back(q);
      v.push_back(m);
      r = listFrom(std::move(v), true);
      return;
    }
    case F_pow: case F_mpow:
      NEED(2);
      if (id == F_mpow) r = mkFloat(powf(asF(a[0]), asF(a[1]))); else arith(vm, A_POW, a[0], a[1], r);
      return;
    case F_open: {
      NEED(1);
      FileObj* f = new FileObj();
      Value fv = mkObj(T_FILE, f);
      f->path = resolvePath(vm, a[0]);
      String m = n > 1 ? toStr(a[1]) : String('r');
      f->mode = m.indexOf('w') >= 0 ? 'w' : m.indexOf('a') >= 0 ? 'a' : 'r';
      if (f->mode == 'r' && (!LittleFS.exists(f->path) || fsIsDir(f->path))) {
        lfail(vm, F("FileNotFoundError"), String(F("No such file: ")) + quoteStr(toStr(a[0])));
        return;
      }
      const String& u = vm.ctx->user;
      if (f->mode == 'r' ? !permCanRead(u, f->path) : !permCanWrite(u, f->path)) {
        if (f->mode != 'r' && limitsQuotaHit()) { lfail(vm, F("OSError"), String(F("Disk quota exceeded: ")) + quoteStr(toStr(a[0]))); return; }
        lfail(vm, F("PermissionError"), String(F("Permission denied: ")) + quoteStr(toStr(a[0])));
        return;
      }
      if (f->mode != 'r' && !LittleFS.exists(f->path)) { fsWriteFile(f->path, String()); permCreated(u, f->path); }
      if (f->mode == 'w' && !fsWriteFile(f->path, String())) {
        lfail(vm, F("OSError"), String(F("cannot write ")) + f->path);
        return;
      }
      r = fv;
      return;
    }
    case F_exit: case F_sexit:
      vm.exitReq = true;
      vm.signal = true;
      if (n && a[0].t == T_STR) { vm.out->println(SSTR(a[0])); vm.exitCode = 1; }
      else vm.exitCode = n && isNum(a[0]) ? asI(a[0]) : 0;
      return;
    case F_sleep: case F_tsleep: NEED(1); doSleep(vm, asF(a[0]) * 1000); return;
    case F_sleep_ms: case F_tsleep_ms: NEED(1); doSleep(vm, asF(a[0])); return;
    case F_ticks_ms: case F_tticks: r = mkInt((int32_t)(millis() & 0x3FFFFFFF)); return;
    case F_tdiff: NEED(2); r = mkInt(asI(a[0]) - asI(a[1])); return;
    case F_ttime: r = mkInt((int32_t)time(nullptr)); return;
    case F_tmono: r = mkFloat(millis() / 1000.0f); return;
    case F_tlocal: {
      time_t t = n ? (time_t)asI(a[0]) : time(nullptr);
      struct tm tmv;
      localtime_r(&t, &tmv);
      int32_t f[8] = {tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec,
                      (tmv.tm_wday + 6) % 7, tmv.tm_yday + 1};
      std::vector<Value> v;
      for (auto x : f) v.push_back(mkInt(x));
      r = listFrom(std::move(v), true);
      return;
    }
    case F_sqrt: NEED(1); if (asF(a[0]) < 0) { VALERR(F("math domain error")); return; } r = mkFloat(sqrtf(asF(a[0]))); return;
    case F_sin: NEED(1); r = mkFloat(sinf(asF(a[0]))); return;
    case F_cos: NEED(1); r = mkFloat(cosf(asF(a[0]))); return;
    case F_tan: NEED(1); r = mkFloat(tanf(asF(a[0]))); return;
    case F_atan2: NEED(2); r = mkFloat(atan2f(asF(a[0]), asF(a[1]))); return;
    case F_floor: NEED(1); r = mkInt((int32_t)floorf(asF(a[0]))); return;
    case F_ceil: NEED(1); r = mkInt((int32_t)ceilf(asF(a[0]))); return;
    case F_log:
      NEED(1);
      if (asF(a[0]) <= 0) { VALERR(F("math domain error")); return; }
      r = mkFloat(n > 1 ? logf(asF(a[0])) / logf(asF(a[1])) : logf(asF(a[0])));
      return;
    case F_exp: NEED(1); r = mkFloat(expf(asF(a[0]))); return;
    case F_fabs: NEED(1); r = mkFloat(fabsf(asF(a[0]))); return;
    case F_randint: NEED(2); r = mkInt(random(asI(a[0]), asI(a[1]) + 1)); return;
    case F_random: r = mkFloat(random(0x7FFFFFFF) / 2147483648.0f); return;
    case F_uniform: NEED(2); r = mkFloat(asF(a[0]) + (asF(a[1]) - asF(a[0])) * (random(0x7FFFFFFF) / 2147483648.0f)); return;
    case F_choice: {
      NEED(1);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      if (v.empty()) { lfail(vm, F("IndexError"), F("cannot choose from an empty sequence")); return; }
      r = v[random(v.size())];
      return;
    }
    case F_system: NEED(1); r = mkInt(jobRunSync(toStr(a[0]), *vm.ctx, *vm.out)); return;
    case F_popen: {
      NEED(1);
      StringOut so;
      jobRunSync(toStr(a[0]), *vm.ctx, so);
      r = mkStr(so.buf);
      return;
    }
    case F_listdir: {
      String p = n ? resolvePath(vm, a[0]) : vm.ctx->cwd;
      if (!fsIsDir(p)) { lfail(vm, F("FileNotFoundError"), String(F("No such directory: ")) + p); return; }
      std::vector<Value> v;
      LcDir d = fsOpenDir(p);
      while (d.next()) v.push_back(mkStr(d.fileName()));
      r = listFrom(std::move(v));
      return;
    }
    case F_getenv: {
      NEED(1);
      String k = toStr(a[0]), v = envGet(k);
      if (!v.length()) {
        if (k == "HOME") v = homeOf(vm.ctx->user);
        else if (k == "USER" || k == "LOGNAME") v = vm.ctx->user;
        else if (k == "PWD") v = vm.ctx->cwd;
      }
      if (v.length()) r = mkStr(v); else if (n > 1) r = a[1];
      return;
    }
    case F_remove: {
      NEED(1);
      String p = resolvePath(vm, a[0]);
      if (!permCanDelete(vm.ctx->user, p)) { lfail(vm, F("PermissionError"), F("Permission denied")); return; }
      if (!fsRemove(p)) lfail(vm, F("OSError"), F("cannot remove")); else permForget(p);
      return;
    }
    case F_mkdir: {
      NEED(1);
      String p = resolvePath(vm, a[0]);
      if (!permCanWrite(vm.ctx->user, p)) { lfail(vm, F("PermissionError"), F("Permission denied")); return; }
      if (!fsMkdirs(p)) lfail(vm, F("OSError"), F("cannot create directory")); else permCreated(vm.ctx->user, p);
      return;
    }
    case F_getcwd: r = mkStr(vm.ctx->cwd); return;
    case F_rename: {
      NEED(2);
      String x = resolvePath(vm, a[0]), y = resolvePath(vm, a[1]);
      if (!permCanDelete(vm.ctx->user, x) || !permCanWrite(vm.ctx->user, y)) { lfail(vm, F("PermissionError"), F("Permission denied")); return; }
      if (!LittleFS.rename(x, y)) lfail(vm, F("OSError"), F("rename failed")); else permMove(x, y);
      return;
    }
    case F_exists: NEED(1); { String p = resolvePath(vm, a[0]); r = mkBool(LittleFS.exists(p) || fsIsDir(p)); } return;
    case F_gmode: {
      NEED(2);
      String m = toStr(a[1]);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      hwMode(p, isNum(a[1]) ? (asI(a[1]) == 1 ? 'O' : asI(a[1]) == 2 ? 'U' : 'I')
                            : (m == "out" ? 'O' : m == "pullup" ? 'U' : m == "opendrain" ? 'D' : 'I'));
      return;
    }
    case F_gwrite: { NEED(2); int p = gpin(vm, a[0]); if (p >= 0) hwWrite(p, truthy(a[1])); return; }
    case F_gread: { NEED(1); int p = gpin(vm, a[0]); if (p >= 0) r = mkInt(digitalRead(p)); return; }
    case F_gtoggle: { NEED(1); int p = gpin(vm, a[0]); if (p >= 0) r = mkInt(hwToggle(p)); return; }
    case F_gpin: NEED(1); r = mkInt(gpin(vm, a[0])); return;
    case F_gadc: r = mkInt(analogRead(A0)); return;
    case F_gpwm: { NEED(2); int p = gpin(vm, a[0]); if (p >= 0) hwPwm(p, asI(a[1]), n > 2 ? asI(a[2]) : 0); return; }
    case F_gtone: { NEED(2); int p = gpin(vm, a[0]); if (p >= 0) hwTone(p, asI(a[1]), n > 2 ? asI(a[2]) : 0); return; }
    case F_gservo: {
      NEED(2);
      int p = gpin(vm, a[0]);
      if (p >= 0 && !hwServo(p, a[1].t == T_NONE ? -1 : asI(a[1]))) lfail(vm, F("OSError"), F("4 servos already in use"));
      return;
    }
    case F_gi2cscan: {
      uint8_t f[112];
      int k = hwI2cScan(f, sizeof f);
      ListObj* l = newList(r);
      for (int i = 0; i < k; i++) l->v.push_back(mkInt(f[i]));
      return;
    }
    case F_gi2cread: {  // i2c_read(addr, n[, reg]) -> list of ints
      NEED(2);
      uint8_t b[32];
      int k = constrain(asI(a[1]), 1, 32);
      int got = hwI2cRead(asI(a[0]), n > 2 ? asI(a[2]) : -1, b, k);
      if (got < 0) { lfail(vm, F("OSError"), F("I2C read failed (no device?)")); return; }
      ListObj* l = newList(r);
      for (int i = 0; i < got; i++) l->v.push_back(mkInt(b[i]));
      return;
    }
    case F_gi2cwrite: {  // i2c_write(addr, [bytes] or str)
      NEED(2);
      uint8_t b[32];
      int k = 0;
      if (a[1].t == T_LIST) for (auto& x : LST(a[1])->v) { if (k < 32) b[k++] = asI(x); }
      else if (isNum(a[1])) b[k++] = asI(a[1]);
      else { String t = toStr(a[1]); for (unsigned i = 0; i < t.length() && k < 32; i++) b[k++] = t[i]; }
      if (!hwI2cWrite(asI(a[0]), b, k)) lfail(vm, F("OSError"), F("I2C write failed (no device?)"));
      return;
    }
    case F_gedge: {  // edge(pin, "rising"|"falling"|"both"|"none") starts counting in the background
      NEED(2);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      char e = edgeArg(toStr(a[1]));
      if (!e || e == 'H' || e == 'L' || !hwEdge(p, e)) lfail(vm, F("ValueError"), F("edge is rising, falling, both or none (pins 0-15)"));
      return;
    }
    case F_gcount: {  // count(pin[, reset])
      NEED(1);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      r = mkInt((int32_t)hwCount(p, 0));
      if (n > 1 && truthy(a[1])) hwCountReset(p);
      return;
    }
    case F_gpulse: {  // pulse_in(pin, level[, timeout_us]) -> us, or -1 (at most 1 s)
      NEED(2);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      uint32_t to = n > 2 ? (uint32_t)asI(a[2]) : 1000000;
      r = mkInt(hwPulse(p, truthy(a[1]), to > 1000000 ? 1000000 : to));
      return;
    }
    case F_gshout: case F_gshin: {  // shift_out(data, clk, value[, bits, lsb]) / shift_in(data, clk[, bits, lsb])
      bool in = id == F_gshin;
      NEED(in ? 2 : 3);
      int d = gpin(vm, a[0]), c = d < 0 ? -1 : gpin(vm, a[1]);
      if (c < 0) return;
      int k = in ? 2 : 3;
      int bits = n > k ? constrain(asI(a[k]), 1, 32) : 8;
      bool lsb = n > k + 1 && truthy(a[k + 1]);
      uint32_t v = hwShift(d, c, in ? 0 : (uint32_t)asI(a[2]), bits, lsb, in);
      if (in) r = mkInt((int32_t)v);
      return;
    }
    case F_gdht: {  // dht(pin[, 11|22]) -> (temperature, humidity)
      NEED(1);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      float t, h;
      int e = hwDht(p, n > 1 && asI(a[1]) == 11 ? 11 : 22, &t, &h);
      if (e < 0) { lfail(vm, F("OSError"), e == -2 ? F("DHT checksum error") : F("DHT sensor did not answer")); return; }
      ListObj* l = newList(r, true);
      l->v.push_back(mkFloat(t));
      l->v.push_back(mkFloat(h));
      return;
    }
    case F_gds: {  // ds18b20(pin) -> [(id, temperature), ...]
      NEED(1);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      uint8_t rom[8][8];
      float t[8];
      int k = hwDs18b20(p, rom, t, 8);
      ListObj* l = newList(r);
      for (int i = 0; i < k; i++) {
        char b[20];
        snprintf_P(b, sizeof b, PSTR("%02x-%02x%02x%02x%02x%02x%02x"), rom[i][0], rom[i][6], rom[i][5], rom[i][4], rom[i][3], rom[i][2], rom[i][1]);
        Value tv;
        ListObj* e = newList(tv, true);
        e->v.push_back(mkStr(String(b)));
        e->v.push_back(isnan(t[i]) ? Value() : mkFloat(t[i]));
        l->v.push_back(tv);
      }
      return;
    }
    case F_gneo: {  // neopixel(pin, [(r, g, b), ...]) or a flat list r, g, b, r, g, b...
      NEED(2);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      if (a[1].t != T_LIST) { lfail(vm, F("TypeError"), F("neopixel wants a list of (r, g, b)")); return; }
      std::vector<uint8_t> rgb;
      for (auto& x : LST(a[1])->v) {
        if (x.t == T_LIST) for (auto& y : LST(x)->v) rgb.push_back(constrain(asI(y), 0, 255));
        else rgb.push_back(constrain(asI(x), 0, 255));
      }
      int k = rgb.size() / 3;
      for (int i = 0; i < k; i++) std::swap(rgb[i * 3], rgb[i * 3 + 1]);  // R,G,B -> G,R,B
      if (!hwNeopixel(p, rgb.data(), k)) lfail(vm, F("ValueError"), F("neopixel: GPIO 0-15 and 1-256 LEDs"));
      return;
    }
    case F_gspi: {  // spi([bytes][, hz, mode, cs]) -> bytes read
      NEED(1);
      uint8_t b[256];
      int k = 0;
      if (a[0].t == T_LIST) for (auto& x : LST(a[0])->v) { if (k < 256) b[k++] = asI(x); }
      else if (isNum(a[0])) b[k++] = asI(a[0]);
      else { String t = toStr(a[0]); for (unsigned i = 0; i < t.length() && k < 256; i++) b[k++] = t[i]; }
      int cs = n > 3 ? (a[3].t == T_NONE ? -1 : gpin(vm, a[3])) : 15;
      if (n > 3 && a[3].t != T_NONE && cs < 0) return;
      if (!hwSpi(b, k, n > 1 ? asI(a[1]) : 1000000, n > 2 ? asI(a[2]) : 0, cs)) { lfail(vm, F("OSError"), F("SPI is not in this build")); return; }
      ListObj* l = newList(r);
      for (int i = 0; i < k; i++) l->v.push_back(mkInt(b[i]));
      return;
    }
    // ---- display, IR, steppers, encoders, touch (lc_dev)
    case F_dinit: {   // init("ssd1306"[, addr]) / init("st7789", cs, dc[, rst, w, h])
      NEED(1);
#if LC_WITH_DISPLAY
      String t = toStr(a[0]), err;
      bool lcd = t == F("st7789");
      auto ia = [&](int i, int d) { return n > i && a[i].t != T_NONE ? (lcd && i < 4 ? gpin(vm, a[i]) : asI(a[i])) : d; };
      if (!dispInit(t, ia(1, -1), ia(2, -1), ia(3, -1), ia(4, 0), ia(5, 0), err)) lfail(vm, F("OSError"), "display: " + err);
#else
      lfail(vm, F("OSError"), F("no display support in this build"));
#endif
      return;
    }
#if LC_WITH_DISPLAY
    case F_dclear: case F_dfill: case F_dpixel: case F_dline: case F_drect: case F_dtext: case F_dshow:
    case F_dprint: case F_dwidth: case F_dheight: case F_dpower: {
      if (!dispAuto()) { lfail(vm, F("OSError"), F("no display: display.init('ssd1306') first")); return; }
      uint32_t white = dispColor() ? 0xFFFF : 1;
      auto colv = [&](const Value& v, uint32_t d) -> uint32_t {
        if (v.t == T_NONE) return d;
        uint32_t c = d;
        if (v.t == T_STR) { if (!dispParseColor(toStr(v), c)) lfail(vm, F("ValueError"), "unknown colour " + toStr(v)); return c; }
        c = (uint32_t)asI(v);
        return dispColor() ? c : (c ? 1 : 0);
      };
      auto col = [&](int i, uint32_t d) -> uint32_t { return n > i ? colv(a[i], d) : d; };
      switch (id) {
        case F_dclear: dispFill(col(0, 0)); break;
        case F_dfill: dispFill(col(0, white)); break;
        case F_dpixel: NEED(2); dispPixel(asI(a[0]), asI(a[1]), col(2, white)); break;
        case F_dline: NEED(4); dispLine(asI(a[0]), asI(a[1]), asI(a[2]), asI(a[3]), col(4, white)); break;
        case F_drect: {
          NEED(4);
          const Value* fk = kw.get("fill");
          dispRect(asI(a[0]), asI(a[1]), asI(a[2]), asI(a[3]), col(4, white), n > 5 ? truthy(a[5]) : fk && truthy(*fk));
          break;
        }
        case F_dtext: {   // text(s, x, y[, colour][, size=1][, bg=None]): like MicroPython's framebuf
          NEED(3);
          const Value* sk = kw.get("size");
          const Value* bk = kw.get("bg");
          int sz = n > 4 ? asI(a[4]) : sk ? asI(*sk) : 1;
          int32_t bg = -1;
          if (bk && bk->t != T_NONE) bg = colv(*bk, 0);
          dispText(asI(a[1]), asI(a[2]), toStr(a[0]), sz, col(3, white), bg);
          break;
        }
        case F_dshow: dispShow(); break;
        case F_dprint: NEED(1); dispPrint(toStr(a[0])); dispShow(); break;
        case F_dwidth: r = mkInt(dispWidth()); break;
        case F_dheight: r = mkInt(dispHeight()); break;
        case F_dpower: dispPower(n < 1 || truthy(a[0])); break;
      }
      return;
    }
#endif
    case F_drgb: NEED(3); r = mkInt(LC_WITH_DISPLAY ? dispRgb(asI(a[0]), asI(a[1]), asI(a[2])) : 0); return;
#if LC_WITH_IO2
    case F_girrecv: {   // ir_recv(pin) -> None or (address, command); starts listening on the first call
      NEED(1);
      int p = gpin(vm, a[0]);
      if (p < 0) return;
      irListen(p);
      uint16_t ad; uint8_t c; bool rep;
      if (irRead(ad, c, rep) && !rep) { ListObj* l = newList(r, true); l->v.push_back(mkInt(ad)); l->v.push_back(mkInt(c)); }
      return;
    }
    case F_girsend: { NEED(3); int p = gpin(vm, a[0]); if (p >= 0) irSend(p, asI(a[1]), asI(a[2])); return; }
    case F_gstinit: {   // stepper_init(motor, [in1, in2, in3, in4]) or [step, dir]
      NEED(2);
      if (a[1].t != T_LIST) { lfail(vm, F("TypeError"), F("stepper_init wants a list of pins")); return; }
      int pins[4], k = 0;
      for (auto& x : LST(a[1])->v) { if (k < 4) { pins[k] = gpin(vm, x); if (pins[k] < 0) return; } k++; }
      if (!stepInit(asI(a[0]), pins, k)) lfail(vm, F("ValueError"), F("motor 0 or 1, with 4 coil pins or [step, dir]"));
      return;
    }
    case F_gstmove: NEED(2); if (!stepMove(asI(a[0]), asI(a[1]), n > 2 ? asI(a[2]) : 300)) lfail(vm, F("ValueError"), F("stepper_init first")); return;
    case F_gstleft: NEED(1); r = mkInt(stepLeft(asI(a[0]))); return;
    case F_gststop: NEED(1); stepStop(asI(a[0]), n > 1 && truthy(a[1])); return;
    case F_genc: {   // encoder(a, b) starts an encoder and returns its count; encoder(a) reads it
      NEED(1);
      int pa = gpin(vm, a[0]);
      if (pa < 0) return;
      int e = encFind(pa);
      if (e < 0) {
        if (n < 2) { lfail(vm, F("ValueError"), F("encoder(a, b) the first time")); return; }
        int pb = gpin(vm, a[1]);
        e = encFind(-1);
        if (pb < 0 || e < 0 || !encInit(e, pa, pb)) { if (pb >= 0) lfail(vm, F("ValueError"), F("two encoders at most, on interrupt pins")); return; }
      }
      r = mkInt(encRead(e));
      return;
    }
    case F_gencreset: { NEED(1); int p = gpin(vm, a[0]); if (p >= 0) encReset(encFind(p)); return; }
#else
    case F_girrecv: case F_girsend: case F_gstinit: case F_gstmove: case F_gstleft: case F_gststop: case F_genc: case F_gencreset:
      lfail(vm, F("OSError"), F("IR, stepper and encoder support is not in this build"));
      return;
#endif
    case F_gtouch: { NEED(1); int p = gpin(vm, a[0]); if (p < 0) return; int v = touchValue(p); if (v < 0) lfail(vm, F("ValueError"), F("not a touch pin on this chip")); else r = mkInt(v); return; }
#if !LC_WITH_DISPLAY
    case F_dclear: case F_dfill: case F_dpixel: case F_dline: case F_drect: case F_dtext: case F_dshow:
    case F_dprint: case F_dwidth: case F_dheight: case F_dpower:
      lfail(vm, F("OSError"), F("no display support in this build"));
      return;
#endif
    case F_grtc: {  // rtc_mem(slot) reads, rtc_mem(slot, value) writes (64 slots)
      NEED(1);
      uint32_t v = n > 1 ? (uint32_t)asI(a[1]) : 0;
      if (!hwRtcMem(asI(a[0]), &v, 1, n > 1)) { lfail(vm, F("IndexError"), F("RTC slots are 0-63")); return; }
      if (n < 2) r = mkInt((int32_t)v);
      return;
    }
    case F_gfread: {  // flash_read(offset, n) -> list of bytes (root)
      NEED(2);
      if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("flash access needs root")); return; }
      int k = constrain(asI(a[1]), 1, 256);
      uint8_t b[256];
      if (!hwFlashRead((uint32_t)asI(a[0]), b, k)) { lfail(vm, F("OSError"), F("flash read failed")); return; }
      ListObj* l = newList(r);
      for (int i = 0; i < k; i++) l->v.push_back(mkInt(b[i]));
      return;
    }
    case F_gsleep:  // deepsleep(ms) (root): the board resets when it wakes up (wire D0 to RST)
      if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("deep sleep needs root")); return; }
      hwDeepSleep(n ? (uint32_t)asI(a[0]) : 0);
      return;
    case F_gisout: { NEED(1); int p = gpin(vm, a[0]); if (p >= 0) r = mkBool(hwIsOut(p)); return; }
    case F_gmem8: case F_gmem16: case F_gmem32: {
      // machine.mem32(addr) reads, machine.mem32(addr, value) writes (root only, see lc_mem.cpp)
      NEED(1);
      int w = id == F_gmem8 ? 8 : id == F_gmem16 ? 16 : 32;
      uint32_t addr = (uint32_t)asI(a[0]);
      if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("memory access needs root")); return; }
      const __FlashStringHelper* why = memCheck(addr, w, n > 1);
      if (why) { lfail(vm, F("ValueError"), why); return; }
      if (n > 1) { memWrite(addr, w, (uint32_t)asI(a[1])); return; }
      r = mkInt((int32_t)memRead(addr, w));
      return;
    }
    case F_gfreq:
      if (n > 0) {
        int hz = asI(a[0]), mhz = hz >= 1000000 ? hz / 1000000 : hz;
        if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("changing the clock needs root")); return; }
        if ((mhz != 80 && mhz != 160) || !cpuSet(mhz)) { lfail(vm, F("ValueError"), F("freq must be 80 or 160 MHz")); return; }
        return;
      }
      r = mkInt((int32_t)ESP.getCpuFreqMHz() * 1000000);
      return;
    case F_greset:
      if (vm.ctx->user != "root") { lfail(vm, F("PermissionError"), F("reset needs root")); return; }
      ESP.restart();
      return;
    case F_guid: { char b[9]; snprintf_P(b, sizeof b, PSTR("%06x"), (unsigned)ESP.getChipId()); r = mkStr(String(b)); return; }
    case F_gticks: r = mkInt((int32_t)ESP.getCycleCount()); return;
    // ---- _b: runtime of compiled BASIC programs (lc_basic.cpp) ----
    case F_bs: NEED(1); r = mkStr(basStr(a[0])); return;
    case F_bp:
      for (int i = 0; i < n; i++) {
        String t = basStr(a[i]);
        vm.out->print(t);
        int nl = t.lastIndexOf('\n');
        vm.bcol = nl >= 0 ? t.length() - nl - 1 : vm.bcol + t.length();
      }
      return;
    case F_bnl: vm.out->print('\n'); vm.bcol = 0; return;
    case F_btab: NEED(1); { int c = asI(a[0]); while (vm.bcol < c && vm.bcol < 200) { vm.out->print(' '); vm.bcol++; } } return;
    case F_bspc: NEED(1); for (int i = 0; i < asI(a[0]) && i < 200; i++) { vm.out->print(' '); vm.bcol++; } return;
    case F_bzone: do { vm.out->print(' '); vm.bcol++; } while (vm.bcol % 14); return;
    case F_bval: NEED(1); { float f = toStr(a[0]).toFloat(); r = f == (int32_t)f && fabsf(f) < 1e9f ? mkInt((int32_t)f) : mkFloat(f); } return;
    case F_basc: NEED(1); { String t = toStr(a[0]); r = mkInt(t.length() ? (uint8_t)t[0] : 0); } return;
    case F_bchr: NEED(1); r = mkStr(String((char)asI(a[0]))); return;
    case F_bleft: NEED(2); { int k = asI(a[1]); r = mkStr(toStr(a[0]).substring(0, k < 0 ? 0 : k)); } return;
    case F_bright: NEED(2); {
      String t = toStr(a[0]);
      int k = asI(a[1]);
      r = mkStr(k >= (int)t.length() ? t : t.substring(t.length() - (k < 0 ? 0 : k)));
      return;
    }
    case F_bmid: NEED(2); {
      String t = toStr(a[0]);
      int st = asI(a[1]) - 1, k = n > 2 ? asI(a[2]) : (int)t.length();
      if (st < 0) st = 0;
      r = mkStr(t.substring(st, st + (k < 0 ? 0 : k)));
      return;
    }
    case F_binstr: NEED(2);
      if (n > 2) { int st = asI(a[0]) - 1; r = mkInt(toStr(a[1]).indexOf(toStr(a[2]), st < 0 ? 0 : st) + 1); }
      else r = mkInt(toStr(a[0]).indexOf(toStr(a[1])) + 1);
      return;
    case F_bstrs: NEED(2); {
      int k = asI(a[0]);
      char c = a[1].t == T_STR ? (SSTR(a[1]).length() ? SSTR(a[1])[0] : ' ') : (char)asI(a[1]);
      String t;
      for (int i = 0; i < k && i < 1000; i++) t += c;
      r = mkStr(t);
      return;
    }
    case F_bsgn: NEED(1); { float f = asF(a[0]); r = mkInt(f > 0 ? 1 : f < 0 ? -1 : 0); } return;
    case F_brnd: {
      float x = n ? asF(a[0]) : 1;
      if (x > 1) r = mkInt(1 + random((int32_t)x));  // RND(6) -> 1..6
      else r = mkFloat(random(0x7FFFFFFF) / 2147483648.0f);
      return;
    }
    case F_btimer: r = mkFloat(millis() / 1000.0f); return;
    case F_btm: {
      time_t t = time(nullptr);
      struct tm lt;
      localtime_r(&t, &lt);
      char b[16];
      strftime(b, sizeof b, n && asI(a[0]) ? "%Y-%m-%d" : "%H:%M:%S", &lt);
      r = mkStr(String(b));
      return;
    }
    case F_bidiv: NEED(2); if (!asI(a[1])) { lfail(vm, F("ZeroDivisionError"), F("division by zero")); return; } r = mkInt(asI(a[0]) / asI(a[1])); return;
    case F_bmod: NEED(2); if (asF(a[1]) == 0) { lfail(vm, F("ZeroDivisionError"), F("division by zero")); return; }
      if (a[0].t == T_INT && a[1].t == T_INT) r = mkInt(a[0].u.i % a[1].u.i); else r = mkFloat(fmodf(asF(a[0]), asF(a[1])));
      return;
    case F_bpw: NEED(2); { float f = powf(asF(a[0]), asF(a[1])); r = f == (int32_t)f && fabsf(f) < 1e9f ? mkInt((int32_t)f) : mkFloat(f); } return;
    case F_bsplit: NEED(2); {  // INPUT: comma-separated items, the last one takes the rest of the line
      String line = toStr(a[0]);
      int k = asI(a[1]), from = 0;
      std::vector<Value> items;
      for (int i = 0; i < k; i++) {
        int c = i == k - 1 ? -1 : line.indexOf(',', from);
        String it = c < 0 ? line.substring(from) : line.substring(from, c);
        from = c < 0 ? line.length() : c + 1;
        it.trim();
        items.push_back(mkStr(it));
      }
      vm.bcol = 0;
      r = listFrom(std::move(items));
      return;
    }
    case F_brd: NEED(1);
      if (a[0].t != T_LIST || vm.bdp >= LST(a[0])->v.size()) { lfail(vm, F("IndexError"), F("out of DATA")); return; }
      r = LST(a[0])->v[vm.bdp++];
      return;
    case F_brestore: vm.bdp = 0; return;
    case F_bpop: NEED(1);
      if (a[0].t != T_LIST || LST(a[0])->v.empty()) { lfail(vm, F("RuntimeError"), F("RETURN without GOSUB")); return; }
      r = LST(a[0])->v.back();
      LST(a[0])->v.pop_back();
      return;
    case F_bix: NEED(1); { int32_t i = asI(a[0]); if (i < 0) { lfail(vm, F("IndexError"), F("subscript out of range")); return; } r = mkInt(i); } return;
    case F_bseed: randomSeed(n ? (uint32_t)asI(a[0]) : micros()); return;
    case F_bcls: if (!n) vm.out->print(F("\x1b[2J\x1b[H")); vm.bcol = 0; return;
    case F_bbye: vm.bquit = true; vm.exitReq = true; vm.signal = true; return;
    // shell scripts compiled to bytecode (lc_job.cpp)
    case F_shx: case F_shc: {
      NEED(1);
      bool cont = shbcExec(asI(a[0]), id == F_shc);
      r = mkBool(shbcRc() == 0);
      int code;
      if (shbcQuit(code)) { vm.exitReq = true; vm.exitCode = code; vm.signal = true; return; }
      if (!cont) { vm.yieldReq = true; vm.sleepMs = 0; vm.signal = true; }
      return;
    }
    case F_sha: NEED(2); shbcAssign(toStr(a[0]), toStr(a[1])); return;
    case F_sht: NEED(4); if (!shbcTest(toStr(a[1]), toStr(a[2]), toStr(a[3]))) shbcExec(asI(a[0]), true); r = mkBool(shbcRc() == 0); return;
    case F_shy: shbcOk(); r = mkBool(true); return;
    case F_shw: {
      NEED(1);
      std::vector<String> w;
      shbcWords(asI(a[0]), w);
      std::vector<Value> items;
      for (auto& x : w) items.push_back(mkStr(x));
      r = listFrom(std::move(items));
      return;
    }
    case F_shv: NEED(2); shbcSet(toStr(a[0]), toStr(a[1])); return;
    case F_shend: vm.exitReq = true; vm.exitCode = shbcRc(); vm.signal = true; return;
    case F_gflashid:
#ifndef HOST_MOCK
      r = mkInt((int32_t)ESP.getFlashChipId());
#else
      r = mkInt(0);
#endif
      return;
    case F_gled: NEED(1); pinMode(LED_BUILTIN, OUTPUT); digitalWrite(LED_BUILTIN, truthy(a[0]) ? LC_LED_ON : !LC_LED_ON); return;
    case F_isinstance: NEED(2); r = mkBool(typeMatches(vm, a[0], a[1])); return;
    case F_hasattr: case F_getattr: {
      NEED(2);
      uint16_t nm = rtName(vm, toStr(a[1]));
      Value v;
      bool ok = getAttr(vm, a[0], nm, v);
      if (!ok && vm.err && vm.etype == "AttributeError" && (id == F_hasattr || n > 2)) {
        vm.err = false;
        vm.signal = vm.exitReq || vm.yieldReq || vm.inputPending;
        r = id == F_hasattr ? mkBool(false) : a[2];
        return;
      }
      if (ok) r = id == F_hasattr ? mkBool(true) : v;
      return;
    }
    case F_setattr: {
      NEED(3);
      uint16_t nm = rtName(vm, toStr(a[1]));
      if (a[0].t == T_INST && !INST(a[0])->native) INST(a[0])->a.set(nm, a[2]);
      else if (a[0].t == T_CLASS) CLS(a[0])->a.set(nm, a[2]);
      else lfail(vm, F("AttributeError"), F("can't set attribute"));
      return;
    }
    case F_delattr: {
      NEED(2);
      uint16_t nm = rtName(vm, toStr(a[1]));
      AttrMap* m = a[0].t == T_INST ? &INST(a[0])->a : a[0].t == T_CLASS ? &CLS(a[0])->a : nullptr;
      if (m) for (size_t i = 0; i < m->k.size(); i++) if (m->k[i] == nm) { m->k.erase(m->k.begin() + i); m->v.erase(m->v.begin() + i); return; }
      lfail(vm, F("AttributeError"), toStr(a[1]));
      return;
    }
    case F_callable: {
      NEED(1);
      uint8_t t = a[0].t;
      r = mkBool(t == T_FUNC || t == T_CLOS || t == T_BUILTIN || t == T_BOUND || t == T_CLASS);
      return;
    }
    case F_map: case F_filter: {
      if (lazyIter(vm, id, a, n, kw, r)) return;
      NEED(2);
      std::vector<Value> out;
      if (id == F_map && n > 2) {  // map(f, a, b): pairs
        std::vector<std::vector<Value>> cols(n - 1);
        size_t m = 0xFFFF;
        for (int i = 1; i < n; i++) { if (!toVec(vm, a[i], cols[i - 1])) return; m = std::min(m, cols[i - 1].size()); }
        for (size_t k = 0; k < m; k++) {
          Value args[8], x;
          int na = std::min(n - 1, 8);
          for (int i = 0; i < na; i++) args[i] = cols[i][k];
          if (!callValue(vm, a[0], args, na, x)) return;
          out.push_back(x);
        }
      } else {
        std::vector<Value> v;
        if (!toVec(vm, a[1], v)) return;
        for (auto& x : v) {
          Value y, xx = x;
          if (id == F_filter && a[0].t == T_NONE) { if (truthy(x)) out.push_back(x); continue; }
          if (!callValue(vm, a[0], &xx, 1, y)) return;
          if (id == F_map) out.push_back(y); else if (truthy(y)) out.push_back(x);
        }
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_set: case F_frozenset: {
      Value lv;
      ListObj* l = newList(lv);
      l->set = true;
      if (n) { std::vector<Value> v; if (!toVec(vm, a[0], v)) return; for (auto& x : v) setAdd(l, x); }
      r = lv;
      return;
    }
    case F_iter: NEED(1); makeIter(vm, a[0], r); return;
    case F_next: {
      NEED(1);
      if (a[0].t == T_INST) {
        if (!dunder(vm, a[0], "__next__", nullptr, 0, r) && !vm.err) TYPEERR(F("object is not an iterator"));
        if (vm.err && vm.etype == "StopIteration" && n > 1) { vm.err = false; vm.signal = false; r = a[1]; }
        return;
      }
      if (a[0].t != T_ITER && a[0].t != T_GEN) { TYPEERR(F("object is not an iterator")); return; }
      if (!(a[0].t == T_GEN ? genNext(vm, (GenObj*)a[0].u.o, r) : iterNext(vm, (IterObj*)a[0].u.o, r)) && !vm.err) {
        if (n > 1) r = a[1]; else lfail(vm, F("StopIteration"), String());
      }
      return;
    }
    case F_id: NEED(1); r = mkInt(isObjT(a[0].t) ? (int32_t)(intptr_t)a[0].u.o : a[0].u.i); return;
    case F_hash: NEED(1); { String t = toRepr(a[0]); uint32_t h = 2166136261u; for (unsigned i = 0; i < t.length(); i++) { h ^= (uint8_t)t[i]; h *= 16777619u; } r = mkInt((int32_t)(h & 0x7FFFFFFF)); } return;
    case F_format: NEED(1); r = mkStr(fmtSpec(vm, a[0], n > 1 ? toStr(a[1]) : String())); return;
    case F_staticmethod: case F_classmethod: case F_property: {
      NEED(1);
      WrapObj* w = new WrapObj();
      w->kind = id == F_staticmethod ? 1 : id == F_classmethod ? 2 : 3;
      w->fn = a[0];
      r = mkObj(T_WRAP, w);
      return;
    }
    case F_super: {
      if (vm.frames.empty() || vm.frames.back().defcls.t != T_CLASS || vm.frames.back().lv.empty()) {
        lfail(vm, F("RuntimeError"), F("super(): no arguments"));
        return;
      }
      Frame& f = vm.frames.back();
      SuperObj* sp = new SuperObj();
      sp->self = f.lv[0];
      sp->cls = CLS(f.defcls)->base;
      r = mkObj(T_SUPER, sp);
      return;
    }
    case F_object: { InstObj* in = new InstObj(); r = mkObj(T_INST, in); return; }
    case F_exception: { Value c; excClass(vm, rtName(vm, F("Exception")), c); r = excNew(vm, c, std::vector<Value>(a, a + n)); return; }
    case F_asin: NEED(1); r = mkFloat(asinf(asF(a[0]))); return;
    case F_acos: NEED(1); r = mkFloat(acosf(asF(a[0]))); return;
    case F_atan: NEED(1); r = mkFloat(atanf(asF(a[0]))); return;
    case F_log10: NEED(1); if (asF(a[0]) <= 0) { VALERR(F("math domain error")); return; } r = mkFloat(log10f(asF(a[0]))); return;
    case F_log2: NEED(1); if (asF(a[0]) <= 0) { VALERR(F("math domain error")); return; } r = mkFloat(log2f(asF(a[0]))); return;
    case F_hypot: NEED(2); r = mkFloat(hypotf(asF(a[0]), asF(a[1]))); return;
    case F_degrees: NEED(1); r = mkFloat(asF(a[0]) * 57.2957795f); return;
    case F_radians: NEED(1); r = mkFloat(asF(a[0]) * 0.0174532925f); return;
    case F_isnan: NEED(1); r = mkBool(isnan(asF(a[0]))); return;
    case F_isinf: NEED(1); r = mkBool(isinf(asF(a[0]))); return;
    case F_trunc: NEED(1); r = mkInt((int32_t)truncf(asF(a[0]))); return;
    case F_fmod: NEED(2); r = mkFloat(fmodf(asF(a[0]), asF(a[1]))); return;
    case F_gcd: { NEED(2); int32_t x = abs(asI(a[0])), y = abs(asI(a[1])); while (y) { int32_t t = x % y; x = y; y = t; } r = mkInt(x); return; }
    case F_factorial: {
      NEED(1);
      int32_t k = asI(a[0]);
      if (k < 0) { VALERR(F("factorial() not defined for negative values")); return; }
      int64_t f = 1;
      for (int32_t i = 2; i <= k; i++) {
        f *= i;
        if (f > 2147483647LL) {  // past int32: carry on in float (inf when too big)
          float g = (float)f;
          for (int32_t j = i + 1; j <= k && g < 3.4e38f; j++) g *= j;
          r = mkFloat(g);
          return;
        }
      }
      r = mkInt((int32_t)f);
      return;
    }
    case F_isclose: {
      NEED(2);
      const Value* rt = kw.get("rel_tol");
      const Value* at = kw.get("abs_tol");
      float x = asF(a[0]), y = asF(a[1]), rel = rt ? asF(*rt) : 1e-6f, ab = at ? asF(*at) : 0;
      r = mkBool(fabsf(x - y) <= fmaxf(rel * fmaxf(fabsf(x), fabsf(y)), ab));
      return;
    }
    case F_shuffle: {
      NEED(1);
      if (a[0].t != T_LIST) { TYPEERR(F("shuffle needs a list")); return; }
      auto& v = LST(a[0])->v;
      for (int i = (int)v.size() - 1; i > 0; i--) std::swap(v[i], v[random(i + 1)]);
      return;
    }
    case F_seed: randomSeed(n ? (uint32_t)asI(a[0]) : (uint32_t)micros()); return;
    case F_randrange: {
      NEED(1);
      int32_t lo = n > 1 ? asI(a[0]) : 0, hi = n > 1 ? asI(a[1]) : asI(a[0]), st = n > 2 ? asI(a[2]) : 1;
      if (st == 0 || (st > 0 ? hi <= lo : hi >= lo)) { VALERR(F("empty range for randrange()")); return; }
      int32_t cnt = st > 0 ? (hi - lo + st - 1) / st : (lo - hi - st - 1) / (-st);
      r = mkInt(lo + st * random(cnt));
      return;
    }
    case F_sample: {
      NEED(2);
      std::vector<Value> v;
      if (!toVec(vm, a[0], v)) return;
      int k = asI(a[1]);
      if (k < 0 || k > (int)v.size()) { VALERR(F("sample larger than population")); return; }
      for (int i = 0; i < k; i++) std::swap(v[i], v[i + random(v.size() - i)]);
      v.resize(k);
      r = listFrom(std::move(v));
      return;
    }
    case F_getrandbits: NEED(1); r = mkInt((int32_t)(RANDOM_REG32 & ((asI(a[0]) >= 32) ? 0x7FFFFFFF : ((1u << asI(a[0])) - 1)))); return;
    case F_strftime: {
      NEED(1);
      struct tm tmv;
      time_t t = time(nullptr);
      localtime_r(&t, &tmv);
      if (n > 1 && a[1].t == T_LIST && LST(a[1])->v.size() >= 6) {
        auto& f = LST(a[1])->v;
        tmv.tm_year = asI(f[0]) - 1900; tmv.tm_mon = asI(f[1]) - 1; tmv.tm_mday = asI(f[2]);
        tmv.tm_hour = asI(f[3]); tmv.tm_min = asI(f[4]); tmv.tm_sec = asI(f[5]);
        if (f.size() > 6) tmv.tm_wday = (asI(f[6]) + 1) % 7;
      }
      char buf[96];
      strftime(buf, sizeof(buf), toStr(a[0]).c_str(), &tmv);
      r = mkStr(buf);
      return;
    }
    case F_mktime: {
      NEED(1);
      if (a[0].t != T_LIST || LST(a[0])->v.size() < 6) { TYPEERR(F("mktime needs a time tuple")); return; }
      auto& f = LST(a[0])->v;
      struct tm tmv = {};
      tmv.tm_year = asI(f[0]) - 1900; tmv.tm_mon = asI(f[1]) - 1; tmv.tm_mday = asI(f[2]);
      tmv.tm_hour = asI(f[3]); tmv.tm_min = asI(f[4]); tmv.tm_sec = asI(f[5]);
      tmv.tm_isdst = -1;
      r = mkInt((int32_t)mktime(&tmv));
      return;
    }
    case F_pjoin: {
      NEED(1);
      String p = toStr(a[0]);
      for (int i = 1; i < n; i++) {
        String q = toStr(a[i]);
        if (q.startsWith("/")) p = q;
        else if (!p.length() || p.endsWith("/")) p += q;
        else p += "/" + q;
      }
      r = mkStr(p);
      return;
    }
    case F_pexists: NEED(1); { String p = resolvePath(vm, a[0]); r = mkBool(LittleFS.exists(p) || fsIsDir(p)); } return;
    case F_pisdir: NEED(1); r = mkBool(fsIsDir(resolvePath(vm, a[0]))); return;
    case F_pisfile: NEED(1); { String p = resolvePath(vm, a[0]); r = mkBool(LittleFS.exists(p) && !fsIsDir(p)); } return;
    case F_pbasename: NEED(1); { String p = toStr(a[0]); int k = p.lastIndexOf('/'); r = mkStr(p.substring(k + 1)); } return;
    case F_pdirname: NEED(1); { String p = toStr(a[0]); int k = p.lastIndexOf('/'); r = mkStr(k < 0 ? String() : k == 0 ? String("/") : p.substring(0, k)); } return;
    case F_psplit: case F_psplitext: {
      NEED(1);
      String p = toStr(a[0]);
      int k;
      if (id == F_psplit) k = p.lastIndexOf('/');
      else { k = p.lastIndexOf('.'); int sl = p.lastIndexOf('/'); if (k <= sl + 1) k = -1; }
      std::vector<Value> v;
      if (id == F_psplit) { v.push_back(mkStr(k < 0 ? String() : k == 0 ? String("/") : p.substring(0, k))); v.push_back(mkStr(p.substring(k + 1))); }
      else { v.push_back(mkStr(k < 0 ? p : p.substring(0, k))); v.push_back(mkStr(k < 0 ? String() : p.substring(k))); }
      r = listFrom(std::move(v), true);
      return;
    }
    case F_pgetsize: case F_stat: {
      NEED(1);
      String p = resolvePath(vm, a[0]);
      if (!LittleFS.exists(p)) { lfail(vm, F("FileNotFoundError"), p); return; }
      File f = LittleFS.open(p, "r");
      int32_t sz = f ? f.size() : 0;
      if (f) f.close();
      if (id == F_pgetsize) { r = mkInt(sz); return; }
      std::vector<Value> v;  // st_mode .. st_size (index 6) like MicroPython
      v.push_back(mkInt(fsIsDir(p) ? 0x4000 : 0x8000));
      for (int i = 0; i < 5; i++) v.push_back(mkInt(0));
      v.push_back(mkInt(sz));
      for (int i = 0; i < 3; i++) v.push_back(mkInt(0));
      r = listFrom(std::move(v), true);
      return;
    }
    case F_rmdir: NEED(1); { String p = resolvePath(vm, a[0]); if (!fsIsDir(p) || !LittleFS.rmdir(p)) lfail(vm, F("OSError"), F("cannot remove directory")); } return;
    case F_chdir: {
      NEED(1);
      String p = resolvePath(vm, a[0]);
      if (!fsIsDir(p)) { lfail(vm, F("FileNotFoundError"), p); return; }
      vm.ctx->cwd = p;
      return;
    }
    case F_uname: {
      std::vector<Value> v;
      v.push_back(mkStr(F(LC_CORE_NAME)));
      v.push_back(mkStr(shellHostname()));
      v.push_back(mkStr(F(LC_VERSION)));
      v.push_back(mkStr(F(LC_NAME " " LC_VERSION)));
      v.push_back(mkStr(F(LC_CPU_NAME)));
      r = listFrom(std::move(v), true);
      return;
    }
    case F_jdumps: case F_jdump: {
      NEED(id == F_jdump ? 2 : 1);
      const Value* ind = kw.get("indent");
      String o;
      jsonDump(vm, o, a[0], ind && ind->t != T_NONE ? asI(*ind) : -1, 0);
      if (vm.err) return;
      if (id == F_jdumps) { r = mkStr(o); return; }
      if (a[1].t != T_FILE) { TYPEERR(F("json.dump needs a file")); return; }
      Value s = mkStr(o);
      callMethod(vm, a[1], rtName(vm, F("write")), &s, 1, kw, r);
      r = Value();
      return;
    }
    case F_jloads: case F_jload: {
      NEED(1);
      String src = a[0].t == T_FILE ? fsReadFile(((FileObj*)a[0].u.o)->path) : toStr(a[0]);
      jsonLoads(vm, src, r);
      return;
    }
    case F_rmatch: case F_rsearch: case F_rfullmatch: case F_rfindall: case F_rsub: case F_rsplit: {
      NEED(2);
      static const int8_t W[] = {M_match, M_search, M_fullmatch, M_findall, M_sub, M_split};
      int which = W[id - F_rmatch];
      int fl = reFlags(kw.get("flags"));
      if (which == M_sub) { if (n > 4) fl = asI(a[4]); reCall(vm, which, toStr(a[0]), fl, a + 1, n - 1, kw, r); }
      else { if (n > 2 && which != M_split) fl = asI(a[2]); if (n > 3 && which == M_split) fl = asI(a[3]); reCall(vm, which, toStr(a[0]), fl, a + 1, std::min(n - 1, which == M_split ? 2 : 1), kw, r); }
      return;
    }
    case F_rcompile: {
      NEED(1);
      Regex re;
      int fl = n > 1 ? asI(a[1]) : reFlags(kw.get("flags"));
      if (!reCompile(vm, toStr(a[0]), fl, re)) return;
      InstObj* in = new InstObj();
      r = mkObj(T_INST, in);
      in->native = 3;
      in->ns = toStr(a[0]);
      in->nat.push_back(fl);
      return;
    }
    case F_rescape: {
      NEED(1);
      String t = toStr(a[0]), o;
      for (unsigned i = 0; i < t.length(); i++) { if (strchr(".^$*+?{}[]\\|()", t[i])) o += '\\'; o += t[i]; }
      r = mkStr(o);
      return;
    }
    case F_defaultdict: {
      DictObj* d = newDict(r);
      if (n) d->dflt = a[0];
      return;
    }
    case F_counter: {
      DictObj* d = newDict(r);
      d->dflt = mkInt(0);
      if (n) {
        if (a[0].t == T_DICT) { d->k = DCT(a[0])->k; d->v = DCT(a[0])->v; return; }
        std::vector<Value> v;
        if (!toVec(vm, a[0], v)) return;
        for (auto& x : v) {
          int i = dictFind(d, x);
          if (i < 0) { d->k.push_back(x); d->v.push_back(mkInt(1)); } else d->v[i] = mkInt(d->v[i].u.i + 1);
        }
      }
      return;
    }
    case F_namedtuple: {
      NEED(2);
      ClassObj* c = new ClassObj();
      Value cv = mkObj(T_CLASS, c);
      c->name = rtName(vm, toStr(a[0]));
      std::vector<Value> fv;
      if (a[1].t == T_STR) {
        String f = SSTR(a[1]);
        f.replace(",", " ");
        Value fs = mkStr(f), parts;
        callMethod(vm, fs, rtName(vm, F("split")), nullptr, 0, kw, parts);
        if (parts.t == T_LIST) fv = LST(parts)->v;
      } else if (!toVec(vm, a[1], fv)) return;
      for (auto& x : fv) c->fields.push_back(rtName(vm, toStr(x)));
      r = cv;
      return;
    }
    case F_dataclass: {  // @dataclass: fields from the class's annotations, after the base class's
      if (!n || a[0].t != T_CLASS) { r = mkTag(T_BUILTIN, F_dataclass); return; }  // @dataclass(...)
      ClassObj* c = CLS(a[0]);
      c->dc = true;
      c->fields.clear();
      if (c->base.t == T_CLASS) c->fields = CLS(c->base)->fields;
      for (auto f : c->ann) if (std::find(c->fields.begin(), c->fields.end(), f) == c->fields.end()) c->fields.push_back(f);
      r = a[0];
      return;
    }
    case F_dcfield: {
      const Value* d = kw.get("default");
      const Value* f = kw.get("default_factory");
      if (f) { WrapObj* w = new WrapObj(); w->kind = 4; w->fn = *f; r = mkObj(T_WRAP, w); }
      else if (d) r = *d;
      return;
    }
    case F_fromkeys: {
      NEED(1);
      std::vector<Value> ks;
      if (!toVec(vm, a[0], ks)) return;
      DictObj* d = newDict(r);
      for (auto& k : ks) dictSet(d, k, n > 1 ? a[1] : Value());
      return;
    }
    case F_asdict: { NEED(1); Value o = a[0]; callMethod(vm, o, rtName(vm, F("_asdict")), nullptr, 0, kw, r); return; }
    case F_b64enc: NEED(1); r = mkStr(b64enc(toStr(a[0]))); return;
    case F_b64dec: NEED(1); r = mkStr(b64dec(toStr(a[0]))); return;
    case F_rqget: httpCall(vm, "GET", a, n, kw, r); return;
    case F_rqpost: httpCall(vm, "POST", a, n, kw, r); return;
    case F_rqput: httpCall(vm, "PUT", a, n, kw, r); return;
    case F_rqdelete: httpCall(vm, "DELETE", a, n, kw, r); return;
    case F_freemem: r = mkInt(ESP.getFreeHeap()); return;
    case F_gccollect: return;
#if LC_WITH_LINK
    case F_uopen: case F_uwrite: case F_uread: case F_uany: case F_uclose: case F_nowon: case F_nowsend: case F_nowrecv:
    case F_nowpeer: case F_wsconn: case F_wssend: case F_wsrecv: case F_wsclose: case F_wsbcast: case F_wsnext: case F_wsclients:
      linkCall(vm, id, a, n, kw, r);
      return;
#endif
#if LC_WITH_USB
    case F_usbtype: case F_usbkey: case F_usbmove: case F_usbclick: case F_usbscroll: case F_usbmedia: case F_usbready:
      linkCall(vm, id, a, n, kw, r);
      return;
#endif
#if LC_WITH_BUS
    case F_mbread: case F_mbwrite: case F_mbget: case F_mbset: case F_coget: case F_coput: case F_copost: case F_covar:
    case F_canopen: case F_cansend: case F_canrecv: case F_canclose:
      busCall(vm, id, a, n, kw, r);
      return;
#endif
#if LC_WITH_BLE
    case F_blserve: case F_blsend: case F_blrecv: case F_blset: case F_blget:
      busCall(vm, id, a, n, kw, r);
      return;
#endif
#if LC_WITH_AUDIO
    case F_autone: case F_auplay: case F_ausay: case F_aubusy: case F_austop: case F_auvol:
      busCall(vm, id, a, n, kw, r);
      return;
#endif
#if LC_WITH_ENGINES
    case F_sqopen: case F_sqrun: case F_sqclose: sqlCall(vm, id, a, n, r); return;
#endif
    case F_mqconnect: case F_mqpub: case F_mqsub: case F_mqcheck: case F_mqclose:
      mqttCall(vm, id, a, n, kw, r);
      return;
    case F_arun: case F_asleep: case F_asleepms: case F_atask: case F_agather: case F_aevent:
    case F_aqueue: case F_awaitfor: case F_acurrent:
      asyncioCall(vm, id, a, n, kw, r);
      return;
    case F_spack: case F_sunpack: case F_sunpackf: case F_scalc: structCall(vm, id, a, n, r); return;
    case F_shopen: shelfOpen(vm, a, n, r); return;
    case F_choices: {
      NEED(1);
      std::vector<Value> pop, w;
      if (!toVec(vm, a[0], pop)) return;
      const Value* wk = n > 1 ? &a[1] : kw.get("weights");
      const Value* kk = kw.get("k");
      int k = kk ? asI(*kk) : 1;
      if (pop.empty()) { lfail(vm, F("IndexError"), F("cannot choose from an empty sequence")); return; }
      if (wk && wk->t != T_NONE && (!toVec(vm, *wk, w) || w.size() != pop.size())) { VALERR(F("weights must match the population")); return; }
      float tot = 0;
      for (auto& x : w) tot += asF(x);
      std::vector<Value> out;
      for (int i = 0; i < k && i < 10000; i++) {
        if (w.empty() || tot <= 0) { out.push_back(pop[random(pop.size())]); continue; }
        float x = random(0x7FFFFFFF) / 2147483648.0f * tot;
        size_t j = 0;
        while (j + 1 < w.size() && (x -= asF(w[j])) >= 0) j++;
        out.push_back(pop[j]);
      }
      r = listFrom(std::move(out));
      return;
    }
    case F_gauss: {
      float mu = n > 0 ? asF(a[0]) : 0, sg = n > 1 ? asF(a[1]) : 1;
      float u1 = (random(0x7FFFFFFF) + 1.0f) / 2147483649.0f, u2 = random(0x7FFFFFFF) / 2147483648.0f;
      r = mkFloat(mu + sg * sqrtf(-2 * logf(u1)) * cosf(6.2831853f * u2));
      return;
    }
    case F_hexlify: {
      NEED(1);
      String in = toStr(a[0]), o;
      String sep = n > 1 ? toStr(a[1]) : String();
      static const char HX[] = "0123456789abcdef";
      for (size_t i = 0; i < in.length(); i++) {
        if (i && sep.length()) o += sep;
        o += HX[(uint8_t)in[i] >> 4];
        o += HX[(uint8_t)in[i] & 15];
      }
      r = mkStr(o);
      return;
    }
    case F_unhexlify: {
      NEED(1);
      String in = toStr(a[0]), o;
      auto hv = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
      if (in.length() % 2) { lfail(vm, F("binascii.Error"), F("Odd-length string")); return; }
      for (size_t i = 0; i < in.length(); i += 2) {
        int h = hv(in[i]), l = hv(in[i + 1]);
        if (h < 0 || l < 0) { lfail(vm, F("binascii.Error"), F("Non-hexadecimal digit found")); return; }
        o += (char)(h * 16 + l);
      }
      r = mkStr(o);
      return;
    }
  }
  TYPEERR(F("not callable"));
}

// ---- shelve
static uint32_t shHash(const String& k) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < k.length(); i++) { h ^= (uint8_t)k[i]; h *= 16777619u; }
  return h;
}
static bool shKey(LpyVM& vm, const Value& k, String& out) {
  if (k.t != T_STR) { TYPEERR(F("shelve keys must be strings")); return false; }
  out = SSTR(k);
  if (out.length() > 250) { VALERR(F("shelve key too long (250 max)")); return false; }
  return true;
}
static bool shOk(LpyVM& vm, ShelfObj* sh) {
  if (sh->closed) { VALERR(F("invalid operation on closed shelf")); return false; }
  return true;
}
// reads the record at off; returns false at the end / on damage
static bool shRead(File& f, uint32_t off, char& kind, String& key, String* val, uint32_t& next) {
  if (!f.seek(off)) return false;
  uint8_t hdr[7];
  if (f.read(hdr, 7) != 7) return false;
  kind = hdr[0];
  uint32_t kl = hdr[1] | hdr[2] << 8, vl = hdr[3] | hdr[4] << 8 | (uint32_t)hdr[5] << 16 | (uint32_t)hdr[6] << 24;
  if ((kind != 'S' && kind != 'D') || kl > 250 || vl > 60000) return false;
  key = String();
  key.reserve(kl);
  for (uint32_t i = 0; i < kl; i++) { int c = f.read(); if (c < 0) return false; key += (char)c; }
  if (val) {
    *val = String();
    if (!val->reserve(vl)) return false;
    char buf[64];
    uint32_t left = vl;
    while (left) {
      int n = f.read((uint8_t*)buf, left < sizeof buf ? left : sizeof buf);
      if (n <= 0) return false;
      val->concat(buf, n);
      left -= n;
    }
  }
  next = off + 7 + kl + vl;
  return true;
}
static int shFind(ShelfObj* sh, File& f, const String& key) {
  uint32_t h = shHash(key);
  for (size_t i = 0; i < sh->h.size(); i++) {
    if (sh->h[i] != h) continue;
    char k; String kk; uint32_t nx;
    if (shRead(f, sh->off[i], k, kk, nullptr, nx) && kk == key) return i;
  }
  return -1;
}
static void shelfOpen(LpyVM& vm, Value* a, int n, Value& r) {
  if (n < 1) { TYPEERR(F("shelve.open(filename, flag='c')")); return; }
  String path = resolvePath(vm, a[0]);
  String flag = n > 1 ? toStr(a[1]) : String('c');
  ShelfObj* sh = new ShelfObj();
  Value sv = mkObj(T_SHELF, sh);
  sh->path = path;
  sh->ro = flag == "r";
  const String& u = vm.ctx->user;
  bool exists = LittleFS.exists(path);
  if (exists && fsIsDir(path)) { lfail(vm, F("IsADirectoryError"), path); return; }
  if (!exists && (sh->ro || flag == "w")) { lfail(vm, F("FileNotFoundError"), String(F("No such file: ")) + path); return; }
  if (sh->ro ? !permCanRead(u, path) : !permCanWrite(u, path) || (exists && !permCanRead(u, path))) {
    lfail(vm, F("PermissionError"), F("Permission denied"));
    return;
  }
  if (flag == "n" || !exists) {
    File f = LittleFS.open(path, "w");
    if (!f) { lfail(vm, F("OSError"), String(F("cannot create ")) + path); return; }
    f.close();
    if (!exists) permCreated(u, path);
  } else {
    File f = LittleFS.open(path, "r");
    uint32_t off = 0, total = f.size();
    char k; String key; uint32_t nx;
    while (off < total && shRead(f, off, k, key, nullptr, nx)) {
      uint32_t h = shHash(key);
      int found = -1;
      for (size_t i = 0; i < sh->h.size(); i++) {
        if (sh->h[i] != h) continue;
        char k2; String kk; uint32_t n2;
        uint32_t keep = off;
        if (shRead(f, sh->off[i], k2, kk, nullptr, n2) && kk == key) { found = i; }
        f.seek(keep);
        if (found >= 0) break;
      }
      if (found >= 0) {
        char k2; String kk; uint32_t n2;
        shRead(f, sh->off[found], k2, kk, nullptr, n2);
        sh->waste += n2 - sh->off[found];
        if (k == 'S') sh->off[found] = off;
        else { sh->h.erase(sh->h.begin() + found); sh->off.erase(sh->off.begin() + found); sh->waste += nx - off; }
      } else if (k == 'S') {
        if (sh->h.size() >= 4000) { lfail(vm, F("MemoryError"), F("shelf has too many keys (4000 max)")); return; }
        sh->h.push_back(h);
        sh->off.push_back(off);
      } else sh->waste += nx - off;
      off = nx;
      if ((sh->h.size() & 63) == 0) yield();
    }
    sh->size = off;  // a damaged tail is ignored (and overwritten by the next compaction)
    if (off < total) sh->waste += total - off;
  }
  r = sv;
}
static bool shelfGet(LpyVM& vm, ShelfObj* sh, const Value& key, Value& r) {
  String k;
  if (!shOk(vm, sh) || !shKey(vm, key, k)) return false;
  File f = LittleFS.open(sh->path, "r");
  if (!f) { lfail(vm, F("OSError"), F("shelf file is gone")); return false; }
  int i = shFind(sh, f, k);
  if (i < 0) return false;
  char kind; String kk, val; uint32_t nx;
  if (!shRead(f, sh->off[i], kind, kk, &val, nx)) { lfail(vm, F("MemoryError"), F("cannot read value")); return false; }
  f.close();
  return jsonLoads(vm, val, r);
}
static void shelfCompact(ShelfObj* sh) {
  String tmp = sh->path + "~";
  File in = LittleFS.open(sh->path, "r"), out = LittleFS.open(tmp, "w");
  if (!in || !out) return;
  uint32_t pos = 0;
  std::vector<uint32_t> noff;
  for (size_t i = 0; i < sh->off.size(); i++) {
    char k; String key; uint32_t nx;
    if (!shRead(in, sh->off[i], k, key, nullptr, nx)) return;
    uint32_t len = nx - sh->off[i];
    in.seek(sh->off[i]);
    uint8_t buf[128];
    uint32_t left = len;
    while (left) {
      int n = in.read(buf, left < sizeof buf ? left : sizeof buf);
      if (n <= 0 || out.write(buf, n) != (size_t)n) { out.close(); LittleFS.remove(tmp); return; }
      left -= n;
    }
    noff.push_back(pos);
    pos += len;
    yield();
  }
  in.close();
  out.close();
  LittleFS.remove(sh->path);
  LittleFS.rename(tmp, sh->path);
  sh->off = noff;
  sh->size = pos;
  sh->waste = 0;
}
// v == nullptr: delete
static void shelfSet(LpyVM& vm, ShelfObj* sh, const Value& key, const Value* v) {
  String k;
  if (!shOk(vm, sh) || !shKey(vm, key, k)) return;
  if (sh->ro) { lfail(vm, F("PermissionError"), F("shelf is read-only")); return; }
  String val;
  if (v) { jsonDump(vm, val, *v, -1, 0); if (vm.err) return; }
  if (val.length() > 60000) { VALERR(F("value too large for a shelf")); return; }
  File rf = LittleFS.open(sh->path, "r");
  int i = rf ? shFind(sh, rf, k) : -1;
  uint32_t oldLen = 0;
  if (i >= 0) { char kd; String kk; uint32_t nx; shRead(rf, sh->off[i], kd, kk, nullptr, nx); oldLen = nx - sh->off[i]; }
  rf.close();
  if (!v && i < 0) { lfail(vm, F("KeyError"), quoteStr(k)); return; }
  FSInfo fi;
  fsInfo(fi);
  if (fi.totalBytes - fi.usedBytes < val.length() + k.length() + 8192) { lfail(vm, F("OSError"), F("No space left on device")); return; }
  File f = LittleFS.open(sh->path, "a");
  if (!f) { lfail(vm, F("OSError"), F("cannot write the shelf")); return; }
  uint8_t hdr[7] = {(uint8_t)(v ? 'S' : 'D'), (uint8_t)k.length(), (uint8_t)(k.length() >> 8),
                    (uint8_t)val.length(), (uint8_t)(val.length() >> 8), (uint8_t)(val.length() >> 16), 0};
  uint32_t at = sh->size;
  bool ok = f.write(hdr, 7) == 7 && f.write((const uint8_t*)k.c_str(), k.length()) == k.length() &&
            f.write((const uint8_t*)val.c_str(), val.length()) == val.length();
  f.close();
  if (!ok) { lfail(vm, F("OSError"), F("No space left on device")); return; }
  uint32_t recLen = 7 + k.length() + val.length();
  sh->size += recLen;
  if (i >= 0) sh->waste += oldLen;
  if (!v) {
    sh->waste += recLen;
    sh->h.erase(sh->h.begin() + i);
    sh->off.erase(sh->off.begin() + i);
  } else if (i >= 0) sh->off[i] = at;
  else {
    if (sh->h.size() >= 4000) { lfail(vm, F("MemoryError"), F("shelf has too many keys (4000 max)")); return; }
    sh->h.push_back(shHash(k));
    sh->off.push_back(at);
  }
  if (sh->waste > 16384 && sh->waste > sh->size / 2) shelfCompact(sh);
}
static void shelfKeys(LpyVM& vm, ShelfObj* sh, std::vector<Value>& keys, std::vector<Value>* vals) {
  if (!shOk(vm, sh)) return;
  if (sh->off.size() > 2000) { lfail(vm, F("MemoryError"), F("too many keys for a list, use get() / in")); return; }
  File f = LittleFS.open(sh->path, "r");
  for (auto o : sh->off) {
    char k; String key, val; uint32_t nx;
    if (!shRead(f, o, k, key, vals ? &val : nullptr, nx)) { lfail(vm, F("OSError"), F("shelf file is damaged")); return; }
    keys.push_back(mkStr(key));
    if (vals) { Value x; if (!jsonLoads(vm, val, x)) return; vals->push_back(x); }
  }
}

// struct: pack/unpack binary data. Byte strings are str here (one char per byte).
static int structSize(char c) {
  switch (c) {
    case 'x': case 'c': case 'b': case 'B': case '?': case 's': return 1;
    case 'h': case 'H': return 2;
    case 'i': case 'I': case 'l': case 'L': case 'f': return 4;
    case 'q': case 'Q': case 'd': return 8;
  }
  return -1;
}
// walks the format: fn(code, count) for each item; returns the total size or -1
template <typename F>
static int structWalk(LpyVM& vm, const String& fmt, bool& big, F fn) {
  big = false;
  size_t i = 0;
  if (i < fmt.length() && strchr("<>!=@", fmt[i])) { big = fmt[i] == '>' || fmt[i] == '!'; i++; }
  int total = 0;
  while (i < fmt.length()) {
    char c = fmt[i];
    if (c == ' ') { i++; continue; }
    int cnt = 1;
    if (isdigit((unsigned char)c)) {
      cnt = 0;
      while (i < fmt.length() && isdigit((unsigned char)fmt[i])) cnt = cnt * 10 + (fmt[i++] - '0');
      if (i >= fmt.length()) break;
      c = fmt[i];
    }
    int sz = structSize(c);
    if (sz < 0) { lfail(vm, F("struct.error"), String(F("bad char in struct format: ")) + c); return -1; }
    if (!fn(c, cnt)) return -1;
    total += sz * cnt;
    i++;
  }
  return total;
}
static void structCall(LpyVM& vm, int id, Value* a, int n, Value& r) {
  if (n < 1 || a[0].t != T_STR) { TYPEERR(F("struct needs a format string")); return; }
  const String fmt = SSTR(a[0]);
  bool big;
  if (id == F_scalc) { int t = structWalk(vm, fmt, big, [](char, int) { return true; }); if (t >= 0) r = mkInt(t); return; }
  if (id == F_spack) {
    String out;
    int ai = 1;
    auto put = [&](uint64_t v, int sz) {
      for (int k = 0; k < sz; k++) out += (char)(uint8_t)(big ? v >> (8 * (sz - 1 - k)) : v >> (8 * k));
    };
    int t = structWalk(vm, fmt, big, [&](char c, int cnt) {
      if (c == 'x') { for (int k = 0; k < cnt; k++) out += (char)0; return true; }
      if (c == 's') {
        if (ai >= n) { lfail(vm, F("struct.error"), F("not enough arguments")); return false; }
        String v = toStr(a[ai++]);
        for (int k = 0; k < cnt; k++) out += k < (int)v.length() ? v[k] : (char)0;
        return true;
      }
      for (int k = 0; k < cnt; k++) {
        if (ai >= n) { lfail(vm, F("struct.error"), F("not enough arguments")); return false; }
        Value& v = a[ai++];
        if (c == 'c') { String sv = toStr(v); out += sv.length() ? sv[0] : (char)0; continue; }
        if (c == 'f') { float f = asF(v); uint32_t u; memcpy(&u, &f, 4); put(u, 4); continue; }
        if (c == 'd') { double d = asF(v); uint64_t u; memcpy(&u, &d, 8); put(u, 8); continue; }
        if (!isNum(v)) { lfail(vm, F("struct.error"), F("required argument is not an integer")); return false; }
        int64_t x = v.t == T_FLOAT ? (int64_t)v.u.f : (int64_t)v.u.i;
        if (c == 'B' && (x < 0 || x > 255)) { lfail(vm, F("struct.error"), F("ubyte format requires 0 <= number <= 255")); return false; }
        if (c == 'b' && (x < -128 || x > 127)) { lfail(vm, F("struct.error"), F("byte format requires -128 <= number <= 127")); return false; }
        if (c == '?') x = truthy(v);
        put((uint64_t)x, structSize(c));
      }
      return true;
    });
    if (t < 0) return;
    if (ai != n) { lfail(vm, F("struct.error"), String(F("pack expected ")) + String(ai - 1) + F(" items for packing (got ") + String(n - 1) + ")"); return; }
    r = mkStr(out);
    return;
  }
  // unpack / unpack_from
  if (n < 2) { TYPEERR(F("unpack needs data")); return; }
  String data = toStr(a[1]);
  int pos = id == F_sunpackf && n > 2 ? asI(a[2]) : 0;
  int need = structWalk(vm, fmt, big, [](char, int) { return true; });
  if (need < 0) return;
  if (pos < 0 || (id == F_sunpack ? (int)data.length() != need : (int)data.length() < pos + need)) {
    lfail(vm, F("struct.error"), String(F("unpack requires a buffer of ")) + String(need) + F(" bytes"));
    return;
  }
  std::vector<Value> res;
  auto get = [&](int sz) {
    uint64_t v = 0;
    for (int k = 0; k < sz; k++) {
      uint8_t b = (uint8_t)data[pos + k];
      if (big) v = (v << 8) | b; else v |= (uint64_t)b << (8 * k);
    }
    pos += sz;
    return v;
  };
  structWalk(vm, fmt, big, [&](char c, int cnt) {
    if (c == 'x') { pos += cnt; return true; }
    if (c == 's') { res.push_back(mkStr(data.substring(pos, pos + cnt))); pos += cnt; return true; }
    for (int k = 0; k < cnt; k++) {
      switch (c) {
        case 'c': res.push_back(mkStr(data.substring(pos, pos + 1))); pos++; break;
        case '?': res.push_back(mkBool(get(1) != 0)); break;
        case 'b': res.push_back(mkInt((int8_t)get(1))); break;
        case 'B': res.push_back(mkInt((uint8_t)get(1))); break;
        case 'h': res.push_back(mkInt((int16_t)get(2))); break;
        case 'H': res.push_back(mkInt((uint16_t)get(2))); break;
        case 'f': { uint32_t u = get(4); float f; memcpy(&f, &u, 4); res.push_back(mkFloat(f)); break; }
        case 'd': { uint64_t u = get(8); double d; memcpy(&d, &u, 8); res.push_back(mkFloat((float)d)); break; }
        case 'q': case 'Q': { uint64_t u = get(8); res.push_back(mkInt((int32_t)u)); break; }
        default: { uint32_t u = get(4); res.push_back(c == 'I' || c == 'L' ? (u > 0x7FFFFFFF ? mkFloat((float)u) : mkInt(u)) : mkInt((int32_t)u)); }
      }
    }
    return true;
  });
  r = listFrom(std::move(res), true);
}

static void asyncioCall(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r) {
  switch (id) {
    case F_arun:
      NEED(1);
      if (!awaitable(a[0])) { TYPEERR(F("asyncio.run() needs a coroutine")); return; }
      r = makeTask(vm, a[0]);
      vm.awaitNow = true;  // the caller waits for it right away
      return;
    case F_asleep: case F_asleepms: {
      AsyncObj* s;
      r = newAsync(AK_SLEEP, &s);
      float t = n ? asF(a[0]) : 0;
      if (t < 0) t = 0;
      s->ms = id == F_asleep ? (uint32_t)(t * 1000) : (uint32_t)t;
      s->hasDl = true;
      if (n > 1) s->result = a[1];
      return;
    }
    case F_atask:
      NEED(1);
      if (!awaitable(a[0])) { TYPEERR(F("create_task() needs a coroutine")); return; }
      r = makeTask(vm, a[0]);
      return;
    case F_agather: {
      AsyncObj* g;
      r = newAsync(AK_GATHER, &g);
      for (int i = 0; i < n; i++) {
        if (!awaitable(a[i])) { TYPEERR(F("gather() needs coroutines or tasks")); return; }
        g->items.push_back(makeTask(vm, a[i]));
      }
      const Value* re = kw.get("return_exceptions");
      g->flag = re && truthy(*re);
      return;
    }
    case F_aevent: r = newAsync(AK_EVENT); return;
    case F_aqueue: r = newAsync(AK_QUEUE); return;
    case F_awaitfor: {
      NEED(1);
      if (!awaitable(a[0])) { TYPEERR(F("wait_for() needs a coroutine")); return; }
      AsyncObj* w;
      r = newAsync(AK_WAITFOR, &w);
      w->a1 = makeTask(vm, a[0]);
      const Value* to = n > 1 ? &a[1] : kw.get("timeout");
      if (to && to->t != T_NONE) { w->hasDl = true; w->ms = (uint32_t)(asF(*to) * 1000); }
      return;
    }
    case F_acurrent: r = vm.curTask; return;
  }
}

static void asyncMethod(LpyVM& vm, Value& o, int m, Value* a, int n, Value& r, bool& handled) {
  AsyncObj* x = AS(o);
  handled = true;
  switch (x->kind) {
    case AK_EVENT:
      if (m == M_set) { x->flag = true; return; }
      if (m == M_clear) { x->flag = false; return; }
      if (m == M_isset) { r = mkBool(x->flag); return; }
      if (m == M_wait) { AsyncObj* w; r = newAsync(AK_EVWAIT, &w); w->a1 = o; return; }
      break;
    case AK_QUEUE:
      if (m == M_put || m == M_putnw) {
        if (n < 1) break;
        if (x->items.size() >= 200) { lfail(vm, F("QueueFull"), F("queue is full")); return; }
        x->items.push_back(a[0]);
        if (m == M_put) r = newAsync(AK_DONE);
        return;
      }
      if (m == M_get) { AsyncObj* w; r = newAsync(AK_QGET, &w); w->a1 = o; return; }
      if (m == M_getnw) {
        if (x->items.empty()) { lfail(vm, F("QueueEmpty"), String()); return; }
        r = x->items.front();
        x->items.erase(x->items.begin());
        return;
      }
      if (m == M_qsize) { r = mkInt(x->items.size()); return; }
      if (m == M_empty) { r = mkBool(x->items.empty()); return; }
      break;
    case AK_TASK:
      if (m == M_done) { r = mkBool(x->done); return; }
      if (m == M_cancelled) { r = mkBool(x->cancelled); return; }
      if (m == M_cancel) {
        if (x->done || x->root) { r = mkBool(false); return; }
        bool self = vm.curTask.t == T_ASYNC && vm.curTask.u.o == o.u.o;
        taskCancel(x);
        if (self) lfail(vm, F("CancelledError"), String());
        r = mkBool(true);
        return;
      }
      if (m == M_result) {
        if (!x->done) { lfail(vm, F("InvalidStateError"), F("result is not set")); return; }
        if (x->etype.length()) { lfail(vm, x->etype.c_str(), x->emsg); return; }
        r = x->result;
        return;
      }
      break;
  }
  handled = false;
}

static Value moduleConst(LpyVM& vm, int c) {
  switch (c) {
    case C_pi: return mkFloat(3.14159265f);
    case C_e: return mkFloat(2.71828183f);
    case C_argv: {
      std::vector<Value> v;
      for (int i = 0; i < vm.nargs; i++) v.push_back(mkStr(vm.args[i]));
      return listFrom(std::move(v));
    }
    case C_platform: return mkStr(F(LC_CORE_NAME));
    case C_osname: return mkStr(F(LC_NAME));
    case C_out: return mkStr(F("out"));
    case C_in: return mkStr(F("in"));
    case C_pullup: return mkStr(F("pullup"));
    case C_high: return mkInt(1);
    case C_low: return mkInt(0);
    case C_led: return mkInt(LED_BUILTIN);
    case C_inf: return mkFloat(INFINITY);
    case C_nan: return mkFloat(NAN);
    case C_tau: return mkFloat(6.28318531f);
    case C_version: return mkStr(String(F("3.4.0 (lpy, " LC_NAME " " LC_VERSION ")")));
    case C_maxsize: return mkInt(0x7FFFFFFF);
    case C_impl: return mkStr(F("lpy"));
    case C_sep: case C_psep: return mkStr(F("/"));
    case C_reI: case C_reIC: return mkInt(2);
    case C_reM: case C_reMULTI: return mkInt(8);
    case C_letters: return mkStr(F("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    case C_lower: return mkStr(F("abcdefghijklmnopqrstuvwxyz"));
    case C_upper: return mkStr(F("ABCDEFGHIJKLMNOPQRSTUVWXYZ"));
    case C_digits: return mkStr(F("0123456789"));
    case C_hexdigits: return mkStr(F("0123456789abcdefABCDEF"));
    case C_punct: return mkStr(F("!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~"));
    case C_ws: return mkStr(F(" \t\n\r\x0b\x0c"));
    case C_printable: return mkStr(F("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~ \t\n\r\x0b\x0c"));
    case C_environ: {  // a copy of the shell environment
      Value r;
      DictObj* d = newDict(r);
      String k, v;
      for (int i = 0; envAt(i, k, v); i++) if (k.length() && k != "?" && k != "!") dictSet(d, mkStr(k), mkStr(v));
      if (vm.ctx) {
        dictSet(d, mkStr(F("USER")), mkStr(vm.ctx->user));
        dictSet(d, mkStr(F("HOME")), mkStr(homeOf(vm.ctx->user)));
        dictSet(d, mkStr(F("PWD")), mkStr(vm.ctx->cwd));
      }
      return r;
    }
    case C_versioninfo: { std::vector<Value> v; v.push_back(mkInt(3)); v.push_back(mkInt(4)); v.push_back(mkInt(0)); return listFrom(std::move(v), true); }
  }
  return Value();
}

// module attribute: returns builtin function or constant
static bool moduleAttr(LpyVM& vm, int mod, uint16_t nm, Value& r) {
  if (mod >= 1000) {  // a user module: its names live in the globals
    if (nm == mod - 1000) for (auto& p : vm.modSelf) if (p.first == nm) { r = p.second; return true; }
    if (vm.globals[nm].t != T_UNDEF) { r = vm.globals[nm]; return true; }
    lfail(vm, F("AttributeError"), String(F("module '")) + vm.names[mod - 1000] + F("' has no attribute '") + vm.names[nm] + "'");
    return false;
  }
  if (nm >= vm.acache.size()) vm.acache.resize(nm + 1, 0);
  uint32_t& ac = vm.acache[nm];
  if (ac && (int)(ac >> 17) == mod + 1) {  // looked up before (time.sleep in a loop...)
    int kind = (ac >> 15) & 3, idx = ac & 0x7fff;
    if (kind == 0) r = mkTag(T_MODULE, idx);
    else if (kind == 1) r = mkTag(T_BUILTIN, idx);
    else r = moduleConst(vm, idx);
    return true;
  }
  String key = tblName(T_MODS, mod) + '.' + vm.names[nm];
  uint32_t tag = (uint32_t)(mod + 1) << 17;
  int sub = tblFind(T_MODS, key.c_str());
  if (sub >= 0) { ac = tag | sub; r = mkTag(T_MODULE, sub); return true; }
  int f = tblFind(T_FUNCS, key.c_str());
  if (f >= 0) { ac = tag | 1 << 15 | f; r = mkTag(T_BUILTIN, f); return true; }
  int c = tblFind(T_CONSTS, key.c_str());
  if (c >= 0) { ac = tag | 2 << 15 | c; r = moduleConst(vm, c); return true; }
  if (mod == MD_typing) { r = Value(); return true; }  // List, Optional...: only used in annotations
  lfail(vm, F("AttributeError"), String(F("module '")) + tblName(T_MODS, mod) + F("' has no attribute '") + vm.names[nm] + "'");
  return false;
}

static void callMethod(LpyVM& vm, Value& o, uint16_t nm, Value* a, int n, const KwArgs& kw, Value& r) {
  int8_t& mc = vm.mcache[nm];
  if (mc == -2) mc = tblFind(T_METHS, vm.names[nm].c_str());
  int m = mc;
  if (o.t == T_ASYNC) {
    bool handled;
    asyncMethod(vm, o, m, a, n, r, handled);
    if (handled) return;
  }
  if (o.t == T_SHELF) {
    ShelfObj* sh = SH(o);
    switch (m) {
      case M_get: if (n < 1) break; if (!shelfGet(vm, sh, a[0], r) && !vm.err) r = n > 1 ? a[1] : Value(); return;
      case M_pop:
        if (n < 1) break;
        if (!shelfGet(vm, sh, a[0], r)) { if (!vm.err) { if (n > 1) r = a[1]; else lfail(vm, F("KeyError"), toRepr(a[0])); } return; }
        shelfSet(vm, sh, a[0], nullptr);
        return;
      case M_setdefault:
        if (n < 1) break;
        if (!shelfGet(vm, sh, a[0], r) && !vm.err) { r = n > 1 ? a[1] : Value(); shelfSet(vm, sh, a[0], &r); }
        return;
      case M_keys: case M_values: case M_items: {
        std::vector<Value> k, v;
        shelfKeys(vm, sh, k, m == M_keys ? nullptr : &v);
        if (vm.err) return;
        if (m == M_keys) { r = listFrom(std::move(k)); return; }
        if (m == M_values) { r = listFrom(std::move(v)); return; }
        std::vector<Value> it;
        for (size_t i = 0; i < k.size(); i++) { std::vector<Value> p2{k[i], v[i]}; it.push_back(listFrom(std::move(p2), true)); }
        r = listFrom(std::move(it));
        return;
      }
      case M_update: {
        if (n < 1 || a[0].t != T_DICT) break;
        DictObj* d = DCT(a[0]);
        for (size_t i = 0; i < d->k.size() && !vm.err; i++) shelfSet(vm, sh, d->k[i], &d->v[i]);
        return;
      }
      case M_clear: {
        if (!shOk(vm, sh)) return;
        File f = LittleFS.open(sh->path, "w");
        f.close();
        sh->h.clear(); sh->off.clear(); sh->size = sh->waste = 0;
        return;
      }
      case M_close: sh->closed = true; sh->h.clear(); sh->off.clear(); sh->h.shrink_to_fit(); sh->off.shrink_to_fit(); return;
      case M_sync: return;
    }
  }
  if (o.t == T_LIST && LST(o)->set) {
    ListObj* l = LST(o);
    switch (m) {
      case M_add: if (n != 1) break; setAdd(l, a[0]); return;
      case M_discard: case M_remove: {
        if (n != 1) break;
        for (size_t i = 0; i < l->v.size(); i++) if (eqv(l->v[i], a[0])) { l->v.erase(l->v.begin() + i); return; }
        if (m == M_remove) lfail(vm, F("KeyError"), toRepr(a[0]));
        return;
      }
      case M_pop:
        if (l->v.empty()) { lfail(vm, F("KeyError"), F("pop from an empty set")); return; }
        r = l->v.back(); l->v.pop_back(); return;
      case M_clear: l->v.clear(); return;
      case M_copy: { ListObj* c = newList(r); c->set = true; c->v = l->v; return; }
      case M_update: case M_union: {
        ListObj* dst = l;
        if (m == M_union) { dst = newList(r); dst->set = true; dst->v = l->v; }
        for (int k = 0; k < n; k++) {
          std::vector<Value> e;
          if (!toVec(vm, a[k], e)) return;
          for (auto& x : e) setAdd(dst, x);
        }
        return;
      }
      case M_intersection: case M_difference: case M_symdiff: {
        ListObj* dst = newList(r);
        dst->set = true;
        dst->v = l->v;
        for (int k = 0; k < n; k++) {
          std::vector<Value> e;
          if (!toVec(vm, a[k], e)) return;
          ListObj tmp;
          tmp.v = e;
          std::vector<Value> out;
          if (m == M_symdiff) {
            for (auto& x : dst->v) if (!setHas(&tmp, x)) out.push_back(x);
            for (auto& x : e) if (!setHas(dst, x) && !setHas_vec(out, x)) out.push_back(x);
          } else {
            for (auto& x : dst->v) if (setHas(&tmp, x) == (m == M_intersection)) out.push_back(x);
          }
          dst->v = out;
          tmp.v.clear();
        }
        return;
      }
      case M_issubset: case M_issuperset: case M_isdisjoint: {
        if (n != 1) break;
        std::vector<Value> e;
        if (!toVec(vm, a[0], e)) return;
        ListObj tmp;
        tmp.v = e;
        bool ok = true;
        if (m == M_issubset) { for (auto& x : l->v) if (!setHas(&tmp, x)) { ok = false; break; } }
        else if (m == M_issuperset) { for (auto& x : e) if (!setHas(l, x)) { ok = false; break; } }
        else { for (auto& x : e) if (setHas(l, x)) { ok = false; break; } }
        r = mkBool(ok);
        return;
      }
    }
  } else if (o.t == T_INST) {
    InstObj* in = INST(o);
    if (in->native == 1) {
      Value* t = in->a.find(rtName(vm, F("text")));
      if (m == M_json) { if (t) jsonLoads(vm, toStr(*t), r); return; }
      if (m == M_close) return;
    } else if (in->native == 2) {
      int ng = in->nat.size() / 2 - 1;
      switch (m) {
        case M_group: {
          if (n <= 1) { r = matchGroup(vm, in, n ? a[0] : mkInt(0)); return; }
          std::vector<Value> g;
          for (int k = 0; k < n; k++) g.push_back(matchGroup(vm, in, a[k]));
          r = listFrom(std::move(g), true);
          return;
        }
        case M_groups: {
          std::vector<Value> g;
          for (int k = 1; k <= ng; k++) { Value x = matchGroup(vm, in, mkInt(k)); g.push_back(x.t == T_NONE && n ? a[0] : x); }
          r = listFrom(std::move(g), true);
          return;
        }
        case M_start: case M_end: case M_span: {
          int k = n ? asI(a[0]) : 0;
          if (n && a[0].t == T_STR) { Value* p = in->a.find(nameFind(vm, SSTR(a[0]).c_str()) < 0 ? 0 : nameFind(vm, SSTR(a[0]).c_str())); k = p ? p->u.i : -1; }
          if (k < 0 || k > ng) { lfail(vm, F("IndexError"), F("no such group")); return; }
          int st = in->nat[2 * k], en = in->nat[2 * k + 1];
          if (m == M_start) r = mkInt(st);
          else if (m == M_end) r = mkInt(en);
          else { std::vector<Value> g; g.push_back(mkInt(st)); g.push_back(mkInt(en)); r = listFrom(std::move(g), true); }
          return;
        }
        case M_groupdict: {
          DictObj* d = newDict(r);
          for (size_t k = 0; k < in->a.k.size(); k++) dictSet(d, mkStr(vm.names[in->a.k[k]]), matchGroup(vm, in, in->a.v[k]));
          return;
        }
      }
    } else if (in->native == 3) {
      if (m == M_match || m == M_search || m == M_fullmatch || m == M_findall || m == M_sub || m == M_split) {
        reCall(vm, m, in->ns, in->nat.empty() ? 0 : in->nat[0], a, n, kw, r);
        return;
      }
    } else if (m == M_asdict && in->cls.t == T_CLASS) {
      DictObj* d = newDict(r);
      for (auto f : CLS(in->cls)->fields) { Value* p = in->a.find(f); dictSet(d, mkStr(vm.names[f]), p ? *p : Value()); }
      return;
    }
  } else if (o.t == T_LIST) {
    std::vector<Value>& v = LST(o)->v;
    switch (m) {
      case M_appendleft: if (n != 1) break; v.insert(v.begin(), a[0]); return;
      case M_popleft:
        if (v.empty()) { lfail(vm, F("IndexError"), F("pop from an empty deque")); return; }
        r = v.front(); v.erase(v.begin()); return;
      case M_extendleft: { if (n != 1) break; std::vector<Value> e; if (!toVec(vm, a[0], e)) return; for (auto& x : e) v.insert(v.begin(), x); return; }
      case M_rotate: {
        if (v.empty()) return;
        int k = n ? asI(a[0]) : 1, len = v.size();
        k = ((k % len) + len) % len;
        std::rotate(v.begin(), v.begin() + (len - k), v.end());
        return;
      }
      case M_append: if (n != 1) break; v.push_back(a[0]); return;
      case M_extend: { if (n != 1) break; std::vector<Value> e; if (!toVec(vm, a[0], e)) return; v.insert(v.end(), e.begin(), e.end()); return; }
      case M_insert: {
        if (n != 2) break;
        int32_t i = asI(a[0]), len = v.size();
        if (i < 0) i += len;
        i = constrain(i, 0, len);
        v.insert(v.begin() + i, a[1]);
        return;
      }
      case M_pop: {
        if (v.empty()) { lfail(vm, F("IndexError"), F("pop from empty list")); return; }
        int32_t i;
        if (!normIndex(vm, n ? a[0] : mkInt(-1), v.size(), i, F("pop"))) return;
        r = v[i];
        v.erase(v.begin() + i);
        return;
      }
      case M_remove: case M_index: {
        if (n < 1) break;
        for (size_t i = 0; i < v.size(); i++)
          if (eqv(v[i], a[0])) {
            if (m == M_remove) v.erase(v.begin() + i); else r = mkInt(i);
            return;
          }
        VALERR(F("value is not in list"));
        return;
      }
      case M_count: { if (n < 1) break; int c = 0; for (auto& x : v) if (eqv(x, a[0])) c++; r = mkInt(c); return; }
      case M_sort: { const Value* rev = kw.get("reverse"); sortValues(vm, v, kw.get("key"), rev && truthy(*rev)); return; }
      case M_reverse: std::reverse(v.begin(), v.end()); return;
      case M_clear: v.clear(); return;
      case M_copy: { std::vector<Value> c = v; r = listFrom(std::move(c)); return; }
    }
  } else if (o.t == T_DICT) {
    DictObj* d = DCT(o);
    switch (m) {
      case M_keys: { std::vector<Value> c = d->k; r = listFrom(std::move(c)); return; }
      case M_values: { std::vector<Value> c = d->v; r = listFrom(std::move(c)); return; }
      case M_items: {
        std::vector<Value> out;
        for (size_t i = 0; i < d->k.size(); i++) {
          std::vector<Value> p;
          p.push_back(d->k[i]);
          p.push_back(d->v[i]);
          out.push_back(listFrom(std::move(p), true));
        }
        r = listFrom(std::move(out));
        return;
      }
      case M_get: case M_pop: {
        if (n < 1) break;
        int i = dictFind(d, a[0]);
        if (i < 0) {
          if (n > 1) r = a[1];
          else if (m == M_pop) lfail(vm, F("KeyError"), toRepr(a[0]));
          return;
        }
        r = d->v[i];
        if (m == M_pop) { d->k.erase(d->k.begin() + i); d->v.erase(d->v.begin() + i); dictDirty(d); }
        return;
      }
      case M_update:
        if (n && a[0].t == T_DICT) for (size_t i = 0; i < DCT(a[0])->k.size(); i++) dictSet(d, DCT(a[0])->k[i], DCT(a[0])->v[i]);
        else if (n) {
          std::vector<Value> e;
          if (!toVec(vm, a[0], e)) return;
          for (auto& x : e) {
            if (x.t != T_LIST || LST(x)->v.size() != 2) { VALERR(F("dictionary update sequence element has wrong length")); return; }
            dictSet(d, LST(x)->v[0], LST(x)->v[1]);
          }
        }
        for (int k = 0; k < kw.n; k++) dictSet(d, mkStr(vm.names[kw.ids[k]]), kw.vals[k]);
        return;
      case M_setdefault: {
        if (n < 1) break;
        int i = dictFind(d, a[0]);
        if (i >= 0) { r = d->v[i]; return; }
        r = n > 1 ? a[1] : Value();
        dictSet(d, a[0], r);
        return;
      }
      case M_popitem: {
        if (d->k.empty()) { lfail(vm, F("KeyError"), F("popitem(): dictionary is empty")); return; }
        std::vector<Value> p;
        p.push_back(d->k.back());
        p.push_back(d->v.back());
        d->k.pop_back();
        d->v.pop_back();
        dictDirty(d);
        r = listFrom(std::move(p), true);
        return;
      }
      case M_most_common: case M_elements: {
        std::vector<Value> out;
        if (m == M_elements) {
          for (size_t i = 0; i < d->k.size(); i++) for (int c = 0; c < asI(d->v[i]) && out.size() < 5000; c++) out.push_back(d->k[i]);
          r = listFrom(std::move(out));
          return;
        }
        for (size_t i = 0; i < d->k.size(); i++) {
          std::vector<Value> p;
          p.push_back(d->k[i]);
          p.push_back(d->v[i]);
          Value t = listFrom(std::move(p), true);
          size_t j = out.size();
          out.push_back(t);
          while (j > 0) {
            int c = cmpv(vm, LST(out[j - 1])->v[1], LST(t)->v[1]);
            if (vm.err) return;
            if (c >= 0) break;
            out[j] = out[j - 1];
            j--;
          }
          out[j] = t;
        }
        if (n && a[0].t != T_NONE && (size_t)asI(a[0]) < out.size()) out.resize(asI(a[0]) < 0 ? 0 : asI(a[0]));
        r = listFrom(std::move(out));
        return;
      }
      case M_fromkeys: {
        if (n < 1) break;
        std::vector<Value> e;
        if (!toVec(vm, a[0], e)) return;
        DictObj* nd = newDict(r);
        for (auto& x : e) dictSet(nd, x, n > 1 ? a[1] : Value());
        return;
      }
      case M_clear: d->k.clear(); d->v.clear(); dictDirty(d); return;
      case M_copy: { DictObj* c = newDict(r); c->k = d->k; c->v = d->v; return; }
    }
  } else if (o.t == T_STR) {
    const String& s = SSTR(o);
    switch (m) {
      case M_upper: { String t = s; t.toUpperCase(); r = mkStr(t); return; }
      case M_lower: case M_casefold: { String t = s; t.toLowerCase(); r = mkStr(t); return; }
      case M_strip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, true, true)); return;
      case M_lstrip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, true, false)); return;
      case M_rstrip: r = mkStr(stripChars(s, n ? &a[0] : nullptr, false, true)); return;
      case M_split: case M_splitlines: {
        std::vector<Value> out;
        int maxs = n > 1 ? asI(a[1]) : -1;
        if (m == M_splitlines || !n || a[0].t == T_NONE) {
          const char* ws = m == M_splitlines ? "\n" : " \t\r\n";
          unsigned i = 0;
          while (i < s.length()) {
            if (m != M_splitlines) while (i < s.length() && strchr(ws, s[i])) i++;
            if (i >= s.length()) break;
            unsigned j = i;
            if (maxs >= 0 && (int)out.size() == maxs) j = s.length();
            else while (j < s.length() && !strchr(ws, s[j])) j++;
            String part = s.substring(i, j);
            if (m == M_splitlines && part.endsWith("\r")) part.remove(part.length() - 1);
            out.push_back(mkStr(part));
            i = j + (m == M_splitlines ? 1 : 0);
          }
        } else {
          String sep = toStr(a[0]);
          if (!sep.length()) { VALERR(F("empty separator")); return; }
          int st = 0;
          for (;;) {
            int k = (maxs >= 0 && (int)out.size() == maxs) ? -1 : s.indexOf(sep, st);
            if (k < 0) { out.push_back(mkStr(s.substring(st))); break; }
            out.push_back(mkStr(s.substring(st, k)));
            st = k + sep.length();
          }
        }
        r = listFrom(std::move(out));
        return;
      }
      case M_join: {
        if (n != 1) break;
        std::vector<Value> v;
        if (!toVec(vm, a[0], v)) return;
        String t;
        for (size_t i = 0; i < v.size(); i++) {
          if (v[i].t != T_STR) { TYPEERR(String(F("sequence item: expected str, got ")) + typeName(v[i])); return; }
          if (i) t += s;
          t += SSTR(v[i]);
        }
        r = mkStr(t);
        return;
      }
      case M_replace: { if (n < 2) break; String t = s; t.replace(toStr(a[0]), toStr(a[1])); r = mkStr(t); return; }
      case M_startswith: case M_endswith: {
        if (n < 1) break;
        String t = s;
        if (n > 1) t = s.substring(asI(a[1]));
        bool ok = false;
        if (a[0].t == T_LIST) {
          for (auto& x : LST(a[0])->v) if (m == M_startswith ? t.startsWith(toStr(x)) : t.endsWith(toStr(x))) { ok = true; break; }
        } else ok = m == M_startswith ? t.startsWith(toStr(a[0])) : t.endsWith(toStr(a[0]));
        r = mkBool(ok);
        return;
      }
      case M_rfind: case M_rindex: {
        if (n < 1) break;
        int k = s.lastIndexOf(toStr(a[0]));
        if (k < 0 && m == M_rindex) { VALERR(F("substring not found")); return; }
        if (k > 0) { String pre = s.substring(0, k); k = u8len(pre); }
        r = mkInt(k);
        return;
      }
      case M_isupper: case M_islower: case M_isspace: case M_isalnum: case M_isnumeric: case M_isdecimal: {
        bool ok = s.length() > 0, cased = false;
        for (unsigned i = 0; i < s.length() && ok; i++) {
          unsigned char c = s[i];
          switch (m) {
            case M_isupper: if (islower(c)) ok = false; if (isupper(c)) cased = true; break;
            case M_islower: if (isupper(c)) ok = false; if (islower(c)) cased = true; break;
            case M_isspace: ok = isspace(c); break;
            case M_isalnum: ok = isalnum(c); break;
            default: ok = isdigit(c); break;
          }
        }
        if (m == M_isupper || m == M_islower) ok = ok && cased;
        r = mkBool(ok);
        return;
      }
      case M_title: case M_capitalize: case M_swapcase: {
        String t = s;
        bool start = true;
        for (unsigned i = 0; i < t.length(); i++) {
          char c = t[i];
          if (m == M_swapcase) t[i] = isupper((unsigned char)c) ? tolower(c) : toupper(c);
          else if (m == M_capitalize) t[i] = i == 0 ? toupper(c) : tolower(c);
          else { t[i] = start ? toupper(c) : tolower(c); start = !isalpha((unsigned char)c); }
        }
        r = mkStr(t);
        return;
      }
      case M_center: case M_ljust: case M_rjust: {
        if (n < 1) break;
        int w = asI(a[0]), len = u8len(s);
        String fill = n > 1 ? toStr(a[1]) : String(' ');
        if (w <= len) { r = o; return; }
        int pad = w - len, left = m == M_ljust ? 0 : m == M_rjust ? pad : pad / 2 + (pad & w & 1);
        String t;
        for (int i = 0; i < left; i++) t += fill;
        t += s;
        for (int i = 0; i < pad - left; i++) t += fill;
        r = mkStr(t);
        return;
      }
      case M_zfill: {
        if (n < 1) break;
        int w = asI(a[0]);
        String t = s, sign;
        if (t.length() && (t[0] == '-' || t[0] == '+')) { sign = t.substring(0, 1); t = t.substring(1); }
        while ((int)(t.length() + sign.length()) < w) t = "0" + t;
        r = mkStr(sign + t);
        return;
      }
      case M_partition: case M_rpartition: {
        if (n < 1) break;
        String sep = toStr(a[0]);
        if (!sep.length()) { VALERR(F("empty separator")); return; }
        int k = m == M_partition ? s.indexOf(sep) : s.lastIndexOf(sep);
        std::vector<Value> p;
        if (k < 0) {
          if (m == M_partition) { p.push_back(o); p.push_back(mkStr(String())); p.push_back(mkStr(String())); }
          else { p.push_back(mkStr(String())); p.push_back(mkStr(String())); p.push_back(o); }
        } else { p.push_back(mkStr(s.substring(0, k))); p.push_back(a[0]); p.push_back(mkStr(s.substring(k + sep.length()))); }
        r = listFrom(std::move(p), true);
        return;
      }
      case M_rsplit: {
        int maxs = n > 1 ? asI(a[1]) : -1;
        const Value* mk = kw.get("maxsplit");
        if (mk) maxs = asI(*mk);
        if (maxs < 0 || !n || a[0].t == T_NONE) {
          if (maxs < 0) { Value sp[2] = {n ? a[0] : Value(), mkInt(-1)}; callMethod(vm, o, rtName(vm, F("split")), sp, n ? 1 : 0, kw, r); return; }
        }
        std::vector<Value> out;
        bool ws = !n || a[0].t == T_NONE;
        String sep = ws ? String(' ') : toStr(a[0]);
        if (!sep.length()) { VALERR(F("empty separator")); return; }
        int end = s.length();
        if (ws) while (end > 0 && isspace((unsigned char)s[end - 1])) end--;
        while (end >= 0) {
          if ((int)out.size() == maxs) {
            int st = 0;
            if (ws) while (st < end && isspace((unsigned char)s[st])) st++;
            if (!ws || st < end) out.push_back(mkStr(s.substring(st, end)));
            break;
          }
          int k = end - 1;
          if (ws) { while (k >= 0 && !isspace((unsigned char)s[k])) k--; }
          else { String head = s.substring(0, end); k = head.lastIndexOf(sep); }
          if (k < 0) { out.push_back(mkStr(s.substring(0, end))); break; }
          out.push_back(mkStr(s.substring(k + (ws ? 1 : sep.length()), end)));
          end = k;
          if (ws) { while (end > 0 && isspace((unsigned char)s[end - 1])) end--; if (end == 0) break; }
        }
        std::reverse(out.begin(), out.end());
        r = listFrom(std::move(out));
        return;
      }
      case M_encode: case M_decode: r = o; return;
      case M_find: case M_index: {
        if (n < 1) break;
        int k = s.indexOf(toStr(a[0]));
        if (k < 0 && m == M_index) { VALERR(F("substring not found")); return; }
        if (k > 0) { String pre = s.substring(0, k); k = u8len(pre); }
        r = mkInt(k);
        return;
      }
      case M_count: {
        if (n < 1) break;
        String sub = toStr(a[0]);
        int c = 0, st = 0;
        if (sub.length()) while ((st = s.indexOf(sub, st)) >= 0) { c++; st += sub.length(); }
        r = mkInt(c);
        return;
      }
      case M_format: r = mkStr(strFormat(vm, s, a, n, kw)); return;
      case M_isdigit: case M_isalpha: {
        bool ok = s.length() > 0;
        for (unsigned i = 0; i < s.length() && ok; i++) ok = m == M_isdigit ? isdigit(s[i]) : isalpha(s[i]);
        r = mkBool(ok);
        return;
      }
      case M_read: r = o; return;  // so os.popen(cmd).read() works
    }
  } else if (o.t == T_FILE) {
    FileObj* f = (FileObj*)o.u.o;
    switch (m) {
      case M_read: {
        String all = fsReadFile(f->path);
        if (f->pos >= all.length()) { r = mkStr(String()); return; }
        int cnt = n && asI(a[0]) >= 0 ? asI(a[0]) : -1;
        String t = cnt < 0 ? all.substring(f->pos) : all.substring(f->pos, f->pos + cnt);
        f->pos += t.length();
        r = mkStr(t);
        return;
      }
      case M_readline: {
        String all = fsReadFile(f->path);
        if (f->pos >= all.length()) { r = mkStr(String()); return; }
        int k = all.indexOf('\n', f->pos);
        unsigned e = k < 0 ? all.length() : k + 1;
        r = mkStr(all.substring(f->pos, e));
        f->pos = e;
        return;
      }
      case M_writelines: {
        if (n < 1) break;
        std::vector<Value> e;
        if (!toVec(vm, a[0], e)) return;
        for (auto& x : e) { Value xs = x; Value rr; callMethod(vm, o, rtName(vm, F("write")), &xs, 1, kw, rr); if (vm.err) return; }
        return;
      }
      case M_flush: return;
      case M_readlines: { std::vector<Value> v; toVec(vm, o, v); r = listFrom(std::move(v)); return; }
      case M_write: {
        if (n < 1) break;
        if (f->mode == 'r') { lfail(vm, F("OSError"), F("file not open for writing")); return; }
        String s = toStr(a[0]);
        if (!fsWriteFile(f->path, s, true)) { lfail(vm, F("OSError"), F("write failed (disk full?)")); return; }
        r = mkInt(u8len(s));
        return;
      }
      case M_close: return;
    }
  }
  // context managers: files, sockets and the like close themselves at the end of a with block
  if (vm.names[nm] == F("__enter__")) { r = o; return; }
  if (vm.names[nm] == F("__exit__")) {
    uint16_t c = rtName(vm, F("close"));
    callMethod(vm, o, c, nullptr, 0, kw, r);
    if (vm.err && vm.etype == F("AttributeError")) { vm.err = false; vm.signal = false; }
    r = Value();
    return;
  }
  lfail(vm, F("AttributeError"), String("'") + typeName(o) + F("' object has no attribute '") + vm.names[nm] + "'");
}

// Calls a user function. The stack holds [callee at base][np args from a0][nk keyword values].
static void callUser(LpyVM& vm, const Value& fv, size_t base, size_t a0, int np, int nk, const uint16_t* ids,
                     const Value* initSelf = nullptr, const Value* defcls = nullptr) {
  int idx = fv.t == T_CLOS ? ((ClosObj*)fv.u.o)->idx : fv.u.i;
  FuncInfo& f = vm.funcs[idx];
  if (f.coro && !vm.coroStart) {
    AsyncObj* co = new AsyncObj();
    Value cv = mkObj(T_ASYNC, co);
    co->kind = AK_CORO;
    co->fn = fv;
    if (defcls) co->defcls = *defcls;
    for (int i = 0; i < np + nk; i++) co->items.push_back(vm.stack[a0 + i]);
    for (int k = 0; k < nk; k++) co->kwIds.push_back(ids[k]);
    vm.stack.resize(base);
    pushm(vm, std::move(cv));
    return;
  }
  vm.coroStart = false;
  if (vm.frames.size() >= LPY_DEPTH) { lfail(vm, F("RecursionError"), F("maximum recursion depth exceeded")); return; }
  size_t npar = f.params.size();
  if ((size_t)np > npar && f.varargs == NO_NAME) {
    TYPEERR(vm.names[f.name] + F("() takes ") + String(npar) + F(" arguments but ") + String(np) + F(" were given"));
    return;
  }
  Frame fr;
  fr.ret = vm.pc;
  fr.base = base;
  fr.ln = f.params;
  Value undef;
  undef.t = T_UNDEF;
  fr.lv.assign(npar, undef);
  for (int i = 0; i < np && (size_t)i < npar; i++) fr.lv[i] = vm.stack[a0 + i];
  if (f.varargs != NO_NAME) {
    std::vector<Value> extra;
    for (int i = npar; i < np; i++) extra.push_back(vm.stack[a0 + i]);
    fr.ln.push_back(f.varargs);
    fr.lv.push_back(listFrom(std::move(extra), true));
  }
  Value kwd;
  if (f.varkw != NO_NAME) newDict(kwd);
  for (int k = 0; k < nk; k++) {
    uint16_t id = ids[k];
    size_t i = 0;
    while (i < npar && f.params[i] != id) i++;
    if (i == npar) {
      if (kwd.t == T_DICT) { dictSet(DCT(kwd), mkStr(vm.names[id]), vm.stack[a0 + np + k]); continue; }
      TYPEERR(vm.names[f.name] + F("() got an unexpected keyword argument '") + vm.names[id] + "'");
      return;
    }
    fr.lv[i] = vm.stack[a0 + np + k];
  }
  if (f.varkw != NO_NAME) { fr.ln.push_back(f.varkw); fr.lv.push_back(kwd); }
  for (size_t i = 0; i < npar; i++) {
    if (fr.lv[i].t != T_UNDEF) continue;
    if (f.defs[i] < 0) {
      TYPEERR(vm.names[f.name] + F("() missing argument '") + vm.names[f.params[i]] + "'");
      return;
    }
    fr.lv[i] = vm.consts[f.defs[i]];
  }
  if (fv.t == T_CLOS) fr.env = fv;
  if (initSelf) fr.initSelf = *initSelf;
  if (defcls) fr.defcls = *defcls;
  if (f.gen) {  // a generator function: runs only when asked for values
    GenObj* g = new GenObj();
    Value gv = mkObj(T_GEN, g);
    g->fr = std::move(fr);
    g->pc = f.addr;
    vm.stack.resize(base);
    pushm(vm, std::move(gv));
    return;
  }
  vm.frames.push_back(std::move(fr));
  vm.pc = f.addr;
}

static int nameFind(LpyVM& vm, const char* s) {
  for (size_t i = 0; i < vm.names.size(); i++) if (vm.names[i] == s) return i;
  return -1;
}
static uint16_t rtName(LpyVM& vm, const String& s) {
  int i = nameFind(vm, s.c_str());
  if (i >= 0) return i;
  vm.names.push_back(s);
  Value undef;
  undef.t = T_UNDEF;
  vm.globals.push_back(undef);
  vm.mcache.push_back(-2);
  return vm.names.size() - 1;
}

// MicroPython style module names map to ours
static int moduleByName(const char* nm) {
  int m = tblFind(T_MODS, nm);
  if (m >= 0) return m;
  static const char* const AL[] = {"machine", "gpio", "utime", "time", "ujson", "json", "ure", "re",
                                   "urequests", "requests", "uos", "os", "urandom", "random",
                                   "ucollections", "collections", "uasyncio", "asyncio", "ustruct", "struct", "dbm", "shelve", "btree", "shelve", "ubinascii", "base64", "usys", "sys",
                                   "binascii", "base64", "ustring", "string",
                                   "umqtt.simple", "mqtt", "umqtt", "mqtt", "__future__", "typing"};
  for (size_t i = 0; i < sizeof(AL) / sizeof(AL[0]); i += 2)
    if (!strcmp(nm, AL[i])) return tblFind(T_MODS, AL[i + 1]);
  return -1;
}

// built-in exception classes (ValueError, KeyError, any *Error / *Warning ...), made on first use
static bool excClass(LpyVM& vm, uint16_t id, Value& g) {
  if (vm.globals[id].t == T_CLASS) { g = vm.globals[id]; return true; }
  const String& n = vm.names[id];
  if (n == F("Exception") && vm.excCls.t == T_CLASS) { g = vm.excCls; return true; }
  if (!(n.endsWith(F("Error")) || n.endsWith(F("Warning")) || n.endsWith(F("Exception")) || n == F("StopIteration") ||
        n == F("KeyboardInterrupt") || n == F("SystemExit") || n == F("GeneratorExit")) || n.length() < 5)
    return false;
  static const char* const PAR[] = {"KeyError", "LookupError", "IndexError", "LookupError", "ZeroDivisionError", "ArithmeticError",
                                    "OverflowError", "ArithmeticError", "FileNotFoundError", "OSError", "PermissionError", "OSError",
                                    "FileExistsError", "OSError", "TimeoutError", "OSError", "ConnectionError", "OSError",
                                    "NotImplementedError", "RuntimeError", "RecursionError", "RuntimeError", "UnicodeDecodeError", "ValueError"};
  ClassObj* c = new ClassObj();
  Value cv = mkObj(T_CLASS, c);
  c->name = id;
  c->base = mkTag(T_BUILTIN, F_exception);
  for (size_t i = 0; i < sizeof(PAR) / sizeof(PAR[0]); i += 2)
    if (n == PAR[i]) { Value b; if (excClass(vm, rtName(vm, PAR[i + 1]), b)) c->base = b; }
  if (n == F("Exception")) vm.excCls = cv; else vm.globals[id] = cv;
  g = cv;
  return true;
}
static Value excNew(LpyVM& vm, const Value& cls, std::vector<Value>&& args) {
  InstObj* in = new InstObj();
  Value v = mkObj(T_INST, in);
  in->cls = cls;
  in->a.set(rtName(vm, F("args")), listFrom(std::move(args), true));
  return v;
}
static bool excRoot(const Value& cls) {  // a class derived from Exception
  Value c = cls;
  for (int g = 0; c.t == T_CLASS && g < 16; g++) c = CLS(c)->base;
  return c.t == T_BUILTIN && c.u.i == F_exception;
}
// the exception being handled as an object: the raised instance, or a new one for errors from lpy itself
static Value excObject(LpyVM& vm) {
  if (vm.eobj.t == T_INST) return vm.eobj;
  Value c;
  uint16_t id = rtName(vm, vm.etype);
  if (id >= vm.globals.size() || !excClass(vm, id, c)) return mkStr(vm.emsg);
  std::vector<Value> a;
  if (vm.emsg.length()) a.push_back(mkStr(vm.emsg));
  vm.eobj = excNew(vm, c, std::move(a));
  return vm.eobj;
}

static void loadName(LpyVM& vm, uint16_t id) {
  if (!vm.frames.empty()) {
    Frame& f = vm.frames.back();
    for (size_t i = 0; i < f.ln.size(); i++)
      if (f.ln[i] == id && f.lv[i].t != T_UNDEF) { push(vm, f.lv[i]); return; }
    if (f.env.t == T_CLOS) {
      ClosObj* c = (ClosObj*)f.env.u.o;
      for (size_t i = 0; i < c->ln.size(); i++)
        if (c->ln[i] == id) { push(vm, c->lv[i]); return; }
      if (vm.funcs[c->idx].name == id && vm.globals[id].t == T_UNDEF) { push(vm, f.env); return; }  // recursion
    }
  }
  Value& g = vm.globals[id];
  if (g.t != T_UNDEF) { push(vm, g); return; }
  const char* nm = vm.names[id].c_str();
  int b = tblFind(T_FUNCS, nm);
  if (b >= 0) { g = mkTag(T_BUILTIN, b); push(vm, g); return; }
  if (!strcmp(nm, "BaseException")) { g = mkTag(T_BUILTIN, F_exception); push(vm, g); return; }
  if (excClass(vm, id, g)) { push(vm, g); return; }
  int m = moduleByName(nm);
  if (m >= 0) { g = mkTag(T_MODULE, m); push(vm, g); return; }
  if (!strcmp(nm, "__name__")) { g = mkStr(F("__main__")); push(vm, g); return; }
  lfail(vm, F("NameError"), String(F("name '")) + vm.names[id] + F("' is not defined"));
}

static void storeLocal(LpyVM& vm, uint16_t id, Value&& v) {
  Frame& f = vm.frames.back();
  for (size_t i = 0; i < f.ln.size(); i++)
    if (f.ln[i] == id) { f.lv[i] = std::move(v); return; }
  f.ln.push_back(id);
  f.lv.push_back(std::move(v));
}


// ============================================================ objects, calls
static int run(LpyVM& vm, Proc* p, uint32_t sliceMs, int stopDepth = -1);
static const int RUN_NESTED_DONE = -9, RUN_NESTED_FAIL = -8;
static void callBuiltin(LpyVM& vm, int id, Value* a, int n, const KwArgs& kw, Value& r);
static void callMethod(LpyVM& vm, Value& o, uint16_t nm, Value* a, int n, const KwArgs& kw, Value& r);

static bool findAttr(LpyVM& vm, const Value& cls, uint16_t id, Value& r, Value* where) {
  Value c = cls;
  for (int guard = 0; c.t == T_CLASS && guard < 16; guard++) {
    Value* p = CLS(c)->a.find(id);
    if (p) { r = *p; if (where) *where = c; return true; }
    c = CLS(c)->base;
  }
  return false;
}
static Value mkBound(const Value& self, const Value& fn, const Value& cls) {
  BoundObj* b = new BoundObj();
  b->self = self; b->fn = fn; b->cls = cls;
  return mkObj(T_BOUND, b);
}


// value of obj.name
static bool getAttr(LpyVM& vm, const Value& o, uint16_t nm, Value& r) {
  const String& name = vm.names[nm];
  switch (o.t) {
    case T_MODULE: return moduleAttr(vm, o.u.i, nm, r);
    case T_INST: {
      InstObj* in = INST(o);
      Value* p = in->a.find(nm);
      if (p) { r = *p; return true; }
      if (name == "__class__") { r = in->cls; return true; }
      if (name == "__dict__") {
        DictObj* d = newDict(r);
        for (size_t i = 0; i < in->a.k.size(); i++) dictSet(d, mkStr(vm.names[in->a.k[i]]), in->a.v[i]);
        return true;
      }
      Value m, where;
      if (findAttr(vm, in->cls, nm, m, &where)) {
        if (isFunc(m)) { r = mkBound(o, m, where); return true; }
        if (m.t == T_WRAP) {
          WrapObj* w = (WrapObj*)m.u.o;
          if (w->kind == 1) { r = w->fn; return true; }
          if (w->kind == 2) { r = mkBound(in->cls, w->fn, where); return true; }
          Value self = o;
          return callValue(vm, w->fn, &self, 1, r);
        }
        r = m;
        return true;
      }
      break;
    }
    case T_CLASS: {
      if (name == "__name__") { r = mkStr(vm.names[CLS(o)->name]); return true; }
      Value m, where;
      if (findAttr(vm, o, nm, m, &where)) {
        if (m.t == T_WRAP) {
          WrapObj* w = (WrapObj*)m.u.o;
          if (w->kind == 2) r = mkBound(o, w->fn, where); else r = w->fn;
        } else r = m;
        return true;
      }
      break;
    }
    case T_WRAP: {
      WrapObj* w = (WrapObj*)o.u.o;
      if (w->kind == 3 && (name == "setter" || name == "getter")) {  // @x.setter
        WrapObj* n = new WrapObj();
        n->kind = name == "setter" ? 5 : 6;
        n->fn = o;
        r = mkObj(T_WRAP, n);
        return true;
      }
      if (name == "fget") { r = w->fn; return true; }
      break;
    }
    case T_SUPER: {
      SuperObj* sp = (SuperObj*)o.u.o;
      Value m, where;
      if (findAttr(vm, sp->cls, nm, m, &where)) {
        r = isFunc(m) ? mkBound(sp->self, m, where) : m;
        return true;
      }
      break;
    }
    case T_BUILTIN:
      if (name == "__name__") { r = mkStr(tblName(T_FUNCS, o.u.i)); return true; }
      if (o.u.i == F_dict && name == "fromkeys") { r = mkTag(T_BUILTIN, F_fromkeys); return true; }
      break;
    case T_FUNC: case T_CLOS:
      if (name == "__name__") { r = mkStr(vm.names[vm.funcs[o.t == T_CLOS ? ((ClosObj*)o.u.o)->idx : o.u.i].name]); return true; }
      break;
    case T_BOUND:
      if (name == "__self__") { r = ((BoundObj*)o.u.o)->self; return true; }
      break;
  }
  lfail(vm, F("AttributeError"), String("'") + typeName(o) + F("' object has no attribute '") + name + "'");
  return false;
}

// Calls the value at stack[base] with the arguments above it; the result
// replaces them (or a frame is pushed for user code, which leaves it there on return).
static void invoke(LpyVM& vm, size_t base, int np, int nk, const uint16_t* ids, uint16_t meth, const Value* defcls = nullptr) {
  Value f = vm.stack[base];
  Value r;
  if (meth != NO_NAME) {
    if (f.t == T_MODULE && f.u.i < 1000) {
      Value fn;
      if (!moduleAttr(vm, f.u.i, meth, fn)) return;
      vm.stack[base] = fn;
      return invoke(vm, base, np, nk, ids, NO_NAME);
    }
    bool ntAsdict = f.t == T_INST && !INST(f)->native && INST(f)->cls.t == T_CLASS &&
                    !CLS(INST(f)->cls)->fields.empty() && vm.names[meth] == "_asdict";
    if (!ntAsdict && ((f.t == T_INST && !INST(f)->native) || f.t == T_CLASS || f.t == T_SUPER || f.t == T_MODULE ||
        f.t == T_BUILTIN || f.t == T_FUNC || f.t == T_CLOS)) {
      if (f.t == T_INST) {
        InstObj* in = INST(f);
        Value* p = in->a.find(meth);
        if (!p) {
          Value m, where;
          if (findAttr(vm, in->cls, meth, m, &where) && isFunc(m)) {  // fast path: plain method
            callUser(vm, m, base, base, np + 1, nk, ids, nullptr, &where);
            return;
          }
        }
      } else if (f.t == T_SUPER) {
        SuperObj* sp = (SuperObj*)f.u.o;
        Value m, where;
        if (findAttr(vm, sp->cls, meth, m, &where) && isFunc(m)) {
          vm.stack[base] = sp->self;
          callUser(vm, m, base, base, np + 1, nk, ids, nullptr, &where);
          return;
        }
        if (vm.names[meth] == F("__init__")) {  // object / Exception __init__
          if (sp->self.t == T_INST && excRoot(sp->cls))
            INST(sp->self)->a.set(rtName(vm, F("args")), listFrom(std::vector<Value>(vm.stack.begin() + base + 1, vm.stack.begin() + base + 1 + np), true));
          vm.stack.resize(base);
          pushm(vm, Value());
          return;
        }
      }
      Value m;
      if (!getAttr(vm, f, meth, m)) return;
      vm.stack[base] = m;
      return invoke(vm, base, np, nk, ids, NO_NAME);
    }
    Value* args = vm.stack.data() + base + 1;
    KwArgs kw{vm, (uint8_t)nk, ids, args + np};
    callMethod(vm, vm.stack[base], meth, args, np, kw, r);
  } else {
    Value* args = vm.stack.data() + base + 1;
    KwArgs kw{vm, (uint8_t)nk, ids, args + np};
    switch (f.t) {
      case T_FUNC: case T_CLOS: callUser(vm, f, base, base + 1, np, nk, ids, nullptr, defcls); return;
      case T_BUILTIN: callBuiltin(vm, f.u.i, args, np, kw, r); break;
      case T_BOUND: {
        BoundObj* b = (BoundObj*)f.u.o;
        Value fn = b->fn, cls = b->cls;
        vm.stack[base] = fn;
        vm.stack.insert(vm.stack.begin() + base + 1, b->self);
        if (isFunc(fn)) { callUser(vm, fn, base, base + 1, np + 1, nk, ids, nullptr, &cls); return; }
        return invoke(vm, base, np + 1, nk, ids, NO_NAME);
      }
      case T_CLASS: {
        ClassObj* c = CLS(f);
        if (c->en) {  // Color(2): the member with that value
          for (auto k : c->ann) {
            Value* m = c->a.find(k);
            Value* mv = m ? INST(*m)->a.find(rtName(vm, F("value"))) : nullptr;
            if (np && mv && eqv(*mv, args[0])) { r = *m; break; }
          }
          if (r.t == T_NONE) { VALERR(String(np ? toRepr(args[0]) : String()) + F(" is not a valid ") + vm.names[c->name]); return; }
          break;
        }
        InstObj* in = new InstObj();
        Value inst = mkObj(T_INST, in);
        in->cls = f;
        if (!c->fields.empty()) {  // namedtuple or dataclass
          for (int k = 0; k < nk; k++) in->a.set(ids[k], args[np + k]);
          for (size_t i = 0; i < c->fields.size(); i++) {
            if ((int)i < np) { in->a.set(c->fields[i], args[i]); continue; }
            if (in->a.find(c->fields[i])) continue;
            Value d;
            if (c->dc && !findAttr(vm, f, c->fields[i], d)) { TYPEERR(String(F("missing argument '")) + vm.names[c->fields[i]] + "'"); return; }
            if (d.t == T_WRAP && ((WrapObj*)d.u.o)->kind == 4) {  // field(default_factory=list)
              Value fn = ((WrapObj*)d.u.o)->fn;
              KwArgs nokw{vm, 0, nullptr, nullptr};
              if (fn.t == T_BUILTIN) callBuiltin(vm, fn.u.i, nullptr, 0, nokw, d);
              else d = Value();
            }
            in->a.set(c->fields[i], d);
          }
          Value pi, where;
          if (c->dc && findAttr(vm, f, rtName(vm, F("__post_init__")), pi, &where) && isFunc(pi)) {
            vm.stack[base] = inst;
            callUser(vm, pi, base, base, 1, 0, ids, &inst, &where);
            return;
          }
          r = inst;
          break;
        }
        Value init, where;
        uint16_t initId = rtName(vm, F("__init__"));
        if (excRoot(f)) in->a.set(rtName(vm, F("args")), listFrom(std::vector<Value>(args, args + np), true));
        if (findAttr(vm, f, initId, init, &where) && isFunc(init)) {
          vm.stack[base] = inst;
          callUser(vm, init, base, base, np + 1, nk, ids, &inst, &where);
          return;
        }
        if (np) in->a.set(rtName(vm, F("args")), listFrom(std::vector<Value>(args, args + np), true));
        r = inst;
        break;
      }
      case T_WRAP: {
        WrapObj* w = (WrapObj*)f.u.o;
        if (w->kind < 5 || np < 1) break;
        WrapObj* p = (WrapObj*)w->fn.u.o;
        WrapObj* n = new WrapObj();
        n->kind = 3;
        n->fn = w->kind == 5 ? p->fn : args[0];
        n->fset = w->kind == 5 ? args[0] : p->fset;
        r = mkObj(T_WRAP, n);
        break;
      }
      case T_INST: {
        Value m, where;
        if (findAttr(vm, INST(f)->cls, rtName(vm, F("__call__")), m, &where) && isFunc(m)) {
          callUser(vm, m, base, base, np + 1, nk, ids, nullptr, &where);
          return;
        }
      }  // fall through
      default:
        TYPEERR(String("'") + typeName(f) + F("' object is not callable"));
        return;
    }
  }
  vm.stack.resize(base);
  pushm(vm, std::move(r));
}

// Calls a Python callable from C++ (sorted(key=...), map(), __str__ ...) and returns its result.
static bool callValueEx(LpyVM& vm, const Value& f, Value* a, int n, Value& r, const Value* defcls) {
  if (vm.err) return false;
  if (vm.nest >= 6) { lfail(vm, F("RecursionError"), F("too many nested calls")); return false; }
  if (vm.stack.size() + n + 2 >= STACK_MAX) { lfail(vm, F("MemoryError"), F("stack overflow")); return false; }
  size_t base = vm.stack.size();
  vm.stack.push_back(f);
  for (int i = 0; i < n; i++) vm.stack.push_back(a[i]);
  size_t depth = vm.frames.size();
  uint32_t pc = vm.pc;
  // on failure, put the VM back as it was before the call so an outer handler sees a sane state
  auto unwind = [&]() {
    while (!vm.handlers.empty() && vm.handlers.back().frames > depth) vm.handlers.pop_back();
    if (vm.frames.size() > depth) vm.frames.resize(depth);
    if (vm.stack.size() > base) vm.stack.resize(base);
    vm.pc = pc;
    vm.signal = true;
    return false;
  };
  invoke(vm, base, n, 0, nullptr, NO_NAME, defcls);
  if (vm.err) return unwind();
  if (vm.frames.size() > depth) {
    vm.nest++;
    int rc = run(vm, nullptr, 0, depth);
    vm.nest--;
    if (rc != RUN_NESTED_DONE) return unwind();
  }
  vm.pc = pc;
  r = pop(vm);
  vm.stack.resize(base);
  return true;
}
static bool callValue(LpyVM& vm, const Value& f, Value* a, int n, Value& r) { return callValueEx(vm, f, a, n, r, nullptr); }

// o.name(*a) if the object's class defines it
static bool dunder(LpyVM& vm, const Value& o, const char* name, Value* a, int n, Value& r) {
  if (o.t != T_INST || INST(o)->native || vm.err) return false;
  int id = nameFind(vm, name);
  if (id < 0) return false;
  Value m, where;
  if (!findAttr(vm, INST(o)->cls, id, m, &where) || !isFunc(m)) return false;
  Value args[4];
  args[0] = o;
  for (int i = 0; i < n && i < 3; i++) args[i + 1] = a[i];
  callValueEx(vm, m, args, n + 1, r, &where);
  return true;
}

// next value of a generator: runs its frame until the next yield (or its end)
static bool genNext(LpyVM& vm, GenObj* g, Value& out) {
  if (g->fi < g->from.size()) { out = g->from[g->fi++]; return true; }
  g->from.clear();
  if (g->state == 2 || vm.err) return false;
  if (g->state == 1) { VALERR(F("generator already executing")); return false; }
  if (vm.nest >= 6 || vm.frames.size() >= LPY_DEPTH) { lfail(vm, F("RecursionError"), F("too many nested generators")); return false; }
  size_t depth = vm.frames.size(), base = vm.stack.size();
  uint32_t pc = vm.pc;
  Frame fr = std::move(g->fr);
  fr.ret = pc;
  fr.base = base;
  fr.gen.t = T_GEN;  // a reference to g, which is alive (the caller holds it)
  fr.gen.u.o = g;
  g->rc++;
  for (auto& x : g->stk) vm.stack.push_back(std::move(x));
  g->stk.clear();
  for (auto& h : g->hs) vm.handlers.push_back({h.pc, (uint16_t)(depth + 1), (uint16_t)(base + h.sp), h.fin});
  g->hs.clear();
  vm.frames.push_back(std::move(fr));
  vm.pc = g->pc;
  g->state = 1;
  vm.nest++;
  int rc = run(vm, nullptr, 0, depth);
  vm.nest--;
  vm.pc = pc;
  if (rc != RUN_NESTED_DONE) {  // an exception left the generator
    g->state = 2;
    while (!vm.handlers.empty() && vm.handlers.back().frames > depth) vm.handlers.pop_back();
    if (vm.frames.size() > depth) vm.frames.resize(depth);
    if (vm.stack.size() > base) vm.stack.resize(base);
    vm.signal = true;
    return false;
  }
  out = pop(vm);
  vm.stack.resize(base);
  if (g->state == 2) return false;  // returned
  if (g->fi < g->from.size()) { out = g->from[g->fi++]; return true; }  // yield from: first item
  return g->state != 3 || genNext(vm, g, out);
}

// next value of an iterator; false at the end
static bool iterNext(LpyVM& vm, IterObj* it, Value& next) {
  if (it->kind) {  // lazy enumerate / zip / map / filter
    for (;;) {
      std::vector<Value> row;
      for (auto& i : it->its) {
        Value x;
        if (!iterNext(vm, (IterObj*)i.u.o, x)) return false;
        row.push_back(std::move(x));
      }
      if (it->kind == 1) row.insert(row.begin(), mkInt(it->i++));
      if (it->kind <= 2) { next = listFrom(std::move(row), true); return true; }
      if (it->kind == 3) return callValue(vm, it->fn, row.data(), row.size(), next);
      Value keep = row[0];
      if (it->fn.t != T_NONE && !callValue(vm, it->fn, row.data(), 1, keep)) return false;
      if (truthy(keep)) { next = row[0]; return true; }
    }
  }
  Value& s = it->src;
  switch (s.t) {
    case T_GEN: return genNext(vm, (GenObj*)s.u.o, next);
    case T_LIST: if (it->i < (int32_t)LST(s)->v.size()) { next = LST(s)->v[it->i++]; return true; } return false;
    case T_DICT: if (it->i < (int32_t)DCT(s)->k.size()) { next = DCT(s)->k[it->i++]; return true; } return false;
    case T_STR: {
      const String& str = SSTR(s);
      if (it->i >= (int32_t)str.length()) return false;
      int j = it->i + 1;
      while (j < (int)str.length() && (str[j] & 0xC0) == 0x80) j++;
      next = mkStr(str.substring(it->i, j));
      it->i = j;
      return true;
    }
    case T_RANGE: {
      RangeObj* rg = (RangeObj*)s.u.o;
      int32_t v = rg->a + it->i * rg->s;
      if (rg->s > 0 ? v < rg->b : v > rg->b) { next = mkInt(v); it->i++; return true; }
      return false;
    }
    case T_INST: {
      Value self = s;
      if (!dunder(vm, self, "__next__", nullptr, 0, next)) { TYPEERR(F("object is not an iterator")); return false; }
      if (vm.err && vm.etype == "StopIteration") {
        vm.err = false;
        vm.signal = vm.exitReq || vm.yieldReq || vm.inputPending;
        return false;
      }
      return !vm.err;
    }
  }
  return false;
}

// wraps any iterable in an IterObj
static bool makeIter(LpyVM& vm, const Value& v, Value& out) {
  if (v.t == T_ITER) { out = v; return true; }
  Value src = v;
  if (v.t == T_FILE || v.t == T_SHELF || (v.t == T_CLASS && CLS(v)->en)) {
    std::vector<Value> lines;
    if (!toVec(vm, v, lines)) return false;
    src = listFrom(std::move(lines));
  } else if (v.t == T_INST) {
    ClassObj* c = INST(v)->cls.t == T_CLASS ? CLS(INST(v)->cls) : nullptr;
    if (c && !c->fields.empty()) {
      std::vector<Value> vals;
      for (auto f : c->fields) { Value* p = INST(v)->a.find(f); vals.push_back(p ? *p : Value()); }
      src = listFrom(std::move(vals), true);
    } else {
      Value r;
      if (!dunder(vm, v, "__iter__", nullptr, 0, r)) {
        if (!vm.err) TYPEERR(F("object is not iterable"));
        return false;
      }
      if (vm.err) return false;
      if (r.t != T_INST) return makeIter(vm, r, out);
      src = r;
    }
  } else if (v.t != T_LIST && v.t != T_STR && v.t != T_DICT && v.t != T_RANGE && v.t != T_GEN) {
    TYPEERR(String("'") + typeName(v) + F("' object is not iterable"));
    return false;
  }
  IterObj* it = new IterObj();
  it->src = src;
  out = mkObj(T_ITER, it);
  return true;
}

// ---- asyncio scheduler
static void doSleep(LpyVM& vm, float ms);
static bool awReady(const Value& aw) {
  AsyncObj* a = AS(aw);
  switch (a->kind) {
    case AK_SLEEP: return a->hasDl && (int32_t)(millis() - a->deadline) >= 0;
    case AK_TASK: return a->done;
    case AK_GATHER: {
      bool all = true;
      for (auto& t : a->items) {
        AsyncObj* x = AS(t);
        if (!x->done) all = false;
        else if (!a->flag && x->etype.length()) return true;  // fail fast
      }
      return all;
    }
    case AK_EVWAIT: return AS(a->a1)->flag;
    case AK_QGET: return !AS(a->a1)->items.empty();
    case AK_WAITFOR: return AS(a->a1)->done || (a->hasDl && (int32_t)(millis() - a->deadline) >= 0);
    case AK_DONE: return true;
  }
  return true;
}
// the awaitable on top of the stack is ready: replace it by its result (or raise)
static void awFinish(LpyVM& vm) {
  Value aw = pop(vm);
  AsyncObj* a = AS(aw);
  Value r;
  switch (a->kind) {
    case AK_SLEEP: case AK_DONE: r = a->result; break;
    case AK_EVWAIT: r = mkBool(true); break;
    case AK_QGET: {
      std::vector<Value>& q = AS(a->a1)->items;
      if (!q.empty()) { r = q.front(); q.erase(q.begin()); }
      break;
    }
    case AK_WAITFOR:
      if (!AS(a->a1)->done) {
        taskCancel(AS(a->a1));
        lfail(vm, F("TimeoutError"), String());
        push(vm, Value());
        return;
      }
      aw = a->a1;
      a = AS(aw);
      [[fallthrough]];  // like awaiting the task
    case AK_TASK:
      if (a->etype.length()) { lfail(vm, a->etype.c_str(), a->emsg); push(vm, Value()); return; }
      r = a->result;
      break;
    case AK_GATHER: {
      std::vector<Value> res;
      for (auto& t : a->items) {
        AsyncObj* x = AS(t);
        if (x->etype.length()) {
          if (!a->flag) { lfail(vm, x->etype.c_str(), x->emsg); push(vm, Value()); return; }
          res.push_back(mkStr(x->etype + (x->emsg.length() ? ": " + x->emsg : String())));
        } else res.push_back(x->result);
      }
      r = listFrom(std::move(res));
      break;
    }
  }
  pushm(vm, std::move(r));
}
static void saveCtx(LpyVM& vm, AsyncObj* t) {
  t->frames = std::move(vm.frames);
  vm.frames.clear();
  t->stack.assign(vm.stack.begin(), vm.stack.end());
  vm.stack.clear();
  t->handlers = std::move(vm.handlers);
  vm.handlers.clear();
  t->pc = vm.pc;
}
static void loadCtx(LpyVM& vm, AsyncObj* t) {
  vm.frames = std::move(t->frames);
  t->frames.clear();
  vm.stack.clear();
  for (auto& v : t->stack) vm.stack.push_back(v);
  t->stack.clear();
  t->stack.shrink_to_fit();
  vm.handlers = std::move(t->handlers);
  t->handlers.clear();
  vm.pc = t->pc;
}
static void startCoro(LpyVM& vm, const Value& cv) {
  AsyncObj* c = AS(cv);
  size_t base = vm.stack.size();
  push(vm, c->fn);
  for (auto& v : c->items) push(vm, v);
  int nk = c->kwIds.size();
  vm.coroStart = true;
  callUser(vm, c->fn, base, base + 1, c->items.size() - nk, nk, c->kwIds.data(), nullptr,
           c->defcls.t == T_CLASS ? &c->defcls : nullptr);
  vm.coroStart = false;
}
static bool taskReady(AsyncObj* t) {
  if (t->done) return false;
  if (!t->started || !t->blocked) return true;
  return !t->stack.empty() && awReady(t->stack.back());
}
static void resumeTask(LpyVM& vm, const Value& tv) {
  AsyncObj* t = AS(tv);
  vm.curTask = tv;
  if (!t->started) {
    t->started = true;
    vm.frames.clear(); vm.stack.clear(); vm.handlers.clear();
    Value aw = t->a1;
    t->a1 = Value();
    if (AS(aw)->kind == AK_CORO) {
      vm.pc = vm.taskEndPc;
      startCoro(vm, aw);
    } else {
      push(vm, aw);
      vm.pc = vm.awaitPc;
    }
    return;
  }
  loadCtx(vm, t);
  if (t->blocked) { t->blocked = false; awFinish(vm); }
}
// the current task waits or ended: run the next one that can go on
static void schedule(LpyVM& vm) {
  if (vm.nest) { lfail(vm, F("RuntimeError"), F("await inside a callback (sorted key, __str__ ...)")); return; }
  int cur = -1;
  if (vm.curTask.t == T_ASYNC) {
    AsyncObj* c = AS(vm.curTask);
    if (c->done) { vm.frames.clear(); vm.stack.clear(); vm.handlers.clear(); }
    else saveCtx(vm, c);
    for (size_t i = 0; i < vm.tasks.size(); i++) if (vm.tasks[i].u.o == vm.curTask.u.o) cur = i;
  }
  vm.curTask = Value();
  size_t n = vm.tasks.size();
  bool timed = false;
  uint32_t wait = 1000, now = millis();
  for (size_t k = 1; k <= n; k++) {
    Value tv = vm.tasks[(cur + k) % n];
    AsyncObj* t = AS(tv);
    if (taskReady(t)) { resumeTask(vm, tv); return; }
    if (t->done || !t->blocked || t->stack.empty()) continue;
    AsyncObj* w = AS(t->stack.back());
    if ((w->kind == AK_SLEEP || w->kind == AK_WAITFOR) && w->hasDl) {
      int32_t d = (int32_t)(w->deadline - now);
      timed = true;
      if (d < (int32_t)wait) wait = d < 0 ? 0 : d;
    }
  }
  if (!timed) {  // everyone waits for an event or a queue that nobody can feed
    for (auto& tv : vm.tasks)
      if (AS(tv)->root && !AS(tv)->done) {
        vm.curTask = tv;
        loadCtx(vm, AS(tv));
        AS(tv)->blocked = false;
        pop(vm);
        push(vm, Value());
        lfail(vm, F("RuntimeError"), F("deadlock: every asyncio task is waiting"));
        return;
      }
    lfail(vm, F("RuntimeError"), F("deadlock: every asyncio task is waiting"));
    return;
  }
  vm.pc = vm.schedPc;  // idle until the first timer
  doSleep(vm, wait > 50 ? 50 : wait);
}
// await: the awaitable is on top of the stack
static void doAwait(LpyVM& vm) {
  Value aw = vm.stack.back();
  if (!awaitable(aw)) {
    TYPEERR(String(F("object ")) + typeName(aw) + F(" can't be used in 'await' expression"));
    return;
  }
  AsyncObj* a = AS(aw);
  if (a->kind == AK_CORO) {
    if (a->done) { lfail(vm, F("RuntimeError"), F("cannot reuse already awaited coroutine")); return; }
    a->done = true;
    vm.stack.pop_back();
    startCoro(vm, aw);
    return;
  }
  if ((a->kind == AK_SLEEP || a->kind == AK_WAITFOR) && a->hasDl && !a->deadline) {
    a->deadline = millis() + a->ms;
    if (!a->deadline) a->deadline = 1;
  }
  if (a->kind != AK_SLEEP && awReady(aw)) { awFinish(vm); return; }  // sleep always lets others run
  if (vm.curTask.t != T_ASYNC) {  // the main program becomes a task
    AsyncObj* root;
    Value rv = newAsync(AK_TASK, &root);
    root->root = root->started = true;
    vm.tasks.insert(vm.tasks.begin(), rv);
    vm.curTask = rv;
  }
  AS(vm.curTask)->blocked = true;
  schedule(vm);
}

// jump to the innermost except: handler, or report the error
// return/break/continue leaving a try block that has a finally: run it first. The finally block
// gets an index into vm.pend instead of an exception message, and O_ENDFIN goes on from there.
static bool enterFinally(LpyVM& vm, const Handler& h, Pend&& p) {
  if (vm.pend.size() >= 16) { lfail(vm, F("RecursionError"), F("too many nested finally blocks")); return true; }
  vm.pend.push_back(std::move(p));
  vm.pc = h.pc;
  pushm(vm, mkInt(vm.pend.size() - 1));
  return true;
}
static void leaveTry(LpyVM& vm, int n) {
  while (n-- > 0 && !vm.handlers.empty()) {
    Handler h = vm.handlers.back();
    vm.handlers.pop_back();
    if (h.fin) { enterFinally(vm, h, Pend{0, (uint8_t)n, vm.pc, Value()}); return; }
  }
}
static bool retFinally(LpyVM& vm) {
  size_t depth = vm.frames.size();
  while (!vm.handlers.empty() && vm.handlers.back().frames >= depth) {
    Handler h = vm.handlers.back();
    vm.handlers.pop_back();
    if (!h.fin) continue;
    Value r = pop(vm);
    vm.stack.resize(h.sp);
    return enterFinally(vm, h, Pend{1, 0, 0, std::move(r)});
  }
  return false;
}

static bool unwind(LpyVM& vm) {
  if (vm.handlers.empty()) return false;
  Handler h = vm.handlers.back();
  vm.handlers.pop_back();
  while (vm.frames.size() > h.frames) vm.frames.pop_back();
  vm.stack.resize(h.sp);
  vm.err = false;
  vm.pc = h.pc;
  pushm(vm, excObject(vm));
  return true;
}

static int traceback(LpyVM& vm) {
  if (vm.lua) {
    uint16_t ln = vm.line < vm.bmap.size() ? vm.bmap[vm.line] : 0;
    vm.out->print(F("lua: "));
    if (ln) { vm.out->print(F("line ")); vm.out->print(ln); vm.out->print(F(": ")); }
    if (vm.etype != "LuaError") { vm.out->print(vm.etype); if (vm.emsg.length()) vm.out->print(F(": ")); }
    vm.out->println(vm.emsg);
    return 1;
  }
  if (vm.bmap.size()) {  // a BASIC program: ?message in line N
    if (vm.bcol) vm.out->println();
    vm.bcol = 0;
    vm.out->print('?');
    vm.out->print(vm.emsg.length() ? vm.emsg : vm.etype);
    uint16_t ln = vm.line < vm.bmap.size() ? vm.bmap[vm.line] : 0;
    if (ln) { vm.out->print(F(" in line ")); vm.out->print(ln); }
    vm.out->println();
    return 1;
  }
  vm.out->print(F("Traceback (most recent call last):\n  line "));
  vm.out->print(vm.line);
  vm.out->print('\n');
  vm.out->print(vm.etype);
  if (vm.emsg.length()) { vm.out->print(F(": ")); vm.out->print(vm.emsg); }
  vm.out->print('\n');
  return 1;
}

// Executes bytecode. Returns -1 to yield, otherwise the exit code.
// With stopDepth >= 0 (a nested call from C++), returns RUN_NESTED_DONE when the
// frame count drops back to stopDepth, or RUN_NESTED_FAIL on an error / exit.
static int run(LpyVM& vm, Proc* p, uint32_t sliceMs, int stopDepth) {
  if (vm.inputPending) {  // a line arrived for input()
    String v = envGet(F("__lpyin"));
    envUnset(F("__lpyin"));
    if (!vm.stack.empty()) vm.stack.back() = mkStr(v);
    vm.inputPending = false;
  }
  vm.signal = vm.err;
  uint32_t t0 = millis();
  uint16_t cnt = 0;
  std::vector<uint8_t>& code = vm.code;
  for (;;) {
    if (++cnt >= 128) {
      cnt = 0;
      if (vm.sync || !p) {
        if (millis() - t0 > 25) { lcIdle(); t0 = millis(); }
        if (lcKilled()) return 130;
      } else {
        if (p->killed) return 130;
        if (millis() - t0 >= sliceMs) return -1;
      }
    }
    uint8_t op = code[vm.pc++];
    switch (op) {
      case O_END: return 0;
      case O_LINE: { uint16_t l = rd16(vm); if (!(l & 0x8000)) vm.line = l; else if (!vm.lua) vm.line = l & 0x7fff; break; }  // 0x8000: a line of an imported module
      case O_CONST: push(vm, vm.consts[rd16(vm)]); break;
      case O_LOAD: loadName(vm, rd16(vm)); break;
      case O_STOREL: { uint16_t id = rd16(vm); storeLocal(vm, id, pop(vm)); break; }
      case O_STOREG: { uint16_t id = rd16(vm); vm.globals[id] = pop(vm); break; }
      case O_STORENL: {  // nonlocal: write into the closure's captured variables
        uint16_t id = rd16(vm);
        Frame& f = vm.frames.back();
        bool done = false;
        if (f.env.t == T_CLOS) {
          ClosObj* c = (ClosObj*)f.env.u.o;
          for (size_t i = 0; i < c->ln.size(); i++) if (c->ln[i] == id) { c->lv[i] = pop(vm); done = true; break; }
        }
        if (!done) vm.globals[id] = pop(vm);
        break;
      }
      case O_POP: vm.stack.pop_back(); break;
      case O_DUP2: { size_t n = vm.stack.size(); push(vm, vm.stack[n - 2]); push(vm, vm.stack[n - 1]); break; }
      case O_BIN: {
        uint8_t bop = code[vm.pc++];
        Value b = pop(vm);
        Value r;
        if (arith(vm, bop, vm.stack.back(), b, r)) vm.stack.back() = std::move(r);
        break;
      }
      case O_NOT: vm.stack.back() = mkBool(!truthy(vm.stack.back())); break;
      case O_NEG: {
        Value& v = vm.stack.back();
        if (isIntish(v)) v = mkInt(-v.u.i);
        else if (v.t == T_FLOAT) v = mkFloat(-v.u.f);
        else TYPEERR(String(F("bad operand type for unary -: '")) + typeName(v) + "'");
        break;
      }
      case O_INV: {
        Value& v = vm.stack.back();
        if (isIntish(v)) v = mkInt(~v.u.i); else TYPEERR(F("bad operand type for unary ~"));
        break;
      }
      case O_INDEX: {
        Value i = pop(vm);
        Value r;
        getIndex(vm, vm.stack.back(), i, r);
        if (!vm.err) vm.stack.back() = std::move(r);
        break;
      }
      case O_STOREIDX: {
        Value v = pop(vm), i = pop(vm), o = pop(vm);
        setIndex(vm, o, i, v);
        break;
      }
      case O_DELIDX: {
        Value i = pop(vm), o = pop(vm);
        delIndex(vm, o, i);
        break;
      }
      case O_SLICE: {
        uint8_t fl = code[vm.pc++];
        Value hi, lo, st;
        if (fl & 8) st = pop(vm);
        if (fl & 2) hi = pop(vm);
        if (fl & 1) lo = pop(vm);
        Value r;
        sliceOf(vm, vm.stack.back(), lo, hi, st, r);
        if (!vm.err) vm.stack.back() = std::move(r);
        break;
      }
      case O_LIST: {
        uint16_t n = rd16(vm);
        bool tuple = n & 0x8000, isSet = n & 0x4000;
        n &= 0x3FFF;
        Value lv;
        ListObj* l = newList(lv, tuple);
        l->set = isSet;
        l->v.reserve(n);
        size_t base = vm.stack.size() - n;
        for (size_t i = base; i < vm.stack.size(); i++) {
          if (isSet) setAdd(l, vm.stack[i]); else l->v.push_back(std::move(vm.stack[i]));
        }
        vm.stack.resize(base);
        pushm(vm, std::move(lv));
        break;
      }
      case O_DICT: {
        uint16_t n = rd16(vm);
        Value d;
        DictObj* o = newDict(d);
        size_t base = vm.stack.size() - 2 * n;
        for (size_t i = base; i < vm.stack.size(); i += 2) dictSet(o, vm.stack[i], vm.stack[i + 1]);
        vm.stack.resize(base);
        pushm(vm, std::move(d));
        break;
      }
      case O_LISTAPPEND: case O_SETADD: {
        uint8_t d = code[vm.pc++];
        Value v = pop(vm);
        ListObj* l = LST(vm.stack[vm.stack.size() - 1 - d]);
        if (op == O_SETADD || l->set) setAdd(l, v); else l->v.push_back(std::move(v));
        break;
      }
      case O_DICTADD: {
        uint8_t d = code[vm.pc++];
        Value v = pop(vm), k = pop(vm);
        Value& dv = vm.stack[vm.stack.size() - 1 - d];
        if (dv.t == T_DICT) dictSet(DCT(dv), k, v);
        break;
      }
      case O_LISTEXT: {
        Value it = pop(vm);
        std::vector<Value> items;
        if (toVec(vm, it, items)) { auto& dst = LST(vm.stack.back())->v; dst.insert(dst.end(), items.begin(), items.end()); }
        break;
      }
      case O_DICTSET: {
        Value v = pop(vm), k = pop(vm);
        dictSet(DCT(vm.stack.back()), k, v);
        break;
      }
      case O_DICTUPD: {
        Value d = pop(vm);
        if (d.t != T_DICT) { TYPEERR(F("argument after ** must be a dict")); break; }
        for (size_t i = 0; i < DCT(d)->k.size(); i++) dictSet(DCT(vm.stack.back()), DCT(d)->k[i], DCT(d)->v[i]);
        break;
      }
      case O_JMP: { int16_t off = (int16_t)rd16(vm); vm.pc += off; break; }
      case O_JF: {
        int16_t off = (int16_t)rd16(vm);
        if (!truthy(vm.stack.back())) vm.pc += off;
        vm.stack.pop_back();
        break;
      }
      case O_JFK: case O_JTK: {
        int16_t off = (int16_t)rd16(vm);
        if (truthy(vm.stack.back()) == (op == O_JTK)) vm.pc += off;
        else vm.stack.pop_back();
        break;
      }
      case O_ITER: {
        Value v = pop(vm), it;
        if (makeIter(vm, v, it)) pushm(vm, std::move(it)); else pushm(vm, Value());
        break;
      }
      case O_FORITER: {
        int16_t off = (int16_t)rd16(vm);
        Value itv = vm.stack.back();
        Value next;
        if (iterNext(vm, (IterObj*)itv.u.o, next)) pushm(vm, std::move(next));
        else if (!vm.err) { vm.stack.pop_back(); vm.pc += off; }
        break;
      }
      case O_UNPACK: {
        uint8_t n = code[vm.pc++];
        int star = -1;
        if (n & 0x80) { n &= 0x7F; star = code[vm.pc++]; }
        Value v = pop(vm);
        std::vector<Value> items;
        if (!toVec(vm, v, items)) break;
        if (star >= 0) {
          if (items.size() + 1 < n) {
            VALERR(String(F("not enough values to unpack (expected at least ")) + String(n - 1) + F(", got ") + String(items.size()) + ")");
            break;
          }
          size_t cnt = items.size() - (n - 1);
          std::vector<Value> mid(items.begin() + star, items.begin() + star + cnt);
          items.erase(items.begin() + star, items.begin() + star + cnt);
          items.insert(items.begin() + star, listFrom(std::move(mid)));
        }
        if (items.size() != n) {
          VALERR(String(F("expected ")) + String(n) + F(" values to unpack, got ") + String(items.size()));
          break;
        }
        for (int i = n - 1; i >= 0; i--) pushm(vm, std::move(items[i]));
        break;
      }
      case O_CALL: case O_CALLM: {
        uint16_t nm = op == O_CALLM ? rd16(vm) : NO_NAME;
        uint8_t np = code[vm.pc++], nk = code[vm.pc++];
        uint16_t ids[24];
        for (int k = 0; k < nk && k < 24; k++) ids[k] = code[vm.pc + 2 * k] | (code[vm.pc + 2 * k + 1] << 8);
        vm.pc += 2 * nk;
        invoke(vm, vm.stack.size() - np - nk - 1, np, nk, ids, nm);
        if (vm.awaitNow) { vm.awaitNow = false; if (!vm.err) doAwait(vm); }
        break;
      }
      case O_CALLX: case O_CALLXM: {
        uint16_t nm = op == O_CALLXM ? rd16(vm) : NO_NAME;
        Value d = pop(vm), l = pop(vm);
        size_t base = vm.stack.size() - 1;
        int np = LST(l)->v.size(), nk = DCT(d)->k.size();
        if (np + nk + base + 2 >= STACK_MAX || nk > 24) { lfail(vm, F("MemoryError"), F("too many arguments")); break; }
        uint16_t ids[24];
        for (auto& x : LST(l)->v) push(vm, x);
        for (int k = 0; k < nk; k++) { ids[k] = rtName(vm, toStr(DCT(d)->k[k])); push(vm, DCT(d)->v[k]); }
        invoke(vm, base, np, nk, ids, nm);
        break;
      }
      case O_ATTR: {
        uint16_t nm = rd16(vm);
        Value o = vm.stack.back(), r;
        if (getAttr(vm, o, nm, r)) vm.stack.back() = std::move(r);
        break;
      }
      case O_STOREATTR: {
        uint16_t nm = rd16(vm);
        Value v = pop(vm), o = pop(vm);
        if (o.t == T_INST && !INST(o)->native) {
          bool pr = false;
          for (Value c = INST(o)->cls; c.t == T_CLASS && !pr; c = CLS(c)->base) pr = CLS(c)->props;
          Value m;
          if (pr && findAttr(vm, INST(o)->cls, nm, m) && m.t == T_WRAP && ((WrapObj*)m.u.o)->kind == 3) {  // property setter
            WrapObj* w = (WrapObj*)m.u.o;
            if (w->fset.t == T_NONE || w->fset.t == T_UNDEF) { lfail(vm, F("AttributeError"), String(F("can't set attribute '")) + vm.names[nm] + "'"); break; }
            Value a[2] = {o, v}, r;
            callValue(vm, w->fset, a, 2, r);
            break;
          }
          INST(o)->a.set(nm, v);
        }
        else if (o.t == T_CLASS) CLS(o)->a.set(nm, v);
        else lfail(vm, F("AttributeError"), String("'") + typeName(o) + F("' object attribute '") + vm.names[nm] + F("' is read-only"));
        break;
      }
      case O_DELATTR: {
        uint16_t nm = rd16(vm);
        Value o = pop(vm);
        AttrMap* m = o.t == T_INST ? &INST(o)->a : o.t == T_CLASS ? &CLS(o)->a : nullptr;
        bool ok = false;
        if (m) for (size_t i = 0; i < m->k.size(); i++) if (m->k[i] == nm) { m->k.erase(m->k.begin() + i); m->v.erase(m->v.begin() + i); ok = true; break; }
        if (!ok) lfail(vm, F("AttributeError"), vm.names[nm]);
        break;
      }
      case O_RET: doret: {
        if (retFinally(vm)) break;
        Value r = pop(vm);
        Frame& f = vm.frames.back();
        if (f.gen.t == T_LIST) r = f.gen;
        else if (f.gen.t == T_GEN) ((GenObj*)f.gen.u.o)->state = 2;
        else if (f.initSelf.t == T_INST) r = f.initSelf;
        vm.pc = f.ret;
        vm.stack.resize(f.base);
        size_t depth = vm.frames.size();
        while (!vm.handlers.empty() && vm.handlers.back().frames >= depth) vm.handlers.pop_back();
        vm.frames.pop_back();
        pushm(vm, std::move(r));
        if (stopDepth >= 0 && (int)vm.frames.size() <= stopDepth) return RUN_NESTED_DONE;
        break;
      }
      case O_YIELD: {
        uint8_t ext = code[vm.pc++];
        Value v = pop(vm);
        Value& g = vm.frames.back().gen;
        if (g.t == T_GEN) {  // pause: keep the frame, stack and try blocks in the generator
          GenObj* go = (GenObj*)g.u.o;
          Frame& f = vm.frames.back();
          size_t depth = vm.frames.size();
          go->pc = vm.pc;
          go->stk.assign(vm.stack.begin() + f.base, vm.stack.end());
          size_t h0 = vm.handlers.size();
          while (h0 > 0 && vm.handlers[h0 - 1].frames >= depth) h0--;
          for (size_t i = h0; i < vm.handlers.size(); i++) { Handler h = vm.handlers[i]; h.sp -= f.base; go->hs.push_back(h); }
          vm.handlers.resize(h0);
          go->state = 0;
          if (ext) {  // yield from: hand out its items one by one
            go->from.clear();
            go->fi = 0;
            if (!toVec(vm, v, go->from)) break;
            go->state = 3;  // nothing to give yet when it was empty
            v = Value();
          }
          vm.pc = f.ret;
          vm.stack.resize(f.base);
          f.gen = Value();
          go->fr = std::move(f);
          vm.frames.pop_back();
          pushm(vm, std::move(v));
          if (stopDepth >= 0 && (int)vm.frames.size() <= stopDepth) return RUN_NESTED_DONE;
          break;
        }
        if (g.t != T_LIST) { lfail(vm, F("SyntaxError"), F("'yield' outside function")); break; }
        if (LST(g)->v.size() >= lpyMaxItems()) { lfail(vm, F("MemoryError"), F("generator produced too many values")); break; }
        if (ext) { std::vector<Value> items; if (toVec(vm, v, items)) LST(g)->v.insert(LST(g)->v.end(), items.begin(), items.end()); }
        else LST(g)->v.push_back(std::move(v));
        break;
      }
      case O_AWAIT: doAwait(vm); break;
      case O_TASKEND: {
        Value r = pop(vm);
        if (vm.curTask.t == T_ASYNC) {
          AsyncObj* c = AS(vm.curTask);
          if (!c->done) { c->done = true; c->result = r; }
        }
        schedule(vm);
        break;
      }
      case O_ASCHED: schedule(vm); break;
      case O_MAKEFUNC: pushm(vm, mkTag(T_FUNC, rd16(vm))); break;
      case O_MAKECLOS: {
        ClosObj* c = new ClosObj();
        Value cv = mkObj(T_CLOS, c);
        c->idx = rd16(vm);
        if (!vm.frames.empty()) {
          Frame& f = vm.frames.back();
          for (size_t i = 0; i < f.ln.size(); i++)
            if (f.lv[i].t != T_UNDEF) { c->ln.push_back(f.ln[i]); c->lv.push_back(f.lv[i]); }
          if (f.env.t == T_CLOS) {
            ClosObj* e = (ClosObj*)f.env.u.o;
            for (size_t i = 0; i < e->ln.size(); i++) {
              bool shadow = false;
              for (auto n : c->ln) if (n == e->ln[i]) { shadow = true; break; }
              if (!shadow) { c->ln.push_back(e->ln[i]); c->lv.push_back(e->lv[i]); }
            }
          }
        }
        pushm(vm, std::move(cv));
        break;
      }
      case O_MAKECLASS: {
        uint16_t nm = rd16(vm);
        ClassObj* c = new ClassObj();
        c->name = nm;
        c->base = pop(vm);
        pushm(vm, mkObj(T_CLASS, c));
        vm.clsStack.push_back(vm.stack.back());
        break;
      }
      case O_CLSEND: {
        if (!vm.clsStack.empty()) vm.clsStack.pop_back();
        if (vm.stack.back().t == T_CLASS) enumClass(vm, vm.stack.back());
        break;
      }
      case O_CLSLOAD: {  // a name in a class body: the class's own attributes first
        uint16_t nm = rd16(vm);
        Value* p = vm.clsStack.empty() ? nullptr : CLS(vm.clsStack.back())->a.find(nm);
        if (p) push(vm, *p); else loadName(vm, nm);
        break;
      }
      case O_CLSANN: {  // x: int in a class body: remember the field order for @dataclass
        uint16_t nm = rd16(vm);
        if (vm.stack.back().t != T_CLASS) break;
        ClassObj* c = CLS(vm.stack.back());
        if (std::find(c->ann.begin(), c->ann.end(), nm) == c->ann.end()) c->ann.push_back(nm);
        break;
      }
      case O_CLSSET: {
        uint16_t nm = rd16(vm);
        Value v = pop(vm);
        if (vm.stack.back().t == T_CLASS) {
          ClassObj* c = CLS(vm.stack.back());
          if (v.t == T_WRAP && ((WrapObj*)v.u.o)->kind == 3) c->props = true;
          c->a.set(nm, v);
        }
        break;
      }
      case O_IMPORT: {
        uint16_t nm = rd16(vm);
        int m = moduleByName(vm.names[nm].c_str());
        if (m < 0) { lfail(vm, F("ImportError"), String(F("no module named '")) + vm.names[nm] + "'"); break; }
        pushm(vm, mkTag(T_MODULE, m));
        break;
      }
      case O_DUP: push(vm, vm.stack.back()); break;
      case O_SWAP: std::swap(vm.stack[vm.stack.size() - 1], vm.stack[vm.stack.size() - 2]); break;
      case O_ROTUP3: {  // a b c -> b c a
        size_t n = vm.stack.size();
        std::rotate(vm.stack.begin() + n - 3, vm.stack.begin() + n - 2, vm.stack.end());
        break;
      }
      case O_ROTDN3: {  // a b c -> c a b
        size_t n = vm.stack.size();
        std::rotate(vm.stack.begin() + n - 3, vm.stack.begin() + n - 1, vm.stack.end());
        break;
      }
      case O_SETUPEXC: case O_SETUPFIN: {
        int16_t off = (int16_t)rd16(vm);
        if (vm.handlers.size() >= 16) { lfail(vm, F("RecursionError"), F("too many nested try blocks")); break; }
        vm.handlers.push_back({(uint32_t)(vm.pc + off), (uint16_t)vm.frames.size(), (uint16_t)vm.stack.size(), (uint8_t)(op == O_SETUPFIN)});
        break;
      }
      case O_LEAVE: {  // break/continue out of n try blocks
        uint8_t n = code[vm.pc++];
        leaveTry(vm, n);
        break;
      }
      case O_ENDFIN: {  // end of a finally block: raise again, or finish the return/break/continue
        Value x = pop(vm);
        if (x.t != T_INT || x.u.i >= (int)vm.pend.size()) { if (!vm.etype.length()) vm.etype = F("RuntimeError"); vm.err = true; vm.signal = true; break; }
        Pend p = vm.pend[x.u.i];
        vm.pend.resize(x.u.i);
        if (p.ret) { pushm(vm, std::move(p.v)); goto doret; }
        vm.pc = p.pc;
        leaveTry(vm, p.n);
        break;
      }
      case O_EXCARGS: {  // X ctx -> X ctx type value traceback
        Value& x = vm.stack[vm.stack.size() - 2];
        bool e = x.t != T_INT;
        pushm(vm, e ? mkStr(vm.etype) : Value());
        pushm(vm, e ? x : Value());
        pushm(vm, Value());
        break;
      }
      case O_WITHEND: {  // X r -> X swallow
        Value r = pop(vm);
        bool sw = vm.stack.back().t != T_INT && truthy(r);
        if (sw) { vm.etype = String(); vm.emsg = String(); }
        pushm(vm, mkBool(sw));
        break;
      }
      case O_REPR: vm.stack.back() = mkStr(toRepr(vm.stack.back())); break;
      case O_MATCHSEQ: {  // case [a, b, *rest]: a list or tuple of the right length
        uint8_t n = code[vm.pc++], star = code[vm.pc++];
        Value v = pop(vm);
        size_t k = v.t == T_LIST && !LST(v)->set ? LST(v)->v.size() : 0;
        pushm(vm, mkBool(v.t == T_LIST && !LST(v)->set && (star == 0xFF ? k == n : k + 1 >= n)));
        break;
      }
      case O_USERMOD: {  // import of a /lib or local module (its code already ran)
        uint16_t m = rd16(vm);
        Value& g = vm.globals[m];
        if (g.t != T_UNDEF && g.t != T_MODULE) {
          bool have = false;
          for (auto& p : vm.modSelf) if (p.first == m) { p.second = g; have = true; }
          if (!have) vm.modSelf.push_back({m, g});
        }
        pushm(vm, mkTag(T_MODULE, 1000 + m));
        break;
      }
      case O_MATCHMAP: { Value v = pop(vm); pushm(vm, mkBool(v.t == T_DICT)); break; }
      case O_MATCHCLS: {
        Value c = pop(vm), v = pop(vm);
        pushm(vm, mkBool(typeMatches(vm, v, c)));
        break;
      }
      case O_MATCHPOS: {  // case Point(1, y): positional part i
        Value i = pop(vm), c = pop(vm), v = pop(vm), r;
        if (c.t != T_CLASS) { if (i.u.i) TYPEERR(F("too many positional patterns")); pushm(vm, std::move(v)); break; }
        std::vector<uint16_t> names = CLS(c)->fields;
        Value ma;
        if (findAttr(vm, c, rtName(vm, F("__match_args__")), ma) && ma.t == T_LIST) {
          names.clear();
          for (auto& x : LST(ma)->v) names.push_back(rtName(vm, toStr(x)));
        }
        if (i.u.i >= (int)names.size()) { TYPEERR(F("too many positional patterns")); break; }
        if (getAttr(vm, v, names[i.u.i], r)) pushm(vm, std::move(r));
        break;
      }
      case O_POPEXC: if (!vm.handlers.empty()) vm.handlers.pop_back(); break;
      case O_EXCMATCH: {
        const String& want = vm.names[rd16(vm)];
        bool m = false;
        int eid = nameFind(vm, vm.etype.c_str());
        if (eid >= 0) {  // user exception classes: match base classes by name
          Value c = vm.globals[eid];
          for (int g = 0; c.t == T_CLASS && g < 16 && !m; g++) { m = vm.names[CLS(c)->name] == want; c = CLS(c)->base; }
        }
        m = m || want == vm.etype || want == "Exception" || want == "BaseException" ||
                 (want == "OSError" && (vm.etype == "FileNotFoundError" || vm.etype == "PermissionError")) ||
                 (want == "ArithmeticError" && vm.etype == "ZeroDivisionError") ||
                 (want == "LookupError" && (vm.etype == "IndexError" || vm.etype == "KeyError"));
        pushm(vm, mkBool(m));
        break;
      }
      case O_RAISE: {
        Value msg = pop(vm), type = pop(vm);
        vm.err = false;
        String t = toStr(type);
        if (t == "KeyboardInterrupt" || t == "SystemExit") {
          vm.exitReq = true;
          vm.exitCode = t == "SystemExit" ? 0 : 130;
          vm.signal = true;
          break;
        }
        vm.etype = t;
        vm.emsg = toStr(msg);
        vm.err = true;
        vm.signal = true;
        break;
      }
      case O_RAISEX: {
        Value x = pop(vm);
        if (x.t == T_BUILTIN && x.u.i == F_exception) excClass(vm, rtName(vm, F("Exception")), x);
        if (x.t == T_CLASS && excRoot(x)) x = excNew(vm, x, std::vector<Value>());  // raise ValueError
        if (x.t != T_INST || !excRoot(INST(x)->cls)) { lfail(vm, F("TypeError"), F("exceptions must derive from BaseException")); break; }
        {
          String t = vm.names[CLS(INST(x)->cls)->name];
          if (t == F("KeyboardInterrupt") || t == F("SystemExit")) {
            vm.exitReq = true;
            vm.exitCode = t == F("SystemExit") ? 0 : 130;
            vm.signal = true;
            break;
          }
          String m = toStr(x);
          vm.err = false;
          lfail(vm, t.c_str(), m);
          vm.eobj = x;
        }
        break;
      }
      case O_RERAISE:
        if (!vm.etype.length()) vm.etype = F("RuntimeError");
        vm.err = true;
        vm.signal = true;
        break;
      case O_TOSTR:
        if (vm.stack.back().t != T_STR) vm.stack.back() = mkStr(toStr(vm.stack.back()));
        break;
      case O_FMT: {
        Value spec = pop(vm);
        String s = fmtSpec(vm, vm.stack.back(), SSTR(spec));
        vm.stack.back() = mkStr(s);
        break;
      }
      default:
        lfail(vm, F("SystemError"), F("bad bytecode"));
    }
    if (!vm.signal) continue;
    // something special happened
    if (vm.err) {
      if (stopDepth >= 0 && (vm.handlers.empty() || vm.handlers.back().frames <= stopDepth)) return RUN_NESTED_FAIL;
      bool handled = false;
      for (int guard = 0; guard < 64 && vm.err; guard++) {
        if (unwind(vm)) { handled = true; break; }
        // an asyncio task failed: remember the error for whoever awaits it, run the others
        if (vm.curTask.t != T_ASYNC || AS(vm.curTask)->root || vm.nest) break;
        AsyncObj* c = AS(vm.curTask);
        if (!c->done) { c->done = true; c->etype = vm.etype; c->emsg = vm.emsg; }
        vm.err = false;
        schedule(vm);
        handled = !vm.err;
      }
      if (vm.err) return traceback(vm);
      if (handled && !vm.yieldReq) { vm.signal = false; continue; }
    }
    vm.signal = false;
    if (vm.exitReq) { if (stopDepth >= 0) { vm.signal = true; return RUN_NESTED_FAIL; } return vm.exitCode; }
    if (vm.yieldReq) {
      vm.yieldReq = false;
      uint32_t ms = vm.sleepMs;
      vm.sleepMs = 0;
      if (vm.sync || !p) {
        if (ms && !lcSleep(ms)) return 130;
        if (!ms) lcIdle();
        continue;
      }
      if (ms) {
        p->wakeAt = millis() + ms;
        if (!p->wakeAt) p->wakeAt = 1;
        p->state = 'S';
      }
      return -1;
    }
    if (vm.inputPending) {
      if (vm.sync || !p || !curJob) { vm.inputPending = false; continue; }
      curJob->readVar = F("__lpyin");
      curJob->readWait = true;
      p->state = 'S';
      p->wakeAt = 0;
      return -1;
    }
  }
}

// ============================================================ API
LpyVM* lpyCreate(const String& prog, String& err, const String& dir) {
  LpyVM* vm = new LpyVM();
  vm->stack.reserve(STACK_MAX + 8);
  gLpyDir = dir;
  gVM = vm;
  bool ok = compileProg(*vm, prog, err);
  gLpyDir = String();
  if (!ok) { lpyNetCleanup(*vm); delete vm; return nullptr; }
  return vm;
}

// directory of the script in argv[0], or the current directory
static String scriptDir(ShellCtx& ctx, const String* argv, int argc) {
  if (argc > 0 && argv[0] != "-c" && argv[0].endsWith(".py"))
    return fsDirname(fsResolve(ctx.cwd, homeOf(ctx.user), argv[0]));
  return ctx.cwd;
}

void lpyDestroy(LpyVM* vm) { if (gVM == vm) gVM = nullptr; lpyNetCleanup(*vm); delete vm; }

int lpyStep(LpyVM* vm, ShellCtx& ctx, Print& out, String* args, int nargs, Proc& p, uint32_t sliceMs) {
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = args;
  vm->nargs = nargs;
  vm->sync = false;
  LpyVM* prev = gVM;
  gVM = vm;
  int rc = run(*vm, &p, sliceMs);
  gVM = prev == vm ? vm : prev;
  return rc;
}

int lpyRunSync(const String& prog, ShellCtx& ctx, Print& out, String* argv, int argc) {
  String err;
  LpyVM* prev = gVM;
  LpyVM* vm = lpyCreate(prog, err, scriptDir(ctx, argv, argc));
  if (!vm) { gVM = prev; out.println(err); return 1; }
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = argv;
  vm->nargs = argc;
  vm->sync = true;
  gVM = vm;
  int rc = run(*vm, nullptr, 0);
  lpyNetCleanup(*vm);
  delete vm;
  gVM = prev;
  return rc;
}

// ---- Lua programs (lc_lua.cpp translates them to this VM) ----
#if LC_WITH_LUA
int lpyRunSyncLua(const String& src, ShellCtx& ctx, Print& out, String* argv, int argc) {
  String py, err;
  std::vector<uint16_t> map;
  if (!luaToPy(src, py, map, err)) { out.println(String(F("lua: ")) + err); return 1; }
  LpyVM* prev = gVM;
  LpyVM* vm = lpyCreateLua(py, map, err, ctx.cwd);
  if (!vm) { gVM = prev; out.println(String(F("lua: ")) + err); return 1; }
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = argv;
  vm->nargs = argc;
  vm->sync = true;
  gVM = vm;
  int rc = run(*vm, nullptr, 0);
  lpyNetCleanup(*vm);
  delete vm;
  gVM = prev;
  return rc;
}
#endif
LpyVM* lpyCreateLua(const String& py, const std::vector<uint16_t>& lineMap, String& err, const String& dir) {
  gCompErrLine = 0;
  LpyVM* vm = lpyCreate(py, err, dir);
  if (!vm) {
    uint16_t ln = gCompErrLine < lineMap.size() ? lineMap[gCompErrLine] : 0;
    err = (ln ? String(F("line ")) + ln + F(": ") : String()) + gCompErr + F(" (in the translated program)");
    return nullptr;
  }
  vm->bmap = lineMap;
  vm->lua = true;
  return vm;
}

// ---- BASIC programs (lc_basic.cpp translates them to this VM) ----
LpyVM* lpyCreateBasic(const String& py, const std::vector<uint16_t>& lineMap, String& err) {
  gCompErrLine = 0;
  LpyVM* vm = lpyCreate(py, err);
  if (!vm) {
    uint16_t ln = gCompErrLine < lineMap.size() ? lineMap[gCompErrLine] : 0;
    err = gCompErr + (ln ? String(F(" in line ")) + ln : String());
    return nullptr;
  }
  vm->bmap = lineMap;
  return vm;
}

int lpyRunBasic(LpyVM* vm, ShellCtx& ctx, Print& out, Proc* p, uint32_t sliceMs) {
  vm->ctx = &ctx;
  vm->out = &out;
  vm->args = nullptr;
  vm->nargs = 0;
  vm->sync = !p;
  LpyVM* prev = gVM;
  gVM = vm;
  int rc = run(*vm, p, sliceMs);
  gVM = prev == vm ? vm : prev;
  return rc;
}

bool lpyBasicQuit(LpyVM* vm) { return vm->bquit; }
uint8_t lpyBasicCol(LpyVM* vm) { return vm->bcol; }

// ------------------------------------------------------------ regex for shell tools (grep, sed)
struct LcRegex { Regex re; };
LcRegex* lcReNew(const String& pat, bool icase, String& err) {
  LcRegex* r = new LcRegex();
  if (!r->re.compile(pat, icase ? 2 : 0) || r->re.ngroups >= 19) {
    err = r->re.err.length() ? r->re.err : String(F("too many groups"));
    delete r;
    return nullptr;
  }
  return r;
}
void lcReFree(LcRegex* r) { delete r; }
// first match at or after from: caps[0..1] whole match, caps[2g..2g+1] group g (-1 if unset)
bool lcReSearch(LcRegex* r, const String& s, int from, int* caps, int ncaps) {
  RMatch m(r->re, s.c_str(), s.length());
  for (int pos = from; pos <= (int)s.length(); pos++) {
    if (m.at(pos)) {
      for (int i = 0; i < ncaps; i++) caps[i] = i < 2 * (r->re.ngroups + 1) ? m.caps[i] : -1;
      return true;
    }
    if (m.fail) return false;
  }
  return false;
}
