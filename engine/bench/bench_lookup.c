/*
 * bench_lookup.c — search-cost benchmark for the zip-zip core.
 *
 * Structures:  zip, zipzip, biased (offline oracle weights), learned,
 *              splay, sorted array (static balanced reference)
 * Workloads:   uniform, zipf(0.99), zipf(1.2), hotspot (1% of keys get 90%
 *              of accesses; hot set re-drawn every phase, 8 phases)
 * Popularity rank -> key goes through a random permutation, so hot keys are
 * scattered across the key space (no accidental locality).
 *
 * Metrics per run (second half = steady state, after warm-up):
 *   ns/lookup, nodes visited per lookup, fraction of lookups that changed
 *   the tree's shape (0 for read-only structures, ~1 for splay).
 *
 * usage: bench_lookup [log2_n=20] [ops=2000000] [seeds=3] [out.csv] [half_life_frac=1.0] [band=5]
 */
#include "zipzip.h"
#include "splay.h"
#include "bzz.h"
#include "btree.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t rs;
static uint64_t rnd(void) {
    rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1Dull;
}
static double urand(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }

static double now_ns(void) {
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

/* ---------------- workloads ---------------- */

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
    switch (w) {
    case W_UNIFORM: for (size_t k = 0; k < ops; k++) out[k] = perm[rnd() % n]; break;
    case W_ZIPF99:  gen_zipf(out, ops, perm, n, 0.99); break;
    case W_ZIPF12:  gen_zipf(out, ops, perm, n, 1.2); break;
    case W_HOTSPOT: {
        size_t h = n / 100, phases = 8, plen = ops / phases;
        for (size_t p = 0; p < phases; p++) {
            size_t base = rnd() % n;                 /* contiguous run of popularity ranks */
            size_t end = (p == phases - 1) ? ops : (p + 1) * plen;
            for (size_t k = p * plen; k < end; k++) {
                if (urand() < 0.9) out[k] = perm[(base + rnd() % h) % n];
                else               out[k] = perm[rnd() % n];
            }
        }
        break;
    }
    }
}

/* ---------------- structures ---------------- */

enum { S_ZIP, S_ZIPZIP, S_BIASED, S_LEARNED, S_LEARNED_LOG, S_SPLAY, S_ARRAY,
       S_BTREE, S_BZZ, S_BZZ_ORACLE, S_BZZ_LEARNED, S_COUNT };
static const char *sname[S_COUNT] = {"zip", "zipzip", "biased_oracle", "learned", "learned_log", "splay", "sorted_array",
                                     "btree", "bzz", "bzz_oracle", "bzz_learned"};

typedef struct { double ns, visited, restruct; double ns2, visited2, restruct2; double writes2; int height; } result;

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t sink;
static double g_half_life_frac = 1.0;   /* learned half-life = frac * n */
static unsigned g_band = 5;             /* blocked tree: rank bits per level */

