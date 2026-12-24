/*
 * zipzip.c — iterative zip-zip tree (insert = unzip, delete = zip).
 * See zipzip.h for the design. Pseudocode follows Tarjan, Levy & Timmel,
 * "Zip Trees", ACM TALG 17(4), 2021, with rank pairs from Gila, Goodrich &
 * Tarjan, "Zip-zip Trees", WADS 2023.
 */
#include "zipzip.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* RNG and rank construction                                          */
/* ------------------------------------------------------------------ */

static uint64_t splitmix64(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* Geometric(1/2) on {0,1,2,...}: number of trailing one bits. */
static uint8_t geometric(uint64_t *s) {
    uint64_t x = splitmix64(s);
    uint8_t g = 0;
    while ((x & 1u) && g < 63) { g++; x >>= 1; }
    return g;
}

static uint8_t bias_of(double w, uint8_t max_bias) {
    if (!(w >= 2.0)) return 0;              /* also catches NaN */
    int b = (int)floor(log2(w));
    if (b > max_bias) b = max_bias;
    return (uint8_t)b;
}

static uint64_t make_rank(const zz_tree *t, const zz_node *x) {
    uint64_t r1 = x->geo;
    switch (t->mode) {
    case ZZ_MODE_ZIP:     return r1 << 32;
    case ZZ_MODE_ZIPZIP:  return (r1 << 32) | x->r2;
    case ZZ_MODE_BIASED:
    case ZZ_MODE_LEARNED:
    case ZZ_MODE_LEARNED_LOG: return ((r1 + x->bias) << 32) | x->r2;
    }
    return r1 << 32;
}

/* ------------------------------------------------------------------ */
/* Core: attach (unzip) and detach (zip)                              */
/* ------------------------------------------------------------------ */

/* Insert node x (key not present). Tie rule: on equal rank the smaller key
 * is the ancestor, so x descends past cur while
 *     x.rank < cur.rank  ||  (x.rank == cur.rank && x.key > cur.key).      */
static void attach(zz_tree *t, zz_node *x) {
    const zz_key_t key = x->key;
    const uint64_t rank = x->rank;
    zz_node *cur = t->root, *prev = NULL;

    x->left = x->right = NULL;
    while (cur && (rank < cur->rank || (rank == cur->rank && key > cur->key))) {
        prev = cur;
        cur = key < cur->key ? cur->left : cur->right;
    }
    if (prev == NULL)            t->root = x;
    else if (key < prev->key)    prev->left = x;
    else                         prev->right = x;

    if (cur == NULL) return;
    if (key < cur->key) x->right = cur; else x->left = cur;

    /* Unzip the path below cur into the left spine (keys < key, hung off
     * right pointers) and the right spine (keys > key, hung off left). */
    prev = x;
    while (cur) {
        zz_node *fix = prev;
        if (cur->key < key) {
            do { prev = cur; cur = cur->right; } while (cur && cur->key < key);
        } else {
            do { prev = cur; cur = cur->left; } while (cur && cur->key > key);
        }
        if (fix->key > key || (fix == x && prev->key > key)) fix->left = cur;
        else                                                fix->right = cur;
    }
}

/* Remove and return the node with `key` (NULL if absent). */
static zz_node *detach(zz_tree *t, zz_key_t key) {
    zz_node *cur = t->root, *prev = NULL;
    while (cur && cur->key != key) {
        prev = cur;
        cur = key < cur->key ? cur->left : cur->right;
    }
    if (!cur) return NULL;

    zz_node *x = cur;
    zz_node *left = x->left, *right = x->right, *repl;
    if (!left)                          repl = right;
    else if (!right)                    repl = left;
    else if (left->rank >= right->rank) repl = left;   /* tie: smaller key up */
    else                                repl = right;

    if (prev == NULL)          t->root = repl;
    else if (key < prev->key)  prev->left = repl;
    else                       prev->right = repl;

    /* Zip the right spine of `left` with the left spine of `right`. */
    while (left && right) {
        if (left->rank >= right->rank) {
            do { prev = left; left = left->right; }
            while (left && left->rank >= right->rank);
            prev->right = right;
        } else {
            do { prev = right; right = right->left; }
            while (right && left->rank < right->rank);
            prev->left = left;
        }
    }
    x->left = x->right = NULL;
    return x;
}

static void rerank(zz_tree *t, zz_node *x, uint8_t new_bias) {
    zz_node *d = detach(t, x->key);
    (void)d;
    x->bias = new_bias;
    x->rank = make_rank(t, x);
    attach(t, x);
}

/* ------------------------------------------------------------------ */
/* Learned weights                                                    */
/* ------------------------------------------------------------------ */

static double decayed(const zz_tree *t, const zz_node *x) {
    if (x->stamp == t->clock) return x->freq;
    return x->freq * exp2(-(double)(t->clock - x->stamp) / t->lp.half_life);
}

static double decayed_mass(const zz_tree *t) {
    if (t->mass_stamp == t->clock) return t->mass;
    return t->mass * exp2(-(double)(t->clock - t->mass_stamp) / t->lp.half_life);
}

/* Learned bias = floor(log2(relative weight)) - slack, where relative weight
 * = f * n / W compares the key's decayed frequency with the average key's
 * (W = total decayed access mass). A key at the average rate gets bias 0, so
 * a uniform workload leaves the tree an ordinary zip-zip tree; only keys at
 * >= 2^(slack+1) times the average rate are lifted. */
static uint8_t learned_bias(const zz_tree *t, double f) {
    double W = decayed_mass(t);
    if (!(W > 0.0) || !(f > 0.0) || t->size == 0) return 0;
    double rel = f * (double)t->size / W;
    if (rel < 2.0) return 0;
    int b = (int)floor(log2(rel)) - (int)t->lp.slack;
    if (b < 0) b = 0;
    if (b > t->lp.max_bias) b = t->lp.max_bias;
    return (uint8_t)b;
}

/* ---- LEARNED_LOG: Morris log counter with epoch decay ----------------
 * lc ~ log2(f + 1). Halving f once per epoch = subtracting 1 from lc, so the
 * effective counter is lc - (E - ep), computed without writing. An access
 * increments lc with probability 2^-lc_eff; that increment IS the event
 * "f crossed a power of two", the only time the bias can rise. With halving
 * every H accesses the total mass W ~ 2H, so the relative weight f*n/W in
 * log2 is lc + round(log2(n / 2H)) — a global integer offset.              */

static inline uint8_t lc_eff(const zz_tree *t, const zz_node *x) {
    uint16_t age = (uint16_t)(t->epoch - x->ep);
    return age >= x->lc ? 0 : (uint8_t)(x->lc - age);
}

static uint8_t log_bias(const zz_tree *t, int c) {
    if (c <= 0) return 0;
    int b = c + t->log_offset - (int)t->lp.slack;
    if (b < 0) b = 0;
    if (b > t->lp.max_bias) b = t->lp.max_bias;
    return (uint8_t)b;
}

static void update_log_offset(zz_tree *t) {
    double r = (double)t->size / (2.0 * (double)t->epoch_len);
    t->log_offset = r > 0 ? (int)lround(log2(r)) : 0;
}

typedef struct { zz_node **v; size_t n, cap; } nodevec;

static void nv_push(nodevec *a, zz_node *x) {
    if (a->n == a->cap) {
        a->cap = a->cap ? a->cap * 2 : 64;
        a->v = (zz_node **)realloc(a->v, a->cap * sizeof *a->v);
        if (!a->v) abort();
    }
    a->v[a->n++] = x;
}

void zz_sweep(zz_tree *t) {
    bool logm = t->mode == ZZ_MODE_LEARNED_LOG;
    if ((t->mode != ZZ_MODE_LEARNED && !logm) || !t->root) return;
    if (logm) update_log_offset(t);
    nodevec stack = {0}, demote = {0};
    nv_push(&stack, t->root);
    while (stack.n) {
        zz_node *x = stack.v[--stack.n];
        uint8_t nb;
        if (logm) {
            uint8_t c = lc_eff(t, x);
            x->lc = c;                       /* normalise: keeps ep from wrapping */
            x->ep = t->epoch;
            nb = log_bias(t, c);
        } else {
            x->freq = decayed(t, x);
            x->stamp = t->clock;
            nb = learned_bias(t, x->freq);
        }
        if (nb < x->bias) nv_push(&demote, x);
        if (x->left)  nv_push(&stack, x->left);
        if (x->right) nv_push(&stack, x->right);
    }
    for (size_t i = 0; i < demote.n; i++) {
        zz_node *x = demote.v[i];
        uint8_t nb = logm ? log_bias(t, x->lc) : learned_bias(t, x->freq);
        rerank(t, x, nb);
        t->st.reranks_down++;
    }
    free(stack.v);
    free(demote.v);
    t->st.sweeps++;
    t->ops_since_sweep = 0;
}

static void tick(zz_tree *t) {
    t->clock++;
    if (t->mode != ZZ_MODE_LEARNED && t->mode != ZZ_MODE_LEARNED_LOG) return;
    uint64_t period = t->size > t->lp.sweep_min ? t->size : t->lp.sweep_min;
    if (++t->ops_since_sweep >= period) zz_sweep(t);
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

void zz_default_learn_params(zz_learn_params *p) {
    p->half_life = 65536.0;
    p->sweep_min = 4096;
    p->max_bias = 40;
    p->slack = 1;
}

void zz_init(zz_tree *t, zz_mode_t mode, uint64_t seed, const zz_learn_params *lp) {
    memset(t, 0, sizeof *t);
    t->mode = mode;
    t->rng = seed ? seed : 0x5EEDu;
    if (lp) t->lp = *lp; else zz_default_learn_params(&t->lp);
    if (t->lp.half_life <= 0) t->lp.half_life = 65536.0;
    t->epoch_len = t->lp.half_life < 1.0 ? 1 : (uint64_t)t->lp.half_life;
    t->epoch_left = t->epoch_len;
}

void zz_destroy(zz_tree *t) {
    nodevec stack = {0};
    if (t->root) nv_push(&stack, t->root);
    while (stack.n) {
        zz_node *x = stack.v[--stack.n];
        if (x->left)  nv_push(&stack, x->left);
        if (x->right) nv_push(&stack, x->right);
        free(x);
    }
    free(stack.v);
    t->root = NULL;
    t->size = 0;
}

static zz_node *lookup(const zz_tree *t, zz_key_t key, uint64_t *visited) {
    zz_node *cur = t->root;
    uint64_t v = 0;
    while (cur) {
        v++;
        if (key < cur->key)       cur = cur->left;
        else if (cur->key < key)  cur = cur->right;
        else break;
    }
    if (visited) *visited += v;
    return cur;
}

bool zz_insert(zz_tree *t, zz_key_t key, zz_val_t val, double weight) {
    zz_node *e = lookup(t, key, NULL);
    if (e) { e->val = val; return false; }

    zz_node *x = (zz_node *)calloc(1, sizeof *x);
    if (!x) abort();
    x->key = key;
    x->val = val;
    x->geo = geometric(&t->rng);
    x->r2 = (uint32_t)(splitmix64(&t->rng) >> 32);
    x->stamp = t->clock;
    if (t->mode == ZZ_MODE_BIASED) x->bias = bias_of(weight, t->lp.max_bias);
    x->rank = make_rank(t, x);
    attach(t, x);
    t->size++;
    tick(t);
    return true;
}

bool zz_erase(zz_tree *t, zz_key_t key) {
    zz_node *x = detach(t, key);
    if (!x) return false;
    free(x);
    t->size--;
    tick(t);
    return true;
}

zz_val_t *zz_find(zz_tree *t, zz_key_t key) {
    t->st.lookups++;
    zz_node *x = lookup(t, key, &t->st.visited);
    if (t->mode == ZZ_MODE_LEARNED) {
        tick(t);
        t->mass = decayed_mass(t) + 1.0;
        t->mass_stamp = t->clock;
        if (x) {
            x->freq = decayed(t, x) + 1.0;
            x->stamp = t->clock;
            uint8_t nb = learned_bias(t, x->freq);
            if (nb > x->bias) {
                rerank(t, x, nb);
                t->st.reranks_up++;
                t->st.restructures++;
            }
        }
    } else if (t->mode == ZZ_MODE_LEARNED_LOG) {
        tick(t);
        if (--t->epoch_left == 0) {
            t->epoch++;
            t->epoch_left = t->epoch_len;
            update_log_offset(t);
        }
        if (x) {
            uint8_t c = lc_eff(t, x);
            uint64_t r = splitmix64(&t->rng);
            /* increment with probability 2^-c: the only write on a lookup */
            if (c < 60 && (r & ((1ull << c) - 1)) == 0) {
                c++;
                x->lc = c;
                x->ep = t->epoch;
                t->st.counter_writes++;
                uint8_t nb = log_bias(t, c);
                if (nb > x->bias) {
                    rerank(t, x, nb);
                    t->st.reranks_up++;
                    t->st.restructures++;
                }
            }
        }
    } else {
        t->clock++;
    }
    return x ? &x->val : NULL;
}

const zz_val_t *zz_find_ro(const zz_tree *t, zz_key_t key) {
    zz_node *x = lookup(t, key, NULL);
    return x ? &x->val : NULL;
}

bool zz_set_weight(zz_tree *t, zz_key_t key, double weight) {
    zz_node *x = lookup(t, key, NULL);
    if (!x) return false;
    uint8_t nb = bias_of(weight, t->lp.max_bias);
    if (nb != x->bias) rerank(t, x, nb);
    return true;
}

int zz_depth_of(const zz_tree *t, zz_key_t key) {
    uint64_t v = 0;
    return lookup(t, key, &v) ? (int)v : 0;
}

/* Iterative traversal carrying depth. */
typedef struct { const zz_node *x; int d; } dframe;

static void depth_scan(const zz_tree *t, int *height, double *sum) {
    *height = 0; *sum = 0.0;
    if (!t->root) return;
    size_t cap = 128, n = 0;
    dframe *s = (dframe *)malloc(cap * sizeof *s);
    if (!s) abort();
    s[n++] = (dframe){t->root, 1};
    while (n) {
        dframe f = s[--n];
        if (f.d > *height) *height = f.d;
        *sum += f.d;
        if (n + 2 > cap) {
            cap *= 2;
            s = (dframe *)realloc(s, cap * sizeof *s);
            if (!s) abort();
        }
        if (f.x->left)  s[n++] = (dframe){f.x->left,  f.d + 1};
        if (f.x->right) s[n++] = (dframe){f.x->right, f.d + 1};
    }
    free(s);
}

int zz_height(const zz_tree *t) { int h; double s; depth_scan(t, &h, &s); return h; }

double zz_avg_depth(const zz_tree *t) {
    int h; double s; depth_scan(t, &h, &s);
    return t->size ? s / (double)t->size : 0.0;
}

typedef struct { const zz_node *x; zz_key_t lo, hi; bool has_lo, has_hi; } vframe;

bool zz_validate(const zz_tree *t) {
    if (!t->root) return t->size == 0;
    size_t cap = 128, n = 0, count = 0;
    vframe *s = (vframe *)malloc(cap * sizeof *s);
    if (!s) abort();
    bool ok = true;
    s[n++] = (vframe){t->root, 0, 0, false, false};
    while (n && ok) {
        vframe f = s[--n];
        const zz_node *x = f.x;
        count++;
        if ((f.has_lo && !(x->key > f.lo)) || (f.has_hi && !(x->key < f.hi))) ok = false;
        if (x->rank != make_rank(t, x)) ok = false;
        /* heap order: left child strictly lower rank; right child lower or
         * equal (equal allowed because the parent has the smaller key). */
        if (x->left  && !(x->left->rank  <  x->rank)) ok = false;
        if (x->right && !(x->right->rank <= x->rank)) ok = false;
        if (n + 2 > cap) {
            cap *= 2;
            s = (vframe *)realloc(s, cap * sizeof *s);
            if (!s) abort();
        }
        if (x->left)  s[n++] = (vframe){x->left,  f.lo, x->key, f.has_lo, true};
        if (x->right) s[n++] = (vframe){x->right, x->key, f.hi, true, f.has_hi};
    }
    free(s);
    return ok && count == t->size;
}
