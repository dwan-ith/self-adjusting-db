#include "btree.h"

#include <stdlib.h>
#include <string.h>

static bt_node *new_node(bool leaf) {
    bt_node *x = (bt_node *)calloc(1, sizeof *x);
    if (!x) abort();
    x->leaf = leaf;
    return x;
}

/* first index i with keys[i] >= key (branch-light binary search) */
static inline int lower_bound(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int half = len >> 1;
        if (k[lo + half] < key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}

void bt_init(bt_tree *t) {
    memset(t, 0, sizeof *t);
    t->root = new_node(true);
    t->height = 1;
}

static void destroy_rec(bt_node *x) {
    if (!x->leaf)
        for (int i = 0; i <= x->n; i++) destroy_rec(x->u.child[i]);
    free(x);
}

void bt_destroy(bt_tree *t) {
    if (t->root) destroy_rec(t->root);
    t->root = NULL;
    t->size = 0;
}

uint64_t *bt_find(bt_tree *t, uint64_t key) {
    bt_node *x = t->root;
    uint64_t v = 1;
    t->lookups++;
    while (!x->leaf) {
        int i = lower_bound(x->keys, x->n, key);
        if (i < x->n && x->keys[i] == key) i++;   /* separators: right child holds key */
        x = x->u.child[i];
        v++;
    }
    t->visited += v;
    int i = lower_bound(x->keys, x->n, key);
    return (i < x->n && x->keys[i] == key) ? &x->u.vals[i] : NULL;
}

/* Insert into subtree x. If x splits, returns the new right sibling and
 * writes the separator to *sep. Sets *dup if the key already existed.     */
static bt_node *ins(bt_node *x, uint64_t key, uint64_t val, uint64_t *sep, bool *dup) {
    if (x->leaf) {
        int i = lower_bound(x->keys, x->n, key);
        if (i < x->n && x->keys[i] == key) { x->u.vals[i] = val; *dup = true; return NULL; }
        if (x->n < BT_K) {
            memmove(&x->keys[i + 1], &x->keys[i], (size_t)(x->n - i) * sizeof(uint64_t));
            memmove(&x->u.vals[i + 1], &x->u.vals[i], (size_t)(x->n - i) * sizeof(uint64_t));
            x->keys[i] = key; x->u.vals[i] = val; x->n++;
            return NULL;
        }
        /* split full leaf: gather K+1 entries, give the upper half away */
        uint64_t k[BT_K + 1], v[BT_K + 1];
        memcpy(k, x->keys, (size_t)i * sizeof *k);       memcpy(v, x->u.vals, (size_t)i * sizeof *v);
        k[i] = key; v[i] = val;
        memcpy(k + i + 1, x->keys + i, (size_t)(BT_K - i) * sizeof *k);
        memcpy(v + i + 1, x->u.vals + i, (size_t)(BT_K - i) * sizeof *v);
        int left = (BT_K + 1) / 2;
        bt_node *r = new_node(true);
        x->n = (uint16_t)left;
        memcpy(x->keys, k, (size_t)left * sizeof *k);    memcpy(x->u.vals, v, (size_t)left * sizeof *v);
        r->n = (uint16_t)(BT_K + 1 - left);
        memcpy(r->keys, k + left, r->n * sizeof *k);     memcpy(r->u.vals, v + left, r->n * sizeof *v);
        r->next = x->next; x->next = r;
        *sep = r->keys[0];
        return r;
    }
    int i = lower_bound(x->keys, x->n, key);
    if (i < x->n && x->keys[i] == key) i++;
    uint64_t csep;
    bt_node *cr = ins(x->u.child[i], key, val, &csep, dup);
    if (!cr) return NULL;
    if (x->n < BT_K) {
        memmove(&x->keys[i + 1], &x->keys[i], (size_t)(x->n - i) * sizeof(uint64_t));
        memmove(&x->u.child[i + 2], &x->u.child[i + 1], (size_t)(x->n - i) * sizeof(bt_node *));
        x->keys[i] = csep; x->u.child[i + 1] = cr; x->n++;
        return NULL;
    }
    /* split full internal node */
    uint64_t k[BT_K + 1]; bt_node *c[BT_K + 2];
    memcpy(k, x->keys, (size_t)i * sizeof *k);
    k[i] = csep;
    memcpy(k + i + 1, x->keys + i, (size_t)(BT_K - i) * sizeof *k);
    memcpy(c, x->u.child, (size_t)(i + 1) * sizeof *c);
    c[i + 1] = cr;
    memcpy(c + i + 2, x->u.child + i + 1, (size_t)(BT_K - i) * sizeof *c);
    int mid = (BT_K + 1) / 2;                 /* k[mid] moves up */
    bt_node *r = new_node(false);
    x->n = (uint16_t)mid;
    memcpy(x->keys, k, (size_t)mid * sizeof *k);
    memcpy(x->u.child, c, (size_t)(mid + 1) * sizeof *c);
    r->n = (uint16_t)(BT_K - mid);
    memcpy(r->keys, k + mid + 1, r->n * sizeof *k);
    memcpy(r->u.child, c + mid + 1, (size_t)(r->n + 1) * sizeof *c);
    *sep = k[mid];
    return r;
}

bool bt_insert(bt_tree *t, uint64_t key, uint64_t val) {
    uint64_t sep;
    bool dup = false;
    bt_node *r = ins(t->root, key, val, &sep, &dup);
    if (r) {
        bt_node *nr = new_node(false);
        nr->n = 1;
        nr->keys[0] = sep;
        nr->u.child[0] = t->root;
        nr->u.child[1] = r;
        t->root = nr;
        t->height++;
    }
    if (!dup) t->size++;
    return !dup;
}
