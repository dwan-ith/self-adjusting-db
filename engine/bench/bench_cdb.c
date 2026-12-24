/*
 * bench_cdb.c — three trees under one engine (same log, node store, record
 * cache and DRAM budget): canonical B-tree, prolly tree, B+-tree.
 *
 *   bench_cdb load <tree> <lg_n> <vsize> <base>
 *   bench_cdb run  <tree> <lg_n> <vsize> <base> <budget_pct> <workload> <warm> <ops> <out.csv>
 * tree: canon | prolly[:target_bytes] | btree
 * env : SHARE record-cache share (0.75; 0 = off), KAPPA density gate (4),
 *       SEED workload seed (0), DIGEST=k digest the database every k ops,
 *       SYNC log force interval (64), NS_COUNT_ONLY=1 exact I/O counts without
 *       disk waits (ops/s and latencies are then written as 0)
 * Keys are 8*i for i < 2^lg_n. "insert" = half skewed reads, half inserts of
 * new keys at random places. Each run works on its own copy of the loaded
 * file and ends with a checkpoint, so every dirty page is counted.
 */
#include "cdb.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
static double now_us(void) { static LARGE_INTEGER f; LARGE_INTEGER c; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart * 1e6 / (double)f.QuadPart; }
#else
static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
#endif
static uint64_t rs = 0x1234567ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double urand(void) { return (double)(rnd() >> 11) * 0x1.0p-53; }
typedef struct { uint64_t items; double theta, zetan, alpha, eta; } zipf;
static double zeta(uint64_t n, double th) { double s = 0; for (uint64_t i = 1; i <= n; i++) s += 1.0 / pow((double)i, th); return s; }
static void zipf_init(zipf *z, uint64_t n, double th) { z->items = n; z->theta = th; z->zetan = zeta(n, th); z->alpha = 1 / (1 - th); z->eta = (1 - pow(2.0 / (double)n, 1 - th)) / (1 - zeta(2, th) / z->zetan); }
static uint64_t zipf_next(const zipf *z) { double u = urand(), uz = u * z->zetan; if (uz < 1) return 0; if (uz < 1 + pow(0.5, z->theta)) return 1; uint64_t r = (uint64_t)((double)z->items * pow(z->eta * u - z->eta + 1, z->alpha)); return r >= z->items ? z->items - 1 : r; }
static uint64_t fnv(uint64_t v) { uint64_t h = 0xCBF29CE484222325ull; for (int i = 0; i < 8; i++) { h ^= v & 0xff; h *= 1099511628211ull; v >>= 8; } return h; }
/* dist: 0 zipf, 1 latest, 2 uniform, 3 moving hotspot */
typedef struct { const char *name; double rd, up, ins, scan, rmw; int dist; bool rins; } wl;
static const wl W[] = {{"ycsb-a", .5, .5, 0, 0, 0, 0, 0}, {"ycsb-b", .95, .05, 0, 0, 0, 0, 0}, {"ycsb-c", 1, 0, 0, 0, 0, 0, 0}, {"ycsb-d", .95, 0, .05, 0, 0, 1, 0}, {"ycsb-e", 0, 0, .05, .95, 0, 0, 0}, {"ycsb-f", .5, 0, 0, 0, .5, 0, 0}, {"hotspot", .95, .05, 0, 0, 0, 3, 0}, {"uniform", .95, .05, 0, 0, 0, 2, 0}, {"insert", .5, 0, .5, 0, 0, 0, 1}};
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static bool cb(void *c, uint64_t k, const void *v, uint32_t l) { (void)k; (void)v; (void)l; return --*(size_t *)c > 0; }
static double envd(const char *n, double d) { const char *s = getenv(n); return s && *s ? atof(s) : d; }
static void copy(const char *a, const char *b) { FILE *x = fopen(a, "rb"), *y = fopen(b, "wb"); if (!x || !y) { fprintf(stderr, "copy failed\n"); exit(1); } static char buf[1 << 20]; size_t r; while ((r = fread(buf, 1, sizeof buf, x)) > 0) if (fwrite(buf, 1, r, y) != r) { fprintf(stderr, "disk full\n"); exit(1); } fclose(x); fclose(y); }

