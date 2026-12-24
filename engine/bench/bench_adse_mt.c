/*
 * bench_adse_mt.c — Phase 5 Multi-Core Storage Engine Scaling Benchmark (1..16 threads).
 *
 * Compares sharded concurrent ADSE (adse_cost, adse_canon, adse_page) on real
 * direct I/O under strict global DRAM budgets across 1, 2, 4, 8, 12 threads.
 *
 * Usage: bench_adse_mt [lg_n=18] [vsize=120] [budget_pct=5] [ops=120000] [shards=16] [out.csv]
 */
#include "adse_mt.h"
#include "plat.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_rs = 0x55551234ull;
static uint64_t rnd(void) { g_rs ^= g_rs << 13; g_rs ^= g_rs >> 7; g_rs ^= g_rs << 17; return g_rs; }
static double urand(void) { return (double)(rnd() >> 11) * 0x1.0p-53; }
static uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

typedef struct { uint64_t items; double theta, zetan, alpha, eta; } zipf_t;
static double zeta(uint64_t n, double th) { double s = 0; for (uint64_t i = 1; i <= n; i++) s += 1.0 / pow((double)i, th); return s; }
static void zipf_init(zipf_t *z, uint64_t n, double th) {
    z->items = n; z->theta = th; z->zetan = zeta(n, th);
    z->alpha = 1.0 / (1.0 - th);
    z->eta = (1.0 - pow(2.0 / (double)n, 1.0 - th)) / (1.0 - zeta(2, th) / z->zetan);
}
static uint64_t zipf_next(const zipf_t *z) {
    double u = urand(), uz = u * z->zetan;
    if (uz < 1.0) return 0;
    if (uz < 1.0 + pow(0.5, z->theta)) return 1;
    uint64_t r = (uint64_t)((double)z->items * pow(z->eta * u - z->eta + 1.0, z->alpha));
    return r >= z->items ? z->items - 1 : r;
}

typedef struct {
    adse_mt        *db;
    const uint64_t *keys;
    const uint8_t  *is_wr;
    size_t          from, to;
    uint32_t        vs;
    uint64_t        seed;
} mt_job;

static void *mt_worker(void *arg) {
    mt_job *j = (mt_job *)arg;
    uint8_t *v = (uint8_t *)calloc(1, j->vs);
    uint8_t *o = (uint8_t *)calloc(1, j->vs);
    uint64_t rng = j->seed;
    for (size_t i = j->from; i < j->to; i++) {
        if (j->is_wr[i]) {
            memcpy(v, &i, 8);
            adse_mt_put(j->db, j->keys[i], v, j->vs);
        } else {
            adse_mt_get(j->db, j->keys[i], o, NULL, &rng);
        }
    }
    free(v); free(o);
    return NULL;
}

