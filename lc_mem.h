// lc_mem.h : raw memory / register access for devmem, memdump and Python machine.mem32
#pragma once
#include <Arduino.h>
#include "lc_config.h"   // which chip: the allowed address ranges differ

// checks that an address can be read (write=false) or written at this width (8, 16 or 32)
// without a CPU exception; on failure returns a reason (flash string)
const __FlashStringHelper* memCheck(uint32_t addr, int width, bool write);
uint32_t memRead(uint32_t addr, int width);
void memWrite(uint32_t addr, int width, uint32_t value);
