/*
 * bench_hotindex.c — Phase 3 Decisive 7-Way HotIndex Experiment (RQ2).
 *
 * Holds DiskTree (DT_BTREE), CostController (POL_COST_MODEL), WAL durability
 * (sync_every=64), DRAM budget, and exact request trace IDENTICAL while swapping
 * ONLY HotIndex across all 7 implementations:
 *   0: hash        1: perleaf      2: btree        3: treap
 *   4: zz_static   5: zz_adaptive  6: zz_aug
 *
 * Usage: bench_hotindex [lg_n=18] [vsize=120] [budget_pct=5] [ops=100000] [seeds=3] [out.csv]
 */
#include "adse.h"
#include "plat.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_rs;
static uint64_t rnd(void) { g_rs ^= g_rs << 13; g_rs ^= g_rs >> 7; g_rs ^= g_rs << 17; return g_rs; }
static double urand(void) { return (double)(rnd() >> 11) * 0x1.0p-53; }
static uint64_t fnv64(uint64_t v) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < 8; i++) { h ^= v & 0xff; h *= 1099511628211ull; v >>= 8; }
    return h;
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

static void copy_file(const char *src, const char *dst) {
    FILE *a = fopen(src, "rb"), *b = fopen(dst, "wb");
    if (!a || !b) { fprintf(stderr, "copy %s -> %s failed\n", src, dst); exit(1); }
    static char buf[1 << 20];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, r, b);
    fclose(a); fclose(b);
}
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static bool scan_lim_cb(void *c, uint64_t k, const void *v, uint32_t l) { (void)k;(void)v;(void)l; return --*(size_t *)c > 0; }

