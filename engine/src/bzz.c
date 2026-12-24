/* bzz.c — rank-band blocked zip-zip tree. See bzz.h. */
#include "bzz.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- node memory layout ---------------- */

#define KEYS(x)  ((uint64_t *)((bz_node *)(x) + 1))
#define CHILD(x) ((bz_node **)(KEYS(x) + (x)->cap))
#define VALS(x)  ((uint64_t *)(CHILD(x) + (x)->cap + 1))
#define META(x)  ((bz_meta *)(VALS(x) + (x)->cap))

static size_t node_bytes(uint16_t cap) {
    return sizeof(bz_node) + (size_t)cap * (2 * sizeof(uint64_t) + sizeof(bz_node *) + sizeof(bz_meta))
           + sizeof(bz_node *);
}

static bz_node *node_alloc(uint8_t level, uint16_t cap) {
    if (cap < 4) cap = 4;
    bz_node *x = (bz_node *)malloc(node_bytes(cap));
    if (!x) abort();
    x->n = 0; x->cap = cap; x->level = level;
    CHILD(x)[0] = NULL;
    return x;
}

/* Return a node with capacity >= need holding x's contents (x may be freed). */
static bz_node *node_reserve(bz_node *x, uint16_t need) {
    if (need <= x->cap) return x;
    uint32_t cap = x->cap;
    while (cap < need) cap *= 2;
    if (cap > 65535) cap = 65535;
    bz_node *y = node_alloc(x->level, (uint16_t)cap);
    uint16_t n = x->n;
    y->n = n;
    memcpy(KEYS(y), KEYS(x), n * sizeof(uint64_t));
    memcpy(VALS(y), VALS(x), n * sizeof(uint64_t));
    memcpy(CHILD(y), CHILD(x), (n + 1u) * sizeof(bz_node *));
    memcpy(META(y), META(x), n * sizeof(bz_meta));
    free(x);
    return y;
}

static inline int lower_bound(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int half = len >> 1;
        if (k[lo + half] < key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}

/* ---------------- ranks, counters ---------------- */

static uint64_t splitmix64(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static uint8_t geometric(uint64_t *s) {
    uint64_t x = splitmix64(s);
    uint8_t g = 0;
    while ((x & 1u) && g < 63) { g++; x >>= 1; }
    return g;
}

/* Biases are FINE: units of 1/k doublings, k = 2^res_shift. The rank uses
 * the coarse part (fb >> res_shift); the hot-class threshold uses fb.
 * With a hot flag the rank becomes (hot, geo + bias): every hot key sits
 * above every cold key, so the hot set is exactly an ancestor-closed tier. */
static inline uint8_t level_for(const bz_tree *t, unsigned geo, unsigned fb, unsigned hot) {
    unsigned l = (geo + (fb >> t->res_shift)) / t->band;
    if (hot) l += BZ_HOT_BASE;
    return (uint8_t)l;
}

static inline uint8_t level_of(const bz_tree *t, const bz_meta *m) {
    return level_for(t, m->geo, m->bias, m->hot);
}

static inline unsigned fb_max(const bz_tree *t) {
    unsigned m = (unsigned)t->max_bias << t->res_shift;
    return m > 255 ? 255 : m;
}

static uint8_t weight_bias(const bz_tree *t, double w) {
    if (!(w > 1.0)) return 0;
    double b = floor(log2(w) * (double)(1u << t->res_shift));
    return (uint8_t)(b > fb_max(t) ? fb_max(t) : b);
}

/* counter in 1/k-doubling units: one epoch (half-life) = subtract k */
static inline uint8_t lc_eff(const bz_tree *t, const bz_meta *m) {
    uint32_t dec = (uint32_t)(uint16_t)(t->epoch - m->ep) << t->res_shift;
    return dec >= m->lc ? 0 : (uint8_t)(m->lc - dec);
}

/* ---------------- cold-key sketch ---------------- */

static inline size_t sk_cell(const bz_tree *t, uint64_t key, unsigned row) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull + (row + 1) * 0xD6E8FEB86659FD93ull;
    h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32;
    return (size_t)row * t->sk_width + (size_t)(h & (t->sk_width - 1));
}
static inline unsigned sk_age(const bz_tree *t) {
    return (unsigned)(uint16_t)(t->epoch - t->sk_epoch) << t->res_shift;
}
/* decayed estimate, same units as lc_eff */
static uint8_t sk_est(const bz_tree *t, uint64_t key) {
    unsigned m = 255;
    for (unsigned r = 0; r < BZ_SK_ROWS; r++) {
        unsigned v = t->sk[sk_cell(t, key, r)];
        if (v < m) m = v;
    }
    unsigned a = sk_age(t);
    return a >= m ? 0 : (uint8_t)(m - a);
}
/* conservative update: raise every cell of `key` to at least `c` */
static void sk_raise(bz_tree *t, uint64_t key, unsigned c) {
    unsigned raw = c + sk_age(t);
    if (raw > 255) raw = 255;
    for (unsigned r = 0; r < BZ_SK_ROWS; r++) {
        uint8_t *v = &t->sk[sk_cell(t, key, r)];
        if (*v < raw) *v = (uint8_t)raw;
    }
}
static void sk_decay(bz_tree *t) {
    unsigned a = sk_age(t);
    if (a) for (size_t i = 0; i < BZ_SK_ROWS * t->sk_width; i++)
        t->sk[i] = t->sk[i] > a ? (uint8_t)(t->sk[i] - a) : 0;
    t->sk_epoch = t->epoch;
}

/* ---------------- adaptive half-life: miniature simulations ---------------- */

static uint8_t fit_beta(size_t cap, const size_t *score_hist);

static inline uint64_t ms_hash(uint64_t k) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; k *= 0xc4ceb9fe1a85ec53ull;
    return k ^ (k >> 33);
}
static inline bool ms_sampled(const bz_tree *t, uint64_t key) {
    return t->ms_rate <= 1 || (ms_hash(key) >> 20) % t->ms_rate == 0;
}
/* slot of key, inserting it if there is room; SIZE_MAX if the table is full */
static size_t ms_slot(bz_tree *t, uint64_t key) {
    size_t i = (size_t)ms_hash(key) & (t->ms_cap - 1);
    while (t->ms_key[i] != UINT64_MAX) {
        if (t->ms_key[i] == key) return i;
        i = (i + 1) & (t->ms_cap - 1);
    }
    if (8 * (t->ms_n + 1) > 7 * t->ms_cap) return SIZE_MAX;   /* keep probes short */
    t->ms_key[i] = key;
    t->ms_n++;
    return i;
}

