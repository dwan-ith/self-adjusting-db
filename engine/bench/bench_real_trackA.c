/*
 * bench_real.c — real-system benchmark: szz vs disk B+-tree vs 2-Tree on
 * the same storage stack (node store with direct I/O, redo log with group
 * commit, shadow-paged checkpoints), under a DRAM budget.
 *
 *   bench_real load <engine> <lg_n> <vsize> <base_path>
 *   bench_real run  <engine> <lg_n> <vsize> <base_path> <budget_pct> <workload>
 *                   <warm_ops> <ops> <out.csv> [alpha] [p] [sync_every] [ckpt_every]
 *
 * engine:   szz | btree | twotree
 * workload: ycsb-a ycsb-b ycsb-c ycsb-d ycsb-e ycsb-f hotspot uniform
 *           (YCSB core workloads, generated to the YCSB spec: scrambled
 *            zipfian theta 0.99, "latest" for D, scans of 1..100 for E)
 * The run copies <base_path>.db to a scratch file first, so every run
 * starts from the identical loaded state.
 */
#include "szz.h"
#include "szx.h"
#include "dbt.h"
#include "zzt.h"
#ifdef HAVE_ROCKSDB
#  include "rdb_adapter.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
static double now_us(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
}
#else
static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
#endif

/* ---------------- engines behind one interface ---------------- */

typedef enum { E_SZZ, E_BT, E_TT, E_RDB, E_SZX, E_ZZT } eng_t;
#ifndef HAVE_ROCKSDB
typedef struct rdb rdb;
#endif
typedef struct {
    eng_t e; szz *z; dbt *b; tt *t; rdb *r; uint32_t vs; szx *x; zzt *zt;
} kvs;

static bool k_get(kvs *k, uint64_t key, void *o) {
    switch (k->e) {
    case E_SZZ: return szz_get(k->z, key, o);
    case E_SZX: return szx_get(k->x, key, o);
    case E_BT: return dbt_get(k->b, key, o);
    case E_TT: return tt_get(k->t, key, o);
    case E_ZZT: return zzt_get(k->zt, key, o);
#ifdef HAVE_ROCKSDB
    case E_RDB: return rdb_get(k->r, key, o);
#endif
    default: return false;
    }
}
static void k_put(kvs *k, uint64_t key, const void *v) {
    switch (k->e) {
    case E_SZZ: szz_put(k->z, key, v); break;
    case E_SZX: szx_put(k->x, key, v); break;
    case E_BT: dbt_put(k->b, key, v); break;
    case E_TT: tt_put(k->t, key, v); break;
    case E_ZZT: zzt_put(k->zt, key, v); break;
#ifdef HAVE_ROCKSDB
    case E_RDB: rdb_put(k->r, key, v); break;
#endif
    default: break;
    }
}
static bool k_cb(void *c, uint64_t key, const void *v) { (void)key; (void)v; size_t *left = (size_t *)c; return --*left > 0; }
static size_t k_scan(kvs *k, uint64_t lo, size_t len) {
    size_t left = len;
    uint64_t hi = lo + 4 * len + 64;        /* bounded window; stops after len records */
    switch (k->e) {
    case E_SZZ: return szz_scan(k->z, lo, hi, (szz_scan_fn)k_cb, &left);
    case E_SZX: return szx_scan(k->x, lo, hi, (szx_scan_fn)k_cb, &left);
    case E_BT: return dbt_scan(k->b, lo, hi, k_cb, &left);
    case E_TT: return tt_scan(k->t, lo, hi, k_cb, &left);
    case E_ZZT: return zzt_scan(k->zt, lo, hi, k_cb, &left);
#ifdef HAVE_ROCKSDB
    case E_RDB: return rdb_scan(k->r, lo, hi, k_cb, &left);
#endif
    default: return 0;
    }
}
static void k_ckpt(kvs *k) {
    switch (k->e) {
    case E_SZZ: szz_checkpoint(k->z); break;
    case E_SZX: szx_checkpoint(k->x); break;
    case E_BT: dbt_checkpoint(k->b); break;
    case E_TT: tt_checkpoint(k->t); break;
    case E_ZZT: zzt_checkpoint(k->zt); break;
#ifdef HAVE_ROCKSDB
    case E_RDB: rdb_flush(k->r); break;
#endif
    default: break;
    }
}
static nstore *k_ns(kvs *k) {
    if (k->e == E_SZX) return szx_store(k->x);
    if (k->e == E_ZZT) return zzt_store(k->zt);
    return k->e == E_SZZ ? szz_store(k->z) : k->e == E_BT ? dbt_store(k->b) : k->e == E_TT ? tt_store(k->t) : NULL;
}
/* data-structure I/O so far (logs excluded for every engine) */
static ns_stats k_stats(kvs *k) {
    ns_stats st = {0};
    nstore *ns = k_ns(k);
    if (ns) return *ns_get_stats(ns);
#ifdef HAVE_ROCKSDB
    uint64_t r, rb, w, wb;
    rdb_io(k->r, &r, &rb, &w, &wb);
    st.reads = r; st.read_bytes = rb; st.writes = w; st.write_bytes = wb;
#endif
    return st;
}
static size_t k_dram(kvs *k) {
    switch (k->e) {
    case E_SZZ: return szz_dram_bytes(k->z);
    case E_SZX: return szx_dram_bytes(k->x);
    case E_BT: return dbt_dram_bytes(k->b);
    case E_TT: return tt_dram_bytes(k->t);
    case E_ZZT: return zzt_dram_bytes(k->zt);
#ifdef HAVE_ROCKSDB
    case E_RDB: return rdb_dram_bytes(k->r);
#endif
    default: return 0;
    }
}
static void k_close(kvs *k) {
    switch (k->e) {
    case E_SZZ: szz_crash(k->z); break;
    case E_SZX: szx_crash(k->x); break;
    case E_BT: dbt_crash(k->b); break;
    case E_TT: tt_close(k->t); break;
    case E_ZZT: zzt_close(k->zt); break;
#ifdef HAVE_ROCKSDB
    case E_RDB: rdb_close(k->r); break;
#endif
    default: break;
    }
}

