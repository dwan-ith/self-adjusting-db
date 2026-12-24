/*
 * sim_tier.c — ROUGH Phase-4 test: does "rank = tier" use a DRAM budget as
 * well as record-granular tiering (2-Tree) and a page buffer pool (B+-tree)?
 *
 * This is an I/O-MODEL SIMULATION, not a run of LeanStore or 2-Tree code.
 * Every scheme sees the same trace and the same DRAM budget; we count page
 * reads (I/O per lookup) and record migrations (write I/O per lookup).
 *
 * Model
 *   records: n keys, R = 128 B each (8 B key + 120 B payload); page = 4 KB
 *   = 32 records. Popularity is scattered over keys by a random permutation.
 *   Budget M = pct% of the data size (n * R).
 *
 *   btree_lru   B+-tree; leaves are pages of 32 consecutive keys; inner nodes
 *               (16 B per leaf) charged to M; rest is an LRU page cache.
 *   twotree     2-Tree approximation: hot store of records (R + 32 B index
 *               entry each) with CLOCK eviction and sampled promotion
 *               (prob p) on cold reads, over the same B+-tree pages + LRU.
 *               Best (alpha = hot share of M, p) per budget is reported:
 *               tuned in the BASELINE's favour.
 *   rt_*        rank = tier on the blocked zip-zip tree (band b):
 *               nodes with level >= T are the DRAM tier, charged
 *               keys*(R + 16) + nodes*16 B; every fringe subtree below the cut
 *               is stored in pages of 32 consecutive key slots anchored at the
 *               fringe's left separator; the rest of M is an LRU page cache.
 *               Best T per budget reported. rt_learned uses online Morris
 *               counters; rt_oracle static true frequencies; rt_plain no bias.
 *               Migration writes = records crossing the T boundary.
 *   rt_hot_*    rank = (hot bit, geo + bias): the hot class is the DRAM tier,
 *               sized to alpha * (M - fences - sketch), best alpha per budget.
 *               Learned: hot keys keep Morris counters in their (DRAM) record;
 *               cold keys are counted in a decayed count-min sketch in DRAM
 *               (BZ_SK_ROWS x 2*cap bytes, charged to M), so lookups never
 *               write cold records. Any counter update that does land on a
 *               cold record (in-record mode, skf = 0) marks its page dirty
 *               and costs one write I/O when the page is evicted.
 *
 * usage: sim_tier [lg_n] [ops] [out.csv] [half_life/n=1] [sweep/n=0.5]
 *                 [workload|all] [sample_shift=0] [sketch_factor=2]
 *   ideal       static record cache holding the M/R most frequent records
 *               (true counts, zero index overhead): a lower bound for static
 *               record-granular placement.
 *
 * Phases: ops split in 3: learn (trees adapt) | warm caches | MEASURE.
 *
 * usage: sim_tier [log2_n=20] [ops=4000000] [out.csv]
 */
#include "bzz.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC 128.0
#define PAGE 4096.0
#define PER_PAGE 32
#define NB 5
static const double budget_pct[NB] = {1, 2, 5, 10, 20};
#define TMAX 3
#define BAND 5
int cmpd(const void *a, const void *b);

/* ---------------- RNG / workloads ---------------- */

static uint64_t rs;
static uint64_t rnd(void) { rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27; return rs * 0x2545F4914F6CDD1Dull; }
static double urand(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }

enum { W_UNIFORM, W_ZIPF08, W_ZIPF099, W_ZIPF12, W_HOTSPOT, W_COUNT };
static const char *wname[W_COUNT] = {"uniform", "zipf0.8", "zipf0.99", "zipf1.2", "hotspot"};

