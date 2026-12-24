/*
 * bench_paper2_ablation.c — Paper 2 Comprehensive Ablation, Baselines & Sensitivity
 *
 * Part A: Symmetric 4-stage oracle-gap decomposition (both zzf and bzz)
 *   - oracle_ro           : static-window exact frequencies, pure find_ro
 *   - morris_frozen_ro    : Morris counters trained on warmup, then pure find_ro
 *                           (identical fast path to oracle_ro -> isolates estimation error)
 *   - online_no_restruct  : online RNG + Morris counter writes active, rerank disabled
 *                           (isolates counting/RNG/dirty-cache-line cost)
 *   - online_full         : full online learning + promotions + demotions
 *                           (default honest sweep_period = n for bzz)
 *
 * Part B: Direct algorithmic baselines on identical traces & seeds
 *   - btree               : order-64 B+-tree
 *   - splay               : top-down Splay tree (Sleator & Tarjan)
 *   - seidel_treap_ora    : Seidel-Aragon (1996) randomized weighted treap (log2(p) - log2(-ln U))
 *   - chen_treap_ora      : Chen et al. (ICML '25) composite-priority treap (-floor(log2(log2(1/p))) + U)
 *   - fu_skiplist_ora     : Fu et al. (ICLR '25) learning-augmented skip-list (max(0, 1+floor(log2(n*p))) + Geom(1/2))
 *   - skiplist_morris     : Online Morris-biased skip-list (same estimator as zz_fast, promote-only;
 *                           isolates BST vs skip-list geometry; NOT Aksenov et al.'s Splay-List)
 *
 * Part C: Parameter sweeps
 *   - zzf_learned: (half_life, decay_steps) on zipf0.99, zipf1.2, hotspot
 *   - bzz_learned: (band, sample_shift) on zipf0.99, zipf1.2, hotspot (honest sweep_period = n)
 *
 * Part D: Adaptive half-life selector (Fixed-Share Hedge over miniature simulations)
 *   - Non-stationary 4-phase trace: zipf1.2 -> rapid hotspot -> uniform -> zipf0.99
 *   - Compares fixed half-lives {n/16, n/4, n, 4n} vs adaptive selector
 *
 * Usage: bench_paper2_ablation [log2_n=18] [ops=1000000] [seeds=5] [out_prefix=engine/results/paper2]
 */
#include "zz_fast.h"
#include "bzz.h"
#include "btree.h"
#include "splay.h"

#include <math.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t g_rs;
static inline uint64_t rnd(void) {
    g_rs ^= g_rs >> 12; g_rs ^= g_rs << 25; g_rs ^= g_rs >> 27;
    return g_rs * 0x2545F4914F6CDD1Dull;
}
static inline double urand(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }
static inline double now_ns(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}
static void shuffle(uint64_t *a, size_t n) {
    for (size_t i = n - 1; i > 0; i--) {
        size_t j = rnd() % (i + 1);
        uint64_t t = a[i]; a[i] = a[j]; a[j] = t;
    }
}

/* =========================================================================
 * Biased Treap Baseline (covers Lin-Luo-Woodruff ICML '22 & Chen et al. ICML '25)
 *   mode 0: weighted treap with priority = -ln(U) / w (exact exponential race)
 *   mode 1: Chen et al. composite priority = (-floor(log2(log2(1/p))), U)
 *           implemented as tier * 2^32 + (uint32_t)(U * 2^32), max-heap order.
 * ========================================================================= */
typedef struct tr_node {
    uint64_t key, val;
    double   prio;       /* max-heap: parent prio >= child prio */
    uint32_t left, right;
} tr_node;

typedef struct {
    tr_node *pool;
    uint32_t cap, used, root;
    uint64_t visited;
    uint64_t rng;
} tr_tree;

