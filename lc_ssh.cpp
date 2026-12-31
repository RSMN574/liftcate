// lc_ssh.cpp : sshd, a small SSH-2 server (one connection at a time).
//
//   key exchange  curve25519-sha256        host key  ecdsa-sha2-nistp256
//   cipher        aes128-ctr               mac       hmac-sha2-256
//   login         password (/etc/passwd)   channels  shell, exec, sftp, scp (-t / -f)
//
// The crypto comes from BearSSL, which is already in the firmware for https. The host key is
// made on first start and kept in /etc/ssh/ssh_host_ecdsa_key (raw private scalar).
#include "lc_config.h"
#if LC_WITH_SSHD
#include "lc_wifi.h"
#include <LittleFS.h>
#if defined(LC_ESP32)
#include "lc_crypto.h"          // sha256 wrappers
#include <mbedtls/ecp.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/aes.h>
#include <mbedtls/md.h>
#include <esp_random.h>
#else
#include <bearssl/bearssl.h>
#endif
#include "lc_kernel.h"
#include "lc_fs.h"
#include "lc_auth.h"
#include "lc_shell.h"
#include "lc_job.h"
#include "lc_perm.h"
#include <algorithm>
#if !defined(HOST_MOCK) && defined(LC_ESP8266)
#include <StackThunk.h>
#define LC_THUNK 1   // the ESP8266 runs the key exchange on BearSSL's separate 6 KB stack
#elif !defined(LC_RP2040) && !defined(HOST_MOCK)  // the Pico core and the host mock have these
// the other boards have big enough stacks
static inline void stack_thunk_add_ref() {}
static inline void stack_thunk_del_ref() {}
static inline int stack_thunk_get_refcnt() { return 1; }
#endif

static const uint16_t SSH_PORT = 22;
static const size_t MAX_PKT = 9000;          // largest packet we accept
static const uint32_t WIN = 8192, CH_MAXPKT = 4096;
static const char SERVER_VERSION[] = "SSH-2.0-liftcate_" LC_VERSION;
static const char KEY_PATH[] = "/etc/ssh/ssh_host_ecdsa_key";

enum {
  MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4, MSG_SERVICE_REQUEST = 5,
  MSG_SERVICE_ACCEPT = 6, MSG_KEXINIT = 20, MSG_NEWKEYS = 21, MSG_KEX_ECDH_INIT = 30, MSG_KEX_ECDH_REPLY = 31,
  MSG_USERAUTH_REQUEST = 50, MSG_USERAUTH_FAILURE = 51, MSG_USERAUTH_SUCCESS = 52, MSG_USERAUTH_BANNER = 53,
  MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_FAILURE = 82, MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_OPEN_CONFIRMATION = 91,
  MSG_CHANNEL_OPEN_FAILURE = 92, MSG_CHANNEL_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94,
  MSG_CHANNEL_EXTENDED_DATA = 95, MSG_CHANNEL_EOF = 96, MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98,
  MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100
};

typedef std::vector<uint8_t> Bytes;

// ---------------------------------------------------------------- byte helpers
static void putU32(Bytes& b, uint32_t v) { b.push_back(v >> 24); b.push_back(v >> 16); b.push_back(v >> 8); b.push_back(v); }
static void putU64(Bytes& b, uint64_t v) { putU32(b, v >> 32); putU32(b, (uint32_t)v); }
static void putBytes(Bytes& b, const void* p, size_t n) { const uint8_t* q = (const uint8_t*)p; b.insert(b.end(), q, q + n); }
static void putStr(Bytes& b, const void* p, size_t n) { putU32(b, n); putBytes(b, p, n); }
static void putStr(Bytes& b, const char* s) { putStr(b, s, strlen(s)); }
static void putStrP(Bytes& b, PGM_P s) { size_t n = strlen_P(s); putU32(b, n); size_t at = b.size(); b.resize(at + n); memcpy_P(b.data() + at, s, n); }
static void putStr(Bytes& b, const String& s) { putStr(b, s.c_str(), s.length()); }
static void putStr(Bytes& b, const Bytes& s) { putStr(b, s.data(), s.size()); }
static void putMpint(Bytes& b, const uint8_t* p, size_t n) {  // unsigned big-endian -> SSH mpint
  while (n && !*p) { p++; n--; }
  bool pad = n && (p[0] & 0x80);
  putU32(b, n + pad);
  if (pad) b.push_back(0);
  putBytes(b, p, n);
}
static uint32_t getU32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

struct Reader {
  const uint8_t* p;
  size_t n, i = 0;
  bool bad = false;
  Reader(const uint8_t* d, size_t len) : p(d), n(len) {}
  uint8_t u8() { if (i + 1 > n) { bad = true; return 0; } return p[i++]; }
  uint32_t u32() { if (i + 4 > n) { bad = true; return 0; } uint32_t v = getU32(p + i); i += 4; return v; }
  uint64_t u64() { uint64_t h = u32(); return (h << 32) | u32(); }
  bool str(const uint8_t*& s, uint32_t& len) {
    len = u32();
    if (bad || i + len > n) { bad = true; len = 0; s = nullptr; return false; }
    s = p + i;
    i += len;
    return true;
  }
  String string() {
    const uint8_t* s;
    uint32_t l;
    if (!str(s, l)) return String();
    String r;
    r.concat((const char*)s, l);
    return r;
  }
};

static void sha256(const void* d, size_t n, uint8_t out[32]) {
  br_sha256_context c;
  br_sha256_init(&c);
  br_sha256_update(&c, d, n);
  br_sha256_out(&c, out);
}