size_t bz_adaptive_bytes(const bz_tree *t) {
    return t->nexp ? t->ms_cap * (sizeof(uint64_t) + (size_t)t->nexp + 1) : 0;
}

void bz_enable_adaptive(bz_tree *t, size_t sample_keys, const double *half_lives, int k) {
    if (k > BZ_MAX_EXPERTS) k = BZ_MAX_EXPERTS;
    if (sample_keys < 64) sample_keys = 64;
    t->ms_rate = t->size > sample_keys ? (t->size + sample_keys - 1) / sample_keys : 1;
    size_t expect = t->size / t->ms_rate + 64, cap = 64;
    while (3 * cap < 4 * expect) cap <<= 1;          /* load factor <= 0.75 */
    t->ms_cap = cap;
    t->ms_n = 0;
    t->ms_key = (uint64_t *)malloc(cap * sizeof *t->ms_key);
    t->ms_c = (uint8_t *)calloc(cap * (size_t)k, 1);
    t->ms_hot = (uint8_t *)calloc(cap, 1);
    if (!t->ms_key || !t->ms_c || !t->ms_hot) abort();
    memset(t->ms_key, 0xff, cap * sizeof *t->ms_key);
    t->ms_hotcap = t->hot_capacity / t->ms_rate;
    if (t->ms_hotcap == 0) t->ms_hotcap = 1;
    t->nexp = k;
    t->active = 0;
    for (int j = 0; j < k; j++) {
        struct bz_expert *e = &t->exp[j];
        memset(e, 0, sizeof *e);
        e->epoch_len = half_lives[j] >= 1.0 ? (uint64_t)half_lives[j] : 1;
        e->epoch_left = e->epoch_len;
        e->w = 1.0 / k;
        /* start from the half-life closest to the tree's current one */
        uint64_t d = e->epoch_len > t->epoch_len ? e->epoch_len - t->epoch_len : t->epoch_len - e->epoch_len;
        uint64_t da = t->exp[t->active].epoch_len > t->epoch_len ? t->exp[t->active].epoch_len - t->epoch_len
                                                                 : t->epoch_len - t->exp[t->active].epoch_len;
        if (j == 0 || d < da) t->active = j;
    }
    t->epoch_len = t->exp[t->active].epoch_len;
    if (t->epoch_left > t->epoch_len) t->epoch_left = t->epoch_len;
    t->exp_block = 256;
    t->exp_left = t->exp_block;
    t->exp_eta = 4.0;
    t->exp_share = 0.02;
}

/* refit every expert's threshold on the sample and reset its hot set to the
 * exact top-capacity keys (called from bz_sweep) */