static void gen_zipf(uint64_t *out, size_t ops, const uint64_t *perm, size_t n, double theta) {
    double *cdf = malloc(n * sizeof *cdf), s = 0;
    for (size_t i = 0; i < n; i++) { s += 1.0 / pow((double)(i + 1), theta); cdf[i] = s; }
    for (size_t k = 0; k < ops; k++) {
        double u = urand() * s; size_t lo = 0, hi = n - 1;
        while (lo < hi) { size_t m = (lo + hi) / 2; if (cdf[m] < u) lo = m + 1; else hi = m; }
        out[k] = perm[lo];
    }
    free(cdf);
}

static void gen_trace(int w, uint64_t *out, size_t ops, const uint64_t *perm, size_t n) {
    switch (w) {
    case W_UNIFORM: for (size_t k = 0; k < ops; k++) out[k] = perm[rnd() % n]; break;
    case W_ZIPF08:  gen_zipf(out, ops, perm, n, 0.8); break;
    case W_ZIPF099: gen_zipf(out, ops, perm, n, 0.99); break;
    case W_ZIPF12:  gen_zipf(out, ops, perm, n, 1.2); break;
    case W_HOTSPOT: {
        size_t h = n / 100, phases = 8, plen = ops / phases;
        for (size_t p = 0; p < phases; p++) {
            size_t base = rnd() % n, end = (p == phases - 1) ? ops : (p + 1) * plen;
            for (size_t k = p * plen; k < end; k++)
                out[k] = (urand() < 0.9) ? perm[(base + rnd() % h) % n] : perm[rnd() % n];
        }
        break;
    }
    }
}

/* ---------------- LRU page cache (hash + doubly linked list) ---------------- */

typedef struct {
    size_t cap, size, mask;
    uint64_t *key; int32_t *prev, *next; int32_t head, tail, freelist;
    int32_t *ht;                 /* open addressing: node index + 1, 0 = empty */
    uint8_t *dirty;              /* page modified in DRAM since it was read    */
    uint64_t hits, misses, writebacks;
} lru;

static uint64_t mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; return x ^ (x >> 33); }

static void lru_init(lru *c, size_t cap) {
    memset(c, 0, sizeof *c);
    c->cap = cap;
    if (cap == 0) return;
    size_t hs = 1; while (hs < cap * 2 + 2) hs <<= 1;
    c->mask = hs - 1;
    c->ht = calloc(hs, sizeof *c->ht);
    c->key = malloc(cap * sizeof *c->key);
    c->prev = malloc(cap * sizeof *c->prev);
    c->next = malloc(cap * sizeof *c->next);
    c->dirty = calloc(cap, 1);
    c->head = c->tail = -1;
    for (size_t i = 0; i < cap; i++) c->next[i] = i + 1 < cap ? (int32_t)(i + 1) : -1;
    c->freelist = 0;
}
static void lru_free(lru *c) { free(c->ht); free(c->key); free(c->prev); free(c->next); free(c->dirty); }

static size_t ht_find(const lru *c, uint64_t k) {
    size_t h = mix(k) & c->mask;
    while (c->ht[h] && c->key[c->ht[h] - 1] != k) h = (h + 1) & c->mask;
    return h;
}
static void ht_delete(lru *c, size_t h) {        /* backward-shift deletion */
    size_t i = h;
    c->ht[i] = 0;
    for (size_t j = (i + 1) & c->mask; c->ht[j]; j = (j + 1) & c->mask) {
        size_t home = mix(c->key[c->ht[j] - 1]) & c->mask;
        if (((j - home) & c->mask) >= ((j - i) & c->mask)) { c->ht[i] = c->ht[j]; c->ht[j] = 0; i = j; }
    }
}
static void unlink_node(lru *c, int32_t x) {
    if (c->prev[x] >= 0) c->next[c->prev[x]] = c->next[x]; else c->head = c->next[x];
    if (c->next[x] >= 0) c->prev[c->next[x]] = c->prev[x]; else c->tail = c->prev[x];
}
static void push_front(lru *c, int32_t x) {
    c->prev[x] = -1; c->next[x] = c->head;
    if (c->head >= 0) c->prev[c->head] = x;
    c->head = x;
    if (c->tail < 0) c->tail = x;
}
/* Mark a resident page dirty; with no cache every modification is a write. */
static void lru_mark_dirty(lru *c, uint64_t k, int count) {
    if (c->cap == 0) { if (count) c->writebacks++; return; }
    size_t h = ht_find(c, k);
    if (c->ht[h]) c->dirty[c->ht[h] - 1] = 1;
}
/* returns 1 on miss (an I/O), 0 on hit */
static int lru_access(lru *c, uint64_t k, int count) {
    if (c->cap == 0) { if (count) c->misses++; return 1; }
    size_t h = ht_find(c, k);
    if (c->ht[h]) {
        int32_t x = c->ht[h] - 1;
        unlink_node(c, x); push_front(c, x);
        if (count) c->hits++;
        return 0;
    }
    int32_t x;
    if (c->size == c->cap) {
        x = c->tail;
        if (c->dirty[x] && count) c->writebacks++;   /* dirty eviction = write I/O */
        c->dirty[x] = 0;
        unlink_node(c, x);
        ht_delete(c, ht_find(c, c->key[x]));
        h = ht_find(c, k);
    } else {
        x = c->freelist; c->freelist = c->next[x]; c->size++;
    }
    c->key[x] = k;
    c->ht[h] = x + 1;
    push_front(c, x);
    if (count) c->misses++;
    return 1;
}