typedef struct { const char *name; double rd, wr, scan; double theta; bool shift; } wl_t;
static const wl_t WLS[] = {
    {"point_zipf12",     1.00, 0.00, 0.00, 1.20, false},
    {"mixed_rw_zipf99",  0.80, 0.20, 0.00, 0.99, false},
    {"mixed_point_scan", 0.50, 0.05, 0.45, 0.99, false},
    {"scan_heavy",       0.10, 0.05, 0.85, 0.99, false},
    {"shifting",         0.90, 0.10, 0.00, 0.99, true }
};

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int lg       = argc > 1 ? atoi(argv[1]) : 17;
    uint32_t vs  = argc > 2 ? (uint32_t)atoi(argv[2]) : 120;
    double bpct  = argc > 3 ? atof(argv[3]) : 5.0;
    uint64_t ops = argc > 4 ? (uint64_t)atoll(argv[4]) : 80000;
    int seeds    = argc > 5 ? atoi(argv[5]) : 3;
    const char *out = argc > 6 ? argv[6] : "results/hotindex_7way.csv";

    uint64_t n = 1ull << lg;
    uint64_t warm = ops / 2;
    double data = (double)n * (8.0 + vs);
    size_t budget = (size_t)(data * bpct / 100.0);

    const char *base = "build/hi7_base";
    remove("build/hi7_base.db"); remove("build/hi7_base.wal");
    printf("Phase 3 Decisive 7-Way HotIndex Benchmark: n=2^%d (%llu), vs=%u B, budget=%.1f%% (%.2f MB), ops=%llu, seeds=%d\n",
           lg, (unsigned long long)n, vs, bpct, (double)budget / 1e6, (unsigned long long)ops, seeds);

    /* Load one identical base B+-tree image */
    adse_config lc = {0};
    lc.disk_tree = DT_BTREE; lc.hot_index = HOT_HASH; lc.policy = POL_PAGE_ONLY;
    lc.vsize = vs; lc.budget = (size_t)(data * 3.0); lc.seed = 42; lc.use_wal = false; lc.pin_inner = true;
    adse *loader = adse_open(base, &lc, true);
    uint8_t *val = (uint8_t *)calloc(1, vs), *obuf = (uint8_t *)calloc(1, vs);
    g_rs = 0x1234567ull;
    uint64_t *perm = (uint64_t *)malloc(n * 8);
    for (uint64_t i = 0; i < n; i++) perm[i] = i;
    for (uint64_t i = n - 1; i > 0; i--) { uint64_t j = rnd() % (i + 1), t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
    for (uint64_t i = 0; i < n; i++) { memcpy(val, &perm[i], 8); adse_put(loader, perm[i], val, vs); }
    adse_close(loader);
    free(perm);

    FILE *csv = fopen(out, "w");
    if (!csv) { perror(out); return 1; }
    fprintf(csv, "workload,hot_index,seed,n,vsize,budget_pct,ops,ops_per_s,mean_us,p50_us,p99_us,"
                 "reads_per_op,read_bytes_op,writes_per_op,wal_bytes_op,hot_hits,hot_count,"
                 "peak_dram_mb,budget_mb,state_1to2,state_2to1\n");

    double *lat = (double *)malloc(ops * sizeof(double));
    const size_t NW = sizeof(WLS) / sizeof(WLS[0]);

    for (size_t wi = 0; wi < NW; wi++) {
        const wl_t *w = &WLS[wi];
        printf("\n=== Workload: %s ===\n", w->name);
        printf("  %-13s %10s %8s %8s %8s %8s %7s %10s\n",
               "hot_index", "ops/s", "mean_us", "p99_us", "reads/op", "B_rd/op", "hot_cnt", "dram_MB");

        for (int hk = 0; hk <= HOT_ZZ_AUG; hk++) {
            double sum_ops_s = 0, sum_mean = 0, sum_p99 = 0, sum_rd = 0, sum_rb = 0, sum_dram = 0, sum_hc = 0;
            for (int sd = 1; sd <= seeds; sd++) {
                copy_file("build/hi7_base.db", "build/hi7_run.db");
                remove("build/hi7_run.wal");

                adse_config rc = {0};
                rc.disk_tree = DT_BTREE; rc.hot_index = (hot_kind)hk; rc.policy = POL_COST_MODEL;
                rc.vsize = vs; rc.budget = budget; rc.seed = (uint64_t)sd * 101ull;
                rc.sync_every = 64; rc.use_wal = true; rc.pin_inner = true;
                adse *db = adse_open("build/hi7_run", &rc, false);

                g_rs = 0xBEEF0000ull + (uint64_t)sd * 997ull + (uint64_t)wi * 31ull;
                zipf_t z; zipf_init(&z, n, w->theta);
                uint64_t hs_base = 0, hs_len = n / 100, hs_phase = (warm + ops) / 4 + 1;

                ns_stats s0 = {0};
                uint64_t wb0 = 0;
                double t0 = 0, peak_dram = 0;
                for (uint64_t i = 0; i < warm + ops; i++) {
                    if (i == warm) {
                        s0 = *ns_get_stats(adse_store(db));
                        wb0 = adse_wal_bytes(db);
                        t0 = plat_now_us();
                    }
                    uint64_t key;
                    if (w->shift) {
                        int ph = (int)(i / hs_phase);
                        if (ph % 2 == 0) key = fnv64(zipf_next(&z)) % n;
                        else {
                            if (i % hs_phase == 0) hs_base = rnd() % n;
                            key = (urand() < 0.9) ? (hs_base + rnd() % hs_len) % n : rnd() % n;
                        }
                    } else {
                        key = fnv64(zipf_next(&z)) % n;
                    }
                    double u = urand();
                    double a = plat_now_us();
                    if (u < w->scan) {
                        size_t left = 16 + (rnd() % 64);
                        adse_scan(db, key, key + left * 2 + 16, scan_lim_cb, &left);
                    } else if (u < w->scan + w->wr) {
                        memcpy(val, &i, 8);
                        adse_put(db, key, val, vs);
                    } else {
                        adse_get(db, key, obuf, NULL);
                    }
                    if (i >= warm) lat[i - warm] = plat_now_us() - a;
                    if ((i & 2047u) == 0 && i >= warm) {
                        double dm = (double)adse_dram_bytes(db);
                        if (dm > peak_dram) peak_dram = dm;
                    }
                }
                double secs = (plat_now_us() - t0) / 1e6;
                ns_stats s1 = *ns_get_stats(adse_store(db));
                uint64_t wb1 = adse_wal_bytes(db);
                const adse_stats *as = adse_get_stats(db);

                qsort(lat, ops, sizeof(double), dcmp);
                double mean = 0; for (uint64_t i = 0; i < ops; i++) mean += lat[i]; mean /= (double)ops;
                double p50 = lat[ops / 2], p99 = lat[(size_t)(ops * 0.99)];
                double ops_s = (double)ops / secs;
                double rd = (double)(s1.reads - s0.reads) / (double)ops;
                double rb = (double)(s1.read_bytes - s0.read_bytes) / (double)ops;
                double wr = (double)(s1.writes - s0.writes) / (double)ops;
                double wb = (double)(wb1 - wb0) / (double)ops;

                fprintf(csv, "%s,%s,%d,%llu,%u,%.1f,%llu,%.1f,%.2f,%.2f,%.2f,%.5f,%.1f,%.5f,%.1f,%llu,%zu,%.3f,%.3f,%llu,%llu\n",
                        w->name, hot_kind_name((hot_kind)hk), sd, (unsigned long long)n, vs, bpct,
                        (unsigned long long)ops, ops_s, mean, p50, p99, rd, rb, wr, wb,
                        (unsigned long long)as->hot_hits, adse_hot_count(db),
                        peak_dram / 1e6, (double)budget / 1e6,
                        (unsigned long long)as->state_1_to_2, (unsigned long long)as->state_2_to_1);
                fflush(csv);

                sum_ops_s += ops_s; sum_mean += mean; sum_p99 += p99;
                sum_rd += rd; sum_rb += rb; sum_dram += peak_dram / 1e6; sum_hc += (double)adse_hot_count(db);
                adse_crash(db);
                remove("build/hi7_run.db"); remove("build/hi7_run.wal");
            }
            printf("  %-13s %10.0f %8.1f %8.1f %8.4f %8.0f %7.0f %6.2f/%.2f\n",
                   hot_kind_name((hot_kind)hk), sum_ops_s / seeds, sum_mean / seeds, sum_p99 / seeds,
                   sum_rd / seeds, sum_rb / seeds, sum_hc / seeds, sum_dram / seeds, (double)budget / 1e6);
        }
    }

    fclose(csv);
    free(lat); free(val); free(obuf);
    remove("build/hi7_base.db"); remove("build/hi7_base.wal");
    printf("\nSaved 7-way results to %s\n", out);
    return 0;
}
