/*
 * bench_adse.c — Unified Q1 Experimental Benchmark Harness for ADSE & Baselines.
 *
 * Modes:
 *   bench_adse load <engine> <lg_n> <vsize> <base_path>
 *   bench_adse run  <engine> <lg_n> <vsize> <base_path> <budget_pct> <workload>
 *                   <warm_ops> <ops> <seed> <out.csv>
 *   bench_adse dump <lg_n> <workload> <warm_ops> <ops> <seed> <out.wlb>
 *
 * Engines:
 *   adse_cost | adse_cost_adapt | adse_canon | adse_szx |
 *   adse_page | adse_rec | adse_5050 | adse_kappa |
 *   btreep | twotree | szxp | zzt
 *
 * Workloads:
 *   ycsb-a .. ycsb-f | hotspot | uniform | multiphase |
 *   phase:<zipf>:<sigma>:<scan_frac>:<write_frac> |
 *   trace-native:<file> | trace-scrambled:<file>
 *
 * Env vars:
 *   HOT_INDEX=hash|perleaf|btree|treap|zz_static|zz_adaptive|zz_aug (default hash)
 *   SYNC_EVERY=64   CKPT_EVERY=250000   DIGEST=0|1   TS_CSV=path/to/timeseries.csv
 *   DEV_PROFILE=nvme|sata|ebs|cxl  (optional cost-model override)
 */
#include "adse.h"
#include "dbt.h"
#include "szx.h"
#include "zzt.h"
#include "plat.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_rs = 0x1234567ull;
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
    z->items = n; z->theta = th;
    if (th <= 1e-6) return;
    z->zetan = zeta(n, th);
    z->alpha = 1.0 / (1.0 - th);
    z->eta = (1.0 - pow(2.0 / (double)n, 1.0 - th)) / (1.0 - zeta(2, th) / z->zetan);
}
static uint64_t zipf_next(const zipf_t *z) {
    if (z->theta <= 1e-6) return rnd() % z->items;
    double u = urand(), uz = u * z->zetan;
    if (uz < 1.0) return 0;
    if (uz < 1.0 + pow(0.5, z->theta)) return 1;
    uint64_t r = (uint64_t)((double)z->items * pow(z->eta * u - z->eta + 1.0, z->alpha));
    return r >= z->items ? z->items - 1 : r;
}

typedef enum { OP_GET = 0, OP_PUT = 1, OP_DEL = 2, OP_SCAN = 3, OP_RMW = 4, OP_INS = 5 } op_kind;

/* ---------------- Trace loader (v1 9B + v2 17B; native & scrambled) ---------------- */
typedef struct { uint64_t key_hash, lex; uint32_t id; } tr_key_ent;
static int cmp_lex(const void *a, const void *b) {
    const tr_key_ent *x = (const tr_key_ent *)a, *y = (const tr_key_ent *)b;
    if (x->lex != y->lex) return x->lex < y->lex ? -1 : 1;
    return x->key_hash < y->key_hash ? -1 : x->key_hash > y->key_hash;
}

typedef struct { uint64_t *keys; uint8_t *ops; uint64_t len, distinct; } trace_t;

static bool trace_load(trace_t *t, const char *path, uint64_t n, uint64_t want, bool native_order) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open trace %s\n", path); return false; }
    char magic[8];
    bool v2 = (fread(magic, 1, 8, f) == 8 && memcmp(magic, "TRV20001", 8) == 0);
    if (!v2) fseek(f, 0, SEEK_SET);

    uint64_t *raw_k = (uint64_t *)malloc(want * 8);
    uint64_t *raw_l = (uint64_t *)malloc(want * 8);
    uint8_t  *raw_o = (uint8_t *)malloc(want);
    size_t cap = 1; while (cap < 2 * want) cap <<= 1;
    uint64_t *hk = (uint64_t *)malloc(cap * 8);
    uint32_t *hv = (uint32_t *)malloc(cap * 4);
    tr_key_ent *uniq = (tr_key_ent *)malloc(want * sizeof(tr_key_ent));
    if (!raw_k || !raw_l || !raw_o || !hk || !hv || !uniq) abort();
    memset(hk, 0xff, cap * 8);

    uint8_t rec[17];
    size_t rsz = v2 ? 17 : 9;
    t->len = 0; t->distinct = 0;
    while (t->len < want && fread(rec, 1, rsz, f) == rsz) {
        uint64_t k = 0, lex = 0;
        memcpy(&k, rec, 8);
        if (k == UINT64_MAX) k--;
        if (v2) { memcpy(&lex, rec + 8, 8); raw_o[t->len] = rec[16]; }
        else    { lex = k; raw_o[t->len] = rec[8]; }
        size_t h = (size_t)(k * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
        while (hk[h] != UINT64_MAX && hk[h] != k) h = (h + 1) & (cap - 1);
        if (hk[h] == UINT64_MAX) {
            uint32_t id = (uint32_t)t->distinct++;
            hk[h] = k; hv[h] = id;
            uniq[id] = (tr_key_ent){k, lex, id};
        }
        raw_k[t->len] = hv[h];
        raw_l[t->len] = lex;
        t->len++;
    }
    fclose(f);

    uint64_t *id_to_key = (uint64_t *)malloc(t->distinct * 8);
    if (native_order) {
        /* Order-preserving mapping: preserves native prefix/spatial locality! */
        qsort(uniq, t->distinct, sizeof(tr_key_ent), cmp_lex);
        for (uint64_t r = 0; r < t->distinct; r++)
            id_to_key[uniq[r].id] = (r * n) / (t->distinct ? t->distinct : 1);
    } else {
        /* Scrambled mapping: isolates pure temporal skew */
        uint64_t *perm = (uint64_t *)malloc(n * 8);
        uint64_t ps = 0xABCDEF12345ull;
        for (uint64_t i = 0; i < n; i++) perm[i] = i;
        for (uint64_t i = n - 1; i > 0; i--) {
            ps ^= ps << 13; ps ^= ps >> 7; ps ^= ps << 17;
            uint64_t j = ps % (i + 1), tmp = perm[i]; perm[i] = perm[j]; perm[j] = tmp;
        }
        for (uint64_t id = 0; id < t->distinct; id++) id_to_key[id] = perm[id % n];
        free(perm);
    }

    t->keys = (uint64_t *)malloc(t->len * 8);
    t->ops  = raw_o;
    for (uint64_t i = 0; i < t->len; i++) t->keys[i] = id_to_key[raw_k[i]];
    free(raw_k); free(raw_l); free(hk); free(hv); free(uniq); free(id_to_key);
    return t->len > 0;
}

