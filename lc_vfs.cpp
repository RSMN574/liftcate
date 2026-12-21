// lc_vfs.cpp : the file tree under every LittleFS.x() call: LittleFS, /sd and /secret
#include "lc_config.h"
#include "lc_vfs.h"
#include <memory>
#include <vector>
#if defined(ARDUINO_ARCH_ESP32)
#include <FSImpl.h>
#endif
#undef LittleFS   // this file talks to the real LittleFS
#include "lc_crypto.h"
#if LC_WITH_SD && !defined(HOST_MOCK)
#if defined(ARDUINO_ARCH_ESP32)
#include <SD.h>
#define LC_SDFS SD
#else
#include <SDFS.h>
#define LC_SDFS SDFS
#endif
#endif

LcVfs lcVfs;

// ---------------------------------------------------------------- which file system
static bool sdUp = false;
static int sdPin = -1;

// "/sd/x" -> the card and "/x"; anything else -> LittleFS and the same path
static fs::FS* route(const char* p, String& rest) {
#if LC_WITH_SD && !defined(HOST_MOCK)
  if (sdUp && strncmp(p, "/sd", 3) == 0 && (p[3] == 0 || p[3] == '/')) {
    rest = p[3] ? String(p + 3) : String("/");
    return &LC_SDFS;
  }
#endif
  rest = p;
  return &LittleFS;
}

// ---------------------------------------------------------------- /secret
#if LC_WITH_SECRET
static SecretState sstate = SECRET_NONE;
static uint8_t skey[32];

bool secretPath(const char* p) { return strncmp(p, "/secret/", 8) == 0 && p[8]; }

// ChaCha20 (RFC 8439): 64-byte blocks, so any offset in a file can be read or written
#define ROTL(a, b) (((a) << (b)) | ((a) >> (32 - (b))))
#define QR(a, b, c, d) a += b; d ^= a; d = ROTL(d, 16); c += d; b ^= c; b = ROTL(b, 12); \
                       a += b; d ^= a; d = ROTL(d, 8); c += d; b ^= c; b = ROTL(b, 7);
static void chachaBlock(const uint8_t* key, const uint8_t* nonce, uint32_t ctr, uint8_t* out) {
  uint32_t s[16], x[16];
  s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
  for (int i = 0; i < 8; i++) s[4 + i] = key[i * 4] | key[i * 4 + 1] << 8 | key[i * 4 + 2] << 16 | (uint32_t)key[i * 4 + 3] << 24;
  s[12] = ctr;
  for (int i = 0; i < 3; i++) s[13 + i] = nonce[i * 4] | nonce[i * 4 + 1] << 8 | nonce[i * 4 + 2] << 16 | (uint32_t)nonce[i * 4 + 3] << 24;
  memcpy(x, s, sizeof x);
  for (int i = 0; i < 10; i++) {
    QR(x[0], x[4], x[8], x[12]) QR(x[1], x[5], x[9], x[13]) QR(x[2], x[6], x[10], x[14]) QR(x[3], x[7], x[11], x[15])
    QR(x[0], x[5], x[10], x[15]) QR(x[1], x[6], x[11], x[12]) QR(x[2], x[7], x[8], x[13]) QR(x[3], x[4], x[9], x[14])
  }
  for (int i = 0; i < 16; i++) {
    uint32_t v = x[i] + s[i];
    out[i * 4] = v; out[i * 4 + 1] = v >> 8; out[i * 4 + 2] = v >> 16; out[i * 4 + 3] = v >> 24;
  }
}
static void chachaXor(const uint8_t* key, const uint8_t* nonce, uint32_t off, uint8_t* buf, size_t n) {
  uint8_t ks[64];
  uint32_t blk = 0xffffffff;
  for (size_t i = 0; i < n; i++, off++) {
    if (off / 64 != blk) { blk = off / 64; chachaBlock(key, nonce, blk, ks); }
    buf[i] ^= ks[off % 64];
  }
}

#define SEC_HDR 16   // "LCS1" + 12-byte nonce