// ---------------------------------------------------------------- host key
static uint8_t hostSk[32], hostPub[65];
// ---------------------------------------------------------------- the four primitives sshd needs
// BearSSL on the ESP8266 and the Pico, mbedTLS on the ESP32 (its core has no BearSSL)
#if defined(LC_ESP32)
static int mbRng(void*, unsigned char* p, size_t n) { esp_fill_random(p, n); return 0; }
static bool p256Pub(const uint8_t sk[32], uint8_t pub[65]) {
  mbedtls_ecp_group g; mbedtls_mpi d; mbedtls_ecp_point q; size_t n = 0;
  mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&q);
  bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&d, sk, 32) &&
            !mbedtls_ecp_mul(&g, &q, &d, &g.G, mbRng, nullptr) &&
            !mbedtls_ecp_point_write_binary(&g, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, pub, 65) && n == 65;
  mbedtls_ecp_point_free(&q); mbedtls_mpi_free(&d); mbedtls_ecp_group_free(&g);
  return ok;
}
// X25519: out = scalar * point (point == nullptr: the base point)
static bool x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t* point) {
  uint8_t k[32], u[32];
  memcpy(k, scalar, 32);
  k[0] &= 248; k[31] &= 127; k[31] |= 64;   // clamp (RFC 7748)
  mbedtls_ecp_group g; mbedtls_mpi d; mbedtls_ecp_point p, r;
  mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_ecp_point_init(&p); mbedtls_ecp_point_init(&r);
  bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_CURVE25519) && !mbedtls_mpi_read_binary_le(&d, k, 32);
  if (ok && point) {
    memcpy(u, point, 32);
    u[31] &= 127;
    ok = !mbedtls_mpi_read_binary_le(&p.MBEDTLS_PRIVATE(X), u, 32) && !mbedtls_mpi_lset(&p.MBEDTLS_PRIVATE(Z), 1);
  }
  ok = ok && !mbedtls_ecp_mul(&g, &r, &d, point ? &p : &g.G, mbRng, nullptr) &&
       !mbedtls_mpi_write_binary_le(&r.MBEDTLS_PRIVATE(X), out, 32);
  mbedtls_ecp_point_free(&r); mbedtls_ecp_point_free(&p); mbedtls_mpi_free(&d); mbedtls_ecp_group_free(&g);
  memset(k, 0, sizeof k);
  return ok;
}
static bool p256Sign(const uint8_t sk[32], const uint8_t hash[32], uint8_t sig[64]) {
  mbedtls_ecp_group g; mbedtls_mpi d, r, s;
  mbedtls_ecp_group_init(&g); mbedtls_mpi_init(&d); mbedtls_mpi_init(&r); mbedtls_mpi_init(&s);
  bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&d, sk, 32) &&
            !mbedtls_ecdsa_sign(&g, &r, &s, &d, hash, 32, mbRng, nullptr) &&
            !mbedtls_mpi_write_binary(&r, sig, 32) && !mbedtls_mpi_write_binary(&s, sig + 32, 32);
  mbedtls_mpi_free(&s); mbedtls_mpi_free(&r); mbedtls_mpi_free(&d); mbedtls_ecp_group_free(&g);
  return ok;
}
struct AesKey { mbedtls_aes_context c; bool init = false; };
static void aesSetKey(AesKey& a, const uint8_t key[16]) {
  if (a.init) mbedtls_aes_free(&a.c);
  mbedtls_aes_init(&a.c); mbedtls_aes_setkey_enc(&a.c, key, 128); a.init = true;
}
struct MacKey { uint8_t k[32]; };
static void macSetKey(MacKey& m, const uint8_t key[32]) { memcpy(m.k, key, 32); }
static void hmac256(const MacKey& m, const uint8_t* a, size_t an, const uint8_t* b, size_t bn, uint8_t out[32]) {
  mbedtls_md_context_t c;
  mbedtls_md_init(&c);
  mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
  mbedtls_md_hmac_starts(&c, m.k, 32);
  mbedtls_md_hmac_update(&c, a, an);
  mbedtls_md_hmac_update(&c, b, bn);
  mbedtls_md_hmac_finish(&c, out);
  mbedtls_md_free(&c);
}
#else
static bool p256Pub(const uint8_t sk[32], uint8_t pub[65]) {
  br_ec_private_key k = {BR_EC_secp256r1, (unsigned char*)sk, 32};
  br_ec_public_key pk;
  uint8_t buf[BR_EC_KBUF_PUB_MAX_SIZE];
  if (br_ec_compute_pub(&br_ec_p256_m15, &pk, buf, &k) != 65) return false;
  memcpy(pub, pk.q, 65);
  return true;
}
static bool x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t* point) {
  const br_ec_impl* ec = &br_ec_c25519_m15;
  if (!point) return ec->mulgen(out, scalar, 32, BR_EC_curve25519) == 32;
  memcpy(out, point, 32);
  return ec->mul(out, 32, scalar, 32, BR_EC_curve25519);
}
static bool p256Sign(const uint8_t sk[32], const uint8_t hash[32], uint8_t sig[64]) {
  br_ec_private_key k = {BR_EC_secp256r1, (unsigned char*)sk, 32};
  return br_ecdsa_i15_sign_raw(&br_ec_p256_m15, &br_sha256_vtable, hash, &k, sig) == 64;
}
struct AesKey { br_aes_ct_ctr_keys k; };
static void aesSetKey(AesKey& a, const uint8_t key[16]) { br_aes_ct_ctr_init(&a.k, key, 16); }
struct MacKey { br_hmac_key_context k; };
static void macSetKey(MacKey& m, const uint8_t key[32]) { br_hmac_key_init(&m.k, &br_sha256_vtable, key, 32); }
static void hmac256(const MacKey& m, const uint8_t* a, size_t an, const uint8_t* b, size_t bn, uint8_t out[32]) {
  br_hmac_context c;
  br_hmac_init(&c, &m.k, 0);
  br_hmac_update(&c, a, an);
  br_hmac_update(&c, b, bn);
  br_hmac_out(&c, out);
}
#endif

static bool hostKeyReady = false;

static void randomBytes(uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++) {
#ifdef HOST_MOCK
    p[i] = (uint8_t)random(256);
#else
    p[i] = (uint8_t)RANDOM_REG32;
#endif
  }
}

static bool loadHostKey() {
  if (hostKeyReady) return true;
  String hex = fsReadFile(KEY_PATH);
  hex.trim();
  if (hex.length() != 64) {
    randomBytes(hostSk, 32);
    hostSk[0] &= 0x7F;  // keep it below the P-256 order
    if (!hostSk[0]) hostSk[0] = 1;
    hex = String();
    for (int i = 0; i < 32; i++) { char b[3]; snprintf(b, 3, "%02x", hostSk[i]); hex += b; }
    fsMkdirs("/etc/ssh");
    fsWriteFile(KEY_PATH, hex + "\n");
    if (fsReadFile(KEY_PATH).length() < 64) klog(F("sshd: WARNING: the host key could not be saved (disk full?), it will change at the next start"));
    klog(F("sshd: generated a new host key"));
  } else {
    for (int i = 0; i < 32; i++) hostSk[i] = strtoul(hex.substring(2 * i, 2 * i + 2).c_str(), nullptr, 16);
  }
  if (!p256Pub(hostSk, hostPub)) return false;
  hostKeyReady = true;
  return true;
}

static void hostKeyBlob(Bytes& b) {
  putStrP(b, PSTR("ecdsa-sha2-nistp256"));
  putStrP(b, PSTR("nistp256"));
  putStr(b, hostPub, 65);
}

// SHA256 fingerprint as OpenSSH prints it: SHA256:base64 (no padding)
String sshHostFingerprint() {
  if (!loadHostKey()) return String();
  Bytes blob;
  hostKeyBlob(blob);
  uint8_t h[32];
  sha256(blob.data(), blob.size(), h);
  static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String o = "SHA256:";
  for (int i = 0; i < 32; i += 3) {
    uint32_t v = h[i] << 16 | (i + 1 < 32 ? h[i + 1] << 8 : 0) | (i + 2 < 32 ? h[i + 2] : 0);
    int n = i + 2 < 32 ? 4 : i + 1 < 32 ? 3 : 2;
    for (int k = 0; k < n; k++) o += T[(v >> (18 - 6 * k)) & 63];
  }
  return o;
}

// ---------------------------------------------------------------- the heavy crypto (runs on the BearSSL stack)
struct KexJob {
  uint8_t qc[32];        // client's ephemeral public key
  uint8_t qs[32];        // ours
  uint8_t k[32];         // shared secret (little-endian u coordinate, as X25519 outputs)
  const uint8_t* hashIn; // exchange hash input (step 2)
  size_t hashLen;
  uint8_t h[32];
  uint8_t sig[64];
  int step;              // 1: make qs and k   2: hash and sign
  bool ok;
};