static result run(int s, const uint64_t *keys_ins, size_t n, const uint64_t *trace, size_t ops,
                  const uint32_t *counts, uint64_t seed) {
    result r = {0};
    size_t half = ops / 2;
    double t0, t1 = 0, t2;
    uint64_t acc = 0;

    if (s == S_BTREE) {
        bt_tree t; bt_init(&t);
        for (size_t i = 0; i < n; i++) bt_insert(&t, keys_ins[i], keys_ins[i]);
        t.lookups = t.visited = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) acc += *bt_find(&t, trace[k]);
        t1 = now_ns();
        uint64_t v1 = t.visited;
        for (size_t k = half; k < ops; k++) acc += *bt_find(&t, trace[k]);
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.visited / ops; r.visited2 = (double)(t.visited - v1) / (ops - half);
        r.height = t.height;
        bt_destroy(&t);
    } else if (s == S_BZZ || s == S_BZZ_ORACLE || s == S_BZZ_LEARNED) {
        bz_tree t;
        bz_init(&t, s == S_BZZ_LEARNED ? BZ_LEARNED_LOG : BZ_STATIC, g_band, seed,
                (double)n * g_half_life_frac);
        for (size_t i = 0; i < n; i++) {
            double w = (s == S_BZZ_ORACLE && counts) ? (double)counts[keys_ins[i]] * (double)n / (double)ops : 1.0;
            bz_insert(&t, keys_ins[i], keys_ins[i], w);
        }
        memset(&t.st, 0, sizeof t.st);
        uint64_t out = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) { bz_find(&t, trace[k], &out); acc += out; }
        t1 = now_ns();
        bz_stats s1 = t.st;
        for (size_t k = half; k < ops; k++) { bz_find(&t, trace[k], &out); acc += out; }
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.st.visited / ops;
        r.visited2 = (double)(t.st.visited - s1.visited) / (ops - half);
        r.restruct = (double)t.st.restructures / ops;
        r.restruct2 = (double)(t.st.restructures - s1.restructures) / (ops - half);
        r.writes2 = (double)(t.st.counter_writes - s1.counter_writes) / (ops - half);
        size_t nodes, kh, nh;
        bz_shape(&t, 0, &nodes, &r.height, &kh, &nh);
        bz_destroy(&t);
    } else if (s == S_SPLAY) {        sp_tree t; sp_init(&t);
        for (size_t i = 0; i < n; i++) sp_insert(&t, keys_ins[i], keys_ins[i]);
        t.lookups = t.visited = t.restructures = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) acc += *sp_find(&t, trace[k]);
        t1 = now_ns();
        uint64_t v1 = t.visited, r1 = t.restructures;
        for (size_t k = half; k < ops; k++) acc += *sp_find(&t, trace[k]);
        t2 = now_ns();
        r.ns = (t2 - t0) / ops;           r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.visited / ops;  r.visited2 = (double)(t.visited - v1) / (ops - half);
        r.restruct = (double)t.restructures / ops; r.restruct2 = (double)(t.restructures - r1) / (ops - half);
        r.writes2 = r.restruct2;
        sp_destroy(&t);
    } else if (s == S_ARRAY) {
        uint64_t *a = (uint64_t *)malloc(n * sizeof *a);
        memcpy(a, keys_ins, n * sizeof *a);
        qsort(a, n, sizeof *a, cmp_u64);
        uint64_t vis = 0, v1 = 0;
        t0 = now_ns();
        for (size_t k = 0; k < ops; k++) {
            if (k == half) { t1 = now_ns(); v1 = vis; }
            uint64_t key = trace[k];
            size_t lo = 0, hi = n;
            while (lo < hi) {
                size_t m = (lo + hi) / 2; vis++;
                if (a[m] < key) lo = m + 1; else if (a[m] > key) hi = m; else { lo = m; break; }
            }
            acc += a[lo];
        }
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)vis / ops; r.visited2 = (double)(vis - v1) / (ops - half);
        r.height = (int)ceil(log2((double)n + 1));
        free(a);
    } else {
        zz_mode_t mode = s == S_ZIP ? ZZ_MODE_ZIP : s == S_ZIPZIP ? ZZ_MODE_ZIPZIP
                       : s == S_BIASED ? ZZ_MODE_BIASED : s == S_LEARNED ? ZZ_MODE_LEARNED : ZZ_MODE_LEARNED_LOG;
        zz_learn_params lp; zz_default_learn_params(&lp);
        lp.half_life = (double)n * g_half_life_frac;
        zz_tree t; zz_init(&t, mode, seed, &lp);
        for (size_t i = 0; i < n; i++) {
            double w = counts ? (double)counts[keys_ins[i]] * (double)n / (double)ops : 1.0;
            zz_insert(&t, keys_ins[i], keys_ins[i], w);
        }
        memset(&t.st, 0, sizeof t.st);
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) acc += *zz_find(&t, trace[k]);
        t1 = now_ns();
        zz_stats s1 = t.st;
        for (size_t k = half; k < ops; k++) acc += *zz_find(&t, trace[k]);
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.st.visited / ops;
        r.visited2 = (double)(t.st.visited - s1.visited) / (ops - half);
        r.restruct = (double)t.st.restructures / ops;
        r.restruct2 = (double)(t.st.restructures - s1.restructures) / (ops - half);
        r.writes2 = s == S_LEARNED ? 1.0 : (double)(t.st.counter_writes - s1.counter_writes) / (ops - half);
        r.height = zz_height(&t);
        zz_destroy(&t);
    }
    sink += acc;
    return r;
}

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 20;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 2000000;
    int seeds = argc > 3 ? atoi(argv[3]) : 3;
    const char *out = argc > 4 ? argv[4] : "results/bench_lookup.csv";
    if (argc > 5) g_half_life_frac = atof(argv[5]);
    if (argc > 6) g_band = (unsigned)atoi(argv[6]);
    size_t n = (size_t)1 << lg;

    uint64_t *perm = (uint64_t *)malloc(n * sizeof *perm);
    uint64_t *ins = (uint64_t *)malloc(n * sizeof *ins);
    uint64_t *trace = (uint64_t *)malloc(ops * sizeof *trace);
    uint32_t *counts = (uint32_t *)malloc(n * sizeof *counts);

    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "workload,structure,seed,n,ops,ns_per_lookup,visited_per_lookup,restructure_frac,"
               "ns_steady,visited_steady,restructure_frac_steady,write_frac_steady,height\n");

    static result agg[W_COUNT][S_COUNT];
    memset(agg, 0, sizeof agg);

    printf("n = 2^%d = %zu keys, %zu lookups/run, %d seeds\n", lg, n, ops, seeds);
    for (int w = 0; w < W_COUNT; w++) {
        for (int seed = 1; seed <= seeds; seed++) {
            rs = 0x9E3779B97F4A7C15ull * (uint64_t)(seed * 131 + w * 7 + 1);
            for (size_t i = 0; i < n; i++) perm[i] = i;
            shuffle(perm, n);
            gen_trace(w, trace, ops, perm, n);
            memset(counts, 0, n * sizeof *counts);
            for (size_t k = 0; k < ops; k++) counts[trace[k]]++;
            for (size_t i = 0; i < n; i++) ins[i] = i;
            shuffle(ins, n);
            for (int s = 0; s < S_COUNT; s++) {
                result r = run(s, ins, n, trace, ops, (s == S_BIASED || s == S_BZZ_ORACLE) ? counts : NULL, (uint64_t)seed);
                fprintf(f, "%s,%s,%d,%zu,%zu,%.2f,%.3f,%.5f,%.2f,%.3f,%.5f,%.5f,%d\n",
                        wname[w], sname[s], seed, n, ops, r.ns, r.visited, r.restruct,
                        r.ns2, r.visited2, r.restruct2, r.writes2, r.height);
                fflush(f);
                agg[w][s].ns += r.ns2 / seeds;
                agg[w][s].visited2 += r.visited2 / seeds;
                agg[w][s].restruct2 += r.restruct2 / seeds;
                agg[w][s].visited += r.visited / seeds;
                agg[w][s].writes2 += r.writes2 / seeds;
            }
        }
        printf("\n[%s] steady-state means over %d seeds\n", wname[w], seeds);
        printf("  %-14s %10s %10s %10s %12s %10s\n", "structure", "ns/lookup", "visited", "visit(all)", "restruct%", "writes%");
        for (int s = 0; s < S_COUNT; s++)
            printf("  %-14s %10.1f %10.2f %10.2f %11.2f%% %9.2f%%\n", sname[s], agg[w][s].ns,
                   agg[w][s].visited2, agg[w][s].visited, 100.0 * agg[w][s].restruct2, 100.0 * agg[w][s].writes2);
    }
    fclose(f);
    fprintf(stderr, "(sink %llu)\n", (unsigned long long)(sink & 1));
    free(perm); free(ins); free(trace); free(counts);
    return 0;
}
