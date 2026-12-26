/*
 * art.c — Adaptive Radix Tree (Leis et al., ICDE 2013) for 64-bit keys in C11.
 */
#include "art.h"

#include <stdlib.h>
#include <string.h>

#define ART_N4   1
#define ART_N16  2
#define ART_N48  3
#define ART_N256 4
#define ART_MAX_PREFIX 8

typedef struct {
    uint64_t key;
    uint64_t val;
} art_leaf;

/* Tag lowest bit of child pointer to distinguish leaves from inner nodes. */
#define IS_LEAF(p)   (((uintptr_t)(p) & 1u) != 0)
#define SET_LEAF(p)  ((art_node *)((uintptr_t)(p) | 1u))
#define LEAF_PTR(p)  ((art_leaf *)((uintptr_t)(p) & ~(uintptr_t)1u))

struct art_node {
    uint8_t type;
    uint8_t num_children;
    uint8_t prefix_len;
    uint8_t prefix[ART_MAX_PREFIX];
};

typedef struct {
    art_node  n;
    uint8_t   keys[4];
    art_node *children[4];
} art_n4;

typedef struct {
    art_node  n;
    uint8_t   keys[16];
    art_node *children[16];
} art_n16;

typedef struct {
    art_node  n;
    uint8_t   keys[256];
    art_node *children[48];
} art_n48;

typedef struct {
    art_node  n;
    art_node *children[256];
} art_n256;

static inline void key_to_bytes(uint64_t key, uint8_t out[8]) {
    out[0] = (uint8_t)(key >> 56);
    out[1] = (uint8_t)(key >> 48);
    out[2] = (uint8_t)(key >> 40);
    out[3] = (uint8_t)(key >> 32);
    out[4] = (uint8_t)(key >> 24);
    out[5] = (uint8_t)(key >> 16);
    out[6] = (uint8_t)(key >> 8);
    out[7] = (uint8_t)(key);
}

static art_node *alloc_node(uint8_t type) {
    art_node *n = NULL;
    switch (type) {
    case ART_N4:   n = (art_node *)calloc(1, sizeof(art_n4)); break;
    case ART_N16:  n = (art_node *)calloc(1, sizeof(art_n16)); break;
    case ART_N48:  n = (art_node *)calloc(1, sizeof(art_n48)); break;
    case ART_N256: n = (art_node *)calloc(1, sizeof(art_n256)); break;
    }
    if (!n) abort();
    n->type = type;
    return n;
}

static art_leaf *make_leaf(uint64_t key, uint64_t val) {
    art_leaf *l = (art_leaf *)malloc(sizeof(art_leaf));
    if (!l) abort();
    l->key = key;
    l->val = val;
    return l;
}

static void copy_header(art_node *dst, const art_node *src) {
    dst->num_children = src->num_children;
    dst->prefix_len = src->prefix_len;
    memcpy(dst->prefix, src->prefix, ART_MAX_PREFIX);
}

static art_node **find_child(art_node *n, uint8_t c) {
    switch (n->type) {
    case ART_N4: {
        art_n4 *p = (art_n4 *)n;
        for (int i = 0; i < n->num_children; i++)
            if (p->keys[i] == c) return &p->children[i];
        return NULL;
    }
    case ART_N16: {
        art_n16 *p = (art_n16 *)n;
        for (int i = 0; i < n->num_children; i++)
            if (p->keys[i] == c) return &p->children[i];
        return NULL;
    }
    case ART_N48: {
        art_n48 *p = (art_n48 *)n;
        uint8_t idx = p->keys[c];
        return idx ? &p->children[idx - 1] : NULL;
    }
    case ART_N256: {
        art_n256 *p = (art_n256 *)n;
        return p->children[c] ? &p->children[c] : NULL;
    }
    }
    return NULL;
}

static int check_prefix(const art_node *n, const uint8_t key[8], int depth) {
    int max_cmp = 8 - depth;
    if (n->prefix_len < max_cmp) max_cmp = n->prefix_len;
    int idx;
    for (idx = 0; idx < max_cmp; idx++) {
        if (n->prefix[idx] != key[depth + idx]) return idx;
    }
    return idx;
}