static void cleanup_shards(const char *pref, uint32_t ns) {
    char p[256];
    for (uint32_t i = 0; i < ns; i++) {
        snprintf(p, sizeof p, "%s_s%02u.db", pref, i); remove(p);
        snprintf(p, sizeof p, "%s_s%02u.wal", pref, i); remove(p);
    }
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int lg       = argc > 1 ? atoi(argv[1]) : 17;
    uint32_t vs  = argc > 2 ? (uint32_t)atoi(argv[2]) : 120;
    double bpct  = argc > 3 ? atof(argv[3]) : 5.0;
    size_t ops   = argc > 4 ? (size_t)atoll(argv[4]) : 80000;
    uint32_t nsh = argc > 5 ? (uint32_t)atoi(argv[5]) : 16;
    const char *out_csv = argc > 6 ? argv[6] : "results/adse_mt_scaling.csv";

    uint64_t n = 1ull << lg;
    size_t budget = (size_t)((double)n * (8.0 + vs) * bpct / 100.0);
    size_t warm = ops / 2;

    uint64_t *keys = (uint64_t *)malloc((warm + ops) * 8);
    uint8_t  *iswr = (uint8_t *)malloc(warm + ops);
    zipf_t z; zipf_init(&z, n, 0.99);
    g_rs = 0x1234567ull;
    for (size_t i = 0; i < warm + ops; i++) {
        keys[i] = splitmix64(zipf_next(&z)) % n;
        iswr[i] = (urand() < 0.05) ? 1 : 0; /* YCSB-B 95R/5W */
    }

    FILE *csv = fopen(out_csv, "w");
    if (!csv) { perror(out_csv); return 1; }
    fprintf(csv, "engine,workload,threads,shards,n,vsize,budget_pct,ops,ops_per_s,reads_per_op,fast_hot_hit_pct,dram_mb,budget_mb\n");

    const char *enames[3] = {"adse_cost", "adse_canon", "adse_page"};
    const dt_kind dts[3]  = {DT_BTREE, DT_CANON, DT_BTREE};
    const adse_policy pols[3] = {POL_COST_MODEL, POL_COST_MODEL, POL_PAGE_ONLY};
    const int tcs[5] = {1, 2, 4, 8, 12};

    printf("Phase 5 Multi-Core Scaling (YCSB-B, n=%llu, budget=%.1f%% = %.2f MB, shards=%u)\n",
           (unsigned long long)n, bpct, (double)budget / 1e6, nsh);

    for (int ei = 0; ei < 3; ei++) {
        printf("\n[%s] ops/s (reads/op):\n", enames[ei]);
        for (int ti = 0; ti < 5; ti++) {
            int T = tcs[ti];
            const char *pref = "build/mt_run";
            cleanup_shards(pref, nsh);
            adse_mt_config mc = {0};
            mc.base.disk_tree = dts[ei]; mc.base.hot_index = HOT_HASH; mc.base.policy = pols[ei];
            mc.base.vsize = vs; mc.base.budget = budget; mc.base.seed = 42;
            mc.base.sync_every = 64; mc.base.use_wal = true; mc.base.pin_inner = true;
            mc.n_shards = nsh; mc.key_space_max = n;

            /* Load with generous temp budget, then reopen under strict budget */
            adse_mt_config lc = mc; lc.base.budget = (size_t)((double)n * (8.0 + vs) * 3.0); lc.base.use_wal = false;
            adse_mt *ldb = adse_mt_open(pref, &lc, true);
            uint8_t *v = (uint8_t *)calloc(1, vs);
            for (uint64_t k = 0; k < n; k++) { memcpy(v, &k, 8); adse_mt_put(ldb, k, v, vs); }
            adse_mt_close(ldb); free(v);

            adse_mt *db = adse_mt_open(pref, &mc, false);
            /* Warmup */
            pthread_t th[32]; mt_job jobs[32];
            for (int i = 0; i < T; i++) {
                jobs[i] = (mt_job){db, keys, iswr, warm * (size_t)i / (size_t)T, warm * (size_t)(i + 1) / (size_t)T, vs, 1000u + (uint64_t)i};
                pthread_create(&th[i], NULL, mt_worker, &jobs[i]);
            }
            for (int i = 0; i < T; i++) pthread_join(th[i], NULL);
            adse_mt_reset_stats(db);

            double t0 = plat_now_us();
            for (int i = 0; i < T; i++) {
                jobs[i] = (mt_job){db, keys + warm, iswr + warm, ops * (size_t)i / (size_t)T, ops * (size_t)(i + 1) / (size_t)T, vs, 2000u + (uint64_t)i};
                pthread_create(&th[i], NULL, mt_worker, &jobs[i]);
            }
            for (int i = 0; i < T; i++) pthread_join(th[i], NULL);
            double secs = (plat_now_us() - t0) / 1e6;

            adse_mt_stats st; adse_mt_get_stats(db, &st);
            double ops_s = (double)ops / secs;
            double rd = (double)st.reads / (double)ops;
            double hhit = st.gets ? 100.0 * (double)st.fast_hot_hits / (double)st.gets : 0.0;
            printf("  %2dT: %9.0f ops/s  reads/op %.4f  fast_hot %.1f%%  dram %.2f/%.2f MB\n",
                   T, ops_s, rd, hhit, (double)st.dram_bytes / 1e6, (double)budget / 1e6);
            fprintf(csv, "%s,ycsb-b,%d,%u,%llu,%u,%.1f,%zu,%.1f,%.5f,%.2f,%.3f,%.3f\n",
                    enames[ei], T, nsh, (unsigned long long)n, vs, bpct, ops, ops_s, rd, hhit,
                    (double)st.dram_bytes / 1e6, (double)budget / 1e6);
            fflush(csv);
            adse_mt_crash(db);
            cleanup_shards(pref, nsh);
        }
    }
    fclose(csv);
    free(keys); free(iswr);
    return 0;
}