static void ms_sweep(bz_tree *t) {
    for (int j = 0; j < t->nexp; j++) {
        struct bz_expert *e = &t->exp[j];
        size_t hist[256] = {0};
        for (size_t i = 0; i < t->ms_cap; i++)
            if (t->ms_key[i] != UINT64_MAX) hist[t->ms_c[i * (size_t)t->nexp + j]]++;
        e->beta = fit_beta(t->ms_hotcap, hist);
        e->hot = 0;
        for (size_t i = 0; i < t->ms_cap; i++) {
            if (t->ms_key[i] == UINT64_MAX) continue;
            bool h = t->ms_c[i * (size_t)t->nexp + j] >= e->beta;
            if (h) { t->ms_hot[i] |= (uint8_t)(1u << j); e->hot++; }
            else t->ms_hot[i] &= (uint8_t)~(1u << j);
        }
    }
}

/* one lookup of `key`: advance every expert's clock; if the key is sampled,
 * replay the capacity-bounded policy for every expert and score it */
static void ms_observe(bz_tree *t, uint64_t key) {
    unsigned k = 1u << t->res_shift;
    for (int j = 0; j < t->nexp; j++) {
        struct bz_expert *e = &t->exp[j];
        if (--e->epoch_left) continue;
        e->epoch_left = e->epoch_len;             /* one half-life: age by k */
        for (size_t i = 0; i < t->ms_cap; i++) {
            uint8_t *cc = &t->ms_c[i * (size_t)t->nexp + j];
            *cc = *cc > k ? (uint8_t)(*cc - k) : 0;
        }
        e->beta = e->beta > k ? (uint8_t)(e->beta - k) : (e->beta ? 1 : 0);
    }
    if (!ms_sampled(t, key)) return;
    size_t s = ms_slot(t, key);
    if (s == SIZE_MAX) return;
    for (int j = 0; j < t->nexp; j++) {
        struct bz_expert *e = &t->exp[j];
        uint8_t *cc = &t->ms_c[s * (size_t)t->nexp + j];
        bool hot = (t->ms_hot[s] >> j) & 1u;
        e->accesses++;
        if (!hot) e->block_miss++;
        if (*cc < 255 && splitmix64(&t->rng) < t->incr_thr[*cc]) (*cc)++;
        if (!hot && e->beta && *cc >= e->beta && e->hot < t->ms_hotcap) {
            t->ms_hot[s] |= (uint8_t)(1u << j);
            e->hot++;
        }
    }
    if (--t->exp_left == 0) {
        double tot = 0, best = -1;
        int lead = t->active;
        for (int j = 0; j < t->nexp; j++) {
            struct bz_expert *e = &t->exp[j];
            double loss = (double)e->block_miss / (double)t->exp_block;
            e->misses += e->block_miss;
            e->block_miss = 0;
            e->w *= exp(-t->exp_eta * loss);
            tot += e->w;
        }
        for (int j = 0; j < t->nexp; j++) {
            struct bz_expert *e = &t->exp[j];
            e->w = (1.0 - t->exp_share) * e->w / tot + t->exp_share / t->nexp;
            if (e->w > best) { best = e->w; lead = j; }
        }
        if (lead != t->active && t->exp[lead].w > 1.05 * t->exp[t->active].w) {
            t->active = lead;
            t->epoch_len = t->exp[lead].epoch_len;        /* adopt its half-life */
            if (t->epoch_left > t->epoch_len) t->epoch_left = t->epoch_len;
            t->st.expert_switches++;
        }
        t->exp_left = t->exp_block;
    }
}

void bz_enable_sketch(bz_tree *t, size_t width) {
    size_t w = 64;
    while (w < width) w <<= 1;
    free(t->sk);
    t->sk = (uint8_t *)calloc(BZ_SK_ROWS * w, 1);
    if (!t->sk) abort();
    t->sk_width = w;
    t->sk_epoch = t->epoch;
}

static uint8_t log_bias(const bz_tree *t, int c) {
    if (c <= 0) return 0;
    int b = c + (((int)t->sample_shift + t->log_offset - (int)t->slack) << t->res_shift);
    if (b < 0) b = 0;
    if (b > (int)fb_max(t)) b = (int)fb_max(t);
    return (uint8_t)b;
}

static inline void hist_move(bz_tree *t, unsigned from, unsigned to) {
    if (from == to) return;
    t->hist[from]--;
    t->hist[to]++;
}

/* Capacity-driven threshold: smallest beta >= 1 with #{score >= beta} <= cap.
 * The hot score is the decayed Morris counter (an absolute log-frequency),
 * not the depth bias: the bias is a RELATIVE weight clamped at 0, so every
 * below-average key would tie at 0 and large budgets could never fill.     */