extern "C" void sshKexCrypto(KexJob* j) {
  if (j->step == 1) {
    uint8_t x[32];
    randomBytes(x, 32);
    j->ok = x25519(j->qs, x, nullptr);
    j->ok = j->ok && x25519(j->k, x, j->qc);
    uint8_t z = 0;
    for (int i = 0; i < 32; i++) z |= j->k[i];
    if (!z) j->ok = false;  // contributory check (RFC 7748)
    memset(x, 0, sizeof(x));
  } else {
    sha256(j->hashIn, j->hashLen, j->h);
    uint8_t hh[32];
    sha256(j->h, 32, hh);  // ecdsa-sha2-nistp256 signs SHA-256(H)
    j->ok = p256Sign(hostSk, hh, j->sig);
  }
}
#ifdef LC_THUNK
make_stack_thunk(sshKexCrypto);
extern "C" void thunk_sshKexCrypto(KexJob* j);
static void runKex(KexJob* j) { stack_thunk_add_ref(); thunk_sshKexCrypto(j); stack_thunk_del_ref(); }
#else
static void runKex(KexJob* j) { sshKexCrypto(j); }
#endif

// ---------------------------------------------------------------- per-direction cipher state
struct CipherDir {
  bool on = false;
  AesKey aes;
  uint8_t ctr[16];
  MacKey mac;
  uint32_t seq = 0;
};
static void ctrXor(CipherDir& d, uint8_t* p, size_t len) {  // len is a multiple of 16
#if defined(LC_ESP32)
  uint8_t ks[16];
  for (; len; len -= 16, p += 16) {
    mbedtls_aes_crypt_ecb(&d.aes.c, MBEDTLS_AES_ENCRYPT, d.ctr, ks);
    for (int i = 0; i < 16; i++) p[i] ^= ks[i];
    for (int i = 15; i >= 0 && !++d.ctr[i]; i--) {}  // 128-bit big-endian counter
  }
#else
  while (len) {
    uint32_t cc = getU32(d.ctr + 12);
    uint64_t room = 0x100000000ULL - cc;
    size_t blocks = len / 16;
    if (blocks > room) blocks = room;
    uint32_t next = br_aes_ct_ctr_run(&d.aes.k, d.ctr, cc, p, blocks * 16);
    d.ctr[12] = next >> 24; d.ctr[13] = next >> 16; d.ctr[14] = next >> 8; d.ctr[15] = next;
    if (next == 0) for (int i = 11; i >= 0 && !++d.ctr[i]; i--) {}  // carry into the upper 96 bits
    p += blocks * 16;
    len -= blocks * 16;
  }
#endif
}
static void macOf(CipherDir& d, const uint8_t* p, size_t n, uint8_t out[32]) {
  uint8_t s[4] = {(uint8_t)(d.seq >> 24), (uint8_t)(d.seq >> 16), (uint8_t)(d.seq >> 8), (uint8_t)d.seq};
  hmac256(d.mac, s, 4, p, n, out);
}

// ---------------------------------------------------------------- connection state
enum Mode { M_NONE, M_SHELL, M_SCP_SINK, M_SCP_SOURCE, M_SFTP };
struct Conn {
  WiFiClient c;
  bool thunk = false;     // holds a reference on the shared 6 KB BearSSL stack
  int phase = 0;          // 0 version, 1 binary packets
  String vc;              // client version line
  Bytes rx, ic, is;       // received bytes, client KEXINIT, our KEXINIT
  bool firstDone = false; // first block of the current packet already decrypted
  CipherDir in, out, nin, nout; // active and pending (after NEWKEYS) cipher states
  bool newkeysIn = false, haveSid = false, strict = false, kexDone = false;
  uint8_t sid[32];
  String user;
  bool authed = false;
  int fails = 0;
  // the one session channel
  bool ch = false, chClosed = false, finishAfter = false, finishReq = false;
  int exitCode = 0;
  uint32_t peer = 0, peerWin = 0, peerMax = 0, myWin = 0;
  Mode mode = M_NONE;
  int sess = -1;
  uint32_t token = 0;
  Bytes chIn;             // channel data not consumed yet (scp / sftp)
  String outq;            // channel data waiting for window
  // scp state
  File f;
  uint32_t left = 0;
  int scpStage = 0;
  String scpPath, scpFile;
  bool scpDir = false;
  // sftp handles
  File h[4];
  bool hDir[4] = {false, false, false, false};
  String hPath[4];
  bool hUsed[4] = {false, false, false, false};
  unsigned long last = 0;
};
static Conn* C = nullptr;
static WiFiServer server(SSH_PORT);

static void closeConn(PGM_P why);

static void sendPacket(const Bytes& payload) {
  Conn& k = *C;
  size_t blk = k.out.on ? 16 : 8;
  size_t pad = blk - ((5 + payload.size()) % blk);
  if (pad < 4) pad += blk;
  Bytes p;
  p.reserve(5 + payload.size() + pad + 32);
  putU32(p, 1 + payload.size() + pad);
  p.push_back(pad);
  putBytes(p, payload.data(), payload.size());
  for (size_t i = 0; i < pad; i++) p.push_back(random(256));
  if (k.out.on) {
    uint8_t m[32];
    macOf(k.out, p.data(), p.size(), m);
    ctrXor(k.out, p.data(), p.size());
    putBytes(p, m, 32);
  }
  k.out.seq++;
  k.c.write(p.data(), p.size());
}

static void disconnect(int reason, PGM_P msg) {
  Bytes b;
  b.push_back(MSG_DISCONNECT);
  putU32(b, reason);
  putStrP(b, msg);
  putStrP(b, PSTR(""));
  sendPacket(b);
  closeConn(msg);
}

// ---------------------------------------------------------------- key exchange
static void sendKexinit() {
  Conn& k = *C;
  Bytes b;
  b.push_back(MSG_KEXINIT);
  uint8_t cookie[16];
  randomBytes(cookie, 16);
  putBytes(b, cookie, 16);
  putStrP(b, PSTR("curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com"));
  putStrP(b, PSTR("ecdsa-sha2-nistp256"));
  putStrP(b, PSTR("aes128-ctr"));
  putStrP(b, PSTR("aes128-ctr"));
  putStrP(b, PSTR("hmac-sha2-256"));
  putStrP(b, PSTR("hmac-sha2-256"));
  putStrP(b, PSTR("none"));
  putStrP(b, PSTR("none"));
  putStrP(b, PSTR(""));
  putStrP(b, PSTR(""));
  b.push_back(0);
  putU32(b, 0);
  k.is = b;
  sendPacket(b);
}

static bool nameIn(const String& list, const char* name) {
  int st = 0;
  while (st <= (int)list.length()) {
    int e = list.indexOf(',', st);
    if (e < 0) e = list.length();
    if (list.substring(st, e) == name) return true;
    st = e + 1;
  }
  return false;
}

static void deriveKey(const Bytes& kmp, const uint8_t h[32], char letter, uint8_t out[32]) {
  br_sha256_context c;
  br_sha256_init(&c);
  br_sha256_update(&c, kmp.data(), kmp.size());
  br_sha256_update(&c, h, 32);
  br_sha256_update(&c, &letter, 1);
  br_sha256_update(&c, C->sid, 32);
  br_sha256_out(&c, out);
}