/* ---------------- Workload generator ---------------- */
typedef struct {
    const char *name;
    double rd, wr, ins, scan, rmw;
    int dist; /* 0 zipf-scr, 1 latest, 2 uniform, 3 hotspot, 4 phase(sigma), 5 multiphase */
    double theta, sigma;
} wl_spec;

static bool parse_wl(const char *s, wl_spec *out) {
    memset(out, 0, sizeof *out);
    out->name = s; out->theta = 0.99;
    if (!strcmp(s, "ycsb-a"))  { out->rd=.50; out->wr=.50; out->dist=0; return true; }
    if (!strcmp(s, "ycsb-b"))  { out->rd=.95; out->wr=.05; out->dist=0; return true; }
    if (!strcmp(s, "ycsb-c"))  { out->rd=1.0; out->dist=0; return true; }
    if (!strcmp(s, "ycsb-d"))  { out->rd=.95; out->ins=.05; out->dist=1; return true; }
    if (!strcmp(s, "ycsb-e"))  { out->scan=.95; out->ins=.05; out->dist=0; return true; }
    if (!strcmp(s, "ycsb-f"))  { out->rd=.50; out->rmw=.50; out->dist=0; return true; }
    if (!strcmp(s, "insert"))  { out->ins=1.0; out->dist=2; return true; }
    if (!strcmp(s, "hotspot")) { out->rd=.95; out->wr=.05; out->dist=3; return true; }
    if (!strcmp(s, "uniform")) { out->rd=.95; out->wr=.05; out->dist=2; return true; }
    if (!strcmp(s, "multiphase")) { out->rd=.90; out->wr=.10; out->dist=5; return true; }
    if (!strncmp(s, "phase:", 6)) {
        double th = 0.99, sg = 0.0, sc = 0.0, wr = 0.0;
        if (sscanf(s + 6, "%lf:%lf:%lf:%lf", &th, &sg, &sc, &wr) >= 2) {
            out->dist = 4; out->theta = th; out->sigma = sg;
            out->scan = sc; out->wr = wr; out->rd = 1.0 - sc - wr;
            return true;
        }
    }
    return false;
}

typedef struct {
    wl_spec  w;
    zipf_t   z;
    uint64_t n, next_ins, ops, total_ops;
    uint64_t hs_base, hs_len, hs_phase;
} gen_t;

