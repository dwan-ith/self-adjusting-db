#include "splay.h"

#include <stdlib.h>

/* Top-down splay; counts every node touched as "visited". */
static sp_node *splay(sp_node *t, uint64_t key, uint64_t *visited) {
    if (!t) return NULL;
    sp_node N = {0}, *l = &N, *r = &N, *y;
    uint64_t v = 0;
    for (;;) {
        v++;
        if (key < t->key) {
            if (!t->left) break;
            if (key < t->left->key) {               /* zig-zig: rotate right */
                y = t->left; t->left = y->right; y->right = t; t = y; v++;
                if (!t->left) break;
            }
            r->left = t; r = t; t = t->left;        /* link right */
        } else if (key > t->key) {
            if (!t->right) break;
            if (key > t->right->key) {              /* rotate left */
                y = t->right; t->right = y->left; y->left = t; t = y; v++;
                if (!t->right) break;
            }
            l->right = t; l = t; t = t->right;      /* link left */
        } else {
            break;
        }
    }
    l->right = t->left;
    r->left = t->right;
    t->left = N.right;
    t->right = N.left;
    if (visited) *visited += v;
    return t;
}

void sp_init(sp_tree *t) { t->root = NULL; t->size = 0; t->lookups = t->visited = t->restructures = 0; }

void sp_destroy(sp_tree *t) {
    /* Flatten by right rotations so no stack is needed. */
    sp_node *x = t->root;
    while (x) {
        if (x->left) {
            sp_node *l = x->left;
            x->left = l->right;
            l->right = x;
            x = l;
        } else {
            sp_node *n = x->right;
            free(x);
            x = n;
        }
    }
    t->root = NULL;
    t->size = 0;
}

bool sp_insert(sp_tree *t, uint64_t key, uint64_t val) {
    sp_node *x = (sp_node *)malloc(sizeof *x);
    if (!x) abort();
    x->key = key; x->val = val;
    if (!t->root) { x->left = x->right = NULL; t->root = x; t->size = 1; return true; }
    t->root = splay(t->root, key, NULL);
    if (key == t->root->key) { t->root->val = val; free(x); return false; }
    if (key < t->root->key) {
        x->left = t->root->left; x->right = t->root; t->root->left = NULL;
    } else {
        x->right = t->root->right; x->left = t->root; t->root->right = NULL;
    }
    t->root = x;
    t->size++;
    return true;
}

uint64_t *sp_find(sp_tree *t, uint64_t key) {
    t->lookups++;
    if (!t->root) return NULL;
    sp_node *old = t->root;
    t->root = splay(t->root, key, &t->visited);
    if (t->root != old) t->restructures++;
    return t->root->key == key ? &t->root->val : NULL;
}