/* ---------------- 2-Tree approximation ---------------- */

#define NA 4
#define NP 2
static const double alphas[NA] = {0.25, 0.5, 0.75, 0.9};
static const double probs[NP] = {0.01, 0.1};

typedef struct {
    size_t hcap, hused, hand;
    uint64_t *slot_key; uint8_t *ref; int32_t *slot_of;
    lru pages;
    double p;
    uint64_t hot_hits, writes, lookups;
} twotree;

static void tt_init(twotree *t, size_t n, size_t hcap, size_t page_cap, double p) {
    memset(t, 0, sizeof *t);
    t->hcap = hcap; t->p = p;
    t->slot_key = malloc((hcap + 1) * sizeof *t->slot_key);
    t->ref = calloc(hcap + 1, 1);
    t->slot_of = malloc(n * sizeof *t->slot_of);
    for (size_t i = 0; i < n; i++) t->slot_of[i] = -1;
    lru_init(&t->pages, page_cap);
}
static void tt_free(twotree *t) { free(t->slot_key); free(t->ref); free(t->slot_of); lru_free(&t->pages); }

static void tt_access(twotree *t, uint64_t key, int count) {
    if (count) t->lookups++;
    int32_t s = t->slot_of[key];
    if (s >= 0) { t->ref[s] = 1; if (count) t->hot_hits++; return; }
    lru_access(&t->pages, key / PER_PAGE, count);
    if (t->hcap == 0 || urand() >= t->p) return;
    size_t slot;
    if (t->hused < t->hcap) slot = t->hused++;
    else {
        while (t->ref[t->hand]) { t->ref[t->hand] = 0; t->hand = (t->hand + 1) % t->hcap; }
        slot = t->hand;
        t->slot_of[t->slot_key[slot]] = -1;          /* demote: dirty cold page */
        if (count) t->writes++;
        t->hand = (t->hand + 1) % t->hcap;
    }
    t->slot_key[slot] = key; t->ref[slot] = 1; t->slot_of[key] = (int32_t)slot;
    if (count) t->writes++;                          /* promote: record leaves page */
}

/* ---------------- main ---------------- */

#define NEXP 4
/* bytes of the half-life selector's sample table (mirrors bz_enable_adaptive) */
static size_t ada_bytes(size_t n, size_t sample, int k) {
    if (sample < 64) sample = 64;
    size_t rate = n > sample ? (n + sample - 1) / sample : 1;
    size_t expect = n / rate + 64, cap = 64;
    while (3 * cap < 4 * expect) cap <<= 1;
    return cap * (8 + (size_t)k + 1);
}

typedef struct { double io, wr, mem_mb; char cfg[64]; } best;