static op_kind gen_next(gen_t *g, uint64_t *key, size_t *scan_len) {
    uint64_t i = g->ops++;
    double u = urand();
    *scan_len = 0;

    if (g->w.dist == 5) {
        /* 6-phase non-stationary regime sequence:
         * 0:Uniform -> 1:Scattered Zipf -> 2:Clustered Hotspot -> 3:Scans -> 4:Moving Hotspot -> 5:Scattered Zipf */
        uint64_t plen = g->total_ops / 6 + 1;
        int ph = (int)(i / plen);
        if (ph == 0) {
            *key = rnd() % g->n;
            return u < 0.05 ? OP_PUT : OP_GET;
        } else if (ph == 1 || ph == 5) {
            *key = splitmix64(zipf_next(&g->z)) % g->n;
            return u < 0.10 ? OP_PUT : OP_GET;
        } else if (ph == 2) {
            *key = (urand() < 0.92) ? (g->n / 4 + rnd() % (g->n / 100)) % g->n : rnd() % g->n;
            return u < 0.10 ? OP_PUT : OP_GET;
        } else if (ph == 3) {
            *key = rnd() % g->n;
            *scan_len = 16 + rnd() % 64;
            return u < 0.75 ? OP_SCAN : OP_GET;
        } else {
            if (i % (plen / 3 + 1) == 0) g->hs_base = rnd() % g->n;
            *key = (urand() < 0.92) ? (g->hs_base + rnd() % (g->n / 100)) % g->n : rnd() % g->n;
            return u < 0.10 ? OP_PUT : OP_GET;
        }
    }

    if (u < g->w.ins) { *key = g->next_ins++; return OP_INS; }
    u -= g->w.ins;

    if (g->w.dist == 1) {
        uint64_t r = zipf_next(&g->z), mx = g->next_ins - 1;
        *key = r > mx ? 0 : mx - r;
    } else if (g->w.dist == 2) {
        *key = rnd() % g->n;
    } else if (g->w.dist == 3) {
        if (i % g->hs_phase == 0) g->hs_base = rnd() % g->n;
        *key = urand() < 0.9 ? (g->hs_base + rnd() % g->hs_len) % g->n : rnd() % g->n;
    } else if (g->w.dist == 4) {
        /* Continuous spatial clustering sigma in [0, 1] matching oracle_solver.c */
        uint64_t r = zipf_next(&g->z);
        double hu = (double)(splitmix64(r ^ 0x516AAull) >> 11) * (1.0 / 9007199254740992.0);
        *key = (hu < g->w.sigma) ? (r % g->n) : (splitmix64(r ^ 0x998877ull) % g->n);
    } else {
        *key = splitmix64(zipf_next(&g->z)) % g->n;
    }

    if (u < g->w.scan) { *scan_len = 1 + rnd() % 100; return OP_SCAN; }
    u -= g->w.scan;
    if (u < g->w.wr)  return OP_PUT;
    u -= g->w.wr;
    if (u < g->w.rmw) return OP_RMW;
    return OP_GET;
}

/* ---------------- Helpers ---------------- */
static void copy_file(const char *src, const char *dst) {
    FILE *a = fopen(src, "rb"), *b = fopen(dst, "wb");
    if (!a || !b) { fprintf(stderr, "copy %s -> %s failed\n", src, dst); exit(1); }
    static char buf[1 << 20]; size_t r;
    while ((r = fread(buf, 1, sizeof buf, a)) > 0) fwrite(buf, 1, r, b);
    fclose(a); fclose(b);
}
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static bool scan_cb_adse(void *c, uint64_t k, const void *v, uint32_t l) { (void)k;(void)v;(void)l; return --*(size_t *)c > 0; }
static bool scan_cb_fix(void *c, uint64_t k, const void *v) { (void)k;(void)v; return --*(size_t *)c > 0; }

static hot_kind parse_hot_index(void) {
    const char *s = getenv("HOT_INDEX");
    if (!s || !strcmp(s, "hash"))        return HOT_HASH;
    if (!strcmp(s, "perleaf"))           return HOT_PER_LEAF;
    if (!strcmp(s, "btree"))             return HOT_BTREE;
    if (!strcmp(s, "treap"))             return HOT_TREAP;
    if (!strcmp(s, "zz_static"))         return HOT_ZZ_STATIC;
    if (!strcmp(s, "zz_adaptive"))       return HOT_ZZ_ADAPTIVE;
    if (!strcmp(s, "zz_aug"))            return HOT_ZZ_AUG;
    return HOT_HASH;
}

static void apply_dev_profile(adse_config *c) {
    const char *p = getenv("DEV_PROFILE");
    if (!p) return;
    if (!strcmp(p, "nvme"))      { c->dev_alpha_r_us = 25;  c->dev_beta_r_b_us = 2500; c->dev_alpha_w_us = 35;  c->dev_beta_w_b_us = 1800; }
    else if (!strcmp(p, "sata")) { c->dev_alpha_r_us = 120; c->dev_beta_r_b_us = 500;  c->dev_alpha_w_us = 180; c->dev_beta_w_b_us = 400; }
    else if (!strcmp(p, "ebs"))  { c->dev_alpha_r_us = 350; c->dev_beta_r_b_us = 250;  c->dev_alpha_w_us = 450; c->dev_beta_w_b_us = 200; }
    else if (!strcmp(p, "cxl"))  { c->dev_alpha_r_us = 1.5; c->dev_beta_r_b_us = 16000;c->dev_alpha_w_us = 2.0; c->dev_beta_w_b_us = 12000; }
}

typedef enum { K_ADSE, K_BT, K_TT, K_SZX, K_ZZT } eng_class;

