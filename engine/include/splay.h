/* splay.h — top-down splay tree (Sleator & Tarjan 1985), baseline only. */
#ifndef SPLAY_H
#define SPLAY_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct sp_node {
    uint64_t key, val;
    struct sp_node *left, *right;
} sp_node;

typedef struct {
    sp_node *root;
    size_t size;
    uint64_t lookups, visited, restructures;
} sp_tree;

void      sp_init(sp_tree *t);
void      sp_destroy(sp_tree *t);
bool      sp_insert(sp_tree *t, uint64_t key, uint64_t val);
uint64_t *sp_find(sp_tree *t, uint64_t key);   /* splays: always writes */

#endif