static uint8_t fit_beta(size_t cap, const size_t *score_hist) {
    size_t above = 0;
    unsigned beta = 256;
    for (int b = 255; b >= 1; b--) {
        if (above + score_hist[b] > cap) break;
        above += score_hist[b];
        beta = (unsigned)b;
    }
    return beta > 255 ? 255 : (uint8_t)beta;
}
static void recompute_beta(bz_tree *t, const size_t *score_hist) {
    if (!t->hot_capacity) return;
    t->hot_bias = fit_beta(t->hot_capacity, score_hist);
}

static void update_log_offset(bz_tree *t) {
    double r = (double)t->size / (2.0 * (double)t->epoch_len);
    t->log_offset = r > 0 ? (int)lround(log2(r)) : 0;
}

/* ---------------- structural core: split and merge ---------------- */

/* Split subtree x around `key` (not present): *L gets keys < key, *R keys > key. */
static void split(bz_node *x, uint64_t key, bz_node **L, bz_node **R) {
    if (!x) { *L = *R = NULL; return; }
    int n = x->n;
    int i = lower_bound(KEYS(x), n, key);
    bz_node *cl, *cr;
    split(CHILD(x)[i], key, &cl, &cr);
    if (i == 0) {                     /* every key of x is > key */
        CHILD(x)[0] = cr;
        *L = cl; *R = x;
        return;
    }
    if (i == n) {                     /* every key of x is < key */
        CHILD(x)[n] = cl;
        *L = x; *R = cr;
        return;
    }
    int rn = n - i;
    bz_node *r = node_alloc(x->level, (uint16_t)(rn < 4 ? 4 : rn));
    r->n = (uint16_t)rn;
    memcpy(KEYS(r), KEYS(x) + i, rn * sizeof(uint64_t));
    memcpy(VALS(r), VALS(x) + i, rn * sizeof(uint64_t));
    memcpy(META(r), META(x) + i, rn * sizeof(bz_meta));
    CHILD(r)[0] = cr;
    memcpy(CHILD(r) + 1, CHILD(x) + i + 1, rn * sizeof(bz_node *));
    x->n = (uint16_t)i;
    CHILD(x)[i] = cl;
    *L = x; *R = r;
}

/* Merge two subtrees where every key of a < every key of b. */
static bz_node *merge(bz_node *a, bz_node *b) {
    if (!a) return b;
    if (!b) return a;
    if (a->level > b->level) {
        CHILD(a)[a->n] = merge(CHILD(a)[a->n], b);
        return a;
    }
    if (b->level > a->level) {
        CHILD(b)[0] = merge(a, CHILD(b)[0]);
        return b;
    }
    bz_node *mid = merge(CHILD(a)[a->n], CHILD(b)[0]);
    uint16_t an = a->n, bn = b->n;
    a = node_reserve(a, (uint16_t)(an + bn));
    memcpy(KEYS(a) + an, KEYS(b), bn * sizeof(uint64_t));
    memcpy(VALS(a) + an, VALS(b), bn * sizeof(uint64_t));
    memcpy(META(a) + an, META(b), bn * sizeof(bz_meta));
    CHILD(a)[an] = mid;
    memcpy(CHILD(a) + an + 1, CHILD(b) + 1, bn * sizeof(bz_node *));
    a->n = (uint16_t)(an + bn);
    free(b);
    return a;
}

/* Insert (key, val, meta); key must be absent. */
static void insert_meta(bz_tree *t, uint64_t key, uint64_t val, bz_meta m) {
    uint8_t lvl = level_of(t, &m);
    bz_node **slot = &t->root;
    bz_node *x = *slot;
    while (x && x->level > lvl) {
        int i = lower_bound(KEYS(x), x->n, key);
        slot = &CHILD(x)[i];
        x = *slot;
    }
    if (x && x->level == lvl) {
        int i = lower_bound(KEYS(x), x->n, key);
        bz_node *cl, *cr;
        split(CHILD(x)[i], key, &cl, &cr);
        x = node_reserve(x, (uint16_t)(x->n + 1));
        int n = x->n;
        memmove(KEYS(x) + i + 1, KEYS(x) + i, (n - i) * sizeof(uint64_t));
        memmove(VALS(x) + i + 1, VALS(x) + i, (n - i) * sizeof(uint64_t));
        memmove(META(x) + i + 1, META(x) + i, (n - i) * sizeof(bz_meta));
        memmove(CHILD(x) + i + 2, CHILD(x) + i + 1, (n - i) * sizeof(bz_node *));
        KEYS(x)[i] = key; VALS(x)[i] = val; META(x)[i] = m;
        CHILD(x)[i] = cl; CHILD(x)[i + 1] = cr;
        x->n = (uint16_t)(n + 1);
        *slot = x;
        return;
    }
    /* x is NULL or lower than lvl: new single-key node above it */
    bz_node *y = node_alloc(lvl, 4);
    bz_node *cl, *cr;
    split(x, key, &cl, &cr);
    y->n = 1;
    KEYS(y)[0] = key; VALS(y)[0] = val; META(y)[0] = m;
    CHILD(y)[0] = cl; CHILD(y)[1] = cr;
    *slot = y;
}

