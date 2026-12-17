// lc_perm.h : file permissions (mode, owner, group) and groups
#pragma once
#include <Arduino.h>

struct PermInfo {
  uint16_t mode = 0644;   // includes 01000 (sticky) for /tmp
  String owner, group;
  bool dir = false;
};
PermInfo permGet(const String& path);
bool permAllowed(const String& user, const String& path, char op);  // 'r' 'w' 'x' on the path itself
bool permCanRead(const String& user, const String& path);
bool permCanWrite(const String& user, const String& path);   // change an existing file, or create a new one
bool permCanDelete(const String& user, const String& path);  // remove / rename away
void permCreated(const String& user, const String& path);    // a user made a new file or directory
void permForget(const String& path);                         // path (and everything under it) is gone
void permMove(const String& from, const String& to);
bool permSet(const String& path, int mode, const String& owner, const String& group);  // -1 / "" keep
String permModeString(const PermInfo& p);                    // drwxr-xr-x
// groups (/etc/group: name:x:gid:member,member)
String userGroup(const String& user);                        // primary group: root or users
bool userInGroup(const String& user, const String& group);
String userGroups(const String& user);                       // space separated
bool groupExists(const String& group);
bool groupAdd(const String& group);
bool groupDel(const String& group);
bool groupAddMember(const String& group, const String& user, bool add);
String groupsDefaultFile();