/* ---------------- workload generators ---------------- */

static uint64_t rs = 0x1234567ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static double urand(void) { return (double)(rnd() >> 11) * 0x1.0p-53; }

/* YCSB ZipfianGenerator (Gray et al.) over [0, items) */
typedef struct { uint64_t items; double theta, zetan, alpha, eta, zeta2; } zipf;
static double zeta(uint64_t n, double th) { double s = 0; for (uint64_t i = 1; i <= n; i++) s += 1.0 / pow((double)i, th); return s; }
static void zipf_init(zipf *z, uint64_t items, double theta) {
    z->items = items; z->theta = theta;
    z->zetan = zeta(items, theta); z->zeta2 = zeta(2, theta);
    z->alpha = 1.0 / (1.0 - theta);
    z->eta = (1 - pow(2.0 / (double)items, 1 - theta)) / (1 - z->zeta2 / z->zetan);
}
static uint64_t zipf_next(const zipf *z) {
    double u = urand(), uz = u * z->zetan;
    if (uz < 1.0) return 0;
    if (uz < 1.0 + pow(0.5, z->theta)) return 1;
    uint64_t r = (uint64_t)((double)z->items * pow(z->eta * u - z->eta + 1, z->alpha));
    return r >= z->items ? z->items - 1 : r;
}
static uint64_t fnv64(uint64_t v) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < 8; i++) { h ^= v & 0xff; h *= 1099511628211ull; v >>= 8; }
    return h;
}

typedef enum { OP_READ, OP_UPDATE, OP_INSERT, OP_SCAN, OP_RMW } op_t;
typedef struct {
    const char *name;
    double rd, up, ins, scan, rmw;
    int dist;                                   /* 0 zipf-scrambled, 1 latest, 2 uniform, 3 hotspot */
} wl;
static const wl WLS[] = {
    {"ycsb-a", 0.50, 0.50, 0, 0, 0, 0}, {"ycsb-b", 0.95, 0.05, 0, 0, 0, 0},
    {"ycsb-c", 1.00, 0, 0, 0, 0, 0},    {"ycsb-d", 0.95, 0, 0.05, 0, 0, 1},
    {"ycsb-e", 0, 0, 0.05, 0.95, 0, 0}, {"ycsb-f", 0.50, 0, 0, 0, 0.50, 0},
    {"hotspot", 0.95, 0.05, 0, 0, 0, 3}, {"uniform", 0.95, 0.05, 0, 0, 0, 2},
};