/* Remove key; on success copy out its value and meta. */
static bool erase_meta(bz_tree *t, uint64_t key, uint64_t *val, bz_meta *m) {
    bz_node **slot = &t->root;
    bz_node *x = *slot;
    int i = 0;
    while (x) {
        i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) break;
        slot = &CHILD(x)[i];
        x = *slot;
    }
    if (!x) return false;
    if (val) *val = VALS(x)[i];
    if (m) *m = META(x)[i];
    bz_node *mg = merge(CHILD(x)[i], CHILD(x)[i + 1]);
    int n = x->n;
    memmove(KEYS(x) + i, KEYS(x) + i + 1, (n - i - 1) * sizeof(uint64_t));
    memmove(VALS(x) + i, VALS(x) + i + 1, (n - i - 1) * sizeof(uint64_t));
    memmove(META(x) + i, META(x) + i + 1, (n - i - 1) * sizeof(bz_meta));
    memmove(CHILD(x) + i + 1, CHILD(x) + i + 2, (n - i - 1) * sizeof(bz_node *));
    CHILD(x)[i] = mg;
    x->n = (uint16_t)(n - 1);
    if (x->n == 0) { *slot = CHILD(x)[0]; free(x); }
    return true;
}

static void rerank(bz_tree *t, uint64_t key, uint8_t new_bias, uint8_t new_hot) {
    uint64_t v; bz_meta m;
    if (!erase_meta(t, key, &v, &m)) return;
    unsigned a = level_of(t, &m);
    hist_move(t, m.bias, new_bias);
    t->hot_count += (size_t)new_hot - (size_t)m.hot;
    m.bias = new_bias;
    m.hot = new_hot;
    unsigned b = level_of(t, &m);
    if (a > b) { unsigned tmp = a; a = b; b = tmp; }
    for (unsigned l = a + 1; l <= b && l < BZ_MAX_LEVELS; l++) t->st.crossings[l]++;
    insert_meta(t, key, v, m);
}

/* incr_thr[c] = 2^64 * P(increment | counter c), P = 2^-(c/k + s):
 * a sampled Morris counter with base 2^(1/k). */
static void build_incr_table(bz_tree *t) {
    for (int c = 0; c < 256; c++) {
        double e = (double)c / (double)(1u << t->res_shift) + (double)t->sample_shift;
        if (e <= 0.0)       t->incr_thr[c] = UINT64_MAX;
        else if (e >= 63.0) t->incr_thr[c] = 0;
        else                t->incr_thr[c] = (uint64_t)ldexp(exp2(-e), 64);
    }
}

void bz_configure(bz_tree *t, uint8_t sample_shift, uint8_t res_shift) {
    t->sample_shift = sample_shift;
    t->res_shift = res_shift > 4 ? 4 : res_shift;
    t->hyst = (uint8_t)(1u << t->res_shift);
    build_incr_table(t);
}

/* ---------------- public API ---------------- */

void bz_init(bz_tree *t, bz_mode_t mode, unsigned band, uint64_t seed, double half_life) {
    memset(t, 0, sizeof *t);
    t->mode = mode;
    t->band = band ? band : 5;
    t->max_bias = 40;
    t->slack = 1;
    t->sample_shift = 3;
    t->res_shift = 2;                         /* quarter-doubling resolution */
    t->hyst = 1u << t->res_shift;             /* stay hot until one doubling below beta */
    build_incr_table(t);
    t->rng = seed ? seed : 0xB10Cull;
    t->epoch_len = half_life >= 1.0 ? (uint64_t)half_life : 65536;
    t->epoch_left = t->epoch_len;
    t->sweep_min = 4096;
}

void bz_destroy(bz_tree *t) {
    size_t cap = 256, n = 0;
    bz_node **s = (bz_node **)malloc(cap * sizeof *s);
    if (!s) abort();
    if (t->root) s[n++] = t->root;
    while (n) {
        bz_node *x = s[--n];
        for (int i = 0; i <= x->n; i++) {
            if (!CHILD(x)[i]) continue;
            if (n == cap) { cap *= 2; s = (bz_node **)realloc(s, cap * sizeof *s); if (!s) abort(); }
            s[n++] = CHILD(x)[i];
        }
        free(x);
    }
    free(s);
    free(t->sk);
    t->sk = NULL;
    free(t->ms_key); free(t->ms_c); free(t->ms_hot);
    t->ms_key = NULL; t->ms_c = NULL; t->ms_hot = NULL;
    t->nexp = 0;
    t->root = NULL;
    t->size = 0;
}

