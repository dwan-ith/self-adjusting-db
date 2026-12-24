/* sha256.h — SHA-256 (FIPS 180-4), with x86 SHA extensions when compiled in. */
#ifndef SHA256_H
#define SHA256_H
#include <stddef.h>
#include <stdint.h>
typedef struct { uint32_t h[8]; uint8_t buf[64]; size_t n; uint64_t len; } sha256_ctx;
void sha256_init(sha256_ctx *c);
void sha256_add(sha256_ctx *c, const void *p, size_t n);
void sha256_end(sha256_ctx *c, uint8_t out[32]);
#endif
