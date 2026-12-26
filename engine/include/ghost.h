/*
 * ghost.h - baseline split controller: one record/page boundary moved by ghost-cache
 * hits (ARC, FAST 2003; AC-Key, USENIX ATC 2020), sized in bytes because the two
 * entry kinds differ in size. Our own implementation, not the AC-Key code.
 */
#ifndef GHOST_H
#define GHOST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct ghost ghost;
ghost  *ghost_create(size_t cacheable, size_t bytes_per_rec, bool ackey_rule);
void    ghost_destroy(ghost *g);
void    ghost_drop_rec(ghost *g, uint64_t key);      /* evicted, or refused admission */
void    ghost_drop_page(ghost *g, uint32_t leaf);
/* A real miss: live_* are the bytes each tier holds now. Moves the boundary. */
void    ghost_miss(ghost *g, uint64_t key, uint32_t leaf, size_t live_rec, size_t live_page);
double  ghost_share(const ghost *g);                 /* record tier's share, 0..0.95 */
size_t  ghost_cacheable(const ghost *g);
size_t  ghost_dram_bytes(const ghost *g);
#endif