static bool parse_engine(const char *name, eng_class *cls, adse_config *ac) {
    memset(ac, 0, sizeof *ac);
    ac->hot_index = parse_hot_index();
    ac->pin_inner = true;
    ac->use_wal = true;
    ac->kappa = 8.0;
    ac->hot_share = 0.75;
    apply_dev_profile(ac);

    if (!strcmp(name, "adse_cost"))       { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_COST_MODEL; return true; }
    if (!strcmp(name, "adse_cost_adapt")) { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_COST_MODEL_ADAPT; return true; }
    if (!strcmp(name, "adse_canon"))      { *cls = K_ADSE; ac->disk_tree = DT_CANON; ac->policy = POL_COST_MODEL; ac->digests = getenv("DIGEST") && atoi(getenv("DIGEST")) > 0; return true; }
    if (!strcmp(name, "adse_szx"))        { *cls = K_ADSE; ac->disk_tree = DT_SZX;   ac->policy = POL_COST_MODEL; return true; }
    if (!strcmp(name, "adse_page"))       { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_PAGE_ONLY; return true; }
    if (!strcmp(name, "adse_rec"))        { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_RECORD_ONLY; return true; }
    if (!strcmp(name, "adse_5050"))       { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_FIXED_50_50; return true; }
    if (!strcmp(name, "adse_kappa"))      { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_DENSITY_KAPPA; return true; }
    if (!strcmp(name, "adse_sim"))        { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_MINISIM; return true; }
    if (!strcmp(name, "adse_ghost"))      { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_GHOST; return true; }
    if (!strcmp(name, "adse_ackey"))      { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_GHOST; ac->ackey_rule = true; return true; }
    if (!strcmp(name, "adse_simcanon"))   { *cls = K_ADSE; ac->disk_tree = DT_CANON; ac->policy = POL_MINISIM; return true; }
    if (!strcmp(name, "adse_sim3canon"))  { *cls = K_ADSE; ac->disk_tree = DT_CANON; ac->policy = POL_MINISIM_3WAY; ac->digests = true; return true; }
    if (!strcmp(name, "adse_sim3btree"))  { *cls = K_ADSE; ac->disk_tree = DT_BTREE; ac->policy = POL_MINISIM_3WAY; return true; }
    if (!strcmp(name, "adse_sim3prolly")) { *cls = K_ADSE; ac->disk_tree = DT_PROLLY; ac->policy = POL_MINISIM_3WAY; ac->digests = true; return true; }
    if (!strcmp(name, "adse_canon_fix"))  {
        *cls = K_ADSE; ac->disk_tree = DT_CANON; ac->policy = POL_FIXED_50_50;
        ac->digests = true; ac->hot_share = 0.50;
        return true;
    }
    if (!strcmp(name, "btreep"))          { *cls = K_BT;  return true; }
    if (!strcmp(name, "twotree"))         { *cls = K_TT;  return true; }
    if (!strcmp(name, "szxp"))            { *cls = K_SZX; return true; }
    if (!strcmp(name, "zzt"))             { *cls = K_ZZT; return true; }
    return false;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 6) { fprintf(stderr, "see bench_adse.c header for usage\n"); return 1; }

    /* ---- Deterministic workload dump for external competitors (Bf-Tree, RocksDB, LeanStore) ---- */
    if (!strcmp(argv[1], "dump")) {
        if (argc < 8) { fprintf(stderr, "usage: bench_adse dump <lg_n> <wl> <warm> <ops> <seed> <out.wlb>\n"); return 1; }
        uint64_t n = 1ull << atoi(argv[2]);
        const char *wname = argv[3];
        uint64_t warm = strtoull(argv[4], NULL, 10), ops = strtoull(argv[5], NULL, 10);
        int seed = atoi(argv[6]);
        wl_spec ws;
        if (!parse_wl(wname, &ws)) { fprintf(stderr, "unknown workload %s\n", wname); return 1; }
        g_rs = 0x1234567ull ^ ((uint64_t)seed * 0x9E3779B97F4A7C15ull);
        gen_t g = {ws, {0}, n, n, 0, warm + ops, 0, n / 100, (warm + ops) / 8 + 1};
        zipf_init(&g.z, n, ws.theta);
        FILE *f = fopen(argv[7], "wb");
        if (!f) { perror(argv[7]); return 1; }
        uint64_t hdr[3] = {n, warm, ops};
        fwrite("WLB1", 1, 4, f); fwrite(hdr, 8, 3, f);
        for (uint64_t i = 0; i < warm + ops; i++) {
            uint64_t key = 0; size_t sl = 0;
            op_kind op = gen_next(&g, &key, &sl);
            uint8_t rec[13]; rec[0] = (uint8_t)op; memcpy(rec + 1, &key, 8);
            uint32_t sl32 = (uint32_t)sl; memcpy(rec + 9, &sl32, 4);
            fwrite(rec, 1, 13, f);
        }
        fclose(f);
        printf("dumped %llu ops (%s, seed=%d) to %s\n", (unsigned long long)(warm + ops), wname, seed, argv[7]);
        return 0;
    }

    bool do_load = !strcmp(argv[1], "load");
    const char *ename = argv[2];
    int lg = atoi(argv[3]);
    uint32_t vs = (uint32_t)atoi(argv[4]);
    const char *base = argv[5];
    uint64_t n = 1ull << lg;
    double data = (double)n * (8.0 + vs);

    eng_class cls; adse_config ac;
    if (!parse_engine(ename, &cls, &ac)) { fprintf(stderr, "unknown engine %s\n", ename); return 1; }

    if (do_load) {
        uint64_t *perm = (uint64_t *)malloc(n * 8);
        g_rs = 0x1234567ull;
        for (uint64_t i = 0; i < n; i++) perm[i] = i;
        for (uint64_t i = n - 1; i > 0; i--) { uint64_t j = rnd() % (i + 1), t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
        uint8_t *v = (uint8_t *)calloc(1, vs);
        double t0 = plat_now_us();
        size_t big = (size_t)(data * 3.0);
        if (cls == K_ADSE) {
            ac.vsize = vs; ac.budget = big; ac.seed = 42; ac.use_wal = false; ac.policy = POL_PAGE_ONLY;
            adse *db = adse_open(base, &ac, true);
            for (uint64_t i = 0; i < n; i++) { memcpy(v, &perm[i], 8); adse_put(db, perm[i], v, vs); }
            adse_close(db);
        } else if (cls == K_SZX) {
            szx_config sc = {0}; sc.vsize = vs; sc.band = 6; sc.leaf_band = 5; sc.budget = big; sc.seed = 42; sc.sync_every = 1;
            szx *x = szx_open(base, &sc, true);
            for (uint64_t i = 0; i < n; i++) { memcpy(v, &perm[i], 8); szx_put(x, perm[i], v); }
            szx_close(x);
        } else {
            dbt *b = dbt_open(base, vs, big, false, 1, true);
            for (uint64_t i = 0; i < n; i++) { memcpy(v, &perm[i], 8); dbt_put(b, perm[i], v); }
            dbt_close(b);
        }
        printf("loaded %s: %llu records x %u B in %.2f s\n", ename, (unsigned long long)n, vs, (plat_now_us() - t0) / 1e6);
        free(perm); free(v);
        return 0;
    }

    if (argc < 12) { fprintf(stderr, "run: missing args (need 11)\n"); return 1; }
    double bpct = atof(argv[6]);
    const char *wname = argv[7];
    uint64_t warm = strtoull(argv[8], NULL, 10), ops = strtoull(argv[9], NULL, 10);
    int seed = atoi(argv[10]);
    const char *out_csv = argv[11];

    int sync_every = getenv("SYNC_EVERY") ? atoi(getenv("SYNC_EVERY")) : 64;
    uint64_t ckpt_every = getenv("CKPT_EVERY") ? strtoull(getenv("CKPT_EVERY"), NULL, 10) : 250000;
    uint64_t digest_every = getenv("DIGEST_EVERY") ? strtoull(getenv("DIGEST_EVERY"), NULL, 10) : 0;
    uint8_t root_dig[32];
    size_t budget = (size_t)(data * bpct / 100.0);

    bool is_trace = false, native_tr = false;
    trace_t tr = {0};
    wl_spec ws = {0};
    if (!strncmp(wname, "trace-native:", 13)) {
        is_trace = true; native_tr = true;
        if (!trace_load(&tr, wname + 13, n, warm + ops, true)) return 1;
    } else if (!strncmp(wname, "trace-scrambled:", 16)) {
        is_trace = true; native_tr = false;
        if (!trace_load(&tr, wname + 16, n, warm + ops, false)) return 1;
    } else if (!parse_wl(wname, &ws)) {
        fprintf(stderr, "unknown workload %s\n", wname);
        return 1;
    }
    if (is_trace && warm + ops > tr.len) { warm = tr.len / 3; ops = tr.len - warm; }

    char run[520], p1[600], p2[600];
    snprintf(run, sizeof run, "%s_run_s%d", base, seed);
    snprintf(p1, sizeof p1, "%s.db", base); snprintf(p2, sizeof p2, "%s.db", run);
    copy_file(p1, p2);
    snprintf(p2, sizeof p2, "%s.wal", run); remove(p2);
    snprintf(p2, sizeof p2, "%s.ttwal", run); remove(p2);

    adse *adb = NULL; dbt *bdb = NULL; tt *tdb = NULL; szx *xdb = NULL; zzt *zdb = NULL;
    if (cls == K_ADSE) {
        ac.vsize = vs; ac.budget = budget; ac.seed = (uint64_t)seed * 101ull + 42; ac.sync_every = sync_every;
        const char *ds_env = getenv("DIGEST_SHARE");
        if (ds_env && ac.policy != POL_MINISIM_3WAY) {
            if (!strcmp(ds_env, "pin")) {
                ac.digests = true; ac.digest_pin = true; ac.digest_split = false;
            } else if (!strcmp(ds_env, "shared") || !strcmp(ds_env, "-1")) {
                ac.digests = true; ac.digest_pin = false; ac.digest_split = false;
            } else {
                ac.digests = true; ac.digest_pin = false; ac.digest_split = true;
                ac.digest_share = atof(ds_env);
            }
        }
        const char *rs_env = getenv("REC_SHARE");
        if (rs_env && !strcmp(ename, "adse_canon_fix")) {
            double rs = atof(rs_env);
            if (rs <= 0.0) { ac.policy = POL_PAGE_ONLY; ac.hot_share = 0.0; }
            else { ac.policy = POL_FIXED_50_50; ac.hot_share = rs > 0.95 ? 0.95 : rs; }
        }
        if (getenv("DIGEST_EVERY") && atoi(getenv("DIGEST_EVERY")) > 0) ac.digests = true;
        adb = adse_open(run, &ac, false);
    } else if (cls == K_BT) {
        bdb = dbt_open(run, vs, budget, true, sync_every, false);
        dbt_set_budget(bdb, budget); dbt_pin_inner(bdb, true);
    } else if (cls == K_TT) {
        tdb = tt_open(run, vs, budget, 0.75, 0.1, true, sync_every, false, (uint64_t)seed + 9);
    } else if (cls == K_SZX) {
        szx_config sc = {0}; sc.vsize = vs; sc.budget = budget; sc.seed = 42; sc.sync_every = sync_every;
        sc.use_wal = true; sc.kappa = 8.0; sc.pin_inner = true;
        xdb = szx_open(run, &sc, false); szx_set_hot_share(xdb, 0.5);
    } else {
        zdb = zzt_open(run, vs, budget, 0.75, true, sync_every, false, (uint64_t)seed + 42);
    }

    g_rs = 0x1234567ull ^ ((uint64_t)seed * 0x9E3779B97F4A7C15ull);
    gen_t g = {ws, {0}, n, n, 0, warm + ops, 0, n / 100, (warm + ops) / 8 + 1};
    if (!is_trace) zipf_init(&g.z, n, ws.theta);

    uint8_t *v = (uint8_t *)calloc(1, vs), *o = (uint8_t *)calloc(1, vs);
    double *lat = (double *)malloc(ops * sizeof(double));
    FILE *ts_f = getenv("TS_CSV") ? fopen(getenv("TS_CSV"), "a") : NULL;
    if (ts_f) {
        fseek(ts_f, 0, SEEK_END);
        if (ftell(ts_f) == 0) fprintf(ts_f, "engine,workload,seed,op,window_ops_s,window_reads_op,rec_dram_pct,page_dram_pct,lambda,state_1to2,state_2to1\n");
    }

    nstore *ns = adb ? adse_store(adb) : bdb ? dbt_store(bdb) : tdb ? tt_store(tdb) : xdb ? szx_store(xdb) : zzt_store(zdb);
    ns_stats s0 = {0}, sw = {0};
    uint64_t wb0 = 0, wc0 = 0;
    double t0 = 0, tw = plat_now_us(), peak_dram = 0;
    const uint64_t TS_WIN = 5000;

    for (uint64_t i = 0; i < warm + ops; i++) {
        if (i == warm) {
            s0 = *ns_get_stats(ns);
            wb0 = adb ? adse_wal_bytes(adb) : zdb ? zzt_wal_bytes(zdb) : 0;
            wc0 = adb ? adse_wal_commits(adb) : zdb ? zzt_wal_commits(zdb) : 0;
            t0 = plat_now_us();
        }
        uint64_t key = 0; size_t slen = 0; op_kind op;
        if (is_trace) {
            key = tr.keys[i];
            op = (tr.ops[i] == 0) ? OP_GET : (tr.ops[i] == 2) ? OP_DEL : OP_PUT;
        } else {
            op = gen_next(&g, &key, &slen);
        }

        double a = plat_now_us();
        if (op == OP_GET) {
            if (adb) adse_get(adb, key, o, NULL);
            else if (bdb) dbt_get(bdb, key, o);
            else if (tdb) tt_get(tdb, key, o);
            else if (xdb) szx_get(xdb, key, o);
            else zzt_get(zdb, key, o);
        } else if (op == OP_PUT || op == OP_INS) {
            memcpy(v, &i, 8);
            if (adb) adse_put(adb, key, v, vs);
            else if (bdb) dbt_put(bdb, key, v);
            else if (tdb) tt_put(tdb, key, v);
            else if (xdb) szx_put(xdb, key, v);
            else zzt_put(zdb, key, v);
        } else if (op == OP_DEL) {
            if (adb) adse_del(adb, key);
            else if (bdb) dbt_del(bdb, key);
            else if (tdb) tt_del(tdb, key);
            else if (xdb) szx_del(xdb, key);
            else zzt_del(zdb, key);
        } else if (op == OP_RMW) {
            if (adb) { adse_get(adb, key, o, NULL); o[0]++; adse_put(adb, key, o, vs); }
            else if (bdb) { dbt_get(bdb, key, o); o[0]++; dbt_put(bdb, key, o); }
            else if (tdb) { tt_get(tdb, key, o); o[0]++; tt_put(tdb, key, o); }
            else if (xdb) { szx_get(xdb, key, o); o[0]++; szx_put(xdb, key, o); }
            else { zzt_get(zdb, key, o); o[0]++; zzt_put(zdb, key, o); }
        } else if (op == OP_SCAN) {
            size_t left = slen;
            uint64_t hi = key + 4 * slen + 64;
            if (adb) adse_scan(adb, key, hi, scan_cb_adse, &left);
            else if (bdb) dbt_scan(bdb, key, hi, scan_cb_fix, &left);
            else if (tdb) tt_scan(tdb, key, hi, scan_cb_fix, &left);
            else if (xdb) szx_scan(xdb, key, hi, scan_cb_fix, &left);
            else zzt_scan(zdb, key, hi, scan_cb_fix, &left);
        }

        if (digest_every && adb && ac.digests && (i + 1) % digest_every == 0) {
            adse_root_digest(adb, root_dig);
        }
        if (ckpt_every && (i + 1) % ckpt_every == 0) {
            if (adb) adse_checkpoint(adb);
            else if (bdb) dbt_checkpoint(bdb);
            else if (tdb) tt_checkpoint(tdb);
            else if (xdb) szx_checkpoint(xdb);
            else zzt_checkpoint(zdb);
        }
        if (i >= warm) lat[i - warm] = plat_now_us() - a;
        if ((i & 2047u) == 0 && i >= warm) {
            size_t dm = adb ? adse_dram_bytes(adb) : bdb ? dbt_dram_bytes(bdb) : tdb ? tt_dram_bytes(tdb) : xdb ? szx_dram_bytes(xdb) : zzt_dram_bytes(zdb);
            if ((double)dm > peak_dram) peak_dram = (double)dm;
        }
        if (ts_f && (i + 1) % TS_WIN == 0) {
            double now = plat_now_us();
            ns_stats sc = *ns_get_stats(ns);
            double wops = (double)TS_WIN / ((now - tw) / 1e6);
            double wrd = (double)(sc.reads - sw.reads) / (double)TS_WIN;
            const adse_stats *as = adb ? adse_get_stats(adb) : NULL;
            fprintf(ts_f, "%s,%s,%d,%llu,%.1f,%.4f,%.2f,%.2f,%.3e,%llu,%llu\n",
                    ename, wname, seed, (unsigned long long)(i + 1), wops, wrd,
                    as ? as->rec_dram_pct : 0.0, as ? as->page_dram_pct : 0.0,
                    as ? as->lambda_cur : 0.0,
                    (unsigned long long)(as ? as->state_1_to_2 : 0),
                    (unsigned long long)(as ? as->state_2_to_1 : 0));
            tw = now; sw = sc;
        }
    }

    double secs = (plat_now_us() - t0) / 1e6;
    ns_stats s1 = *ns_get_stats(ns);
    uint64_t wb1 = adb ? adse_wal_bytes(adb) : zdb ? zzt_wal_bytes(zdb) : 0;
    uint64_t wc1 = adb ? adse_wal_commits(adb) : zdb ? zzt_wal_commits(zdb) : 0;
    const adse_stats *as = adb ? adse_get_stats(adb) : NULL;

    qsort(lat, ops, sizeof(double), dcmp);
    double mean = 0; for (uint64_t i = 0; i < ops; i++) mean += lat[i]; mean /= (double)ops;
    double p50 = lat[ops / 2], p99 = lat[(size_t)(ops * 0.99)], p999 = lat[(size_t)(ops * 0.999)];
    double rd = (double)(s1.reads - s0.reads) / (double)ops;
    double rb = (double)(s1.read_bytes - s0.read_bytes) / (double)ops;
    double wr = (double)(s1.writes - s0.writes) / (double)ops;
    double wb = (double)(s1.write_bytes - s0.write_bytes) / (double)ops;
    double walb = (double)(wb1 - wb0) / (double)ops;
    double walf = (double)(wc1 - wc0) / (double)ops;
    double meas_io_us = (double)((s1.read_ns_total - s0.read_ns_total) + (s1.write_ns_total - s0.write_ns_total)) / (1e3 * (double)ops);

    const char *tmode = is_trace ? (native_tr ? "native" : "scrambled") : "synthetic";
    bool dram_ok = peak_dram <= (double)budget * 1.01 + 4096.0;
    double d_rd = (double)(s1.digest_reads - s0.digest_reads) / (double)ops;
    double d_wr = (double)(s1.digest_writes - s0.digest_writes) / (double)ops;
    double d_rb = (double)(s1.digest_read_bytes - s0.digest_read_bytes) / (double)ops;
    double d_wb = (double)(s1.digest_write_bytes - s0.digest_write_bytes) / (double)ops;
    double tot_io = rd + wr;

    printf("%-15s %-22s %4.1f%% s=%d | %8.0f ops/s p99 %7.1f us | rd %.4f (%5.0f B) wr %.4f wal %.0f B | dram %.2f/%.2f MB%s\n",
           ename, wname, bpct, seed, (double)ops / secs, p99, rd, rb, wr, walb,
           peak_dram / 1e6, (double)budget / 1e6, dram_ok ? "" : " [OVER-BUDGET!]");

    if (getenv("DIAG") && adb) {
        const adse_stats *d = adse_get_stats(adb);
        printf("    diag: hot %zu rec %.1f%% | resident pages %.1f%% pinned %.1f%% store-ovh %.1f%% | hot-hit %.3f | rejects cost %llu adm %llu dens %llu | promo %llu 1to2 %llu lambda %.2e\n",
               adse_hot_count(adb), 100.0 * (double)adse_hot_bytes(adb) / (double)budget,
               100.0 * (double)ns_resident_bytes(ns) / (double)budget,
               100.0 * (double)ns_pinned_bytes(ns) / (double)budget,
               100.0 * (double)ns_overhead_bytes(ns) / (double)budget,
               (double)d->hot_hits / (double)(d->gets + d->puts + 1),
               (unsigned long long)d->cost_rejects, (unsigned long long)d->admission_rejects,
               (unsigned long long)d->density_rejects, (unsigned long long)d->promotions,
               (unsigned long long)d->state_1_to_2, d->lambda_cur);
        adse_print_sim(adb);
    }

    FILE *csv = fopen(out_csv, "a");
    if (csv) {
        fseek(csv, 0, SEEK_END);
        if (ftell(csv) == 0) {
            fprintf(csv, "engine,disk_tree,hot_index,policy,workload,trace_mode,seed,n,vsize,budget_pct,"
                         "ops,ops_per_s,mean_us,p50_us,p99_us,p999_us,"
                         "data_reads_op,data_read_bytes_op,data_writes_op,data_write_bytes_op,"
                         "wal_bytes_op,wal_fsyncs_op,peak_dram_bytes,budget_bytes,"
                         "rec_dram_pct,page_dram_pct,state_1to2,state_2to1,meas_io_us_op,dram_ok\n");
        }
        fprintf(csv, "%s,%s,%s,%s,%s,%s,%d,%llu,%u,%.2f,%llu,%.1f,%.2f,%.2f,%.2f,%.2f,"
                     "%.5f,%.1f,%.5f,%.1f,%.1f,%.5f,%.0f,%zu,%.2f,%.2f,%llu,%llu,%.3f,%d\n",
                ename, cls == K_ADSE ? adse_dt_name(ac.disk_tree) : ename,
                cls == K_ADSE ? hot_kind_name(ac.hot_index) : "-",
                cls == K_ADSE ? adse_policy_name(ac.policy) : "-",
                wname, tmode, seed, (unsigned long long)n, vs, bpct,
                (unsigned long long)ops, (double)ops / secs, mean, p50, p99, p999,
                rd, rb, wr, wb, walb, walf, peak_dram, budget,
                as ? as->rec_dram_pct : 0.0, as ? as->page_dram_pct : 0.0,
                (unsigned long long)(as ? as->state_1_to_2 : 0),
                (unsigned long long)(as ? as->state_2_to_1 : 0),
                meas_io_us, dram_ok ? 1 : 0);
        fclose(csv);
    }
    if (ts_f) fclose(ts_f);

    if (getenv("WP1_CSV") && adb) {
        const char *ds_lbl = getenv("DIGEST_SHARE") ? getenv("DIGEST_SHARE") : "shared";
        const char *rs_lbl = getenv("REC_SHARE") ? getenv("REC_SHARE") : "auto";
        FILE *wf = fopen(getenv("WP1_CSV"), "a");
        if (wf) {
            fseek(wf, 0, SEEK_END);
            if (ftell(wf) == 0) {
                fprintf(wf, "engine,workload,seed,n,vsize,budget_pct,digest_every,digest_share,rec_share,"
                            "ops,ops_per_s,total_io_op,data_reads_op,data_writes_op,"
                            "digest_reads_op,digest_writes_op,digest_read_bytes_op,digest_write_bytes_op,"
                            "read_bytes_op,write_bytes_op,wal_bytes_op,peak_dram_bytes,budget_bytes,"
                            "rec_dram_pct,page_dram_pct,digest_dram_pct,dram_ok\n");
            }
            fprintf(wf, "%s,%s,%d,%llu,%u,%.2f,%llu,%s,%s,"
                        "%llu,%.1f,%.5f,%.5f,%.5f,"
                        "%.5f,%.5f,%.1f,%.1f,"
                        "%.1f,%.1f,%.1f,%.0f,%zu,"
                        "%.2f,%.2f,%.2f,%d\n",
                    ename, wname, seed, (unsigned long long)n, vs, bpct,
                    (unsigned long long)digest_every, ds_lbl, rs_lbl,
                    (unsigned long long)ops, (double)ops / secs, tot_io, rd, wr,
                    d_rd, d_wr, d_rb, d_wb, rb, wb, walb, peak_dram, budget,
                    as ? as->rec_dram_pct : 0.0, as ? as->page_dram_pct : 0.0,
                    as ? as->digest_dram_pct : 0.0, dram_ok ? 1 : 0);
            fclose(wf);
        }
    }

    if (adb) adse_crash(adb); else if (bdb) dbt_crash(bdb); else if (tdb) tt_close(tdb);
    else if (xdb) szx_crash(xdb); else zzt_crash(zdb);
    snprintf(p2, sizeof p2, "%s.db", run); remove(p2);
    snprintf(p2, sizeof p2, "%s.wal", run); remove(p2);
    snprintf(p2, sizeof p2, "%s.ttwal", run); remove(p2);
    free(tr.keys); free(tr.ops); free(v); free(o); free(lat);
    return 0;
}
