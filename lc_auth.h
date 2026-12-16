// lc_auth.h : users and passwords (/etc/passwd, salted SHA1)
#pragma once
#include <Arduino.h>

String authDefaultPasswd();                       // "root:<hash>\n"
bool authCheck(const String& user, const String& password);
bool authUserExists(const String& user);
bool authSetPassword(const String& user, const String& password);  // add or update
bool authDeleteUser(const String& user);
String authHomeOf(const String& user);