bool bz_find_ro(const bz_tree *t, uint64_t key, uint64_t *out) {
    const bz_node *x = t->root;
    while (x) {
        int i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) { if (out) *out = VALS(x)[i]; return true; }
        x = CHILD(x)[i];
    }
    return false;
}

bool bz_insert(bz_tree *t, uint64_t key, uint64_t val, double weight) {
    bz_node *x = t->root;
    while (x) {                                   /* update if present */
        int i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) { VALS(x)[i] = val; return false; }
        x = CHILD(x)[i];
    }
    bz_meta m = {0};
    m.geo = geometric(&t->rng);
    m.bias = t->mode == BZ_STATIC ? weight_bias(t, weight) : 0;
    m.hot = (t->hot_bias && m.bias >= t->hot_bias) ? 1 : 0;
    m.ep = t->epoch;
    insert_meta(t, key, val, m);
    t->hist[m.bias]++;
    t->hot_count += m.hot;
    t->size++;
    if (t->mode == BZ_LEARNED_LOG) update_log_offset(t);
    return true;
}

bool bz_erase(bz_tree *t, uint64_t key) {
    bz_meta m;
    if (!erase_meta(t, key, NULL, &m)) return false;
    t->hist[m.bias]--;
    t->hot_count -= m.hot;
    t->size--;
    return true;
}

bool bz_find(bz_tree *t, uint64_t key, uint64_t *out) {
    bz_node *x = t->root;
    uint64_t v = 0;
    int i = 0;
    t->st.lookups++;
    while (x) {
        v++;
        i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) break;
        x = CHILD(x)[i];
    }
    t->st.visited += v;
    if (!x) {
        if (t->mode == BZ_LEARNED_LOG) goto tick;
        return false;
    }
    if (out) *out = VALS(x)[i];
    if (t->mode == BZ_LEARNED_LOG && t->nexp) ms_observe(t, key);   /* score half-lives */
    if (t->mode == BZ_LEARNED_LOG && t->sk && !META(x)[i].hot) {
        /* cold key: count in the DRAM sketch; the record is not written
         * unless the key is promoted (it then moves into the hot tier)      */
        uint8_t c = sk_est(t, key);
        uint64_t r = splitmix64(&t->rng);
        if (c < 255 && r < t->incr_thr[c]) {
            c++;
            sk_raise(t, key, c);
            t->st.sketch_writes++;
            if (t->hot_bias && c >= t->hot_bias &&
                (!t->hot_capacity || t->hot_count < t->hot_capacity)) {
                bz_meta *m = &META(x)[i];
                m->lc = c;
                m->ep = t->epoch;
                rerank(t, key, log_bias(t, c), 1);
                t->st.restructures++;
                t->st.level_changes_up++;
            }
        }
        goto tick;
    }
    if (t->mode == BZ_LEARNED_LOG) {
        uint64_t r = splitmix64(&t->rng);
        /* Pre-sampling gate: incr_thr[c] <= incr_thr[0] for all c >= 0, so
         * checking r < incr_thr[0] first avoids loading cold META(x)[i]. */
        if (r < t->incr_thr[0]) {
            bz_meta *m = &META(x)[i];
            uint8_t c = lc_eff(t, m);
            /* sampled Morris increment: the only write a lookup can make */
            if (c < 255 && r < t->incr_thr[c]) {
                c++;
                m->lc = c;
                m->ep = t->epoch;
                t->st.counter_writes++;
                uint8_t nb = log_bias(t, c);
                uint8_t nh = (uint8_t)(m->hot || (t->hot_bias && c >= t->hot_bias &&
                             (!t->hot_capacity || t->hot_count < t->hot_capacity)));
                if (nb > m->bias || nh != m->hot) {
                    uint8_t old_level = level_of(t, m);
                    uint8_t new_level = level_for(t, m->geo, nb, nh);
                    if (new_level == old_level) {
                        hist_move(t, m->bias, nb);        /* same block: no restructure */
                        t->hot_count += (size_t)nh - (size_t)m->hot;
                        m->bias = nb;
                        m->hot = nh;
                        t->st.bias_only_updates++;
                    } else {
                        rerank(t, key, nb, nh);
                        t->st.restructures++;
                        t->st.level_changes_up++;
                    }
                }
            }
        }
tick:
        if (--t->epoch_left == 0) {
            t->epoch++;
            t->epoch_left = t->epoch_len;
            update_log_offset(t);
        }
        uint64_t period = t->sweep_period ? t->sweep_period
                        : (t->size > t->sweep_min ? t->size : t->sweep_min);
        if (++t->ops_since_sweep >= period) bz_sweep(t);
    }
    return x != NULL;
}