int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "see header\n"); return 1; }
    cdb_config c = {0}; const char *tn = argv[2];
    c.tree = !strncmp(tn, "prolly", 6) ? CDB_PROLLY : !strcmp(tn, "btree") ? CDB_BTREE : CDB_CANON;
    if (c.tree == CDB_CANON && strcmp(tn, "canon")) { fprintf(stderr, "unknown tree\n"); return 1; }
    if (strchr(tn, ':')) c.prolly_target = (uint32_t)atoi(strchr(tn, ':') + 1);
    uint64_t n = 1ull << atoi(argv[3]); uint32_t vs = (uint32_t)atoi(argv[4]); const char *base = argv[5];
    double data = (double)n * (8.0 + vs), t0 = now_us();
    c.seed = 42; c.max_val = vs; c.digests = envd("DIGEST", 0) > 0;
    char p[600], q[600]; uint8_t v[CBT_MAX_VAL] = {0};
    if (!strcmp(argv[1], "load")) {
        uint64_t *pm = (uint64_t *)malloc(n * 8); for (uint64_t i = 0; i < n; i++) pm[i] = i;
        for (uint64_t i = n - 1; i > 0; i--) { uint64_t j = rnd() % (i + 1), t = pm[i]; pm[i] = pm[j]; pm[j] = t; }
        c.budget = (size_t)(data * 3); c.sync_every = 1 << 30; c.digests = c.tree != CDB_BTREE;
        dbt *b = NULL; cbt *t = NULL;                        /* the tree alone: no log during bulk load */
        if (c.tree == CDB_BTREE) b = dbt_open(base, vs, c.budget, false, 1, true);
        else { cbt_config k = {0}; k.rule = c.tree == CDB_PROLLY ? CBT_PROLLY : CBT_CANON; k.seed = 42; k.max_val = vs; k.prolly_target = c.prolly_target; k.pin_inner = true; k.digests = true; t = cbt_open(base, &k, c.budget, true, NULL); }
        for (uint64_t i = 0; i < n; i++) { memcpy(v, &pm[i], 8); if (b) dbt_put(b, pm[i] * 8, v); else cbt_put(t, pm[i] * 8, v, vs); }
        double ins = (now_us() - t0) / (double)n;
        if (b) { printf("btree: %.2f us/insert, valid %d\n", ins, dbt_validate(b)); dbt_close(b); }
        else {
            uint64_t lf, in, bl; double fill; cbt_layout(t, &lf, &in, &bl, &fill); const cbt_stats *s = cbt_get_stats(t);
            printf("%s: %.2f us/insert, valid %d, height %d, leaves %llu (%.2f blocks each, %.0f%% full), inner %llu, leaf pages changed per insert %.3f, pages examined %.3f\n", tn, ins, cbt_validate(t), cbt_height(t), (unsigned long long)lf, (double)bl / (double)lf, fill * 100, (unsigned long long)in, (double)s->leaf_changed / (double)n, (double)s->window_pages / (double)n);
            cbt_checkpoint(t, 0); cbt_close(t);
        }
        snprintf(p, 600, "%s.db", base); FILE *f = fopen(p, "rb"); fseek(f, 0, SEEK_END); printf("  file %.1f MB for %.1f MB of data\n", ftell(f) / 1e6, data / 1e6); fclose(f);
        return 0;
    }
    if (argc < 11) return 1;
    double pct = atof(argv[6]); const wl *w = NULL; for (size_t i = 0; i < sizeof W / sizeof *W; i++) if (!strcmp(W[i].name, argv[7])) w = &W[i];
    if (!w) { fprintf(stderr, "unknown workload\n"); return 1; }
    uint64_t warm = strtoull(argv[8], 0, 10), ops = strtoull(argv[9], 0, 10); uint64_t dig = (uint64_t)envd("DIGEST", 0);
    char run[520]; snprintf(run, sizeof run, "%s_run", base); snprintf(p, 600, "%s.db", base); snprintf(q, 600, "%s.db", run); copy(p, q); snprintf(q, 600, "%s.wal", run); remove(q);
    c.budget = (size_t)(data * pct / 100); c.cache_share = envd("SHARE", 0.75); c.kappa = envd("KAPPA", 4); c.sync_every = (int)envd("SYNC", 64);
    { FILE *f = fopen(q, "wb"); fclose(f); }
    cdb *d = cdb_open(run, &c, false);
    for (int s = (int)envd("SEED", 0); s > 0; s--) rs = rs * 6364136223846793005ull + 1442695040888963407ull;
    zipf z; zipf_init(&z, n, 0.99);
    uint64_t next = n, hb = 0, hl = n / 100, hp = (warm + ops) / 8 + 1; double *lat = (double *)malloc(ops * sizeof(double)); ns_stats a = {0}; double peak = 0, dt = 0; uint8_t o[CBT_MAX_VAL], dg[32]; uint64_t miss = 0;
    if (cdb_cbt(d)) cbt_reset_stats(cdb_cbt(d));
    for (uint64_t i = 0; i < warm + ops; i++) {
        if (i == warm) { cdb_checkpoint(d); a = *ns_get_stats(cdb_store(d)); if (cdb_cbt(d)) { cbt_reset_stats(cdb_cbt(d)); a = *ns_get_stats(cdb_store(d)); } t0 = now_us(); dt = 0; }
        double u = urand(), s0 = now_us(); uint64_t id;
        if (u < w->ins) { uint64_t k = w->rins ? rnd() % n * 8 + 1 + rnd() % 7 : 8 * next++; memcpy(v, &i, 8); cdb_put(d, k, v, vs); }
        else {
            u -= w->ins;
            if (w->dist == 1) { uint64_t r = zipf_next(&z); id = r >= next ? 0 : next - 1 - r; } else if (w->dist == 2) id = rnd() % n;
            else if (w->dist == 3) { if (i / hp * hp == i || !i) hb = rnd() % n; id = urand() < .9 ? (hb + rnd() % hl) % n : rnd() % n; } else id = fnv(zipf_next(&z)) % n;
            uint64_t k = id * 8;
            if (u < w->scan) { size_t len = 1 + rnd() % 100; cdb_scan(d, k, k + 8 * (4 * len + 64), cb, &len); }
            else if ((u -= w->scan) < w->up) { memcpy(v, &i, 8); cdb_put(d, k, v, vs); }
            else if ((u -= w->up) < w->rmw) { miss += !cdb_get(d, k, o, NULL); o[0]++; cdb_put(d, k, o, vs); }
            else miss += !cdb_get(d, k, o, NULL);
        }
        if (dig && (i + 1) % dig == 0) { double x = now_us(); cdb_root(d, dg); dt += now_us() - x; }
        if (i >= warm) lat[i - warm] = now_us() - s0;
        if ((i & 1023) == 0 && i >= warm) { double m = (double)cdb_dram_bytes(d); if (m > peak) peak = m; }
    }
    double secs = (now_us() - t0) / 1e6; cdb_checkpoint(d);
    if (envd("NS_COUNT_ONLY", 0) == 1) { secs = 1e30; memset(lat, 0, ops * sizeof *lat); dt = 0; }
    ns_stats b = *ns_get_stats(cdb_store(d)); double N = (double)ops;
    qsort(lat, ops, sizeof *lat, dcmp);
    const cdb_stats *cs = cdb_get_stats(d); const cbt_stats *ts = cdb_cbt(d) ? cbt_get_stats(cdb_cbt(d)) : NULL;
    double r = (double)(b.reads - a.reads) / N, rb = (double)(b.read_bytes - a.read_bytes) / N, wr = (double)(b.writes - a.writes) / N, wb = (double)(b.write_bytes - a.write_bytes) / N;
    printf("%-11s %-8s %4.1f%% share %.2f k %.0f | reads %.4f (%5.0f B) writes %.4f (%5.0f B) | %7.0f ops/s p50 %.1f p99 %.0f | dram %.2f/%.2f MB cached %zu gate %llu dig %.1f us/op miss %llu\n", tn, w->name, pct, c.cache_share, c.kappa, r, rb, wr, wb, N / secs, lat[ops / 2], lat[(size_t)(N * .99)], peak / 1e6, (double)c.budget / 1e6, cdb_cached(d), (unsigned long long)cs->gate_rejects, dt / N, (unsigned long long)miss);
    FILE *f = fopen(argv[10], "a"); fseek(f, 0, SEEK_END);
    if (!ftell(f)) fprintf(f, "tree,workload,budget_pct,share,kappa,seed,digest_every,n,vsize,ops,reads_per_op,read_bytes_per_op,writes_per_op,write_bytes_per_op,ops_per_s,p50_us,p99_us,peak_dram,budget,cached,leaf_changed_per_op,digest_us_per_op\n");
    fprintf(f, "%s,%s,%g,%g,%g,%d,%llu,%llu,%u,%llu,%.5f,%.1f,%.5f,%.1f,%.0f,%.2f,%.1f,%.0f,%zu,%zu,%.4f,%.2f\n", tn, w->name, pct, c.cache_share, c.kappa, (int)envd("SEED", 0), (unsigned long long)dig, (unsigned long long)n, vs, (unsigned long long)ops, r, rb, wr, wb, N / secs, lat[ops / 2], lat[(size_t)(N * .99)], peak, c.budget, cdb_cached(d), ts ? (double)ts->leaf_changed / N : 0, dt / N);
    fclose(f); cdb_crash(d);
    snprintf(q, 600, "%s.db", run); remove(q); snprintf(q, 600, "%s.wal", run); remove(q);
    return 0;
}
