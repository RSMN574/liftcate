/* js_glue_host.h : between js_glue.c and lc_engine.cpp */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int lcjs_run(void* host, const char* code, size_t len, const char* name, void* mem, size_t size, int argc, const char** argv, int show);
void lcjs_out(void* host, const void* s, size_t n);
int lcjs_stop(void* host);
void lcjs_sleep(void* host, int ms);
/* rc < 0: failed, the answer is the reason. The answer is from malloc() */
char* lcjs_ask(void* host, int kind, const char* a, size_t na, const char* b, size_t nb, size_t* nr, int* rc);
int lcjs_gpio(int op, const char* pin, const char* mode, int v);   /* 0 read, 1 write, 2 mode, 3 adc; -1000: bad pin */
int64_t lcjs_millis(void);
uint32_t lcjs_seed(void);
#ifdef __cplusplus
}
#endif
