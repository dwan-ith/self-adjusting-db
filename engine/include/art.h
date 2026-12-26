/*
 * art.h — Adaptive Radix Tree (Leis, Kemper, Neumann, ICDE 2013) in C11
 * for 64-bit unsigned integer keys (big-endian byte order for range order).
 * Supports Node4, Node16, Node48, Node256 with lazy expansion & path compression.
 */
#ifndef ART_H
#define ART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct art_node art_node;

typedef struct {
    art_node *root;
    size_t    size;
    uint64_t  lookups;
    uint64_t  visited;
} art_tree;

void      art_init(art_tree *t);
void      art_destroy(art_tree *t);
bool      art_insert(art_tree *t, uint64_t key, uint64_t val);
uint64_t *art_find(art_tree *t, uint64_t key);
uint64_t *art_find_ptr_ro(const art_tree *t, uint64_t key);
bool      art_find_ro(const art_tree *t, uint64_t key, uint64_t *out);

#endif /* ART_H */
