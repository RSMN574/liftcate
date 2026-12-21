// lc_nano.h : full-screen editor (`nano FILE`), driven key by key from the terminal session
#pragma once
#include "lc_shell.h"

bool nanoBegin(LcSession& s, const String& path, String& err);  // switches the session to NANO
void nanoKey(LcSession& s, uint8_t c);                           // one byte from the terminal
void nanoRender(LcSession& s);                                   // redraw what changed
void nanoFree(LcSession& s);                                     // session closed
