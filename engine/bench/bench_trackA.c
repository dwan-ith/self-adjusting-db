/*
 * bench_trackA.c — Track A (Zip-Zip as the Core) Experiments 1 & 2
 *
 * Compares:
 *   - Compact 32-byte arena-packed 2-rank (r1, r2) Zip-Zip Tree:
 *       zzf_zip (r2=0 ablation), zzf_zipzip, zzf_oracle, zzf_learned
 *   - Optimized blocked Zip-Zip (KEYS->CHILD->VALS->META + pre-sampled META):
 *       bzz, bzz_oracle, bzz_learned
 *   - Baselines:
 *       btree (order-64 B+-Tree), art (Adaptive Radix Tree), splay
 *
 * Workloads: uniform, zipf0.99, zipf1.2, hotspot (8 shifting phases)
 * Usage: bench_trackA [log2_n=20] [ops=2000000] [seeds=5] [out.csv]
 */
#include "zz_fast.h"
#include "art.h"
#include "bzz.h"
#include "btree.h"
#include "splay.h"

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
            size_t base = rnd() % n;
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

enum {
    S_ZZF_ZIP, S_ZZF_ZIPZIP, S_ZZF_ORACLE, S_ZZF_LEARNED,
    S_BZZ, S_BZZ_ORACLE, S_BZZ_LEARNED,
    S_BTREE, S_ART, S_SPLAY, S_COUNT
};
static const char *sname[S_COUNT] = {
    "zzf_zip", "zzf_zipzip", "zzf_oracle", "zzf_learned",
    "bzz", "bzz_oracle", "bzz_learned",
    "btree", "art", "splay"
};

typedef struct {
    double ns, visited, restruct, demot, total_rst;
    double ns2, visited2, restruct2, demot2, total_rst2, writes2;
} result;

static uint64_t sink;

static result run_one(int s, const uint64_t *keys_ins, size_t n,
                      const uint64_t *trace, size_t ops,
                      const uint32_t *counts, uint64_t seed) {
    result r = {0};
    size_t half = ops / 2;
    double t0, t1 = 0, t2;
    uint64_t acc = 0;

    if (s == S_ZZF_ZIP || s == S_ZZF_ZIPZIP || s == S_ZZF_ORACLE || s == S_ZZF_LEARNED) {
        zzf_mode_t mode = s == S_ZZF_ZIP ? ZZF_ZIP
                        : s == S_ZZF_ZIPZIP ? ZZF_ZIPZIP
                        : s == S_ZZF_ORACLE ? ZZF_BIASED : ZZF_LEARNED;
        zzf_tree t;
        zzf_init(&t, mode, n, seed, (double)n);
        for (size_t i = 0; i < n; i++) {
            double w = (s == S_ZZF_ORACLE && counts)
                       ? (double)counts[i] * (double)n / (double)(ops - half) : 1.0;
            zzf_insert(&t, keys_ins[i], keys_ins[i], w);
        }
        memset(&t.st, 0, sizeof t.st);
        uint64_t out = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) { zzf_find(&t, trace[k], &out); acc += out; }
        t1 = now_ns();
        zzf_stats s1 = t.st;
        for (size_t k = half; k < ops; k++) { zzf_find(&t, trace[k], &out); acc += out; }
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.st.visited / ops;
        r.visited2 = (double)(t.st.visited - s1.visited) / (ops - half);
        r.restruct = (double)t.st.restructures / ops;
        r.demot = (double)t.st.demotions / ops;
        r.total_rst = (double)(t.st.restructures + t.st.demotions) / ops;
        r.restruct2 = (double)(t.st.restructures - s1.restructures) / (ops - half);
        r.demot2 = (double)(t.st.demotions - s1.demotions) / (ops - half);
        r.total_rst2 = r.restruct2 + r.demot2;
        r.writes2 = (double)(t.st.counter_writes - s1.counter_writes) / (ops - half);
        zzf_destroy(&t);
    } else if (s == S_BZZ || s == S_BZZ_ORACLE || s == S_BZZ_LEARNED) {
        bz_tree t;
        bz_init(&t, s == S_BZZ_LEARNED ? BZ_LEARNED_LOG : BZ_STATIC, 5, seed, (double)n);
        /* Honest default sweep_period = n (sweeps run in both warmup and steady-state) */
        for (size_t i = 0; i < n; i++) {
            double w = (s == S_BZZ_ORACLE && counts)
                       ? (double)counts[i] * (double)n / (double)(ops - half) : 1.0;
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
        r.restruct = (double)t.st.level_changes_up / ops;
        r.demot = (double)t.st.level_changes_down / ops;
        r.total_rst = (double)(t.st.level_changes_up + t.st.level_changes_down) / ops;
        r.restruct2 = (double)(t.st.level_changes_up - s1.level_changes_up) / (ops - half);
        r.demot2 = (double)(t.st.level_changes_down - s1.level_changes_down) / (ops - half);
        r.total_rst2 = r.restruct2 + r.demot2;
        r.writes2 = (double)(t.st.counter_writes - s1.counter_writes) / (ops - half);
        bz_destroy(&t);
    } else if (s == S_BTREE) {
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
        r.visited = (double)t.visited / ops;
        r.visited2 = (double)(t.visited - v1) / (ops - half);
        bt_destroy(&t);
    } else if (s == S_ART) {
        art_tree t; art_init(&t);
        for (size_t i = 0; i < n; i++) art_insert(&t, keys_ins[i], keys_ins[i]);
        t.lookups = t.visited = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) acc += *art_find(&t, trace[k]);
        t1 = now_ns();
        uint64_t v1 = t.visited;
        for (size_t k = half; k < ops; k++) acc += *art_find(&t, trace[k]);
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.visited / ops;
        r.visited2 = (double)(t.visited - v1) / (ops - half);
        art_destroy(&t);
    } else if (s == S_SPLAY) {
        sp_tree t; sp_init(&t);
        for (size_t i = 0; i < n; i++) sp_insert(&t, keys_ins[i], keys_ins[i]);
        t.lookups = t.visited = t.restructures = 0;
        t0 = now_ns();
        for (size_t k = 0; k < half; k++) acc += *sp_find(&t, trace[k]);
        t1 = now_ns();
        uint64_t v1 = t.visited, r1 = t.restructures;
        for (size_t k = half; k < ops; k++) acc += *sp_find(&t, trace[k]);
        t2 = now_ns();
        r.ns = (t2 - t0) / ops; r.ns2 = (t2 - t1) / (ops - half);
        r.visited = (double)t.visited / ops;
        r.visited2 = (double)(t.visited - v1) / (ops - half);
        r.restruct = (double)t.restructures / ops;
        r.restruct2 = (double)(t.restructures - r1) / (ops - half);
        r.total_rst = r.restruct;
        r.total_rst2 = r.restruct2;
        r.writes2 = r.restruct2;
        sp_destroy(&t);
    }

    sink += acc;
    return r;
}