typedef struct {
    const wl *w; zipf z; uint64_t n, next_ins;
    uint64_t hs_base, hs_len, hs_phase, ops;
} gen;

static uint64_t pick(gen *g) {
    switch (g->w->dist) {
    case 1: { uint64_t r = zipf_next(&g->z); uint64_t mx = g->next_ins - 1; return r > mx ? 0 : mx - r; }
    case 2: return rnd() % g->n;
    case 3:
        if (g->ops % g->hs_phase == 0) g->hs_base = rnd() % g->n;
        return urand() < 0.9 ? (g->hs_base + rnd() % g->hs_len) % g->n : rnd() % g->n;
    default: return fnv64(zipf_next(&g->z)) % g->n;
    }
}
static op_t next_op(gen *g, uint64_t *key, size_t *len) {
    double u = urand();
    const wl *w = g->w;
    g->ops++;
    if (u < w->ins) { *key = g->next_ins++; return OP_INSERT; }
    u -= w->ins;
    *key = pick(g);
    if (u < w->scan) { *len = 1 + rnd() % 100; return OP_SCAN; }
    u -= w->scan;
    if (u < w->up) return OP_UPDATE;
    u -= w->up;
    if (u < w->rmw) return OP_RMW;
    return OP_READ;
}

/* ---------------- helpers ---------------- */

/* ---------------- trace replay ----------------
 * Binary trace from tools/trace_conv: (u64 key hash, u8 op) records. Keys get
 * dense ids in order of first appearance; id i maps to loaded key
 * perm[i mod n] (a fixed random permutation), so the trace's popularity
 * distribution is kept while hot keys stay scattered over the key space.
 * get -> read; set and delete -> update (keys are never removed, so every
 * read hits, as in a cache's backing store). */
typedef struct { uint64_t *key; uint8_t *op; uint64_t len, distinct; } trace;

static bool trace_load(trace *t, const char *path, uint64_t n, uint64_t want) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open trace %s\n", path); return false; }
    t->key = (uint64_t *)malloc(want * 8); t->op = (uint8_t *)malloc(want);
    size_t cap = 1; while (cap < 2 * want) cap <<= 1;
    uint64_t *hk = (uint64_t *)malloc(cap * 8); uint32_t *hv = (uint32_t *)malloc(cap * 4);
    uint64_t *perm = (uint64_t *)malloc(n * 8);
    if (!t->key || !t->op || !hk || !hv || !perm) { fprintf(stderr, "trace: out of memory\n"); return false; }
    memset(hk, 0xff, cap * 8);
    uint64_t ps = 0xABCDEF12345ull;
    for (uint64_t i = 0; i < n; i++) perm[i] = i;
    for (uint64_t i = n - 1; i > 0; i--) { ps ^= ps << 13; ps ^= ps >> 7; ps ^= ps << 17; uint64_t j = ps % (i + 1), x = perm[i]; perm[i] = perm[j]; perm[j] = x; }
    uint8_t rec[9];
    while (t->len < want && fread(rec, 1, 9, f) == 9) {
        uint64_t k; memcpy(&k, rec, 8);
        if (k == UINT64_MAX) k--;
        size_t h = (size_t)(k * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
        while (hk[h] != UINT64_MAX && hk[h] != k) h = (h + 1) & (cap - 1);
        if (hk[h] == UINT64_MAX) { hk[h] = k; hv[h] = (uint32_t)t->distinct++; }
        t->key[t->len] = perm[hv[h] % n];
        t->op[t->len++] = rec[8];
    }
    fclose(f); free(hk); free(hv); free(perm);
    fprintf(stderr, "trace %s: %llu requests, %llu distinct keys%s\n", path, (unsigned long long)t->len,
            (unsigned long long)t->distinct, t->distinct > n ? " (folded onto the loaded keys)" : "");
    return t->len > 0;
}
static op_t trace_next(const trace *t, uint64_t i, uint64_t *key) {
    *key = t->key[i];
    return t->op[i] == 0 ? OP_READ : OP_UPDATE;
}