static void add_child(art_node **ref, uint8_t c, art_node *child) {
    art_node *n = *ref;
    switch (n->type) {
    case ART_N4: {
        art_n4 *p = (art_n4 *)n;
        if (n->num_children < 4) {
            int idx = 0;
            while (idx < n->num_children && p->keys[idx] < c) idx++;
            memmove(p->keys + idx + 1, p->keys + idx, (size_t)(n->num_children - idx));
            memmove(p->children + idx + 1, p->children + idx, (size_t)(n->num_children - idx) * sizeof(art_node *));
            p->keys[idx] = c;
            p->children[idx] = child;
            n->num_children++;
            return;
        }
        art_n16 *nn = (art_n16 *)alloc_node(ART_N16);
        copy_header(&nn->n, n);
        memcpy(nn->keys, p->keys, 4);
        memcpy(nn->children, p->children, 4 * sizeof(art_node *));
        free(p);
        *ref = &nn->n;
        add_child(ref, c, child);
        return;
    }
    case ART_N16: {
        art_n16 *p = (art_n16 *)n;
        if (n->num_children < 16) {
            int idx = 0;
            while (idx < n->num_children && p->keys[idx] < c) idx++;
            memmove(p->keys + idx + 1, p->keys + idx, (size_t)(n->num_children - idx));
            memmove(p->children + idx + 1, p->children + idx, (size_t)(n->num_children - idx) * sizeof(art_node *));
            p->keys[idx] = c;
            p->children[idx] = child;
            n->num_children++;
            return;
        }
        art_n48 *nn = (art_n48 *)alloc_node(ART_N48);
        copy_header(&nn->n, n);
        for (int i = 0; i < 16; i++) {
            nn->keys[p->keys[i]] = (uint8_t)(i + 1);
            nn->children[i] = p->children[i];
        }
        free(p);
        *ref = &nn->n;
        add_child(ref, c, child);
        return;
    }
    case ART_N48: {
        art_n48 *p = (art_n48 *)n;
        if (n->num_children < 48) {
            int pos = 0;
            while (p->children[pos]) pos++;
            p->children[pos] = child;
            p->keys[c] = (uint8_t)(pos + 1);
            n->num_children++;
            return;
        }
        art_n256 *nn = (art_n256 *)alloc_node(ART_N256);
        copy_header(&nn->n, n);
        for (int i = 0; i < 256; i++) {
            if (p->keys[i]) nn->children[i] = p->children[p->keys[i] - 1];
        }
        free(p);
        *ref = &nn->n;
        add_child(ref, c, child);
        return;
    }
    case ART_N256: {
        art_n256 *p = (art_n256 *)n;
        p->children[c] = child;
        n->num_children++;
        return;
    }
    }
}

static bool rec_insert(art_node **ref, const uint8_t kb[8], uint64_t key, uint64_t val, int depth) {
    art_node *n = *ref;
    if (!n) {
        *ref = SET_LEAF(make_leaf(key, val));
        return true;
    }
    if (IS_LEAF(n)) {
        art_leaf *l = LEAF_PTR(n);
        if (l->key == key) {
            l->val = val;
            return false;
        }
        uint8_t lb[8];
        key_to_bytes(l->key, lb);
        art_n4 *nn = (art_n4 *)alloc_node(ART_N4);
        int p = 0;
        while (depth + p < 8 && kb[depth + p] == lb[depth + p]) {
            nn->n.prefix[p] = kb[depth + p];
            p++;
        }
        nn->n.prefix_len = (uint8_t)p;
        *ref = &nn->n;
        add_child(ref, lb[depth + p], n);
        add_child(ref, kb[depth + p], SET_LEAF(make_leaf(key, val)));
        return true;
    }

    int mismatch = check_prefix(n, kb, depth);
    if (mismatch != n->prefix_len) {
        art_n4 *nn = (art_n4 *)alloc_node(ART_N4);
        nn->n.prefix_len = (uint8_t)mismatch;
        memcpy(nn->n.prefix, n->prefix, (size_t)mismatch);
        *ref = &nn->n;
        uint8_t old_byte = n->prefix[mismatch];
        n->prefix_len = (uint8_t)(n->prefix_len - (mismatch + 1));
        memmove(n->prefix, n->prefix + mismatch + 1, n->prefix_len);
        add_child(ref, old_byte, n);
        add_child(ref, kb[depth + mismatch], SET_LEAF(make_leaf(key, val)));
        return true;
    }

    depth += n->prefix_len;
    art_node **child = find_child(n, kb[depth]);
    if (child) return rec_insert(child, kb, key, val, depth + 1);
    add_child(ref, kb[depth], SET_LEAF(make_leaf(key, val)));
    return true;
}

