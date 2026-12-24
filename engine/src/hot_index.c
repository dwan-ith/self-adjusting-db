/*
 * hot_index.c — Factory dispatcher for all 7 pluggable HotIndex implementations.
 */
#include "hot_index.h"
#include <stdio.h>
#include <stdlib.h>

extern hot_index *hot_hash_create(uint32_t max_val, size_t init_cap, uint64_t seed);
extern hot_index *hot_perleaf_create(uint32_t max_val, size_t init_cap, uint64_t seed);
extern hot_index *hot_btree_create(uint32_t max_val, size_t init_cap, uint64_t seed);
extern hot_index *hot_treap_create(uint32_t max_val, size_t init_cap, uint64_t seed);
extern hot_index *hot_zz_create(hot_kind kind, uint32_t max_val, size_t init_cap, uint64_t seed);
extern hot_index *hot_zz_aug_create(uint32_t max_val, size_t init_cap, uint64_t seed);

const char *hot_kind_name(hot_kind kind) {
    switch (kind) {
    case HOT_HASH:        return "hash";
    case HOT_PER_LEAF:    return "perleaf";
    case HOT_BTREE:       return "btree";
    case HOT_TREAP:       return "treap";
    case HOT_ZZ_STATIC:   return "zz_static";
    case HOT_ZZ_ADAPTIVE: return "zz_adaptive";
    case HOT_ZZ_AUG:      return "zz_aug";
    default:              return "unknown";
    }
}

hot_index *hot_index_create(hot_kind kind, uint32_t max_val, size_t init_cap, uint64_t seed) {
    switch (kind) {
    case HOT_HASH:        return hot_hash_create(max_val, init_cap, seed);
    case HOT_PER_LEAF:    return hot_perleaf_create(max_val, init_cap, seed);
    case HOT_BTREE:       return hot_btree_create(max_val, init_cap, seed);
    case HOT_TREAP:       return hot_treap_create(max_val, init_cap, seed);
    case HOT_ZZ_STATIC:
    case HOT_ZZ_ADAPTIVE: return hot_zz_create(kind, max_val, init_cap, seed);
    case HOT_ZZ_AUG:      return hot_zz_aug_create(max_val, init_cap, seed);
    default:
        fprintf(stderr, "hot_index: unknown kind %d\n", (int)kind);
        abort();
    }
}