static void copy_file(const char *src, const char *dst) {
    FILE *a = fopen(src, "rb"), *b = fopen(dst, "wb");
    if (!a || !b) { fprintf(stderr, "copy %s -> %s failed\n", src, dst); exit(1); }
    static char buf[1 << 20];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, r, b);
    fclose(a); fclose(b);
}
static void cat(char *o, size_t cap, const char *a, const char *b) { snprintf(o, cap, "%s%s", a, b); }

static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static eng_t parse_eng(const char *s) {
    if (!strcmp(s, "szz")) return E_SZZ;
    if (!strcmp(s, "szx") || !strcmp(s, "szxp") || !strcmp(s, "szxr")) return E_SZX;
    if (!strcmp(s, "btree") || !strcmp(s, "btreep")) return E_BT;
    if (!strcmp(s, "twotree")) return E_TT;
    if (!strcmp(s, "zzt")) return E_ZZT;
#ifdef HAVE_ROCKSDB
    if (!strcmp(s, "rocksdb")) return E_RDB;
#endif
    fprintf(stderr, "unknown engine %s\n", s); exit(1);
}

int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "usage: see header\n"); return 1; }
    bool load = !strcmp(argv[1], "load");
    eng_t e = parse_eng(argv[2]);
    int lg = atoi(argv[3]);
    uint32_t vs = (uint32_t)atoi(argv[4]);
    const char *base = argv[5];
    uint64_t n = 1ull << lg;
    double data = (double)n * (8.0 + vs);
    char p1[600], p2[600];

    if (load) {
        /* load in a random order with a generous budget, then checkpoint */
        uint64_t *perm = (uint64_t *)malloc(n * 8);
        for (uint64_t i = 0; i < n; i++) perm[i] = i;
        for (uint64_t i = n - 1; i > 0; i--) { uint64_t j = rnd() % (i + 1), t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
        uint8_t *v = (uint8_t *)calloc(1, vs);
        double t0 = now_us();
        kvs k = {e, NULL, NULL, NULL, NULL, vs, NULL, NULL};
        size_t big = (size_t)(data * 3);
#ifdef HAVE_ROCKSDB
        if (e == E_RDB) {
            /* random-order puts, then a full compaction: the steady state of a loaded LSM */
            k.r = rdb_open(base, vs, 64u << 20, 1000000, true);
            for (uint64_t i = 0; i < n; i++) { memcpy(v, &perm[i], 8); rdb_put(k.r, perm[i], v); }
            rdb_flush(k.r); rdb_compact(k.r); rdb_close(k.r);
            char cmd[700]; snprintf(cmd, sizeof cmd, "du -sb '%s'", base);
            printf("loaded rocksdb: %llu records in %.1f s\n", (unsigned long long)n, (now_us() - t0) / 1e6);
            if (system(cmd) != 0) { /* size report only */ }
            return 0;
        }
#endif
        if (e == E_SZZ) { szz_config c = {0}; c.vsize = vs; c.band = getenv("SZZ_BAND") ? (unsigned)atoi(getenv("SZZ_BAND")) : 5; c.leaf_band = getenv("SZZ_LEAF_BAND") ? (unsigned)atoi(getenv("SZZ_LEAF_BAND")) : 0; c.budget = big; c.seed = 42; c.sync_every = 1; k.z = szz_open(base, &c, true); }
        else if (e == E_SZX) { szx_config c = {0}; c.vsize = vs; c.band = getenv("SZX_BAND") ? (unsigned)atoi(getenv("SZX_BAND")) : 6; c.leaf_band = getenv("SZX_LEAF_BAND") ? (unsigned)atoi(getenv("SZX_LEAF_BAND")) : 5; c.budget = big; c.seed = 42; c.sync_every = 1; k.x = szx_open(base, &c, true); }
        else k.b = dbt_open(base, vs, big, false, 1, true);       /* 2-Tree loads into its cold B+-tree */
        for (uint64_t i = 0; i < n; i++) { memcpy(v, &perm[i], 8); if (e == E_SZZ) szz_put(k.z, perm[i], v); else if (e == E_SZX) szx_put(k.x, perm[i], v); else dbt_put(k.b, perm[i], v); }
        if (e == E_SZZ) szz_close(k.z); else if (e == E_SZX) { printf("szx: valid %d\n", szx_validate(k.x)); szx_close(k.x); } else dbt_close(k.b);
        cat(p1, sizeof p1, base, ".db");
        FILE *f = fopen(p1, "rb"); fseek(f, 0, SEEK_END); long long sz = ftell(f); fclose(f);
        printf("loaded %s: %llu records in %.1f s, file %.1f MB (data %.1f MB, %.0f%% space efficiency)\n",
               argv[2], (unsigned long long)n, (now_us() - t0) / 1e6, sz / 1e6, data / 1e6, 100.0 * data / (double)sz);
        free(perm); free(v);
        return 0;
    }

    if (argc < 11) { fprintf(stderr, "run: missing args\n"); return 1; }
    double pct = atof(argv[6]);
    const char *wname = argv[7];
    uint64_t warm = (uint64_t)atoll(argv[8]), ops = (uint64_t)atoll(argv[9]);
    const char *out = argv[10];
    double alpha = argc > 11 ? atof(argv[11]) : 0.75;
    double pp = argc > 12 ? atof(argv[12]) : 0.1;
    int sync_every = argc > 13 ? atoi(argv[13]) : 64;
    uint64_t ckpt_every = argc > 14 ? (uint64_t)atoll(argv[14]) : 250000;
    const wl *w = NULL;
    for (size_t i = 0; i < sizeof WLS / sizeof *WLS; i++) if (!strcmp(WLS[i].name, wname)) w = &WLS[i];
    static const wl TRACE_WL = {"trace", 0, 0, 0, 0, 0, 0};
    trace tr = {0};
    if (!strncmp(wname, "trace:", 6)) {
        w = &TRACE_WL;
        if (!trace_load(&tr, wname + 6, n, warm + ops)) return 1;
        if (warm + ops > tr.len) { warm = tr.len / 3; ops = tr.len - warm; }
        const char *b = strrchr(wname, '/'); wname = b ? b + 1 : wname + 6;
    }
    if (!w) { fprintf(stderr, "unknown workload\n"); return 1; }
    size_t M = (size_t)(data * pct / 100.0);

    /* fresh copy of the loaded database */
    char run[520]; snprintf(run, sizeof run, "%s_run", base);
    cat(p1, sizeof p1, base, ".db"); cat(p2, sizeof p2, run, ".db");
    if (e == E_RDB) {
        char cmd[1400]; snprintf(cmd, sizeof cmd, "rm -rf '%s' && cp -r '%s' '%s'", run, base, run);
        if (system(cmd) != 0) { fprintf(stderr, "copy failed\n"); return 1; }
    } else copy_file(p1, p2);
    cat(p2, sizeof p2, run, ".wal"); remove(p2);
    cat(p2, sizeof p2, run, ".ttwal"); remove(p2);

    kvs k = {e, NULL, NULL, NULL, NULL, vs, NULL, NULL};
#ifdef HAVE_ROCKSDB
    if (e == E_RDB) k.r = rdb_open(run, vs, M, sync_every, false); else
#endif
    if (e == E_SZZ) {
        szz_config c = {0}; c.vsize = vs; c.band = 5; c.budget = M; c.seed = 42; c.sync_every = sync_every; c.use_wal = true;
        k.z = szz_open(run, &c, false);
        double per = (20.0 + vs) * 1.3 + 24.0;           /* node bytes per hot record incl. slack + index */
        szz_set_hot_share(k.z, alpha, per);
        if (getenv("SZZ_ADAPT_SHARE")) szz_set_adaptive_share(k.z, true);
    } else if (e == E_SZX) {
        szx_config c = {0}; c.vsize = vs; c.budget = M; c.seed = 42; c.sync_every = sync_every; c.use_wal = true;
        c.kappa = getenv("SZX_KAPPA") ? atof(getenv("SZX_KAPPA")) : 8.0;
        c.pin_inner = !strcmp(argv[2], "szxp");
        c.rank_tier = !strcmp(argv[2], "szxr");
        k.x = szx_open(run, &c, false);
        szx_set_hot_share(k.x, alpha);
    } else if (e == E_BT) {
        k.b = dbt_open(run, vs, M, true, sync_every, false);
        dbt_set_budget(k.b, M);
        if (!strcmp(argv[2], "btreep")) dbt_pin_inner(k.b, true);
    } else if (e == E_ZZT) {
        k.zt = zzt_open(run, vs, M, alpha, true, sync_every, false, 42);
    } else {
        k.t = tt_open(run, vs, M, alpha, pp, true, sync_every, false, 9);
    }

    gen g = {0};
    g.w = w; g.n = n; g.next_ins = n;
    g.hs_len = n / 100; g.hs_phase = (warm + ops) / 8 + 1;
    zipf_init(&g.z, n, 0.99);
    uint8_t *v = (uint8_t *)calloc(1, vs), *o = (uint8_t *)calloc(1, vs);
    double *lat = (double *)malloc(ops * sizeof(double));
    ns_stats s0 = {0};
    double t0 = 0, peak_dram = 0;
    uint64_t found = 0;
    for (uint64_t i = 0; i < warm + ops; i++) {
        if (i == warm) { s0 = k_stats(&k); t0 = now_us(); }
        uint64_t key; size_t len = 0;
        op_t op = tr.len ? trace_next(&tr, i, &key) : next_op(&g, &key, &len);
        double a = now_us();
        switch (op) {
        case OP_READ: found += k_get(&k, key, o); break;
        case OP_UPDATE: memcpy(v, &i, 8); k_put(&k, key, v); break;
        case OP_INSERT: memcpy(v, &key, 8); k_put(&k, key, v); break;
        case OP_SCAN: found += k_scan(&k, key, len) > 0; break;
        case OP_RMW: found += k_get(&k, key, o); o[0]++; k_put(&k, key, o); break;
        }
        if (ckpt_every && (i + 1) % ckpt_every == 0) k_ckpt(&k);
        if (i >= warm) lat[i - warm] = now_us() - a;
        if ((i & 4095) == 0) { double d = (double)k_dram(&k); if (i >= warm && d > peak_dram) peak_dram = d; }
    }
    double secs = (now_us() - t0) / 1e6;
    ns_stats s1v = k_stats(&k), *s1 = &s1v;
    double rd = (double)(s1->reads - s0.reads) / (double)ops, wr = (double)(s1->writes - s0.writes) / (double)ops;
    double wb = (double)(s1->write_bytes - s0.write_bytes) / (double)ops;
    double rb = (double)(s1->read_bytes - s0.read_bytes) / (double)ops;
    qsort(lat, ops, sizeof *lat, dcmp);
    double mean = 0; for (uint64_t i = 0; i < ops; i++) mean += lat[i]; mean /= (double)ops;
    double p50 = lat[ops / 2], p99 = lat[(size_t)(ops * 0.99)], p999 = lat[(size_t)(ops * 0.999)];
    uint64_t mig = e == E_SZX ? szx_get_stats(k.x)->promotions + szx_get_stats(k.x)->demotions : e == E_ZZT ? zzt_get_stats(k.zt)->promotions + zzt_get_stats(k.zt)->demotions : e == E_SZZ ? szz_get_stats(k.z)->promotions + szz_get_stats(k.z)->demotions : e == E_TT ? tt_migrations(k.t) : 0;
    char cfg[64];
    if (e == E_SZZ) snprintf(cfg, sizeof cfg, "a=%.2f%s hot=%zu", szz_hot_share(k.z), getenv("SZZ_ADAPT_SHARE") ? "(ada)" : "", szz_hot_count(k.z));
    else if (e == E_SZX) snprintf(cfg, sizeof cfg, "a=%.2f k=%s hot=%zu", alpha, getenv("SZX_KAPPA") ? getenv("SZX_KAPPA") : "8", szx_hot_count(k.x));
    else if (e == E_ZZT) snprintf(cfg, sizeof cfg, "a=%.2f hits=%llu", alpha, (unsigned long long)zzt_get_stats(k.zt)->hot_hits);
    else if (e == E_TT) snprintf(cfg, sizeof cfg, "a=%.2f p=%.2f", alpha, pp);
    else snprintf(cfg, sizeof cfg, "-");
    printf("%-8s %-8s %5.1f%% %9.0f ops/s  mean %7.1f us  p50 %7.1f  p99 %8.1f  p99.9 %8.1f  reads/op %.3f (%.0f B)  writes/op %.3f (%.0f B)  dram %.1f/%.1f MB  %s\n",
           argv[2], wname, pct, (double)ops / secs, mean, p50, p99, p999, rd, rb, wr, wb, peak_dram / 1e6, (double)M / 1e6, cfg);
    FILE *f = fopen(out, "a");
    if (f) {
        fseek(f, 0, SEEK_END);
        if (ftell(f) == 0) fprintf(f, "engine,workload,budget_pct,n,vsize,ops,ops_per_s,mean_us,p50_us,p99_us,p999_us,reads_per_op,read_bytes_per_op,writes_per_op,write_bytes_per_op,peak_dram_mb,budget_mb,migrations,cfg\n");
        fprintf(f, "%s,%s,%.1f,%llu,%u,%llu,%.0f,%.2f,%.2f,%.2f,%.2f,%.4f,%.1f,%.4f,%.1f,%.2f,%.2f,%llu,%s\n",
                argv[2], wname, pct, (unsigned long long)n, vs, (unsigned long long)ops, (double)ops / secs, mean, p50, p99, p999,
                rd, rb, wr, wb, peak_dram / 1e6, (double)M / 1e6, (unsigned long long)mig, cfg);
        fclose(f);
    }
    (void)found;
    if (getenv("BR_DEBUG") && k_ns(&k)) { nstore *ns = k_ns(&k); fprintf(stderr, "  resident %zu pinned %zu overhead %zu total %zu blocks %llu\n",
        ns_resident_bytes(ns), ns_pinned_bytes(ns), ns_overhead_bytes(ns), k_dram(&k), (unsigned long long)ns_file_blocks(ns));
        const ns_stats *q = ns_get_stats(ns);
        fprintf(stderr, "  hits %llu misses %llu evictions %llu (dirty %llu)\n", (unsigned long long)q->hits,
                (unsigned long long)q->misses, (unsigned long long)q->evictions, (unsigned long long)q->dirty_evictions);
        if (e == E_SZZ) { const szz_stats *z = szz_get_stats(k.z);
            fprintf(stderr, "  gets %llu puts %llu nodes/op %.2f promotions %llu demotions %llu admission tests %llu\n",
                    (unsigned long long)z->gets, (unsigned long long)z->puts, (double)z->nodes_visited / (double)(z->gets + z->puts + 1),
                    (unsigned long long)z->promotions, (unsigned long long)z->demotions, (unsigned long long)z->admission_tests);
            fprintf(stderr, "  misses by level:"); for (int l = 0; l < 16; l++) if (z->miss_by_level[l]) fprintf(stderr, " L%d=%llu", l, (unsigned long long)z->miss_by_level[l]); fprintf(stderr, "\n"); } }
    if (getenv("BR_DEBUG") && e == E_SZX) { const szx_stats *z = szx_get_stats(k.x);
        fprintf(stderr, "  szx: hot %zu/%zu hot_hits %llu promotions %llu demotions %llu writebacks %llu adm_tests %llu density_rejects %llu nodes/op %.2f\n",
                szx_hot_count(k.x), szx_hot_capacity(k.x), (unsigned long long)z->hot_hits, (unsigned long long)z->promotions, (unsigned long long)z->demotions,
                (unsigned long long)z->writebacks, (unsigned long long)z->admission_tests, (unsigned long long)z->density_rejects, (double)z->nodes_visited / (double)(z->gets + z->puts + 1));
        fprintf(stderr, "  tier: tau_q %d tier_rejects %llu tier_demotions %llu\n", z->tau_q, (unsigned long long)z->tier_rejects, (unsigned long long)z->tier_demotions);
        fprintf(stderr, "  misses by level:"); for (int l = 0; l < 16; l++) if (z->miss_by_level[l]) fprintf(stderr, " L%d=%llu", l, (unsigned long long)z->miss_by_level[l]); fprintf(stderr, "\n"); }
    k_close(&k);
    free(v); free(o); free(lat);
    return 0;
}
