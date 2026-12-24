/*
 * zz_fast.c — Compact 32-Byte Arena-Packed Two-Rank (r1, r2) Zip-Zip Tree.
 */
#include "zz_fast.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(zzf_node) == 32, "zzf_node must be exactly 32 bytes");

#define M_GEO(m)   ((uint32_t)((m) & 0x3Fu))
#define M_BIAS(m)  ((uint32_t)(((m) >> 6) & 0x3Fu))
#define M_LC(m)    ((uint32_t)(((m) >> 12) & 0x3Fu))
#define M_EP(m)    ((uint32_t)(((m) >> 18) & 0x3FFFu))
#define PACK_META(geo, bias, lc, ep) \
    (((uint32_t)(geo) & 0x3Fu) | (((uint32_t)(bias) & 0x3Fu) << 6) | \
     (((uint32_t)(lc) & 0x3Fu) << 12) | (((uint32_t)(ep) & 0x3FFFu) << 18))

static inline uint64_t splitmix64(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static inline uint32_t geometric(uint64_t *s) {
    uint64_t x = splitmix64(s);
    uint32_t g = 0;
    while ((x & 1u) && g < 63u) { g++; x >>= 1; }
    return g;
}

static inline uint32_t pack_rank(zzf_mode_t mode, uint32_t geo, uint32_t bias, uint32_t r2) {
    if (mode == ZZF_ZIP) return (geo << 24);
    if (mode == ZZF_ZIPZIP) return (geo << 24) | (r2 & 0xFFFFFFu);
    uint32_t r1 = geo + bias;
    if (r1 > 255u) r1 = 255u;
    return (r1 << 24) | (r2 & 0xFFFFFFu);
}

static void grow_pool(zzf_tree *t) {
    uint32_t nc = t->cap ? t->cap * 2u : 1024u;
    zzf_node *np = (zzf_node *)realloc(t->pool, (size_t)nc * sizeof(zzf_node));
    if (!np) abort();
    t->pool = np;
    t->cap = nc;
}

/* Atomic relaxed helpers for seqlock-compatible structural mutations.
 * On x86-64 these compile to plain loads/stores with zero overhead while
 * keeping concurrent optimistic readers free of C11 data races. */
static inline uint32_t aload_u32(const uint32_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
static inline void     astore_u32(uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELAXED); }
static inline uint64_t aload_u64(const uint64_t *p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }
static inline void     astore_u64(uint64_t *p, uint64_t v) { __atomic_store_n(p, v, __ATOMIC_RELAXED); }

/* Draw next skip distance from Geom(2^-sample_shift) on {1, 2, 3, ...}.
 * Reuses a 64-bit random word across multiple shift-bit trials so expected
 * cost per sample is <1 RNG call and non-sampled lookups only decrement skip_left. */
static inline uint32_t next_geom_skip(zzf_tree *t) {
    uint8_t s = t->sample_shift;
    if (s == 0) return 1u;
    if (s >= 20u) s = 20u;
    const uint64_t mask = (1ull << s) - 1ull;
    uint32_t skip = 1u;
    for (;;) {
        if (t->skip_bits_left < (int)s) {
            t->skip_bits = splitmix64(&t->sample_rng);
            t->skip_bits_left = 64;
        }
        uint64_t chunk = t->skip_bits & mask;
        t->skip_bits >>= s;
        t->skip_bits_left -= (int)s;
        if (chunk == 0) return skip;
        skip++;
    }
}

/* Iterative Tarjan-Levy-Timmel unzip attach using 32-bit arena indices. */
static void attach(zzf_tree *t, uint32_t xid) {
    zzf_node *P = t->pool;
    const uint64_t key = P[xid].key;
    const uint32_t rank = P[xid].rank;
    uint32_t cur = aload_u32(&t->root), prev = 0;

    astore_u32(&P[xid].left, 0);
    astore_u32(&P[xid].right, 0);
    while (cur && (rank < P[cur].rank || (rank == P[cur].rank && key > P[cur].key))) {
        prev = cur;
        cur = key < P[cur].key ? aload_u32(&P[cur].left) : aload_u32(&P[cur].right);
    }
    if (!prev)                  astore_u32(&t->root, xid);
    else if (key < P[prev].key) astore_u32(&P[prev].left, xid);
    else                        astore_u32(&P[prev].right, xid);

    if (!cur) return;
    if (key < P[cur].key) astore_u32(&P[xid].right, cur);
    else                  astore_u32(&P[xid].left, cur);

    prev = xid;
    while (cur) {
        uint32_t fix = prev;
        if (P[cur].key < key) {
            do { prev = cur; cur = aload_u32(&P[cur].right); } while (cur && P[cur].key < key);
        } else {
            do { prev = cur; cur = aload_u32(&P[cur].left); } while (cur && P[cur].key > key);
        }
        if (P[fix].key > key || (fix == xid && P[prev].key > key)) astore_u32(&P[fix].left, cur);
        else                                                        astore_u32(&P[fix].right, cur);
    }
}

/* Iterative Tarjan-Levy-Timmel zip detach using 32-bit arena indices. */
static uint32_t detach(zzf_tree *t, uint64_t key) {
    zzf_node *P = t->pool;
    uint32_t cur = aload_u32(&t->root), prev = 0;
    while (cur && P[cur].key != key) {
        prev = cur;
        cur = key < P[cur].key ? aload_u32(&P[cur].left) : aload_u32(&P[cur].right);
    }
    if (!cur) return 0;

    uint32_t left = aload_u32(&P[cur].left), right = aload_u32(&P[cur].right), repl;
    if (!left)                              repl = right;
    else if (!right)                        repl = left;
    else if (P[left].rank >= P[right].rank) repl = left;
    else                                    repl = right;

    if (!prev)                  astore_u32(&t->root, repl);
    else if (key < P[prev].key) astore_u32(&P[prev].left, repl);
    else                        astore_u32(&P[prev].right, repl);

    while (left && right) {
        if (P[left].rank >= P[right].rank) {
            do { prev = left; left = aload_u32(&P[left].right); }
            while (left && P[left].rank >= P[right].rank);
            astore_u32(&P[prev].right, right);
        } else {
            do { prev = right; right = aload_u32(&P[right].left); }
            while (right && P[left].rank < P[right].rank);
            astore_u32(&P[prev].left, left);
        }
    }
    astore_u32(&P[cur].left, 0);
    astore_u32(&P[cur].right, 0);
    return cur;
}

static inline void rerank(zzf_tree *t, uint32_t xid, uint32_t new_bias) {
    zzf_node *P = t->pool;
    uint64_t key = P[xid].key;
    uint32_t r2 = P[xid].rank & 0xFFFFFFu;
    uint32_t m = P[xid].meta;
    if (t->on_mutate_begin) t->on_mutate_begin(t->mutate_ctx);
    detach(t, key);
    P[xid].meta = PACK_META(M_GEO(m), new_bias, M_LC(m), M_EP(m));
    P[xid].rank = pack_rank(t->mode, M_GEO(m), new_bias, r2);
    attach(t, xid);
    if (t->on_mutate_end) t->on_mutate_end(t->mutate_ctx);
}

static inline uint32_t lc_eff(const zzf_tree *t, uint32_t m) {
    uint32_t age = (t->epoch - M_EP(m)) & 0x3FFFu;
    uint32_t lc = M_LC(m);
    return age >= lc ? 0u : (lc - age);
}

static inline uint32_t log_bias(const zzf_tree *t, int c) {
    if (c < 2) return 0u;    /* require >=2 Morris increments to avoid uniform noise */
    int b = c + t->log_offset - (int)t->slack;
    if (b < 0) return 0u;
    if (b > (int)t->max_bias) return t->max_bias;
    return (uint32_t)b;
}

static void update_log_offset(zzf_tree *t) {
    /* Account for geometric sampling (p = 2^-sample_shift): effective decayed
     * sampled mass is 2 * epoch_len * p. */
    double p = 1.0 / (double)(1ull << t->sample_shift);
    double eff_mass = 2.0 * (double)t->epoch_len * p;
    double r = (double)t->size / (eff_mass > 1.0 ? eff_mass : 1.0);
    t->log_offset = r > 0.0 ? (int)lround(log2(r)) : 0;
}

static inline void advance_epoch(zzf_tree *t, uint64_t elapsed_ops) {
    if (elapsed_ops == 0) return;
    if (elapsed_ops < t->epoch_left) {
        t->epoch_left -= elapsed_ops;
        return;
    }
    uint64_t rem = elapsed_ops - t->epoch_left;
    uint64_t inc = 1u + rem / t->epoch_len;
    t->epoch = (t->epoch + (uint32_t)inc) & 0x3FFFu;
    t->epoch_left = t->epoch_len - (rem % t->epoch_len);
    update_log_offset(t);
}

void zzf_init(zzf_tree *t, zzf_mode_t mode, size_t reserve_n, uint64_t seed, double half_life) {
    memset(t, 0, sizeof *t);
    t->mode = mode;
    t->rng = seed ? seed : 0x5EEDu;
    t->sample_rng = splitmix64(&t->rng) ^ 0xA5A5A5A55A5A5A5Aull;
    if (t->sample_rng == 0) t->sample_rng = 0xD1B54A32D192ED03ull;
    t->sample_shift = 3;     /* sample w.p. 1/8 via unbiased geometric skip */
    t->sample_mask = (1u << t->sample_shift) - 1u;
    t->decay_steps = 2;      /* inspect 2 arena slots per sample */
    t->skip_left = next_geom_skip(t);
    t->max_bias = 40;
    t->slack = 2;
    t->epoch_len = half_life < 1.0 ? 65536u : (uint64_t)half_life;
    t->epoch_left = t->epoch_len;
    t->used = 1;             /* slot 0 = NULL */
    t->decay_cursor = 1;
    uint32_t cap = 1024u;
    while (cap <= reserve_n + 2) cap *= 2u;
    t->cap = cap;
    t->pool = (zzf_node *)calloc(cap, sizeof(zzf_node));
    if (!t->pool) abort();
}

void zzf_set_config(zzf_tree *t, uint8_t sample_shift, uint8_t decay_steps, uint8_t slack) {
    if (sample_shift > 20u) sample_shift = 20u;
    t->sample_shift = sample_shift;
    t->sample_mask = (1u << sample_shift) - 1u;
    t->decay_steps = decay_steps;
    t->slack = slack;
    t->skip_bits_left = 0;
    t->skip_left = next_geom_skip(t);
    if (t->mode == ZZF_LEARNED) update_log_offset(t);
}

void zzf_destroy(zzf_tree *t) {
    free(t->pool);
    t->pool = NULL;
    t->root = 0;
    t->size = 0;
}

bool zzf_insert(zzf_tree *t, uint64_t key, uint64_t val, double weight) {
    zzf_node *P = t->pool;
    uint32_t cur = t->root;
    while (cur) {
        if (key < P[cur].key)      cur = P[cur].left;
        else if (P[cur].key < key) cur = P[cur].right;
        else { P[cur].val = val; return false; }
    }
    uint32_t id;
    if (t->free_head) {
        id = t->free_head;
        t->free_head = P[id].right;
    } else {
        if (t->used >= t->cap) { grow_pool(t); P = t->pool; }
        id = t->used++;
    }
    uint32_t geo = geometric(&t->rng);
    uint32_t r2 = (uint32_t)(splitmix64(&t->rng) >> 40) & 0xFFFFFFu;
    uint32_t bias = 0;
    if (t->mode == ZZF_BIASED && weight >= 2.0) {
        int b = (int)floor(log2(weight));
        if (b > (int)t->max_bias) b = t->max_bias;
        bias = (uint32_t)b;
    }
    P[id].key = key;
    P[id].val = val;
    P[id].rank = pack_rank(t->mode, geo, bias, r2);
    P[id].meta = PACK_META(geo, bias, 0, t->epoch);
    attach(t, id);
    t->size++;
    if (t->mode == ZZF_LEARNED) update_log_offset(t);
    return true;
}

bool zzf_delete(zzf_tree *t, uint64_t key, uint64_t *out_val) {
    uint32_t id = detach(t, key);
    if (!id) return false;
    if (out_val) *out_val = t->pool[id].val;
    t->pool[id].key = 0;
    t->pool[id].val = 0;
    t->pool[id].rank = 0;
    t->pool[id].meta = 0;
    t->pool[id].left = 0;
    t->pool[id].right = t->free_head;
    t->free_head = id;
    t->size--;
    return true;
}

/* Incremental O(1) amortized decay: inspect decay_steps arena slots per sampled
 * lookup instead of a stop-the-world 1M-node DFS sweep. */
static inline void incremental_decay(zzf_tree *t) {
    if (t->used <= 1 || t->decay_steps == 0) return;
    zzf_node *P = t->pool;
    for (int step = 0; step < (int)t->decay_steps; step++) {
        uint32_t id = t->decay_cursor++;
        if (id >= t->used) { t->decay_cursor = 1; id = 1; }
        uint32_t m = P[id].meta;
        uint32_t cur_bias = M_BIAS(m);
        if (cur_bias == 0) continue; /* fast skip: already at base rank */
        uint32_t c = lc_eff(t, m);
        uint32_t nb = log_bias(t, (int)c);
        if (nb < cur_bias) {
            if (t->no_restruct) {
                P[id].meta = PACK_META(M_GEO(m), cur_bias, c, t->epoch);
            } else {
                P[id].meta = PACK_META(M_GEO(m), cur_bias, c, t->epoch);
                rerank(t, id, nb);
                t->st.demotions++;
            }
        }
    }
}

static inline void sample_update_node(zzf_tree *t, uint32_t cur) {
    t->st.samples++;
    uint32_t m = t->pool[cur].meta;
    uint32_t c = lc_eff(t, m);
    uint64_t r = splitmix64(&t->rng);
    if (c < 60u && (r & ((1ull << c) - 1ull)) == 0) {
        c++;
        uint32_t old_bias = M_BIAS(m);
        uint32_t nb = log_bias(t, (int)c);
        t->pool[cur].meta = PACK_META(M_GEO(m), old_bias, c, t->epoch);
        t->st.counter_writes++;
        if (nb > old_bias && !t->no_restruct) {
            rerank(t, cur, nb);
            t->st.restructures++;
        }
    }
    incremental_decay(t);
}

void zzf_observe_sampled(zzf_tree *t, uint64_t key, uint64_t elapsed_ops) {
    if (t->mode != ZZF_LEARNED || t->freeze_learning) return;
    t->st.lookups += elapsed_ops;
    advance_epoch(t, elapsed_ops);
    const zzf_node *P = t->pool;
    uint32_t cur = aload_u32(&t->root);
    while (cur) {
        uint64_t k = P[cur].key;
        if (key < k)      cur = aload_u32(&P[cur].left);
        else if (k < key) cur = aload_u32(&P[cur].right);
        else break;
    }
    if (cur) sample_update_node(t, cur);
    else     incremental_decay(t);
}

bool zzf_find(zzf_tree *t, uint64_t key, uint64_t *out) {
    const zzf_node *P = t->pool;
    uint32_t cur = aload_u32(&t->root);
    uint64_t v = 0;
    t->st.lookups++;
    while (cur) {
        v++;
        uint64_t k = P[cur].key;
        if (key < k)      cur = aload_u32(&P[cur].left);
        else if (k < key) cur = aload_u32(&P[cur].right);
        else break;
    }
    t->st.visited += v;
    if (!cur) return false;
    if (out) *out = aload_u64(&P[cur].val);

    if (t->mode == ZZF_LEARNED && !t->freeze_learning) {
        if (--t->epoch_left == 0) {
            t->epoch = (t->epoch + 1u) & 0x3FFFu;
            t->epoch_left = t->epoch_len;
            update_log_offset(t);
        }
        /* Unbiased geometric skip gate: Geom(2^-sample_shift) eliminates
         * periodic phase blind spots while keeping non-sampled lookups
         * free of RNG calls and meta cache-line touches. */
        if (--t->skip_left == 0) {
            t->skip_left = next_geom_skip(t);
            sample_update_node(t, cur);
        }
    }
    return true;
}

bool zzf_find_ro(const zzf_tree *t, uint64_t key, uint64_t *out) {
    const zzf_node *P = t->pool;
    uint32_t cur = aload_u32(&t->root);
    while (cur) {
        uint64_t k = P[cur].key;
        if (key < k)      cur = aload_u32(&P[cur].left);
        else if (k < key) cur = aload_u32(&P[cur].right);
        else { if (out) *out = aload_u64(&P[cur].val); return true; }
    }
    return false;
}

typedef struct { uint32_t id; uint64_t lo, hi; bool has_lo, has_hi; } zzf_vf;

bool zzf_validate(const zzf_tree *t) {
    if (!t->root) return t->size == 0;
    const zzf_node *P = t->pool;
    size_t cap = 128, n = 0, count = 0;
    zzf_vf *s = (zzf_vf *)malloc(cap * sizeof *s);
    if (!s) abort();
    bool ok = true;
    s[n++] = (zzf_vf){t->root, 0, 0, false, false};
    while (n && ok) {
        zzf_vf f = s[--n];
        const zzf_node *x = &P[f.id];
        count++;
        if ((f.has_lo && !(x->key > f.lo)) || (f.has_hi && !(x->key < f.hi))) ok = false;
        if (x->left  && !(P[x->left].rank  <  x->rank)) ok = false;
        if (x->right && !(P[x->right].rank <= x->rank)) ok = false;
        if (n + 2 > cap) { cap *= 2; s = (zzf_vf *)realloc(s, cap * sizeof *s); if (!s) abort(); }
        if (x->left)  s[n++] = (zzf_vf){x->left,  f.lo, x->key, f.has_lo, true};
        if (x->right) s[n++] = (zzf_vf){x->right, x->key, f.hi, true, f.has_hi};
    }
    free(s);
    return ok && count == t->size;
}