static inline uint64_t sm64(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static void tr_init(tr_tree *t, size_t n, uint64_t seed) {
    memset(t, 0, sizeof *t);
    t->cap = (uint32_t)(n + 2);
    t->used = 1;
    t->pool = (tr_node *)calloc(t->cap, sizeof(tr_node));
    if (!t->pool) abort();
    t->rng = seed ? seed : 0xBEEFull;
}
static void tr_destroy(tr_tree *t) { free(t->pool); t->pool = NULL; }

static void tr_split(tr_tree *t, uint32_t x, uint64_t key, uint32_t *L, uint32_t *R) {
    tr_node *P = t->pool;
    if (!x) { *L = *R = 0; return; }
    if (P[x].key < key) {
        tr_split(t, P[x].right, key, &P[x].right, R);
        *L = x;
    } else {
        tr_split(t, P[x].left, key, L, &P[x].left);
        *R = x;
    }
}

static uint32_t tr_insert_rec(tr_tree *t, uint32_t x, uint32_t id) {
    tr_node *P = t->pool;
    if (!x) return id;
    if (P[id].prio > P[x].prio) {
        tr_split(t, x, P[id].key, &P[id].left, &P[id].right);
        return id;
    }
    if (P[id].key < P[x].key) P[x].left  = tr_insert_rec(t, P[x].left, id);
    else                      P[x].right = tr_insert_rec(t, P[x].right, id);
    return x;
}

static void tr_insert(tr_tree *t, uint64_t key, uint64_t val, double p, int mode) {
    uint32_t id = t->used++;
    double u = (double)(sm64(&t->rng) >> 11) * (1.0 / 9007199254740992.0);
    if (u < 1e-15) u = 1e-15;
    double prio;
    if (mode == 0) {
        /* Exponential race / Gumbel trick: max(log(p) - log(-ln(U))) gives
         * exact P[x beats S] = p_x / sum(p in S). */
        prio = log2(p > 1e-18 ? p : 1e-18) - log2(-log(u));
    } else {
        /* Chen et al. (ICML '25) composite priority:
         * -floor(log2(log2(1/p))) + U(0,1). */
        double lp = p < 1e-18 ? 1e-18 : (p > 0.999999 ? 0.999999 : p);
        double inv = log2(1.0 / lp);
        double tier = inv <= 1.0 ? 0.0 : -floor(log2(inv));
        prio = tier + u;
    }
    t->pool[id] = (tr_node){key, val, prio, 0, 0};
    t->root = tr_insert_rec(t, t->root, id);
}

static bool tr_find_ro(const tr_tree *t, uint64_t key, uint64_t *out) {
    const tr_node *P = t->pool;
    uint32_t cur = t->root;
    while (cur) {
        if (key < P[cur].key)      cur = P[cur].left;
        else if (P[cur].key < key) cur = P[cur].right;
        else { if (out) *out = P[cur].val; return true; }
    }
    return false;
}

static bool tr_find(tr_tree *t, uint64_t key, uint64_t *out) {
    const tr_node *P = t->pool;
    uint32_t cur = t->root;
    uint64_t v = 0;
    while (cur) {
        v++;
        if (key < P[cur].key)      cur = P[cur].left;
        else if (P[cur].key < key) cur = P[cur].right;
        else { t->visited += v; if (out) *out = P[cur].val; return true; }
    }
    t->visited += v;
    return false;
}

/* =========================================================================
 * Splay-List-style Adaptive Skip-List Baseline (Aksenov et al., DISC '20 spirit)
 *   - Geometric base height (p = 1/2), max level 28
 *   - Online sampled Morris counter promotes key upward when log-freq rises
 * ========================================================================= */
#define SL_MAX_LVL 28
typedef struct sl_node2 {
    uint64_t key, val;
    uint16_t ep;
    uint8_t  height, geo, bias, lc, pad[2];
    struct sl_node2 *next[];
} sl_node2;

typedef struct {
    sl_node2 *head;
    int       top_lvl;
    size_t    size;
    uint64_t  rng, sample_rng, skip_bits;
    int       skip_bits_left;
    uint32_t  skip_left;
    uint64_t  visited, promotions, counter_writes;
    int       log_offset;
    uint64_t  epoch_len, epoch_left;
    uint16_t  epoch;
    uint8_t   sample_shift;
    uint8_t   slack;
} spl_list;

static sl_node2 *spl_alloc(int h) {
    sl_node2 *x = (sl_node2 *)calloc(1, sizeof(sl_node2) + (size_t)h * sizeof(sl_node2 *));
    if (!x) abort();
    x->height = (uint8_t)h;
    return x;
}

static uint32_t spl_next_skip(spl_list *s) {
    uint8_t sh = s->sample_shift;
    const uint64_t mask = (1ull << sh) - 1ull;
    uint32_t skip = 1u;
    for (;;) {
        if (s->skip_bits_left < (int)sh) {
            s->skip_bits = sm64(&s->sample_rng);
            s->skip_bits_left = 64;
        }
        uint64_t c = s->skip_bits & mask;
        s->skip_bits >>= sh;
        s->skip_bits_left -= (int)sh;
        if (c == 0) return skip;
        skip++;
    }
}

static void spl_init(spl_list *s, uint64_t seed, double half_life) {
    memset(s, 0, sizeof *s);
    s->head = spl_alloc(SL_MAX_LVL);
    s->top_lvl = 1;
    s->rng = seed ? seed : 0x517A7ull;
    s->sample_rng = sm64(&s->rng) ^ 0x9E3779B97F4A7C15ull;
    s->sample_shift = 3;
    s->slack = 2;
    s->skip_left = spl_next_skip(s);
    s->epoch_len = half_life >= 1.0 ? (uint64_t)half_life : 65536u;
    s->epoch_left = s->epoch_len;
}

static void spl_destroy(spl_list *s) {
    sl_node2 *x = s->head;
    while (x) { sl_node2 *nx = x->next[0]; free(x); x = nx; }
    s->head = NULL;
}

static void spl_insert_biased(spl_list *s, uint64_t key, uint64_t val, int base_lvl) {
    sl_node2 *upd[SL_MAX_LVL];
    sl_node2 *cur = s->head;
    for (int l = s->top_lvl - 1; l >= 0; l--) {
        while (cur->next[l] && cur->next[l]->key < key) cur = cur->next[l];
        upd[l] = cur;
    }
    if (cur->next[0] && cur->next[0]->key == key) { cur->next[0]->val = val; return; }
    uint64_t r = sm64(&s->rng);
    int g = 0; while ((r & 1u) && g < SL_MAX_LVL - 2) { g++; r >>= 1; }
    int h = base_lvl + g + 1;
    if (h > SL_MAX_LVL) h = SL_MAX_LVL;
    if (h > s->top_lvl) {
        for (int l = s->top_lvl; l < h; l++) upd[l] = s->head;
        s->top_lvl = h;
    }
    sl_node2 *n = spl_alloc(h);
    n->key = key; n->val = val; n->geo = (uint8_t)g; n->ep = s->epoch;
    for (int l = 0; l < h; l++) { n->next[l] = upd[l]->next[l]; upd[l]->next[l] = n; }
    s->size++;
    double eff = 2.0 * (double)s->epoch_len / (double)(1ull << s->sample_shift);
    s->log_offset = (int)lround(log2((double)s->size / (eff > 1.0 ? eff : 1.0)));
}

static void spl_insert(spl_list *s, uint64_t key, uint64_t val) {
    spl_insert_biased(s, key, val, 0);
}

static bool spl_find_ro(const spl_list *s, uint64_t key, uint64_t *out) {
    const sl_node2 *cur = s->head;
    for (int l = s->top_lvl - 1; l >= 0; l--) {
        while (cur->next[l] && cur->next[l]->key < key) cur = cur->next[l];
    }
    cur = cur->next[0];
    if (!cur || cur->key != key) return false;
    if (out) *out = cur->val;
    return true;
}

static bool spl_find_count(spl_list *s, uint64_t key, uint64_t *out) {
    const sl_node2 *cur = s->head;
    uint64_t v = 0;
    for (int l = s->top_lvl - 1; l >= 0; l--) {
        while (cur->next[l] && cur->next[l]->key < key) { cur = cur->next[l]; v++; }
    }
    cur = cur->next[0];
    v++;
    s->visited += v;
    if (!cur || cur->key != key) return false;
    if (out) *out = cur->val;
    return true;
}

static void spl_promote(spl_list *s, uint64_t key, uint8_t new_bias) {
    sl_node2 *upd[SL_MAX_LVL];
    sl_node2 *cur = s->head;
    for (int l = s->top_lvl - 1; l >= 0; l--) {
        while (cur->next[l] && cur->next[l]->key < key) cur = cur->next[l];
        upd[l] = cur;
    }
    sl_node2 *target = cur->next[0];
    if (!target || target->key != key) return;
    int nh = (int)target->geo + (int)new_bias + 1;
    if (nh > SL_MAX_LVL) nh = SL_MAX_LVL;
    if (nh <= target->height) { target->bias = new_bias; return; }
    sl_node2 *nn = spl_alloc(nh);
    nn->key = target->key; nn->val = target->val; nn->ep = target->ep;
    nn->geo = target->geo; nn->bias = new_bias; nn->lc = target->lc;
    if (nh > s->top_lvl) {
        for (int l = s->top_lvl; l < nh; l++) upd[l] = s->head;
        s->top_lvl = nh;
    }
    for (int l = 0; l < target->height; l++) { nn->next[l] = target->next[l]; upd[l]->next[l] = nn; }
    for (int l = target->height; l < nh; l++) { nn->next[l] = upd[l]->next[l]; upd[l]->next[l] = nn; }
    free(target);
    s->promotions++;
}

static bool spl_find(spl_list *s, uint64_t key, uint64_t *out) {
    sl_node2 *cur = s->head;
    uint64_t v = 0;
    for (int l = s->top_lvl - 1; l >= 0; l--) {
        while (cur->next[l] && cur->next[l]->key < key) { cur = cur->next[l]; v++; }
    }
    cur = cur->next[0];
    v++;
    s->visited += v;
    if (!cur || cur->key != key) return false;
    if (out) *out = cur->val;
    if (--s->epoch_left == 0) {
        s->epoch++;
        s->epoch_left = s->epoch_len;
    }
    if (--s->skip_left == 0) {
        s->skip_left = spl_next_skip(s);
        uint16_t age = (uint16_t)(s->epoch - cur->ep);
        uint8_t c = age >= cur->lc ? 0 : (uint8_t)(cur->lc - age);
        uint64_t r = sm64(&s->rng);
        if (c < 60 && (r & ((1ull << c) - 1ull)) == 0) {
            c++;
            cur->lc = c;
            cur->ep = s->epoch;
            s->counter_writes++;
            if (c >= 2) {
                int b = (int)c + s->log_offset - (int)s->slack;
                if (b < 0) b = 0;
                if (b > SL_MAX_LVL - 2) b = SL_MAX_LVL - 2;
                if ((uint8_t)b > cur->bias) spl_promote(s, key, (uint8_t)b);
            }
        }
    }
    return true;
}

/* =========================================================================
 * Workload Generation
 * ========================================================================= */
enum { W_UNIFORM, W_ZIPF99, W_ZIPF12, W_HOTSPOT, W_COUNT };
static const char *wname[W_COUNT] = {"uniform", "zipf0.99", "zipf1.2", "hotspot"};

static void gen_zipf(uint64_t *out, size_t ops, const uint64_t *perm, size_t n, double theta) {
    double *cdf = (double *)malloc(n * sizeof *cdf);
    double s = 0;
    for (size_t i = 0; i < n; i++) { s += 1.0 / pow((double)(i + 1), theta); cdf[i] = s; }
    for (size_t i = 0; i < n; i++) cdf[i] /= s;
    for (size_t k = 0; k < ops; k++) {
        double u = urand();
        size_t lo = 0, hi = n - 1;
        while (lo < hi) { size_t m = (lo + hi) / 2; if (cdf[m] < u) lo = m + 1; else hi = m; }
        out[k] = perm[lo];
    }
    free(cdf);
}

static void gen_trace(int w, uint64_t *out, size_t ops, const uint64_t *perm, size_t n) {
    if (w == W_UNIFORM) { for (size_t k = 0; k < ops; k++) out[k] = perm[rnd() % n]; }
    else if (w == W_ZIPF99) gen_zipf(out, ops, perm, n, 0.99);
    else if (w == W_ZIPF12) gen_zipf(out, ops, perm, n, 1.2);
    else {
        size_t h = n / 100, phases = 8, plen = ops / phases;
        for (size_t p = 0; p < phases; p++) {
            size_t base = rnd() % n;
            size_t end = (p == phases - 1) ? ops : (p + 1) * plen;
            for (size_t k = p * plen; k < end; k++) {
                if (urand() < 0.9) out[k] = perm[(base + rnd() % h) % n];
                else               out[k] = perm[rnd() % n];
            }
        }
    }
}

/* Non-stationary 4-phase trace for adaptive half-life evaluation:
 *   Phase 0: stationary zipf1.2
 *   Phase 1: rapid shifting hotspot (4 sub-phases of 0.5% keys)
 *   Phase 2: uniform noise
 *   Phase 3: stationary zipf0.99 */
static void gen_nonstationary(uint64_t *out, size_t ops, const uint64_t *perm, size_t n) {
    size_t q = ops / 4;
    gen_zipf(out, q, perm, n, 1.2);
    size_t h = n / 200; if (h < 4) h = 4;
    size_t sub = q / 4;
    for (size_t p = 0; p < 4; p++) {
        size_t base = rnd() % n;
        size_t st = q + p * sub, en = (p == 3) ? 2 * q : st + sub;
        for (size_t k = st; k < en; k++)
            out[k] = (urand() < 0.92) ? perm[(base + rnd() % h) % n] : perm[rnd() % n];
    }
    for (size_t k = 2 * q; k < 3 * q; k++) out[k] = perm[rnd() % n];
    gen_zipf(out + 3 * q, ops - 3 * q, perm, n, 0.99);
}

static uint64_t g_sink;

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 18;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 1000000;
    int seeds = argc > 3 ? atoi(argv[3]) : 3;
    const char *prefix = argc > 4 ? argv[4] : "engine/results/paper2";
    size_t n = (size_t)1 << lg;
    size_t half = ops / 2;

    char p_abl[512], p_swp[512], p_ada[512];
    snprintf(p_abl, sizeof p_abl, "%s_ablation.csv", prefix);
    snprintf(p_swp, sizeof p_swp, "%s_sweep.csv", prefix);
    snprintf(p_ada, sizeof p_ada, "%s_adaptive.csv", prefix);

    FILE *fa = fopen(p_abl, "w");
    FILE *fs = fopen(p_swp, "w");
    FILE *fd = fopen(p_ada, "w");
    if (!fa || !fs || !fd) { perror("fopen"); return 1; }
    fprintf(fa, "workload,variant,seed,n,ops,ns_steady,visited_steady,promos_pct,demotions_pct,total_rst_pct,writes_pct\n");
    fprintf(fs, "structure,workload,param1,param2,seed,n,ops,ns_steady,visited_steady,promos_pct,demotions_pct,total_rst_pct\n");
    fprintf(fd, "policy,seed,n,ops,ns_all,visited_all,promos_pct,demotions_pct,switches,selected_hl\n");

    uint64_t *perm = (uint64_t *)malloc(n * sizeof *perm);
    uint64_t *ins = (uint64_t *)malloc(n * sizeof *ins);
    uint64_t *trace = (uint64_t *)malloc(ops * sizeof *trace);
    uint32_t *counts = (uint32_t *)malloc(n * sizeof *counts);
    uint32_t *ins_cnt = (uint32_t *)malloc(n * sizeof *ins_cnt);

    printf("Paper 2 Ablation & Baselines: n = 2^%d = %zu, ops = %zu, seeds = %d\n", lg, n, ops, seeds);

    /* ---------- Parts A & B: Symmetric Oracle-Gap Ablation + Baselines ---------- */
    enum { NVAR = 14 };
    const char *names[NVAR] = {
        "zzf_oracle_ro", "zzf_morris_frz", "zzf_online_norst", "zzf_online_full",
        "bzz_oracle_ro", "bzz_morris_frz", "bzz_online_norst", "bzz_online_full",
        "btree", "splay", "seidel_treap_ora", "chen_treap_ora", "fu_skiplist_ora", "skiplist_morris"
    };
    for (int w = 0; w < W_COUNT; w++) {
        printf("\n=== Workload: %s ===\n", wname[w]);
        double sum_ns[NVAR] = {0}, sum_vis[NVAR] = {0}, sum_pr[NVAR] = {0}, sum_dm[NVAR] = {0}, sum_wr[NVAR] = {0};
        for (int seed = 1; seed <= seeds; seed++) {
            g_rs = 0x51F091A2B3C4D5E7ull * (uint64_t)(seed * 97 + w * 13 + 1);
            for (size_t i = 0; i < n; i++) perm[i] = i;
            shuffle(perm, n);
            gen_trace(w, trace, ops, perm, n);
            memset(counts, 0, n * sizeof *counts);
            /* Static offline oracle frequencies over the measured steady-state window */
            for (size_t k = half; k < ops; k++) counts[trace[k]]++;
            for (size_t i = 0; i < n; i++) ins[i] = i;
            shuffle(ins, n);
            for (size_t i = 0; i < n; i++) ins_cnt[i] = counts[ins[i]];

            double ns[NVAR] = {0}, vis[NVAR] = {0}, pr[NVAR] = {0}, dm[NVAR] = {0}, wr[NVAR] = {0};
            uint64_t acc = 0, out = 0;
            double steady_n = (double)(ops - half);

            /* 0: zzf_oracle_ro */
            {
                zzf_tree t; zzf_init(&t, ZZF_BIASED, n, seed, (double)n);
                for (size_t i = 0; i < n; i++)
                    zzf_insert(&t, ins[i], ins[i], (double)ins_cnt[i] * (double)n / steady_n);
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { zzf_find_ro(&t, trace[k], &out); acc += out; }
                ns[0] = (now_ns() - t0) / steady_n;
                t.st.visited = 0;
                for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                vis[0] = (double)t.st.visited / steady_n;
                zzf_destroy(&t);
            }
            /* 1: zzf_morris_frozen_ro (uses identical zzf_find_ro fast path as oracle_ro!) */
            {
                zzf_tree t; zzf_init(&t, ZZF_LEARNED, n, seed, (double)n);
                for (size_t i = 0; i < n; i++) zzf_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { zzf_find_ro(&t, trace[k], &out); acc += out; }
                ns[1] = (now_ns() - t0) / steady_n;
                t.freeze_learning = true; t.st = (zzf_stats){0};
                for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                vis[1] = (double)t.st.visited / steady_n;
                zzf_destroy(&t);
            }
            /* 2: zzf_online_no_restruct (isolates sampling + Morris counter write overhead) */
            {
                zzf_tree t; zzf_init(&t, ZZF_LEARNED, n, seed, (double)n);
                for (size_t i = 0; i < n; i++) zzf_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                t.no_restruct = true; t.st = (zzf_stats){0};
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                ns[2] = (now_ns() - t0) / steady_n;
                vis[2] = (double)t.st.visited / steady_n;
                wr[2]  = 100.0 * (double)t.st.counter_writes / steady_n;
                zzf_destroy(&t);
            }
            /* 3: zzf_online_full */
            {
                zzf_tree t; zzf_init(&t, ZZF_LEARNED, n, seed, (double)n);
                for (size_t i = 0; i < n; i++) zzf_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                t.st = (zzf_stats){0};
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                ns[3] = (now_ns() - t0) / steady_n;
                vis[3] = (double)t.st.visited / steady_n;
                pr[3]  = 100.0 * (double)t.st.restructures / steady_n;
                dm[3]  = 100.0 * (double)t.st.demotions / steady_n;
                wr[3]  = 100.0 * (double)t.st.counter_writes / steady_n;
                zzf_destroy(&t);
            }
            /* 4: bzz_oracle_ro */
            {
                bz_tree t; bz_init(&t, BZ_STATIC, 5, seed, (double)n);
                for (size_t i = 0; i < n; i++)
                    bz_insert(&t, ins[i], ins[i], (double)ins_cnt[i] * (double)n / steady_n);
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { bz_find_ro(&t, trace[k], &out); acc += out; }
                ns[4] = (now_ns() - t0) / steady_n;
                memset(&t.st, 0, sizeof t.st);
                for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
                vis[4] = (double)t.st.visited / steady_n;
                bz_destroy(&t);
            }
            /* 5: bzz_morris_frozen_ro (uses identical bz_find_ro fast path as oracle_ro!) */
            {
                bz_tree t; bz_init(&t, BZ_LEARNED_LOG, 5, seed, (double)n);
                for (size_t i = 0; i < n; i++) bz_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { bz_find(&t, trace[k], &out); acc += out; }
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { bz_find_ro(&t, trace[k], &out); acc += out; }
                ns[5] = (now_ns() - t0) / steady_n;
                t.freeze_learning = true; memset(&t.st, 0, sizeof t.st);
                for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
                vis[5] = (double)t.st.visited / steady_n;
                bz_destroy(&t);
            }
            /* 6: bzz_online_no_restruct */
            {
                bz_tree t; bz_init(&t, BZ_LEARNED_LOG, 5, seed, (double)n);
                for (size_t i = 0; i < n; i++) bz_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { bz_find(&t, trace[k], &out); acc += out; }
                t.no_restruct = true; memset(&t.st, 0, sizeof t.st);
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
                ns[6] = (now_ns() - t0) / steady_n;
                vis[6] = (double)t.st.visited / steady_n;
                wr[6]  = 100.0 * (double)t.st.counter_writes / steady_n;
                bz_destroy(&t);
            }
            /* 7: bzz_online_full (honest default sweep_period = n) */
            {
                bz_tree t; bz_init(&t, BZ_LEARNED_LOG, 5, seed, (double)n);
                for (size_t i = 0; i < n; i++) bz_insert(&t, ins[i], ins[i], 1.0);
                for (size_t k = 0; k < half; k++) { bz_find(&t, trace[k], &out); acc += out; }
                memset(&t.st, 0, sizeof t.st);
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
                ns[7] = (now_ns() - t0) / steady_n;
                vis[7] = (double)t.st.visited / steady_n;
                pr[7]  = 100.0 * (double)t.st.level_changes_up / steady_n;
                dm[7]  = 100.0 * (double)t.st.level_changes_down / steady_n;
                wr[7]  = 100.0 * (double)t.st.counter_writes / steady_n;
                bz_destroy(&t);
            }
            /* 8: btree */
            {
                bt_tree t; bt_init(&t);
                for (size_t i = 0; i < n; i++) bt_insert(&t, ins[i], ins[i]);
                t.visited = 0;
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) acc += *bt_find(&t, trace[k]);
                ns[8] = (now_ns() - t0) / steady_n;
                vis[8] = (double)t.visited / steady_n;
                bt_destroy(&t);
            }
            /* 9: splay */
            {
                sp_tree t; sp_init(&t);
                for (size_t i = 0; i < n; i++) sp_insert(&t, ins[i], ins[i]);
                for (size_t k = 0; k < half; k++) acc += *sp_find(&t, trace[k]);
                t.visited = t.restructures = 0;
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) acc += *sp_find(&t, trace[k]);
                ns[9] = (now_ns() - t0) / steady_n;
                vis[9] = (double)t.visited / steady_n;
                pr[9]  = 100.0 * (double)t.restructures / steady_n;
                wr[9]  = pr[9];
                sp_destroy(&t);
            }
            /* 10: seidel_treap_ora (Seidel-Aragon 1996 randomized weighted treap) */
            {
                tr_tree t; tr_init(&t, n, seed);
                for (size_t i = 0; i < n; i++) {
                    double p = ins_cnt[i] ? (double)ins_cnt[i] / steady_n : 0.5 / steady_n;
                    tr_insert(&t, ins[i], ins[i], p, 0);
                }
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { tr_find_ro(&t, trace[k], &out); acc += out; }
                ns[10] = (now_ns() - t0) / steady_n;
                t.visited = 0;
                for (size_t k = half; k < ops; k++) { tr_find(&t, trace[k], &out); acc += out; }
                vis[10] = (double)t.visited / steady_n;
                tr_destroy(&t);
            }
            /* 11: chen_treap_ora (Chen et al. ICML '25 composite-priority treap) */
            {
                tr_tree t; tr_init(&t, n, seed);
                for (size_t i = 0; i < n; i++) {
                    double p = ins_cnt[i] ? (double)ins_cnt[i] / steady_n : 0.5 / steady_n;
                    tr_insert(&t, ins[i], ins[i], p, 1);
                }
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { tr_find_ro(&t, trace[k], &out); acc += out; }
                ns[11] = (now_ns() - t0) / steady_n;
                t.visited = 0;
                for (size_t k = half; k < ops; k++) { tr_find(&t, trace[k], &out); acc += out; }
                vis[11] = (double)t.visited / steady_n;
                tr_destroy(&t);
            }
            /* 12: fu_skiplist_ora (Fu et al. ICLR '25 learning-augmented skip-list) */
            {
                spl_list t; spl_init(&t, seed, (double)n);
                for (size_t i = 0; i < n; i++) {
                    double np = (double)ins_cnt[i] * (double)n / steady_n;
                    int bl = (np >= 1.0) ? (1 + (int)floor(log2(np))) : 0;
                    if (bl > SL_MAX_LVL - 2) bl = SL_MAX_LVL - 2;
                    spl_insert_biased(&t, ins[i], ins[i], bl);
                }
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { spl_find_ro(&t, trace[k], &out); acc += out; }
                ns[12] = (now_ns() - t0) / steady_n;
                t.visited = 0;
                for (size_t k = half; k < ops; k++) { spl_find_count(&t, trace[k], &out); acc += out; }
                vis[12] = (double)t.visited / steady_n;
                spl_destroy(&t);
            }
            /* 13: skiplist_morris (online Morris-biased skip-list, promote-only ablation) */
            {
                spl_list t; spl_init(&t, seed, (double)n);
                for (size_t i = 0; i < n; i++) spl_insert(&t, ins[i], ins[i]);
                for (size_t k = 0; k < half; k++) { spl_find(&t, trace[k], &out); acc += out; }
                t.visited = t.promotions = t.counter_writes = 0;
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { spl_find(&t, trace[k], &out); acc += out; }
                ns[13] = (now_ns() - t0) / steady_n;
                vis[13] = (double)t.visited / steady_n;
                pr[13]  = 100.0 * (double)t.promotions / steady_n;
                wr[13]  = 100.0 * (double)t.counter_writes / steady_n;
                spl_destroy(&t);
            }

            g_sink += acc;
            for (int i = 0; i < NVAR; i++) {
                fprintf(fa, "%s,%s,%d,%zu,%zu,%.2f,%.3f,%.4f,%.4f,%.4f,%.4f\n",
                        wname[w], names[i], seed, n, ops, ns[i], vis[i], pr[i], dm[i], pr[i] + dm[i], wr[i]);
                sum_ns[i] += ns[i]; sum_vis[i] += vis[i]; sum_pr[i] += pr[i]; sum_dm[i] += dm[i]; sum_wr[i] += wr[i];
            }
        }
        printf("  %-17s %8s %8s %8s %8s %8s %8s\n", "variant", "ns/op", "visits", "promo%", "demot%", "tot_rst%", "write%");
        for (int i = 0; i < NVAR; i++) {
            printf("  %-17s %8.1f %8.2f %7.3f%% %7.3f%% %7.3f%% %7.3f%%\n",
                   names[i], sum_ns[i] / seeds, sum_vis[i] / seeds,
                   sum_pr[i] / seeds, sum_dm[i] / seeds,
                   (sum_pr[i] + sum_dm[i]) / seeds, sum_wr[i] / seeds);
        }
        fflush(stdout); fflush(fa);
    }

    /* ---------- Part C: Parameter Sensitivity Sweep ---------- */
    printf("\n=== Part C: Parameter Sweep (seed=1) ===\n");
    const int sw_ws[] = {W_ZIPF99, W_ZIPF12, W_HOTSPOT};
    for (int wi = 0; wi < 3; wi++) {
        int w = sw_ws[wi];
        g_rs = 0xCAFEBABE1234ull + (uint64_t)w * 31;
        for (size_t i = 0; i < n; i++) perm[i] = i;
        shuffle(perm, n);
        gen_trace(w, trace, ops, perm, n);
        for (size_t i = 0; i < n; i++) ins[i] = i;
        shuffle(ins, n);

        /* zzf_learned sweep: half_life_div in {8, 4, 1}, decay_steps in {2, 8, 32} */
        const int hl_divs[] = {8, 4, 1};
        const int dsteps[] = {2, 8, 32};
        for (int hi = 0; hi < 3; hi++) {
            for (int di = 0; di < 3; di++) {
                zzf_tree t; zzf_init(&t, ZZF_LEARNED, n, 1, (double)n / (double)hl_divs[hi]);
                zzf_set_config(&t, 3, (uint8_t)dsteps[di], 2);
                for (size_t i = 0; i < n; i++) zzf_insert(&t, ins[i], ins[i], 1.0);
                uint64_t out = 0, acc = 0;
                for (size_t k = 0; k < half; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                t.st = (zzf_stats){0};
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
                double ns = (now_ns() - t0) / (ops - half);
                double vis = (double)t.st.visited / (ops - half);
                double pr = 100.0 * (double)t.st.restructures / (ops - half);
                double dm = 100.0 * (double)t.st.demotions / (ops - half);
                g_sink += acc;
                fprintf(fs, "zzf_learned,%s,n/%d,d=%d,1,%zu,%zu,%.2f,%.3f,%.4f,%.4f,%.4f\n",
                        wname[w], hl_divs[hi], dsteps[di], n, ops, ns, vis, pr, dm, pr + dm);
                printf("  zzf %-8s hl=n/%-2d d=%-2d -> %6.1f ns, %5.2f vis, tot_rst=%.3f%%\n",
                       wname[w], hl_divs[hi], dsteps[di], ns, vis, pr + dm);
                zzf_destroy(&t);
            }
        }
        /* bzz_learned sweep: band in {4, 5, 6}, sample_shift in {2, 3, 4, 5} */
        const unsigned bands[] = {4, 5, 6};
        const uint8_t shifts[] = {2, 3, 4, 5};
        for (int bi = 0; bi < 3; bi++) {
            for (int si = 0; si < 4; si++) {
                bz_tree t; bz_init(&t, BZ_LEARNED_LOG, bands[bi], 1, (double)n);
                bz_configure(&t, shifts[si], 2);
                for (size_t i = 0; i < n; i++) bz_insert(&t, ins[i], ins[i], 1.0);
                uint64_t out = 0, acc = 0;
                for (size_t k = 0; k < half; k++) { bz_find(&t, trace[k], &out); acc += out; }
                memset(&t.st, 0, sizeof t.st);
                double t0 = now_ns();
                for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
                double ns = (now_ns() - t0) / (ops - half);
                double vis = (double)t.st.visited / (ops - half);
                double pr = 100.0 * (double)t.st.level_changes_up / (ops - half);
                double dm = 100.0 * (double)t.st.level_changes_down / (ops - half);
                g_sink += acc;
                fprintf(fs, "bzz_learned,%s,b=%u,s=%u,1,%zu,%zu,%.2f,%.3f,%.4f,%.4f,%.4f\n",
                        wname[w], bands[bi], shifts[si], n, ops, ns, vis, pr, dm, pr + dm);
                printf("  bzz %-8s b=%u s=%u   -> %6.1f ns, %5.2f vis, tot_rst=%.3f%%\n",
                       wname[w], bands[bi], shifts[si], ns, vis, pr + dm);
                bz_destroy(&t);
            }
        }
    }

    /* ---------- Part D: Adaptive Half-Life Selector on Non-Stationary Trace ---------- */
    printf("\n=== Part D: Adaptive Half-Life Selector (4-phase non-stationary, hot_cap=2%%) ===\n");
    const double hl_mult[] = {1.0/16.0, 1.0/4.0, 1.0, 4.0};
    const char *hl_names[] = {"fixed_n/16", "fixed_n/4", "fixed_n", "fixed_4n", "adaptive_hedge"};
    for (int seed = 1; seed <= seeds; seed++) {
        g_rs = 0xDEADBEEFCAFEull * (uint64_t)seed;
        for (size_t i = 0; i < n; i++) perm[i] = i;
        shuffle(perm, n);
        gen_nonstationary(trace, ops, perm, n);
        for (size_t i = 0; i < n; i++) ins[i] = i;
        shuffle(ins, n);

        double hls[4];
        for (int j = 0; j < 4; j++) hls[j] = (double)n * hl_mult[j];

        for (int p = 0; p < 5; p++) {
            bz_tree t;
            double hl = p < 4 ? hls[p] : hls[2];
            bz_init(&t, BZ_LEARNED_LOG, 5, seed, hl);
            t.hot_capacity = n / 50; /* 2% hot tier */
            bz_enable_sketch(&t, t.hot_capacity * 2);
            t.sweep_period = n / 2;
            for (size_t i = 0; i < n; i++) bz_insert(&t, ins[i], ins[i], 1.0);
            if (p == 4) bz_enable_adaptive(&t, 1024, hls, 4);
            uint64_t out = 0, acc = 0;
            double t0 = now_ns();
            for (size_t k = 0; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
            double ns = (now_ns() - t0) / ops;
            double vis = (double)t.st.visited / ops;
            double pr = 100.0 * (double)t.st.level_changes_up / ops;
            double dm = 100.0 * (double)t.st.level_changes_down / ops;
            double hot_pct = 100.0 * (double)t.hot_count / (double)n;
            g_sink += acc;
            fprintf(fd, "%s,%d,%zu,%zu,%.2f,%.3f,%.4f,%.4f,%llu,%llu\n",
                    hl_names[p], seed, n, ops, ns, vis, pr, dm,
                    (unsigned long long)t.st.expert_switches,
                    (unsigned long long)t.epoch_len);
            printf("  seed=%d %-15s -> %6.1f ns, %5.2f vis, promo=%.3f%%, demot=%.3f%%, sw=%llu, end_hl=%llu (hot=%.1f%%)\n",
                   seed, hl_names[p], ns, vis, pr, dm,
                   (unsigned long long)t.st.expert_switches,
                   (unsigned long long)t.epoch_len, hot_pct);
            bz_destroy(&t);
        }
    }

    fclose(fa); fclose(fs); fclose(fd);
    free(perm); free(ins); free(trace); free(counts); free(ins_cnt);
    fprintf(stderr, "(sink %llu)\n", (unsigned long long)(g_sink & 1));
    printf("\nSaved: %s, %s, %s\n", p_abl, p_swp, p_ada);
    return 0;
}