static void onKexinit(const uint8_t* p, size_t n) {
  Conn& k = *C;
  k.ic.assign(p, p + n);
  Reader r(p + 17, n - 17);
  String kex = r.string(), hk = r.string(), ec = r.string(), es = r.string(), mc = r.string(), ms = r.string();
  if (r.bad || !(nameIn(kex, "curve25519-sha256") || nameIn(kex, "curve25519-sha256@libssh.org")) ||
      !nameIn(hk, "ecdsa-sha2-nistp256") || !nameIn(ec, "aes128-ctr") || !nameIn(es, "aes128-ctr") ||
      !nameIn(mc, "hmac-sha2-256") || !nameIn(ms, "hmac-sha2-256")) {
    disconnect(3, PSTR("no common algorithms (need curve25519-sha256, ecdsa-sha2-nistp256, aes128-ctr, hmac-sha2-256)"));
    return;
  }
  if (!k.haveSid && nameIn(kex, "kex-strict-c-v00@openssh.com")) k.strict = true;
  if (k.is.empty()) sendKexinit();
}

static void onEcdhInit(const uint8_t* p, size_t n) {
  Conn& k = *C;
  Reader r(p + 1, n - 1);
  const uint8_t* qc;
  uint32_t ql;
  if (!r.str(qc, ql) || ql != 32 || !loadHostKey()) { disconnect(3, PSTR("bad key exchange")); return; }
  KexJob* j = new KexJob();
  memcpy(j->qc, qc, 32);
  j->step = 1;
  runKex(j);
  if (!j->ok) { delete j; disconnect(3, PSTR("key exchange failed")); return; }
  // RFC 8731: the 32 output bytes are read as an unsigned big-endian number for the mpint K
  Bytes kmp;
  putMpint(kmp, j->k, 32);
  Bytes ks;
  hostKeyBlob(ks);
  Bytes hin;
  putStr(hin, k.vc);
  putStr(hin, SERVER_VERSION);
  putStr(hin, k.ic);
  putStr(hin, k.is);
  putStr(hin, ks);
  putStr(hin, j->qc, 32);
  putStr(hin, j->qs, 32);
  putBytes(hin, kmp.data(), kmp.size());
  j->hashIn = hin.data();
  j->hashLen = hin.size();
  j->step = 2;
  runKex(j);
  if (!j->ok) { delete j; disconnect(3, PSTR("signing failed")); return; }
  if (!k.haveSid) { memcpy(k.sid, j->h, 32); k.haveSid = true; }
  Bytes sig;
  putStrP(sig, PSTR("ecdsa-sha2-nistp256"));
  Bytes rs;
  putMpint(rs, j->sig, 32);
  putMpint(rs, j->sig + 32, 32);
  putStr(sig, rs);
  Bytes b;
  b.push_back(MSG_KEX_ECDH_REPLY);
  putStr(b, ks);
  putStr(b, j->qs, 32);
  putStr(b, sig);
  sendPacket(b);
  // keys: IV c2s 'A', s2c 'B', key c2s 'C', s2c 'D', mac c2s 'E', s2c 'F'
  uint8_t ivc[32], ivs[32], kc[32], kss[32], mc[32], ms[32];
  deriveKey(kmp, j->h, 'A', ivc);
  deriveKey(kmp, j->h, 'B', ivs);
  deriveKey(kmp, j->h, 'C', kc);
  deriveKey(kmp, j->h, 'D', kss);
  deriveKey(kmp, j->h, 'E', mc);
  deriveKey(kmp, j->h, 'F', ms);
  delete j;
  aesSetKey(k.nin.aes, kc);
  memcpy(k.nin.ctr, ivc, 16);
  macSetKey(k.nin.mac, mc);
  aesSetKey(k.nout.aes, kss);
  memcpy(k.nout.ctr, ivs, 16);
  macSetKey(k.nout.mac, ms);
  Bytes nk;
  nk.push_back(MSG_NEWKEYS);
  sendPacket(nk);
  uint32_t seq = k.out.seq;
  k.out = k.nout;
  k.out.on = true;
  k.out.seq = k.strict ? 0 : seq;
  k.is.clear();
}

// ---------------------------------------------------------------- channel output
static void chSend(const String& data) { if (C->ch && !C->chClosed) C->outq += data; }
static void chSend(const uint8_t* p, size_t n) { if (C->ch && !C->chClosed) C->outq.concat((const char*)p, n); }

static void flushChannel() {
  Conn& k = *C;
  while (k.ch && k.outq.length() && k.peerWin) {
    size_t n = std::min((size_t)k.outq.length(), (size_t)std::min(k.peerWin, std::min(k.peerMax, (uint32_t)2048)));
    Bytes b;
    b.push_back(MSG_CHANNEL_DATA);
    putU32(b, k.peer);
    putStr(b, k.outq.c_str(), n);
    sendPacket(b);
    k.outq.remove(0, n);
    k.peerWin -= n;
  }
}

static void tryFinish() {
  Conn& k = *C;
  if (!k.ch || k.chClosed || !k.finishReq) return;
  flushChannel();
  if (k.outq.length()) return;  // wait for window; the tick calls again
  int status = k.exitCode;
  Bytes b;
  b.push_back(MSG_CHANNEL_REQUEST);
  putU32(b, k.peer);
  putStrP(b, PSTR("exit-status"));
  b.push_back(0);
  putU32(b, status);
  sendPacket(b);
  Bytes e;
  e.push_back(MSG_CHANNEL_EOF);
  putU32(e, k.peer);
  sendPacket(e);
  Bytes c;
  c.push_back(MSG_CHANNEL_CLOSE);
  putU32(c, k.peer);
  sendPacket(c);
  k.chClosed = true;
}
static void chFinish(int status) {
  if (C->finishReq) return;
  C->finishReq = true;
  C->exitCode = status;
  tryFinish();
}

static void consumed(size_t n) {  // give the client more window
  Conn& k = *C;
  k.myWin -= std::min((uint32_t)n, k.myWin);
  if (k.myWin < WIN / 2) {
    Bytes b;
    b.push_back(MSG_CHANNEL_WINDOW_ADJUST);
    putU32(b, k.peer);
    putU32(b, WIN - k.myWin);
    sendPacket(b);
    k.myWin = WIN;
  }
}

// ---------------------------------------------------------------- scp (legacy protocol: scp -O)
static bool userCanWrite(const String& p) { return permCanWrite(C->user, p); }
static String userPath(const String& p) { return fsResolve(homeOf(C->user), homeOf(C->user), p); }