void art_init(art_tree *t) {
    memset(t, 0, sizeof *t);
}

static void destroy_rec(art_node *n) {
    if (!n) return;
    if (IS_LEAF(n)) { free(LEAF_PTR(n)); return; }
    switch (n->type) {
    case ART_N4: {
        art_n4 *p = (art_n4 *)n;
        for (int i = 0; i < n->num_children; i++) destroy_rec(p->children[i]);
        break;
    }
    case ART_N16: {
        art_n16 *p = (art_n16 *)n;
        for (int i = 0; i < n->num_children; i++) destroy_rec(p->children[i]);
        break;
    }
    case ART_N48: {
        art_n48 *p = (art_n48 *)n;
        for (int i = 0; i < 48; i++) if (p->children[i]) destroy_rec(p->children[i]);
        break;
    }
    case ART_N256: {
        art_n256 *p = (art_n256 *)n;
        for (int i = 0; i < 256; i++) if (p->children[i]) destroy_rec(p->children[i]);
        break;
    }
    }
    free(n);
}

void art_destroy(art_tree *t) {
    destroy_rec(t->root);
    t->root = NULL;
    t->size = 0;
}

bool art_insert(art_tree *t, uint64_t key, uint64_t val) {
    uint8_t kb[8];
    key_to_bytes(key, kb);
    bool added = rec_insert(&t->root, kb, key, val, 0);
    if (added) t->size++;
    return added;
}

uint64_t *art_find(art_tree *t, uint64_t key) {
    uint8_t kb[8];
    key_to_bytes(key, kb);
    art_node *n = t->root;
    int depth = 0;
    uint64_t v = 0;
    t->lookups++;
    while (n) {
        v++;
        if (IS_LEAF(n)) {
            t->visited += v;
            art_leaf *l = LEAF_PTR(n);
            return l->key == key ? &l->val : NULL;
        }
        if (n->prefix_len) {
            if (check_prefix(n, kb, depth) != n->prefix_len) {
                t->visited += v;
                return NULL;
            }
            depth += n->prefix_len;
        }
        art_node **child = find_child(n, kb[depth]);
        n = child ? *child : NULL;
        depth++;
    }
    t->visited += v;
    return NULL;
}

uint64_t *art_find_ptr_ro(const art_tree *t, uint64_t key) {
    uint8_t kb[8];
    key_to_bytes(key, kb);
    art_node *n = t->root;
    int depth = 0;
    while (n) {
        if (IS_LEAF(n)) {
            art_leaf *l = LEAF_PTR(n);
            return l->key == key ? &l->val : NULL;
        }
        if (n->prefix_len) {
            if (check_prefix(n, kb, depth) != n->prefix_len) return NULL;
            depth += n->prefix_len;
        }
        art_node **child = find_child(n, kb[depth]);
        n = child ? *child : NULL;
        depth++;
    }
    return NULL;
}

bool art_find_ro(const art_tree *t, uint64_t key, uint64_t *out) {
    uint8_t kb[8];
    key_to_bytes(key, kb);
    art_node *n = t->root;
    int depth = 0;
    while (n) {
        if (IS_LEAF(n)) {
            art_leaf *l = LEAF_PTR(n);
            if (l->key == key) { if (out) *out = l->val; return true; }
            return false;
        }
        if (n->prefix_len) {
            if (check_prefix(n, kb, depth) != n->prefix_len) return false;
            depth += n->prefix_len;
        }
        art_node **child = find_child(n, kb[depth]);
        n = child ? *child : NULL;
        depth++;
    }
    return false;
}
