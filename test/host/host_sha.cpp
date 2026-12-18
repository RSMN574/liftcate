// test-only SHA-1 for the host emulator (bearssl layout: vtable, buf[64], count, val[5])
#include <stddef.h>
#include <stdint.h>
#include <string.h>
struct S1 { const void* vt; unsigned char buf[64]; uint64_t count; uint32_t val[5]; };
static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static void blk(uint32_t* h, const unsigned char* p) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
  for (int i = 16; i < 80; i++) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
    else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
    else { f = b ^ c ^ d; k = 0xCA62C1D6; }
    uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d; d = c; c = rol(b, 30); b = a; a = t;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
extern "C" void br_sha1_init(void* v) {
  S1* s = (S1*)v; s->count = 0;
  uint32_t iv[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  memcpy(s->val, iv, sizeof iv);
}
extern "C" void br_sha1_update(void* v, const void* d, size_t n) {
  S1* s = (S1*)v; const unsigned char* p = (const unsigned char*)d;
  while (n--) { s->buf[s->count & 63] = *p++; s->count++; if ((s->count & 63) == 0) blk(s->val, s->buf); }
}
extern "C" void br_sha1_out(const void* v, void* out) {
  S1 s = *(const S1*)v; uint64_t bits = s.count * 8; unsigned char pad = 0x80, z = 0;
  br_sha1_update(&s, &pad, 1);
  while ((s.count & 63) != 56) br_sha1_update(&s, &z, 1);
  unsigned char L[8]; for (int i = 0; i < 8; i++) L[i] = bits >> (56 - 8 * i);
  br_sha1_update(&s, L, 8);
  unsigned char* o = (unsigned char*)out;
  for (int i = 0; i < 5; i++) { o[4*i] = s.val[i] >> 24; o[4*i+1] = s.val[i] >> 16; o[4*i+2] = s.val[i] >> 8; o[4*i+3] = s.val[i]; }
}