typedef struct { uint64_t key; uint8_t nb, nh; } demotion;

/* Background maintenance: apply decay to every counter, re-fit the hot
 * threshold to the capacity, demote keys that fell below it (with one
 * doubling of hysteresis). Amortised O(1) per lookup (period >= n). */
void bz_sweep(bz_tree *t) {
    if (t->mode != BZ_LEARNED_LOG || !t->root) return;
    update_log_offset(t);
    size_t cap = 256, n = 0, dcap = 64, dn = 0;
    bz_node **s = (bz_node **)malloc(cap * sizeof *s);
    demotion *d = (demotion *)malloc(dcap * sizeof *d);
    if (!s || !d) abort();
    /* pass 1: decay counters; histogram of hot scores (counters) */
    size_t shist[256] = {0}, hothist[256] = {0};
    if (t->sk) sk_decay(t);
    if (t->nexp) ms_sweep(t);
    s[n++] = t->root;
    while (n) {
        bz_node *x = s[--n];
        for (int i = 0; i < x->n; i++) {
            bz_meta *m = &META(x)[i];
            uint8_t c;
            if (t->sk && !m->hot) c = sk_est(t, KEYS(x)[i]);   /* no record write */
            else { c = lc_eff(t, m); m->lc = c; m->ep = t->epoch; }
            shist[c]++;
            if (m->hot) hothist[c]++;
        }
        for (int i = 0; i <= x->n; i++) {
            if (!CHILD(x)[i]) continue;
            if (n == cap) { cap *= 2; s = (bz_node **)realloc(s, cap * sizeof *s); if (!s) abort(); }
            s[n++] = CHILD(x)[i];
        }
    }
    recompute_beta(t, shist);
    /* hysteresis: hot keys stay while score >= beta - h; under a capacity,
     * narrow h until (#score >= beta) + (retained hot keys below beta) fits */
    unsigned h = t->hyst;
    if (t->hot_capacity && t->hot_bias) {
        size_t above = 0;
        for (unsigned b = t->hot_bias; b < 256; b++) above += shist[b];
        for (; h > 0; h--) {
            size_t kept = above;
            for (unsigned b = t->hot_bias > h ? t->hot_bias - h : 0; b < t->hot_bias; b++)
                kept += hothist[b];
            if (kept <= t->hot_capacity) break;
        }
    }
    memset(t->hist, 0, sizeof t->hist);   /* rebuilt from stored biases below */
    /* pass 2: demote */
    s[n++] = t->root;
    while (n) {
        bz_node *x = s[--n];
        for (int i = 0; i < x->n; i++) {
            bz_meta *m = &META(x)[i];
            bool cold_sk = t->sk && !m->hot;
            unsigned sc = cold_sk ? sk_est(t, KEYS(x)[i]) : m->lc;
            /* keep hot keys above the cut; under a capacity also admit
             * keys whose score reached beta (they are within the fitted set) */
            uint8_t nh = (uint8_t)(t->hot_bias &&
                         ((m->hot && sc + h >= t->hot_bias) ||
                          (t->hot_capacity && sc >= t->hot_bias)));
            uint8_t nb = log_bias(t, (int)sc);
            if (t->sk) {
                if (cold_sk && !nh) nb = m->bias;          /* stays cold: untouched */
                else if (cold_sk) { m->lc = (uint8_t)sc; m->ep = t->epoch; }  /* promote */
                else if (!nh) sk_raise(t, KEYS(x)[i], sc); /* demote: hand count back */
            }
            if (nb < m->bias || nh != m->hot) {
                uint8_t new_level = level_for(t, m->geo, nb, nh);
                if (new_level == x->level) {
                    t->hot_count += (size_t)nh - (size_t)m->hot;
                    m->bias = nb;
                    m->hot = nh;
                    t->st.bias_only_updates++;
                } else {
                    if (dn == dcap) { dcap *= 2; d = (demotion *)realloc(d, dcap * sizeof *d); if (!d) abort(); }
                    d[dn++] = (demotion){KEYS(x)[i], nb, nh};
                }
            }
            t->hist[m->bias]++;               /* biases of demotion targets fixed in rerank */
        }
        for (int i = 0; i <= x->n; i++) {
            if (!CHILD(x)[i]) continue;
            if (n == cap) { cap *= 2; s = (bz_node **)realloc(s, cap * sizeof *s); if (!s) abort(); }
            s[n++] = CHILD(x)[i];
        }
    }
    for (size_t k = 0; k < dn; k++) {
        rerank(t, d[k].key, d[k].nb, d[k].nh);
        t->st.level_changes_down++;
    }
    free(s);
    free(d);
    t->st.sweeps++;
    t->ops_since_sweep = 0;
}