static void scpPump() {
  Conn& k = *C;
  if (k.mode == M_SCP_SINK) {
    while (k.chIn.size()) {
      if (k.scpStage == 1) {  // receiving file bytes (+ trailing \0)
        size_t n = std::min((size_t)k.left, k.chIn.size());
        if (n) { if (k.f) k.f.write(k.chIn.data(), n); k.left -= n; k.chIn.erase(k.chIn.begin(), k.chIn.begin() + n); consumed(n); continue; }
        k.chIn.erase(k.chIn.begin());
        consumed(1);
        if (k.f) k.f.close();
        permCreated(k.user, k.scpFile);
        klog(String(F("sshd: scp upload ")) + k.scpFile);
        chSend(String('\0'));
        k.scpStage = 0;
        continue;
      }
      auto nl = std::find(k.chIn.begin(), k.chIn.end(), (uint8_t)'\n');
      if (nl == k.chIn.end()) { if (k.chIn.size() > 512) chFinish(1); return; }
      String line;
      line.concat((const char*)k.chIn.data(), nl - k.chIn.begin());
      size_t used = nl - k.chIn.begin() + 1;
      k.chIn.erase(k.chIn.begin(), nl + 1);
      consumed(used);
      char t = line[0];
      if (t == 'C' || t == 'D') {
        int s1 = line.indexOf(' '), s2 = line.indexOf(' ', s1 + 1);
        uint32_t size = strtoul(line.substring(s1 + 1, s2).c_str(), nullptr, 10);
        String name = line.substring(s2 + 1);
        String target = k.scpPath;
        if (k.scpDir || fsIsDir(target)) target = (target == "/" ? String() : target) + "/" + name;
        if (name.indexOf('/') >= 0 || name == ".." || !userCanWrite(target)) { chSend(String("\x01scp: permission denied\n")); continue; }
        if (t == 'D') {
          fsMkdirs(target);
          k.scpPath = target;
          k.scpDir = true;
          chSend(String('\0'));
          continue;
        }
        fsMkdirs(fsDirname(target));
        k.f = LittleFS.open(target, "w");
        if (!k.f) { chSend(String("\x01scp: cannot write ") + target + "\n"); continue; }
        k.left = size;
        k.scpStage = 1;
        k.scpFile = target;
        chSend(String('\0'));
      } else if (t == 'E') {
        k.scpPath = fsDirname(k.scpPath);
        chSend(String('\0'));
      } else if (t == 'T') {
        chSend(String('\0'));
      } else {
        chFinish(1);
        return;
      }
    }
  } else if (k.mode == M_SCP_SOURCE) {
    // stages: 0 wait for \0, 1 header sent, wait \0, 2 data sent, wait \0 -> done
    if (k.chIn.empty()) return;
    uint8_t ack = k.chIn[0];
    k.chIn.erase(k.chIn.begin());
    consumed(1);
    if (ack != 0) { chFinish(1); return; }
    if (k.scpStage == 0) {
      if (!LittleFS.exists(k.scpPath) || fsIsDir(k.scpPath)) {
        chSend(String("\x01scp: ") + k.scpPath + ": No such file\n");
        chFinish(1);
        return;
      }
      if (!permCanRead(k.user, k.scpPath)) {
        chSend(String("\x01scp: ") + k.scpPath + ": Permission denied\n");
        chFinish(1);
        return;
      }
      k.f = LittleFS.open(k.scpPath, "r");
      chSend(String("C0644 ") + (uint32_t)k.f.size() + " " + fsBasename(k.scpPath) + "\n");
      k.left = k.f.size();
      k.scpStage = 1;
    } else if (k.scpStage == 1) {
      k.scpStage = 2;  // the tick streams the file and appends \0
    } else if (k.scpStage == 3) {
      chFinish(0);
    }
  }
}

static void scpStream() {  // M_SCP_SOURCE: send file data as the window allows
  Conn& k = *C;
  if (k.mode != M_SCP_SOURCE || k.scpStage != 2) return;
  if (k.outq.length() > 2048) return;
  uint8_t buf[1024];
  if (k.left) {
    int n = k.f.read(buf, std::min((uint32_t)sizeof(buf), k.left));
    if (n <= 0) { k.left = 0; } else { chSend(buf, n); k.left -= n; }
  }
  if (!k.left) {
    k.f.close();
    chSend(String('\0'));
    k.scpStage = 3;
  }
}

// ---------------------------------------------------------------- sftp (version 3)
enum {
  FX_INIT = 1, FX_VERSION = 2, FX_OPEN = 3, FX_CLOSE = 4, FX_READ = 5, FX_WRITE = 6, FX_LSTAT = 7, FX_FSTAT = 8,
  FX_SETSTAT = 9, FX_FSETSTAT = 10, FX_OPENDIR = 11, FX_READDIR = 12, FX_REMOVE = 13, FX_MKDIR = 14, FX_RMDIR = 15,
  FX_REALPATH = 16, FX_STAT = 17, FX_RENAME = 18, FX_STATUS = 101, FX_HANDLE = 102, FX_DATA = 103, FX_NAME = 104,
  FX_ATTRS = 105, FX_EXTENDED = 200, FX_EXTENDED_REPLY = 201
};
enum { ST_OK = 0, ST_EOF = 1, ST_NO_SUCH_FILE = 2, ST_PERMISSION = 3, ST_FAILURE = 4, ST_UNSUPPORTED = 8 };

static void sftpSend(const Bytes& body) {
  Bytes b;
  putU32(b, body.size());
  putBytes(b, body.data(), body.size());
  chSend(b.data(), b.size());
}
static void sftpStatus(uint32_t id, uint32_t code, const char* msg) {
  Bytes b;
  b.push_back(FX_STATUS);
  putU32(b, id);
  putU32(b, code);
  putStrP(b, msg);
  putStrP(b, PSTR("en"));
  sftpSend(b);
}
static void putAttrs(Bytes& b, bool dir, uint32_t size, time_t mtime) {
  putU32(b, 0x1 | 0x4 | 0x8);  // size, permissions, acmodtime
  putU64(b, size);
  putU32(b, dir ? 040755 : 0100644);
  putU32(b, mtime);
  putU32(b, mtime);
}
static bool statPath(const String& p, bool& dir, uint32_t& size, time_t& mt) {
  if (p == "/") { dir = true; size = 0; mt = 0; return true; }
  if (!LittleFS.exists(p)) return false;
  dir = fsIsDir(p);
  size = 0;
  mt = 0;
  if (!dir) { File f = LittleFS.open(p, "r"); size = f.size(); mt = f.getLastWrite(); f.close(); }
  return true;
}
static String longName(const String& name, bool dir, uint32_t size) {
  char b[64];
  snprintf(b, sizeof(b), "%s 1 root root %8u Jan  1 00:00 ", dir ? "drwxr-xr-x" : "-rw-r--r--", (unsigned)size);
  return String(b) + name;
}
static String cleanPath(const String& in) {
  String p = in.length() ? in : String(".");
  return userPath(p);
}

