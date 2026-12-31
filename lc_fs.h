// lc_fs.h : root filesystem (LittleFS) and path helpers
#pragma once
#include <Arduino.h>
#include <LittleFS.h>

bool fsInit();                       // mount, format + populate on first boot
void fsPopulateDefaults(bool force); // create /etc, /home, /tmp ...
String fsResolve(const String& cwd, const String& home, const String& path);
bool fsIsDir(const String& path);
bool fsRemoveRecursive(const String& path);
bool fsRemove(const String& path);   // remove file/empty dir, keep parent dirs
bool fsMkdirs(const String& path);   // mkdir -p
String fsDirname(const String& path);
String fsReadFile(const String& path);
bool fsWriteFile(const String& path, const String& data, bool append = false);
const __FlashStringHelper* fsRomLib(const String& path);  // /lib module kept in the firmware (small filesystem), or nullptr
String fsBasename(const String& path);
String fsJoin(const String& dir, const String& name);
