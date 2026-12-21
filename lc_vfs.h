// lc_vfs.h : one file tree over LittleFS, an SD card mounted at /sd, and the encrypted /secret
// folder. Every `LittleFS.x(...)` in liftcate goes through here (lc_port.h defines LittleFS as
// lcVfs), so commands, Python, FTP, SSH and the web server see /sd and /secret like any folder.
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <LittleFS.h>

class LcVfs {
 public:
  bool begin();
  bool format();
  File open(const char* path, const char* mode = "r");
  File open(const String& path, const char* mode = "r") { return open(path.c_str(), mode); }
  bool exists(const char* path);
  bool exists(const String& path) { return exists(path.c_str()); }
  bool remove(const char* path);
  bool remove(const String& path) { return remove(path.c_str()); }
  bool rename(const char* from, const char* to);
  bool rename(const String& from, const String& to) { return rename(from.c_str(), to.c_str()); }
  bool mkdir(const char* path);
  bool mkdir(const String& path) { return mkdir(path.c_str()); }
  bool rmdir(const char* path);
  bool rmdir(const String& path) { return rmdir(path.c_str()); }
#if defined(ARDUINO_ARCH_ESP32)
  size_t totalBytes();
  size_t usedBytes();
#else
  Dir openDir(const char* path);
  Dir openDir(const String& path) { return openDir(path.c_str()); }
  bool info(FSInfo& i);
#endif
};
extern LcVfs lcVfs;

// SD card (LC_WITH_SD): mount at /sd with the card's chip-select pin on the SPI bus
bool sdMount(int cs, String& err);
void sdUnmount();
bool sdMounted();
bool sdInfo(uint64_t& total, uint64_t& used);
int sdCs();

// /secret (LC_WITH_SECRET): files there are encrypted on flash (ChaCha20, a key derived from a
// passphrase and the chip). They can be read only while the folder is unlocked.
enum SecretState { SECRET_NONE, SECRET_LOCKED, SECRET_OPEN };
SecretState secretState();
bool secretInit(const String& pass, String& err);    // new key; files already in /secret are re-encrypted
bool secretUnlock(const String& pass, String& err);
void secretLock();
bool secretPasswd(const String& oldPass, const String& newPass, String& err);
bool secretNeedsPass();
void secretBoot();                                   // unlocks at boot when no passphrase is set
bool secretPath(const char* path);                   // under /secret/