static void sftpRequest(const uint8_t* p, size_t n) {
  Conn& k = *C;
  Reader r(p, n);
  uint8_t t = r.u8();
  if (t == FX_INIT) {
    Bytes b;
    b.push_back(FX_VERSION);
    putU32(b, 3);
    putStrP(b, PSTR("limits@openssh.com"));
    putStrP(b, PSTR("1"));
    sftpSend(b);
    return;
  }
  uint32_t id = r.u32();
  switch (t) {
    case FX_EXTENDED: {
      String what = r.string();
      if (what == "limits@openssh.com") {
        Bytes b;
        b.push_back(FX_EXTENDED_REPLY);
        putU32(b, id);
        putU64(b, 4096 + 64);  // max packet
        putU64(b, 2048);       // max read
        putU64(b, 2048);       // max write
        putU64(b, 4);          // open handles
        sftpSend(b);
      } else sftpStatus(id, ST_UNSUPPORTED, "unsupported");
      return;
    }
    case FX_REALPATH: {
      String path = cleanPath(r.string());
      Bytes b;
      b.push_back(FX_NAME);
      putU32(b, id);
      putU32(b, 1);
      putStr(b, path);
      putStr(b, path);
      putAttrs(b, true, 0, 0);
      sftpSend(b);
      return;
    }
    case FX_STAT: case FX_LSTAT: case FX_FSTAT: {
      String path;
      if (t == FX_FSTAT) {
        String hs = r.string();
        int hi = hs.toInt();
        if (hi < 0 || hi > 3 || !k.hUsed[hi]) { sftpStatus(id, ST_FAILURE, "bad handle"); return; }
        path = k.hPath[hi];
      } else path = cleanPath(r.string());
      bool dir;
      uint32_t size;
      time_t mt;
      if (!statPath(path, dir, size, mt)) { sftpStatus(id, ST_NO_SUCH_FILE, "No such file"); return; }
      Bytes b;
      b.push_back(FX_ATTRS);
      putU32(b, id);
      putAttrs(b, dir, size, mt);
      sftpSend(b);
      return;
    }
    case FX_OPEN: case FX_OPENDIR: {
      String path = cleanPath(r.string());
      uint32_t pflags = t == FX_OPEN ? r.u32() : 0;
      int hi = 0;
      while (hi < 4 && k.hUsed[hi]) hi++;
      if (hi == 4) { sftpStatus(id, ST_FAILURE, "too many open files"); return; }
      if (t == FX_OPENDIR) {
        if (!fsIsDir(path) && path != "/") { sftpStatus(id, ST_NO_SUCH_FILE, "No such directory"); return; }
        k.hDir[hi] = true;
        k.hPath[hi] = path;
        k.h[hi] = File();
      } else {
        bool wr = pflags & (0x02 | 0x08 | 0x10);  // WRITE, CREAT, TRUNC
        if (wr && !userCanWrite(path)) { sftpStatus(id, ST_PERMISSION, "Permission denied"); return; }
        if (!wr && (!LittleFS.exists(path) || fsIsDir(path))) { sftpStatus(id, ST_NO_SUCH_FILE, "No such file"); return; }
        if (!wr && !permCanRead(k.user, path)) { sftpStatus(id, ST_PERMISSION, "Permission denied"); return; }
        if (wr) fsMkdirs(fsDirname(path));
        if (wr && !LittleFS.exists(path)) { File t = LittleFS.open(path, "w"); t.close(); permCreated(k.user, path); }
        const char* mode = !wr ? "r" : (pflags & 0x10) ? "w" : (pflags & 0x04) ? "a" : (LittleFS.exists(path) ? "r+" : "w");
        k.h[hi] = LittleFS.open(path, mode);
        if (!k.h[hi]) { sftpStatus(id, ST_FAILURE, "cannot open"); return; }
        k.hDir[hi] = false;
        k.hPath[hi] = path;
        if (wr) klog(String(F("sshd: sftp write ")) + path);
      }
      k.hUsed[hi] = true;
      Bytes b;
      b.push_back(FX_HANDLE);
      putU32(b, id);
      putStr(b, String(hi));
      sftpSend(b);
      return;
    }
    case FX_CLOSE: {
      int hi = r.string().toInt();
      if (hi >= 0 && hi < 4 && k.hUsed[hi]) { if (k.h[hi]) k.h[hi].close(); k.hUsed[hi] = false; k.hDir[hi] = false; }
      sftpStatus(id, ST_OK, "");
      return;
    }
    case FX_READ: {
      int hi = r.string().toInt();
      uint64_t off = r.u64();
      uint32_t len = std::min(r.u32(), (uint32_t)2048);
      if (hi < 0 || hi > 3 || !k.hUsed[hi] || k.hDir[hi]) { sftpStatus(id, ST_FAILURE, "bad handle"); return; }
      File& f = k.h[hi];
      if (off >= f.size()) { sftpStatus(id, ST_EOF, "EOF"); return; }
      f.seek(off);
      Bytes b;
      b.push_back(FX_DATA);
      putU32(b, id);
      size_t at = b.size();
      putU32(b, 0);
      b.resize(at + 4 + len);
      int got = f.read(b.data() + at + 4, len);
      if (got < 0) got = 0;
      b.resize(at + 4 + got);
      b[at] = got >> 24; b[at + 1] = got >> 16; b[at + 2] = got >> 8; b[at + 3] = got;
      sftpSend(b);
      return;
    }
    case FX_WRITE: {
      int hi = r.string().toInt();
      uint64_t off = r.u64();
      const uint8_t* d;
      uint32_t dl;
      r.str(d, dl);
      if (r.bad || hi < 0 || hi > 3 || !k.hUsed[hi] || k.hDir[hi]) { sftpStatus(id, ST_FAILURE, "bad handle"); return; }
      File& f = k.h[hi];
      if (f.position() != off) f.seek(off);
      if (f.write(d, dl) != dl) { sftpStatus(id, ST_FAILURE, "write failed (disk full?)"); return; }
      sftpStatus(id, ST_OK, "");
      return;
    }
    case FX_READDIR: {
      int hi = r.string().toInt();
      if (hi < 0 || hi > 3 || !k.hUsed[hi] || !k.hDir[hi]) { sftpStatus(id, ST_FAILURE, "bad handle"); return; }
      if (k.hPath[hi].length() == 0) { sftpStatus(id, ST_EOF, "EOF"); return; }  // already listed
      Bytes b;
      b.push_back(FX_NAME);
      putU32(b, id);
      size_t cntAt = b.size();
      putU32(b, 0);
      uint32_t cnt = 0;
      LcDir d = fsOpenDir(k.hPath[hi]);
      while (d.next() && b.size() < 3500) {
        bool dir = d.isDirectory();
        uint32_t size = dir ? 0 : d.fileSize();
        putStr(b, d.fileName());
        putStr(b, longName(d.fileName(), dir, size));
        putAttrs(b, dir, size, d.fileTime());
        cnt++;
      }
      b[cntAt] = cnt >> 24; b[cntAt + 1] = cnt >> 16; b[cntAt + 2] = cnt >> 8; b[cntAt + 3] = cnt;
      k.hPath[hi] = String();  // one batch per directory (fits small folders; LittleFS dirs are small)
      if (!cnt) { sftpStatus(id, ST_EOF, "EOF"); return; }
      sftpSend(b);
      return;
    }
    case FX_REMOVE: case FX_RMDIR: {
      String path = cleanPath(r.string());
      if (!permCanDelete(k.user, path) || path == "/") { sftpStatus(id, ST_PERMISSION, "Permission denied"); return; }
      if (!LittleFS.exists(path)) { sftpStatus(id, ST_NO_SUCH_FILE, "No such file"); return; }
      bool ok = t == FX_RMDIR ? fsRemoveRecursive(path) : fsRemove(path);
      if (ok) permForget(path);
      sftpStatus(id, ok ? ST_OK : ST_FAILURE, ok ? "" : "failed");
      return;
    }
    case FX_MKDIR: {
      String path = cleanPath(r.string());
      if (!userCanWrite(path)) { sftpStatus(id, ST_PERMISSION, "Permission denied"); return; }
      bool ok = fsMkdirs(path);
      if (ok) permCreated(k.user, path);
      sftpStatus(id, ok ? ST_OK : ST_FAILURE, "");
      return;
    }
    case FX_RENAME: {
      String a = cleanPath(r.string()), b = cleanPath(r.string());
      if (!permCanDelete(k.user, a) || !userCanWrite(b)) { sftpStatus(id, ST_PERMISSION, "Permission denied"); return; }
      bool ok = LittleFS.rename(a, b);
      if (ok) permMove(a, b);
      sftpStatus(id, ok ? ST_OK : ST_FAILURE, "");
      return;
    }
    case FX_SETSTAT: case FX_FSETSTAT:
      sftpStatus(id, ST_OK, "");
      return;
  }
  sftpStatus(id, ST_UNSUPPORTED, "unsupported");
}