static void set_best(best *b, double io, double wr, double mem, const char *cfg) {
    if (b->cfg[0] == 0 || io < b->io) { b->io = io; b->wr = wr; b->mem_mb = mem; snprintf(b->cfg, sizeof b->cfg, "%s", cfg); }
}

static double top_bytes(const bz_tree *t, int T) {
    size_t nodes, kh, nh; int h;
    bz_shape(t, T, &nodes, &h, &kh, &nh);
    return (double)kh * (REC + 16.0) + (double)nh * 16.0;
}

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 20;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 4000000;
    const char *out = argc > 3 ? argv[3] : "results/sim_tier.csv";
    double hl_frac = argc > 4 ? atof(argv[4]) : 1.0;     /* decay half-life / n   */
    double sw_frac = argc > 5 ? atof(argv[5]) : 0.5;     /* sweep period / n      */
    const char *only = argc > 6 && strcmp(argv[6], "all") != 0 ? argv[6] : NULL; /* one workload */
    int samp = argc > 7 ? atoi(argv[7]) : 0;             /* access sampling 2^-samp  */
    double skf = argc > 8 ? atof(argv[8]) : 2;           /* cold sketch width / hot cap (0 = in-record counters) */
    size_t ada = argc > 9 ? (size_t)atoll(argv[9]) : 0;  /* adaptive half-life: sampled keys (0 = fixed) */
    size_t n = (size_t)1 << lg;
    size_t A = ops / 3, B = 2 * ops / 3;              /* learn | warm | measure */
    double data = (double)n * REC;
    double inner = (double)(n / PER_PAGE) * 16.0 * 1.05;

    uint64_t *perm = malloc(n * sizeof *perm), *trace = malloc(ops * sizeof *trace), *ins = malloc(n * sizeof *ins);
    uint32_t *cnt = malloc(n * sizeof *cnt);
    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "workload,budget_pct,scheme,read_io_per_lookup,write_io_per_lookup,dram_mb_used,config\n");
    printf("n = 2^%d records x %.0f B = %.0f MB; %zu ops (measure last third)\n", lg, REC, data / 1e6, ops);

    for (int w = 0; w < W_COUNT; w++) {
        if (only && strcmp(only, wname[w]) != 0) continue;
        rs = 0x1234567ull + 977ull * (uint64_t)w;
        for (size_t i = 0; i < n; i++) perm[i] = i;
        for (size_t i = n - 1; i > 0; i--) { size_t j = rnd() % (i + 1); uint64_t t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
        gen_trace(w, trace, ops, perm, n);
        memset(cnt, 0, n * sizeof *cnt);
        for (size_t k = 0; k < ops; k++) cnt[trace[k]]++;
        for (size_t i = 0; i < n; i++) ins[i] = i;
        for (size_t i = n - 1; i > 0; i--) { size_t j = rnd() % (i + 1); uint64_t t = ins[i]; ins[i] = ins[j]; ins[j] = t; }
        size_t measured = ops - B;

        best res[NB][8];
        memset(res, 0, sizeof res);
        enum { R_BTREE, R_2TREE, R_LEARN, R_ORACLE, R_PLAIN, R_HOT_LEARN, R_HOT_ORACLE, R_IDEAL, R_N };
        const char *rname[R_N] = {"btree_lru", "twotree_best", "rt_learned", "rt_oracle", "rt_plain",
                                  "rt_hot_learned", "rt_hot_oracle", "ideal_static"};

        /* --- ideal static record cache --- */
        {
            uint32_t *sorted = malloc(n * sizeof *sorted);
            memcpy(sorted, cnt, n * sizeof *sorted);
            qsort(sorted, n, sizeof *sorted, cmpd);
            for (int bi = 0; bi < NB; bi++) {
                double M = data * budget_pct[bi] / 100.0;
                size_t k = (size_t)(M / REC);
                if (k > n) k = n;
                uint32_t thr = k ? sorted[k - 1] : UINT32_MAX;
                /* records with count > thr are cached; ties approximated */
                uint64_t miss = 0;
                for (size_t q = B; q < ops; q++) if (cnt[trace[q]] < thr) miss++;
                set_best(&res[bi][R_IDEAL], (double)miss / measured, 0, M / 1e6, "top-M/R by true count");
            }
            free(sorted);
        }

        /* --- B+-tree + LRU --- */
        for (int bi = 0; bi < NB; bi++) {
            double M = data * budget_pct[bi] / 100.0;
            double avail = M - inner;
            lru c; lru_init(&c, avail > 0 ? (size_t)(avail / PAGE) : 0);
            for (size_t q = 0; q < ops; q++) lru_access(&c, trace[q] / PER_PAGE, q >= B);
            char cfg[64]; snprintf(cfg, sizeof cfg, "pages=%zu", c.cap);
            set_best(&res[bi][R_BTREE], (double)c.misses / measured, 0, M / 1e6, cfg);
            lru_free(&c);
        }

        /* --- 2-Tree approximation: best (alpha, p) per budget --- */
        for (int bi = 0; bi < NB; bi++) {
            double M = data * budget_pct[bi] / 100.0;
            for (int a = 0; a < NA; a++) for (int pi = 0; pi < NP; pi++) {
                size_t hcap = (size_t)(alphas[a] * M / (REC + 32.0));
                double rest = M - (double)hcap * (REC + 32.0) - inner;
                twotree t; tt_init(&t, n, hcap, rest > 0 ? (size_t)(rest / PAGE) : 0, probs[pi]);
                for (size_t q = 0; q < ops; q++) tt_access(&t, trace[q], q >= B);
                char cfg[64]; snprintf(cfg, sizeof cfg, "alpha=%.2f p=%.2f", alphas[a], probs[pi]);
                set_best(&res[bi][R_2TREE], (double)t.pages.misses / measured, (double)t.writes / measured, M / 1e6, cfg);
                tt_free(&t);
            }
        }

        /* --- rank = tier variants ---
         * rt_learned/oracle/plain: tier = {level >= T}, T in 1..3 (probabilistic
         *   membership: rank = geo + bias). Fringe subtrees ~1 page, no fence index.
         * rt_hot_learned/oracle: rank = (hot bit, geo + bias); the hot class is
         *   the DRAM tier (level >= BZ_HOT_BASE), sized to alpha * (M - fences):
         *   learned -> engine re-fits beta each sweep to hot_capacity;
         *   oracle  -> beta fitted once from true counts. Cold region is laid
         *   out in key-range pages between hot keys and needs a fence index
         *   (charged like B+-tree inner nodes). Best alpha per budget reported,
         *   the same tuning the 2-Tree baseline gets. */
        static const double halphas[3] = {0.5, 0.75, 0.9};
        typedef struct { int rid; bz_mode_t mode; int oracle; double alpha; int bi; } rtcfg;
        rtcfg cfgs[64]; int ncfg = 0;
        cfgs[ncfg++] = (rtcfg){R_LEARN, BZ_LEARNED_LOG, 0, 0, -1};
        cfgs[ncfg++] = (rtcfg){R_ORACLE, BZ_STATIC, 1, 0, -1};
        cfgs[ncfg++] = (rtcfg){R_PLAIN, BZ_STATIC, 0, 0, -1};
        for (int bi = 0; bi < NB; bi++) for (int a = 0; a < 3; a++) {
            cfgs[ncfg++] = (rtcfg){R_HOT_LEARN, BZ_LEARNED_LOG, 0, halphas[a], bi};
            cfgs[ncfg++] = (rtcfg){R_HOT_ORACLE, BZ_STATIC, 1, halphas[a], bi};
        }
        for (int ci = 0; ci < ncfg; ci++) {
            rtcfg c = cfgs[ci];
            int Ts[TMAX], nT = 0;
            double fixed = 0;                                 /* fence index for cold pages */
            bool hot = c.alpha > 0;
            if (hot) { Ts[nT++] = BZ_HOT_BASE; fixed = inner; }
            else for (int T = 1; T <= TMAX; T++) Ts[nT++] = T;
            int tmax = Ts[nT - 1];

            bz_tree t;
            bz_init(&t, c.mode, BAND, 11, hl_frac * (double)n);
            t.sweep_period = (uint64_t)(sw_frac * (double)n);
            bz_configure(&t, (uint8_t)samp, 2);
            if (hot) {
                double M = data * budget_pct[c.bi] / 100.0;
                double room = M - inner;
                size_t cap = room > 0 ? (size_t)(c.alpha * room / (REC + 16.0)) : 0;
                if (!c.oracle && skf > 0 && cap > 0) {
                    /* the sketch is DRAM too: charge it, then re-size the hot set */
                    bz_enable_sketch(&t, (size_t)(skf * (double)cap));
                    double skb = (double)(BZ_SK_ROWS * t.sk_width);
                    fixed += skb;
                    room -= skb;
                    cap = room > 0 ? (size_t)(c.alpha * room / (REC + 16.0)) : 0;
                }
                if (!c.oracle && ada > 0 && cap > 0) {
                    /* the half-life selector's sample table is DRAM too */
                    double ab = (double)ada_bytes(n, ada, NEXP);
                    fixed += ab;
                    room -= ab;
                    cap = room > 0 ? (size_t)(c.alpha * room / (REC + 16.0)) : 0;
                }
                if (cap == 0) { bz_destroy(&t); continue; }
                if (!c.oracle) t.hot_capacity = cap;
                else {
                    /* fit beta to true counts: largest hot set <= cap */
                    size_t h[256] = {0};
                    for (size_t i = 0; i < n; i++) {
                        double w = (double)cnt[i];   /* absolute: no clamp at the mean */
                        unsigned fb = w > 1.0 ? (unsigned)floor(log2(w) * (double)(1u << t.res_shift)) : 0;
                        h[fb > 255 ? 255 : fb]++;
                    }
                    size_t above = 0; unsigned beta = 256;
                    for (int b = 255; b >= 1; b--) { if (above + h[b] > cap) break; above += h[b]; beta = (unsigned)b; }
                    t.hot_bias = beta > 255 ? 255 : (uint8_t)beta;
                }
            }
            for (size_t i = 0; i < n; i++) {
                double wgt = !c.oracle ? 1.0
                           : hot ? (double)cnt[ins[i]]
                                 : (double)cnt[ins[i]] * (double)n / (double)ops;
                bz_insert(&t, ins[i], ins[i], wgt);
            }
            if (hot && !c.oracle && ada > 0) {
                const double hls[NEXP] = {n / 16.0, n / 4.0, (double)n, 4.0 * n};
                bz_enable_adaptive(&t, ada, hls, NEXP);
                if (bz_adaptive_bytes(&t) != ada_bytes(n, ada, NEXP)) { fprintf(stderr, "ada bytes mismatch\n"); exit(1); }
            }
            for (size_t q = 0; q < A; q++) bz_find(&t, trace[q], NULL);       /* learn */
            double tb[TMAX];
            lru caches[TMAX][NB];
            bool feas[TMAX][NB];
            for (int j = 0; j < nT; j++) {
                tb[j] = top_bytes(&t, Ts[j]) + fixed;
                for (int bi = 0; bi < NB; bi++) {
                    double M = data * budget_pct[bi] / 100.0;
                    feas[j][bi] = tb[j] <= M && (!hot || bi == c.bi);
                    lru_init(&caches[j][bi], feas[j][bi] ? (size_t)((M - tb[j]) / PAGE) : 0);
                }
            }
            uint64_t cross0[TMAX] = {0};
            uint64_t fl[BZ_MAX_LEVELS];
            for (size_t q = A; q < ops; q++) {
                if (q == B) for (int j = 0; j < nT; j++) cross0[j] = t.st.crossings[Ts[j]];
                uint64_t key = trace[q];
                int lvl = bz_probe(&t, key, tmax, fl);
                uint64_t pg[TMAX];
                for (int j = 0; j < nT; j++) {
                    int T = Ts[j];
                    if (lvl >= T) continue;                         /* DRAM tier */
                    uint64_t lo = fl[T] == BZ_NO_KEY ? n : fl[T];
                    uint64_t base = fl[T] == BZ_NO_KEY ? 0 : fl[T] + 1;
                    pg[j] = (lo << 16) | ((key - base) / PER_PAGE);
                    for (int bi = 0; bi < NB; bi++)
                        if (feas[j][bi]) lru_access(&caches[j][bi], pg[j], q >= B);
                }
                uint64_t cw = t.st.counter_writes;
                bz_find(&t, key, NULL);                             /* keep adapting */
                /* a counter update on a cold record dirties its page (it is
                 * written back on eviction); hot-record counters live in DRAM */
                int nl = t.st.counter_writes != cw ? bz_level_of(&t, key) : -1;
                if (nl >= 0)
                    for (int j = 0; j < nT; j++) {
                        if (lvl >= Ts[j] || nl >= Ts[j]) continue;  /* hot or just promoted */
                        for (int bi = 0; bi < NB; bi++)
                            if (feas[j][bi]) lru_mark_dirty(&caches[j][bi], pg[j], q >= B);
                    }
            }
            for (int j = 0; j < nT; j++) {
                double tb_end = top_bytes(&t, Ts[j]) + fixed;
                double wr = (double)(t.st.crossings[Ts[j]] - cross0[j]) / measured;
                for (int bi = 0; bi < NB; bi++) {
                    double M = data * budget_pct[bi] / 100.0;
                    if (!feas[j][bi]) { lru_free(&caches[j][bi]); continue; }
                    double io = (double)caches[j][bi].misses / measured;
                    double wr_all = wr + (double)caches[j][bi].writebacks / measured;
                    char cfg[64];
                    if (hot) snprintf(cfg, sizeof cfg, "a=%.2f beta=%u hl=%.2fn sw=%llu end=%.1fMB%s", c.alpha,
                                      (unsigned)t.hot_bias, (double)t.epoch_len / (double)n,
                                      (unsigned long long)t.st.expert_switches, tb_end / 1e6, tb_end > M ? " OVER" : "");
                    else snprintf(cfg, sizeof cfg, "T=%d top=%.1fMB end=%.1fMB%s", Ts[j],
                                  tb[j] / 1e6, tb_end / 1e6, tb_end > M ? " OVER" : "");
                    set_best(&res[bi][c.rid], io, wr_all, M / 1e6, cfg);
                    lru_free(&caches[j][bi]);
                }
            }
            bz_destroy(&t);
        }

        printf("\n[%s] read I/O per lookup (write I/O per lookup) — lower is better\n", wname[w]);
        printf("  %-13s", "budget");
        for (int bi = 0; bi < NB; bi++) printf("%15.0f%%", budget_pct[bi]);
        printf("\n");
        for (int r = 0; r < R_N; r++) {
            printf("  %-13s", rname[r]);
            for (int bi = 0; bi < NB; bi++) {
                if (res[bi][r].cfg[0] == 0) { printf("%16s", "infeasible"); continue; }
                char cell[32];
                snprintf(cell, sizeof cell, "%.3f(%.3f)", res[bi][r].io, res[bi][r].wr);
                printf("%16s", cell);
                fprintf(f, "%s,%.0f,%s,%.5f,%.5f,%.2f,%s\n", wname[w], budget_pct[bi], rname[r],
                        res[bi][r].io, res[bi][r].wr, res[bi][r].mem_mb, res[bi][r].cfg);
            }
            printf("\n");
        }
        fflush(f);
    }
    fclose(f);
    free(perm); free(trace); free(ins); free(cnt);
    return 0;
}

int cmpd(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x < y) - (x > y);   /* descending */
}