static double t_crit_95(int df) {
    static const double tbl[] = {12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365, 2.306, 2.262};
    if (df <= 0) return 0.0;
    if (df <= 9) return tbl[df - 1];
    return 1.96;
}

static uint64_t splitmix64_k(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 20;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 2000000;
    int seeds = argc > 3 ? atoi(argv[3]) : 5;
    const char *out = argc > 4 ? argv[4] : "engine/results/trackA_lookup.csv";
    int sparse_keys = argc > 5 ? atoi(argv[5]) : 0;
    size_t n = (size_t)1 << lg;

    uint64_t *perm = (uint64_t *)malloc(n * sizeof *perm);
    uint64_t *ins = (uint64_t *)malloc(n * sizeof *ins);
    uint64_t *ins_keys = (uint64_t *)malloc(n * sizeof *ins_keys);
    uint64_t *trace = (uint64_t *)malloc(ops * sizeof *trace);
    uint64_t *trace_keys = (uint64_t *)malloc(ops * sizeof *trace_keys);
    uint32_t *counts = (uint32_t *)malloc(n * sizeof *counts);

    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "key_mode,workload,structure,seed,n,ops,ns_all,visited_all,promos_all,demotions_all,total_restruct_all,"
               "ns_steady,visited_steady,promos_steady,demotions_steady,total_restruct_steady,writes_steady\n");

    double ns_vals[W_COUNT][S_COUNT][16];
    double vis_vals[W_COUNT][S_COUNT][16];
    double rst_vals[W_COUNT][S_COUNT][16];
    double dem_vals[W_COUNT][S_COUNT][16];
    double wrt_vals[W_COUNT][S_COUNT][16];

    printf("Track A Exp 1 & 2 (%s keys): n = 2^%d = %zu keys, ops = %zu (steady = %zu), seeds = %d\n",
           sparse_keys ? "sparse64" : "dense", lg, n, ops, ops / 2, seeds);

    for (int w = 0; w < W_COUNT; w++) {
        for (int seed = 1; seed <= seeds; seed++) {
            rs = 0x9E3779B97F4A7C15ull * (uint64_t)(seed * 131 + w * 7 + 1);
            for (size_t i = 0; i < n; i++) perm[i] = i;
            shuffle(perm, n);
            gen_trace(w, trace, ops, perm, n);
            memset(counts, 0, n * sizeof *counts);
            /* Static offline oracle frequencies over the measured steady-state window */
            for (size_t k = ops / 2; k < ops; k++) counts[trace[k]]++;
            for (size_t i = 0; i < n; i++) ins[i] = i;
            shuffle(ins, n);

            if (sparse_keys) {
                for (size_t i = 0; i < n; i++) ins_keys[i] = splitmix64_k(ins[i]);
                for (size_t k = 0; k < ops; k++) trace_keys[k] = splitmix64_k(trace[k]);
            } else {
                memcpy(ins_keys, ins, n * sizeof *ins);
                memcpy(trace_keys, trace, ops * sizeof *trace);
            }

            /* For oracle weights, pass counts indexed by ins[i] via helper array */
            uint32_t *ins_counts = (uint32_t *)malloc(n * sizeof *ins_counts);
            for (size_t i = 0; i < n; i++) ins_counts[i] = counts[ins[i]];

            for (int s = 0; s < S_COUNT; s++) {
                result r = run_one(s, ins_keys, n, trace_keys, ops,
                                   (s == S_ZZF_ORACLE || s == S_BZZ_ORACLE) ? ins_counts : NULL,
                                   (uint64_t)seed);
                fprintf(f, "%s,%s,%s,%d,%zu,%zu,%.2f,%.3f,%.5f,%.5f,%.5f,%.2f,%.3f,%.5f,%.5f,%.5f,%.5f\n",
                        sparse_keys ? "sparse64" : "dense",
                        wname[w], sname[s], seed, n, ops, r.ns, r.visited,
                        r.restruct, r.demot, r.total_rst,
                        r.ns2, r.visited2, r.restruct2, r.demot2, r.total_rst2, r.writes2);
                fflush(f);
                if (seed <= 16) {
                    ns_vals[w][s][seed - 1] = r.ns2;
                    vis_vals[w][s][seed - 1] = r.visited2;
                    rst_vals[w][s][seed - 1] = r.restruct2;
                    dem_vals[w][s][seed - 1] = r.demot2;
                    wrt_vals[w][s][seed - 1] = r.writes2;
                }
            }
            free(ins_counts);
        }

        double tc = t_crit_95(seeds - 1);
        printf("\n[%s] steady-state mean +/- 95%% CI over %d seeds\n", wname[w], seeds);
        printf("  %-14s %15s %10s %10s %10s %10s %10s\n",
               "structure", "ns/lookup", "visited", "promos%", "demots%", "tot_rst%", "writes%");
        for (int s = 0; s < S_COUNT; s++) {
            double m_ns = 0, m_vis = 0, m_rst = 0, m_dem = 0, m_wrt = 0;
            for (int i = 0; i < seeds; i++) {
                m_ns += ns_vals[w][s][i];
                m_vis += vis_vals[w][s][i];
                m_rst += rst_vals[w][s][i];
                m_dem += dem_vals[w][s][i];
                m_wrt += wrt_vals[w][s][i];
            }
            m_ns /= seeds; m_vis /= seeds; m_rst /= seeds; m_dem /= seeds; m_wrt /= seeds;
            double var = 0;
            for (int i = 0; i < seeds; i++) {
                double d = ns_vals[w][s][i] - m_ns;
                var += d * d;
            }
            double ci = (seeds > 1) ? tc * sqrt(var / (seeds - 1)) / sqrt((double)seeds) : 0.0;
            printf("  %-14s %7.1f +/- %4.1f %10.2f %9.3f%% %9.3f%% %9.3f%% %9.3f%%\n",
                   sname[s], m_ns, ci, m_vis, 100.0 * m_rst, 100.0 * m_dem,
                   100.0 * (m_rst + m_dem), 100.0 * m_wrt);
        }
        fflush(stdout);
    }

    fclose(f);
    fprintf(stderr, "(sink %llu)\n", (unsigned long long)(sink & 1));
    free(perm); free(ins); free(ins_keys); free(trace); free(trace_keys); free(counts);
    return 0;
}