static void sftpPump() {
  Conn& k = *C;
  while (k.chIn.size() >= 4 && k.outq.length() < 6000) {
    uint32_t len = getU32(k.chIn.data());
    if (len > 4096 + 64) { chFinish(1); return; }
    if (k.chIn.size() < 4 + len) return;
    sftpRequest(k.chIn.data() + 4, len);
    k.chIn.erase(k.chIn.begin(), k.chIn.begin() + 4 + len);
    consumed(4 + len);
  }
}

// ---------------------------------------------------------------- channel requests
static void chReply(bool want, bool ok) {
  if (!want) return;
  Bytes b;
  b.push_back(ok ? MSG_CHANNEL_SUCCESS : MSG_CHANNEL_FAILURE);
  putU32(b, C->peer);
  sendPacket(b);
}

static void startExec(const String& cmd) {
  Conn& k = *C;
  // scp -t <dir/file> (upload to us) / scp -f <file> (download)
  if (cmd.startsWith(F("scp "))) {
    String rest = cmd.substring(4);
    bool sink = false, source = false;
    String path;
    int st = 0;
    while (st < (int)rest.length()) {
      int e = rest.indexOf(' ', st);
      if (e < 0) e = rest.length();
      String w = rest.substring(st, e);
      st = e + 1;
      if (w == "-t") sink = true;
      else if (w == "-f") source = true;
      else if (w == "--") continue;
      else if (w.startsWith("-")) continue;
      else if (w.length()) path = w;
    }
    if (path.startsWith("'") && path.endsWith("'")) path = path.substring(1, path.length() - 1);
    k.scpPath = userPath(path.length() ? path : String("."));
    k.scpStage = 0;
    if (sink) { k.mode = M_SCP_SINK; k.scpDir = fsIsDir(k.scpPath); chSend(String('\0')); return; }
    if (source) { k.mode = M_SCP_SOURCE; return; }
  }
  // any other command runs in the shell, synchronously
  ShellCtx ctx;
  ctx.user = k.user;
  ctx.cwd = homeOf(k.user);
  StringOut so;
  klog(String(F("sshd: ")) + k.user + F(" exec: ") + cmd);
  int rc = jobRunSync(cmd, ctx, so);
  String o = so.buf;
  o.replace("\n", "\r\n");
  chSend(o);
  chFinish(rc & 0xFF);
}

static void onChannelRequest(Reader& r) {
  Conn& k = *C;
  r.u32();
  String type = r.string();
  bool want = r.u8();
  if (type == "pty-req" || type == "env" || type == "window-change" || type == "x11-req" || type == "auth-agent-req@openssh.com") {
    chReply(want, type != "x11-req" && type != "auth-agent-req@openssh.com");
    return;
  }
  if (k.mode != M_NONE) { chReply(want, false); return; }
  if (type == "shell") {
    k.sess = shellAttachWeb(k.user, "ssh/");
    if (k.sess < 0) { chReply(want, false); chSend(String("too many sessions\r\n")); chFinish(1); return; }
    k.token = sessions[k.sess].pipe->token;
    k.mode = M_SHELL;
    chReply(want, true);
    return;
  }
  if (type == "exec") {
    String cmd = r.string();
    chReply(want, true);
    startExec(cmd);
    return;
  }
  if (type == "subsystem") {
    String sub = r.string();
    if (sub == "sftp") { k.mode = M_SFTP; chReply(want, true); return; }
  }
  chReply(want, false);
}

// ---------------------------------------------------------------- packet dispatch
static void onPacket(const uint8_t* p, size_t n) {
  Conn& k = *C;
  if (!n) return;
  uint8_t t = p[0];
  if (k.strict && !k.kexDone && t != MSG_KEXINIT && t != MSG_KEX_ECDH_INIT && t != MSG_NEWKEYS) {
    disconnect(3, PSTR("unexpected message during strict key exchange"));
    return;
  }
  Reader r(p + 1, n - 1);
  switch (t) {
    case MSG_DISCONNECT: closeConn(PSTR("client disconnected")); return;
    case MSG_IGNORE: case MSG_DEBUG: case MSG_UNIMPLEMENTED: return;
    case MSG_KEXINIT: onKexinit(p, n); return;
    case MSG_KEX_ECDH_INIT: onEcdhInit(p, n); return;
    case MSG_NEWKEYS: {
      uint32_t seq = k.in.seq;
      k.in = k.nin;
      k.in.on = true;
      k.in.seq = k.strict ? 0 : seq;
      k.kexDone = true;
      return;
    }
    case MSG_SERVICE_REQUEST: {
      String s = r.string();
      if (s != "ssh-userauth") { disconnect(7, PSTR("service not available")); return; }
      Bytes b;
      b.push_back(MSG_SERVICE_ACCEPT);
      putStr(b, s);
      sendPacket(b);
      return;
    }
    case MSG_USERAUTH_REQUEST: {
      String u = r.string(), svc = r.string(), method = r.string();
      if (k.authed) return;
      if (method == "password") {
        r.u8();
        String pw = r.string();
        if (authCheck(u, pw)) {
          k.user = u;
          k.authed = true;
          klog(String(F("sshd: login ")) + u + F(" from ") + k.c.remoteIP().toString());
          Bytes b;
          b.push_back(MSG_USERAUTH_SUCCESS);
          sendPacket(b);
          return;
        }
        klog(String(F("sshd: FAILED password for '")) + u + F("' from ") + k.c.remoteIP().toString());
        if (++k.fails >= 3) { disconnect(14, PSTR("too many authentication failures")); return; }
        delay(500);
      }
      Bytes b;
      b.push_back(MSG_USERAUTH_FAILURE);
      putStrP(b, PSTR("password"));
      b.push_back(0);
      sendPacket(b);
      return;
    }
    case MSG_GLOBAL_REQUEST: {
      r.string();
      if (r.u8()) { Bytes b; b.push_back(MSG_REQUEST_FAILURE); sendPacket(b); }
      return;
    }
  }
  if (!k.authed) { disconnect(2, PSTR("not authenticated")); return; }
  switch (t) {
    case MSG_CHANNEL_OPEN: {
      String type = r.string();
      uint32_t sender = r.u32(), win = r.u32(), maxp = r.u32();
      Bytes b;
      if (type != "session" || k.ch) {
        b.push_back(MSG_CHANNEL_OPEN_FAILURE);
        putU32(b, sender);
        putU32(b, type != "session" ? 3 : 4);
        putStr(b, type != "session" ? "only session channels" : "one channel per connection");
        putStrP(b, PSTR(""));
        sendPacket(b);
        return;
      }
      k.ch = true;
      k.peer = sender;
      k.peerWin = win;
      k.peerMax = maxp;
      k.myWin = WIN;
      b.push_back(MSG_CHANNEL_OPEN_CONFIRMATION);
      putU32(b, sender);
      putU32(b, 0);
      putU32(b, WIN);
      putU32(b, CH_MAXPKT);
      sendPacket(b);
      return;
    }
    case MSG_CHANNEL_REQUEST: onChannelRequest(r); return;
    case MSG_CHANNEL_WINDOW_ADJUST: r.u32(); k.peerWin += r.u32(); return;
    case MSG_CHANNEL_DATA: {
      r.u32();
      const uint8_t* d;
      uint32_t dl;
      if (!r.str(d, dl)) return;
      if (k.mode == M_SHELL) {
        WebPipe* wp = shellWebPipe(k.sess, k.token);
        if (wp) wp->in.concat((const char*)d, dl);
        consumed(dl);
      } else {
        k.chIn.insert(k.chIn.end(), d, d + dl);
      }
      return;
    }
    case MSG_CHANNEL_EOF:  // the client sent all its input
      if (k.mode == M_SHELL) { WebPipe* wp = shellWebPipe(k.sess, k.token); if (wp) wp->in += "exit\r"; }
      else k.finishAfter = true;
      return;
    case MSG_CHANNEL_CLOSE:
      if (!k.chClosed) {
        Bytes b;
        b.push_back(MSG_CHANNEL_CLOSE);
        putU32(b, k.peer);
        sendPacket(b);
        k.chClosed = true;
      }
      closeConn(PSTR("channel closed"));
      return;
    case MSG_CHANNEL_SUCCESS: case MSG_CHANNEL_FAILURE: case MSG_REQUEST_FAILURE: return;
  }
  Bytes b;
  b.push_back(MSG_UNIMPLEMENTED);
  putU32(b, k.in.seq - 1);
  sendPacket(b);
}