// A File whose bytes are encrypted on the way to flash. Positions and sizes leave out the header.
class CryptFile : public fs::FileImpl {
 public:
  CryptFile(File f, const uint8_t* nonce, bool append) : f_(f), append_(append) { memcpy(nonce_, nonce, 12); }
  size_t write(const uint8_t* buf, size_t n) override {
    uint32_t off = append_ ? size() : pos();   // "a": every write lands at the end
    uint8_t tmp[64];
    size_t done = 0;
    while (done < n) {
      size_t k = n - done > sizeof tmp ? sizeof tmp : n - done;
      memcpy(tmp, buf + done, k);
      chachaXor(skey, nonce_, off + done, tmp, k);
      size_t w = f_.write(tmp, k);
      done += w;
      if (w < k) break;
    }
    return done;
  }
#if defined(ARDUINO_ARCH_ESP32)
  size_t read(uint8_t* buf, size_t n) override {
#else
  int read(uint8_t* buf, size_t n) override {
#endif
    uint32_t off = pos();
    int k = f_.read(buf, n);
    if (k > 0) chachaXor(skey, nonce_, off, buf, k);
    return k;
  }
  void flush() override { f_.flush(); }
  bool seek(uint32_t p, SeekMode m) override {
    if (m == SeekSet) return f_.seek(p + SEC_HDR, SeekSet);
    if (m == SeekCur) return f_.seek(p, SeekCur);
    return f_.seek(p, SeekEnd);
  }
  size_t position() const override { return pos(); }
  size_t size() const override { size_t s = ((File&)f_).size(); return s > SEC_HDR ? s - SEC_HDR : 0; }
  void close() override { f_.close(); }
  time_t getLastWrite() override { return f_.getLastWrite(); }
  const char* name() const override { return ((File&)f_).name(); }
#if defined(ARDUINO_ARCH_ESP32)
  bool setBufferSize(size_t s) override { return f_.setBufferSize(s); }
  const char* path() const override { return ((File&)f_).path(); }
  boolean isDirectory(void) override { return false; }
  fs::FileImplPtr openNextFile(const char*) override { return fs::FileImplPtr(); }
  boolean seekDir(long) override { return false; }
  String getNextFileName(void) override { return String(); }
  String getNextFileName(bool*) override { return String(); }
  void rewindDirectory(void) override {}
  operator bool() override { return (bool)f_; }
#else
  bool truncate(uint32_t s) override { return f_.truncate(s + SEC_HDR); }
  const char* fullName() const override { return ((File&)f_).fullName(); }
  bool isFile() const override { return true; }
  bool isDirectory() const override { return false; }
  time_t getCreationTime() override { return f_.getCreationTime(); }
#endif
 private:
  uint32_t pos() const { size_t p = ((File&)f_).position(); return p > SEC_HDR ? p - SEC_HDR : 0; }
  File f_;
  bool append_;
  uint8_t nonce_[12];
};

static File secretOpen(const char* p, const char* mode) {
  if (sstate != SECRET_OPEN) return File();
  bool rd = mode[0] == 'r', ap = mode[0] == 'a', plus = mode[1] == '+';
  uint8_t hdr[SEC_HDR];
  bool have = false;
  if (LittleFS.exists(p) && mode[0] != 'w') {
    File h = LittleFS.open(p, "r");
    if (!h) return File();
    if (h.isDirectory()) return h;  // a folder: nothing to decrypt
    have = h.read(hdr, SEC_HDR) == SEC_HDR && memcmp(hdr, "LCS1", 4) == 0;
    size_t sz = h.size();
    if (!have && sz) { h.close(); return File(); }   // not one of ours (or damaged): refuse rather than show junk
    if (!have && rd && !plus) { h.seek(0, SeekSet); return h; }   // an empty file
    h.close();
  }
  if (rd && !have && !plus) return File();
  if (!have) {
    memcpy(hdr, "LCS1", 4);
    for (int i = 4; i < SEC_HDR; i += 4) { uint32_t r = RANDOM_REG32; memcpy(hdr + i, &r, 4); }
  }
  // a new or empty file in "a" mode needs its header first
  File f = LittleFS.open(p, (!have && ap) ? (plus ? "w+" : "w") : mode);
  if (!f) return File();
  if (!have) f.write(hdr, SEC_HDR);
  else if (rd || plus) f.seek(SEC_HDR, SeekSet);
  std::shared_ptr<fs::FileImpl> impl(new CryptFile(f, hdr + 4, ap));
#if defined(ARDUINO_ARCH_ESP32)
  return File(impl);
#else
  return File(impl, nullptr);
#endif
}

// key = SHA-256 repeated 2000 times over salt, the chip's id and the passphrase
static void deriveKey(const String& salt, const String& pass, uint8_t* out) {
  br_sha256_context c;
  String id = String(ESP.getChipId(), HEX) + ':' + String(ESP.getFlashChipId(), HEX);
  br_sha256_init(&c);
  br_sha256_update(&c, salt.c_str(), salt.length());
  br_sha256_update(&c, id.c_str(), id.length());
  br_sha256_update(&c, pass.c_str(), pass.length());
  br_sha256_out(&c, out);
  for (int i = 0; i < 2000; i++) {
    br_sha256_init(&c);
    br_sha256_update(&c, out, 32);
    br_sha256_update(&c, pass.c_str(), pass.length());
    br_sha256_out(&c, out);
    if ((i & 255) == 0) yield();
  }
}
static String hexOf(const uint8_t* b, int n) {
  String s;
  char t[3];
  for (int i = 0; i < n; i++) { snprintf(t, sizeof t, "%02x", b[i]); s += t; }
  return s;
}
static String checkOf(const uint8_t* key) {
  uint8_t h[32];
  br_sha256_context c;
  br_sha256_init(&c);
  br_sha256_update(&c, key, 32);
  br_sha256_update(&c, "liftcate-secret", 15);
  br_sha256_out(&c, h);
  return hexOf(h, 8);
}
static String confGet(const String& c, const char* k) {
  String key = String(k) + '=';
  int a = c.startsWith(key) ? 0 : c.indexOf("\n" + key);
  if (a < 0) return String();
  if (a > 0) a++;
  a += key.length();
  int e = c.indexOf('\n', a);
  return c.substring(a, e < 0 ? c.length() : e);
}
static String readConf() {
  File f = LittleFS.open("/etc/secret.conf", "r");
  String s = f ? f.readString() : String();
  f.close();
  return s;
}

SecretState secretState() { return sstate; }
bool secretNeedsPass() { return confGet(readConf(), "pass") == "1"; }

bool secretUnlock(const String& pass, String& err) {
  String c = readConf();
  if (!c.length()) { err = F("no /secret yet: secret init"); return false; }
  uint8_t k[32];
  deriveKey(confGet(c, "salt"), pass, k);
  if (checkOf(k) != confGet(c, "check")) { err = F("wrong passphrase"); return false; }
  memcpy(skey, k, 32);
  sstate = SECRET_OPEN;
  return true;
}
void secretLock() {
  if (sstate == SECRET_OPEN) { memset(skey, 0, 32); sstate = SECRET_LOCKED; }
}
void secretBoot() {
  String c = readConf();
  if (!c.length()) { sstate = SECRET_NONE; return; }
  sstate = SECRET_LOCKED;
  String err;
  if (confGet(c, "pass") != "1") secretUnlock(String(), err);
}

// read every file in /secret with the current key, then write it back with the new one
static bool rekey(const uint8_t* newKey, String& err) {
  LcDir d = fsOpenDir("/secret");
  std::vector<String> names;
  while (d.next()) if (d.isFile()) names.push_back(String("/secret/") + d.fileName());
  for (auto& n : names) {
    String data;
    {
      File f = secretOpen(n.c_str(), "r");
      if (!f) { err = "cannot read " + n; return false; }
      if (f.size() > 32768) { err = n + " is too large"; return false; }
      data = f.readString();
      f.close();
    }
    uint8_t old[32];
    memcpy(old, skey, 32);
    memcpy(skey, newKey, 32);
    File f = secretOpen(n.c_str(), "w");
    bool ok = f && f.write((const uint8_t*)data.c_str(), data.length()) == data.length();
    f.close();
    if (!ok) { memcpy(skey, old, 32); err = "cannot write " + n; return false; }
    memcpy(skey, old, 32);
  }
  return true;
}

static bool writeKey(const String& pass, String& err, bool keepFiles) {
  String salt;
  for (int i = 0; i < 4; i++) salt += String(RANDOM_REG32, HEX);
  uint8_t k[32];
  deriveKey(salt, pass, k);
  if (keepFiles && !rekey(k, err)) return false;
  File f = LittleFS.open("/etc/secret.conf", "w");
  if (!f) { err = F("cannot write /etc/secret.conf"); return false; }
  f.print(String(F("# /secret key check (the key itself is never stored)\nsalt=")) + salt + F("\ncheck=") + checkOf(k) +
          F("\npass=") + (pass.length() ? "1" : "0") + "\n");
  f.close();
  memcpy(skey, k, 32);
  sstate = SECRET_OPEN;
  return true;
}

bool secretInit(const String& pass, String& err) {
  if (sstate == SECRET_LOCKED) { err = F("/secret is locked: unlock it first, or use secret passwd"); return false; }
  if (!LittleFS.exists("/secret")) LittleFS.mkdir("/secret");
  return writeKey(pass, err, sstate == SECRET_OPEN);
}
bool secretPasswd(const String& oldPass, const String& newPass, String& err) {
  if (!secretUnlock(oldPass, err)) return false;
  return writeKey(newPass, err, true);
}
#else
bool secretPath(const char*) { return false; }
SecretState secretState() { return SECRET_NONE; }
#endif

// ---------------------------------------------------------------- LcVfs
bool LcVfs::begin() { return LittleFS.begin(); }
bool LcVfs::format() { return LittleFS.format(); }

File LcVfs::open(const char* p, const char* mode) {
#if LC_WITH_SECRET
  if (secretPath(p)) return secretOpen(p, mode);
#endif
  String r;
  fs::FS* f = route(p, r);
  return f->open(r.c_str(), mode);
}
bool LcVfs::exists(const char* p) { String r; fs::FS* f = route(p, r); return f->exists(r.c_str()); }
bool LcVfs::remove(const char* p) { String r; fs::FS* f = route(p, r); return f->remove(r.c_str()); }
bool LcVfs::mkdir(const char* p) { String r; fs::FS* f = route(p, r); return f->mkdir(r.c_str()); }
bool LcVfs::rmdir(const char* p) { String r; fs::FS* f = route(p, r); return f->rmdir(r.c_str()); }

bool LcVfs::rename(const char* a, const char* b) {
  String ra, rb;
  fs::FS* fa = route(a, ra);
  fs::FS* fb = route(b, rb);
  if (fa == fb && secretPath(a) == secretPath(b)) return fa->rename(ra.c_str(), rb.c_str());
  // across file systems, or in or out of /secret: copy through open() (which encrypts or
  // decrypts), then remove the original. Files only.
  File in = open(a, "r");
  if (!in || in.isDirectory()) return false;
  File out = open(b, "w");
  if (!out) return false;
  uint8_t buf[256];
  int n;
  bool ok = true;
  while ((n = in.read(buf, sizeof buf)) > 0) if (out.write(buf, n) != (size_t)n) { ok = false; break; }
  in.close();
  out.close();
  if (!ok) { remove(b); return false; }
  return remove(a);
}

#if defined(ARDUINO_ARCH_ESP32)
size_t LcVfs::totalBytes() { return LittleFS.totalBytes(); }
size_t LcVfs::usedBytes() { return LittleFS.usedBytes(); }
#else
Dir LcVfs::openDir(const char* p) { String r; fs::FS* f = route(p, r); return f->openDir(r.c_str()); }
bool LcVfs::info(FSInfo& i) { return LittleFS.info(i); }
#endif

// ---------------------------------------------------------------- SD card
#if LC_WITH_SD && !defined(HOST_MOCK)
bool sdMount(int cs, String& err) {
  if (sdUp) { err = F("already mounted"); return false; }
#if defined(ARDUINO_ARCH_ESP32)
  bool ok = SD.begin(cs);
#else
  SDFS.setConfig(SDFSConfig(cs, SD_SCK_MHZ(10)));
  bool ok = SDFS.begin();
#endif
  if (!ok) { err = F("no card found (check wiring, CS pin and FAT32 format)"); return false; }
  if (!LittleFS.exists("/sd")) LittleFS.mkdir("/sd");   // so `ls /` shows the mount point
  sdUp = true;
  sdPin = cs;
  return true;
}
void sdUnmount() {
  if (!sdUp) return;
  LC_SDFS.end();
  sdUp = false;
}
bool sdInfo(uint64_t& total, uint64_t& used) {
  if (!sdUp) return false;
#if defined(ARDUINO_ARCH_ESP32)
  total = SD.totalBytes(); used = SD.usedBytes();
#elif defined(LC_RP2040)
  fs::FSInfo i;   // 64-bit sizes on this core
  if (!SDFS.info(i)) return false;
#else
  fs::FSInfo64 i;
  if (!SDFS.info64(i)) return false;
  total = i.totalBytes; used = i.usedBytes;
#endif
  return true;
}
#else
bool sdMount(int, String& err) { err = F("SD card support is not in this build"); return false; }
void sdUnmount() {}
bool sdInfo(uint64_t&, uint64_t&) { return false; }
#endif
bool sdMounted() { return sdUp; }
int sdCs() { return sdPin; }
