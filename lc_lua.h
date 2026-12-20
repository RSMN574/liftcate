// lc_lua.h : Lua programs translated to Python source for the lpy VM (lc_lua.cpp)
#pragma once
#include <Arduino.h>
#include <vector>
#include "lc_config.h"

// lineMap[python line] = Lua line, for error messages
bool luaToPy(const String& src, String& py, std::vector<uint16_t>& lineMap, String& err);
