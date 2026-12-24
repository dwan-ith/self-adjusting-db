/* btree.h — in-memory B+-tree, the competitor every DB reviewer expects.
 * Fanout BT_K keys per node (internal and leaf), insert + point lookup.   */
#ifndef BTREE_H
#define BTREE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef BT_K
#define BT_K 32
#endif

typedef struct bt_node {
    uint16_t n;            /* number of keys                                */
    uint8_t  leaf;
    uint64_t keys[BT_K];
    union {
        struct bt_node *child[BT_K + 1];   /* internal: n + 1 children      */
        uint64_t        vals[BT_K];        /* leaf: one value per key       */
    } u;
    struct bt_node *next;  /* leaf chain (range scans)                      */
} bt_node;

typedef struct {
    bt_node *root;
    size_t size;
    int height;
    uint64_t lookups, visited;   /* nodes touched by bt_find               */
} bt_tree;

void      bt_init(bt_tree *t);
void      bt_destroy(bt_tree *t);
bool      bt_insert(bt_tree *t, uint64_t key, uint64_t val);
uint64_t *bt_find(bt_tree *t, uint64_t key);

#endif