int bz_level_of(const bz_tree *t, uint64_t key) {
    const bz_node *x = t->root;
    while (x) {
        int i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) return x->level;
        x = CHILD(x)[i];
    }
    return -1;
}

int bz_probe(const bz_tree *t, uint64_t key, int tmax, uint64_t *fringe_lo) {
    const bz_node *x = t->root;
    uint64_t lo = BZ_NO_KEY;
    bool done[BZ_MAX_LEVELS] = {false};
    if (tmax >= BZ_MAX_LEVELS) tmax = BZ_MAX_LEVELS - 1;
    /* Levels strictly decrease along the path, so threshold T is fixed at
     * the first node with level < T (larger T are fixed earlier). */
    while (x) {
        for (int T = 1; T <= tmax; T++)
            if (!done[T] && x->level < T) { fringe_lo[T] = lo; done[T] = true; }
        int i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) break;
        if (i > 0) lo = KEYS(x)[i - 1];
        x = CHILD(x)[i];
    }
    for (int T = 1; T <= tmax; T++) if (!done[T]) fringe_lo[T] = lo;
    return x ? x->level : -1;
}

int bz_depth_of(const bz_tree *t, uint64_t key) {
    const bz_node *x = t->root;
    int d = 0;
    while (x) {
        d++;
        int i = lower_bound(KEYS(x), x->n, key);
        if (i < x->n && KEYS(x)[i] == key) return d;
        x = CHILD(x)[i];
    }
    return 0;
}

typedef struct { const bz_node *x; uint64_t lo, hi; bool has_lo, has_hi; int parent_level; int depth; } vfr;

static bool walk(const bz_tree *t, bool check, int T, size_t *nodes, int *height,
                 size_t *keys_hi, size_t *nodes_hi) {
    size_t cap = 256, n = 0, count = 0, hot = 0;
    size_t hist[256] = {0};
    vfr *s = (vfr *)malloc(cap * sizeof *s);
    if (!s) abort();
    bool ok = true;
    *nodes = 0; *height = 0; *keys_hi = 0; *nodes_hi = 0;
    if (t->root) s[n++] = (vfr){t->root, 0, 0, false, false, 1 << 30, 1};
    while (n) {
        vfr f = s[--n];
        const bz_node *x = f.x;
        (*nodes)++;
        if (f.depth > *height) *height = f.depth;
        if (x->level >= T) { (*keys_hi) += x->n; (*nodes_hi)++; }
        if (check) {
            if (x->n == 0) ok = false;
            if (!(x->level < f.parent_level)) ok = false;
            for (int i = 0; i < x->n; i++) {
                uint64_t k = KEYS(x)[i];
                if (i > 0 && !(KEYS(x)[i - 1] < k)) ok = false;
                if ((f.has_lo && !(k > f.lo)) || (f.has_hi && !(k < f.hi))) ok = false;
                if (level_of(t, &META(x)[i]) != x->level) ok = false;
                hist[META(x)[i].bias]++;
                hot += META(x)[i].hot;
            }
        }
        count += x->n;
        for (int i = 0; i <= x->n; i++) {
            const bz_node *c = CHILD(x)[i];
            if (!c) continue;
            if (n == cap) { cap *= 2; s = (vfr *)realloc(s, cap * sizeof *s); if (!s) abort(); }
            vfr g = {c, f.lo, f.hi, f.has_lo, f.has_hi, x->level, f.depth + 1};
            if (i > 0)    { g.lo = KEYS(x)[i - 1]; g.has_lo = true; }
            if (i < x->n) { g.hi = KEYS(x)[i];     g.has_hi = true; }
            s[n++] = g;
        }
    }
    free(s);
    if (check) {
        if (hot != t->hot_count) ok = false;
        if (memcmp(hist, t->hist, sizeof hist) != 0) ok = false;
        if (t->hot_capacity && hot > t->hot_capacity) ok = false;
    }
    return ok && count == t->size;
}

bool bz_validate(const bz_tree *t) {
    size_t a, c, d; int h;
    return walk(t, true, 0, &a, &h, &c, &d);
}

void bz_shape(const bz_tree *t, int T, size_t *nodes, int *height,
              size_t *keys_at_or_above, size_t *nodes_at_or_above) {
    walk(t, false, T, nodes, height, keys_at_or_above, nodes_at_or_above);
}