// reads complete packets out of rx
static void readPackets() {
  Conn& k = *C;
  while (C && k.phase == 1) {
    size_t blk = k.in.on ? 16 : 8;
    if (k.rx.size() < blk) return;
    if (k.in.on && !k.firstDone) { ctrXor(k.in, k.rx.data(), 16); k.firstDone = true; }
    uint32_t len = getU32(k.rx.data());
    size_t mac = k.in.on ? 32 : 0;
    if (len < 5 || len + 4 > MAX_PKT || (len + 4) % blk) { disconnect(2, PSTR("bad packet length")); return; }
    if (k.rx.size() < len + 4 + mac) return;
    if (k.in.on) {
      if (len + 4 > 16) ctrXor(k.in, k.rx.data() + 16, len + 4 - 16);
      uint8_t m[32];
      macOf(k.in, k.rx.data(), len + 4, m);
      uint8_t diff = 0;
      for (int i = 0; i < 32; i++) diff |= m[i] ^ k.rx[len + 4 + i];
      if (diff) { disconnect(5, PSTR("MAC error")); return; }
    }
    k.firstDone = false;
    k.in.seq++;
    uint8_t pad = k.rx[4];
    if (pad + 1u > len) { disconnect(2, PSTR("bad padding")); return; }
    Bytes payload(k.rx.begin() + 5, k.rx.begin() + 4 + len - pad);
    k.rx.erase(k.rx.begin(), k.rx.begin() + len + 4 + mac);
    onPacket(payload.data(), payload.size());
  }
}

static void closeConn(PGM_P why) {
  if (!C) return;
  klog(String(F("sshd: connection closed (")) + FPSTR(why) + ")");
  if (C->sess >= 0 && shellWebPipe(C->sess, C->token)) shellKillSession(C->sess);
  for (int i = 0; i < 4; i++) if (C->h[i]) C->h[i].close();
  if (C->f) C->f.close();
  C->c.stop();
#ifndef HOST_MOCK
  if (C->thunk) stack_thunk_del_ref();
#endif
  delete C;
  C = nullptr;
}

// A connection needs about 16 KB in total, and the key exchange needs one
// contiguous 6.2 KB block for the BearSSL stack unless TLS already holds it.
static bool sshMemoryOk() {
  if (ESP.getFreeHeap() < 16000) return false;
#ifndef HOST_MOCK
  if (stack_thunk_get_refcnt() == 0 && ESP.getMaxFreeBlockSize() < 6200 + 256) return false;
#endif
  return true;
}

void sshStart() {
  server.begin();
  server.setNoDelay(true);
  if (loadHostKey()) klog(String(F("sshd: host key ecdsa-sha2-nistp256 ")) + sshHostFingerprint());
}
void sshStop() {
  closeConn(PSTR("sshd stopped"));
  server.stop();
}
void sshTick() {
  if (server.hasClient()) {
    WiFiClient c = server.accept();
    if (C) { c.print(F("SSH-2.0-liftcate busy: one ssh connection at a time\r\n")); c.stop(); }
    else if (!sshMemoryOk()) {
      c.print(F("SSH-2.0-liftcate not enough free memory, try again later\r\n"));
      c.stop();
      klog(String(F("sshd: not enough memory for a connection (free ")) + ESP.getFreeHeap() +
           F(", largest block ") + ESP.getMaxFreeBlockSize() + ")");
    } else {
      C = new Conn();
#ifndef HOST_MOCK
      // Take the BearSSL stack now, while the heap still has a big enough
      // block. Allocating it later, in the middle of the key exchange, can
      // fail on a fragmented heap and abort() the whole system.
      stack_thunk_add_ref();
      C->thunk = true;
#endif
      C->rx.reserve(2560);  // one block up front instead of many small regrowths
      C->c = c;
      C->c.setNoDelay(true);
      C->last = millis();
      C->c.print(String(SERVER_VERSION) + "\r\n");
      klog(String(F("sshd: connection from ")) + c.remoteIP().toString());
    }
  }
  if (!C) return;
  Conn& k = *C;
  if (!k.c.connected()) { closeConn(PSTR("client gone")); return; }
  int budget = 2048;
  while (k.c.available() && budget-- > 0 && k.rx.size() < MAX_PKT + 64) k.rx.push_back(k.c.read());
  if (k.rx.size()) k.last = millis();
  if (k.phase == 0) {
    auto nl = std::find(k.rx.begin(), k.rx.end(), (uint8_t)'\n');
    if (nl == k.rx.end()) { if (k.rx.size() > 255) closeConn(PSTR("bad version line")); return; }
    String line;
    line.concat((const char*)k.rx.data(), nl - k.rx.begin());
    k.rx.erase(k.rx.begin(), nl + 1);
    line.trim();
    if (!line.startsWith(F("SSH-2.0-"))) return;  // other banner lines are allowed before it
    k.vc = line;
    k.phase = 1;
    sendKexinit();
  }
  readPackets();
  if (!C) return;
  if (!k.authed && millis() - k.last > 60000) { closeConn(PSTR("login timeout")); return; }
  if (k.ch && !k.chClosed) {
    if (k.mode == M_SHELL) {
      WebPipe* wp = shellWebPipe(k.sess, k.token);
      if (wp) {
        if (wp->out.length()) { chSend(wp->out); wp->out = String(); }
      } else chFinish(0);  // the shell exited
    } else if (k.mode == M_SCP_SINK || k.mode == M_SCP_SOURCE) {
      scpPump();
      if (C) scpStream();
    } else if (k.mode == M_SFTP) {
      sftpPump();
    }
    if (C) flushChannel();
    if (C && !k.chClosed && k.mode == M_SHELL && !shellWebPipe(k.sess, k.token)) chFinish(0);
    if (C && !k.chClosed && k.finishAfter && k.chIn.empty()) chFinish(0);
    if (C) tryFinish();
  }
}
#endif
