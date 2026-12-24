/*
 * bench_sync.c — what it costs to compare two replicas.
 *   bench_sync <canon|prolly[:target]|btree> <lg_n> <vsize> <out.csv>
 * Replica A and B hold the same 2^lg_n records, inserted in two independent
 * random orders. Then k records are changed in B and the replicas compared,
 * for k = 0, 1, 10, 100, 1000, 10000 (cumulative differences).
 * canon / prolly: top-down digest comparison (cbt_diff); bytes are those the
 * other side would send. btree: the same idea with the digests given for
 * free: one 32-byte digest and 8-byte key per leaf of B, plus the contents of
 * every leaf of B that A has no identical copy of.
 * In memory; removes its files.
 */
#include "cbt.h"
#include "dbt.h"
#include "sha256.h"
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
static uint64_t rs = 0x9876543ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static const char *P[2] = {"build/sync_a", "build/sync_b"};
static void cleanup(void) { char b[64]; for (int i = 0; i < 2; i++) { snprintf(b, 64, "%s.db", P[i]); remove(b); snprintf(b, 64, "%s.wal", P[i]); remove(b); } }
static void val(uint8_t *v, uint64_t k, uint64_t ver, uint32_t vs) { memset(v, 0, vs); memcpy(v, &k, 8); if (vs >= 16) memcpy(v + 8, &ver, 8); else v[0] ^= (uint8_t)ver; }
typedef struct { uint8_t d[32]; uint32_t bytes; } lf;
static int cmp(const void *a, const void *b) { return memcmp(a, b, 32); }
/* one digest per leaf, computed over its records */
static lf *leaves(dbt *t, uint64_t n, uint32_t vs, size_t *cnt) {
    lf *o = NULL; size_t c = 0, cap = 0; nid_t cur = 0; sha256_ctx h; uint32_t bytes = 0; uint8_t v[CBT_MAX_VAL];
    for (uint64_t i = 0; i <= n; i++) {
        nid_t id = 0; int m; uint64_t k = i * 8;
        if (i < n) { if (!dbt_get(t, k, v)) abort(); dbt_last_leaf(t, &id, &m); }
        if (i == n || id != cur) {
            if (cur) { if (c == cap) { cap = cap ? 2 * cap : 1024; o = (lf *)realloc(o, cap * sizeof *o); if (!o) abort(); } sha256_end(&h, o[c].d); o[c++].bytes = bytes; }
            cur = id; bytes = 0; sha256_init(&h);
        }
        if (i < n) { sha256_add(&h, &k, 8); sha256_add(&h, v, vs); bytes += 8 + vs; }
    }
    *cnt = c; return o;
}
int main(int argc, char **argv) {
    if (argc < 5) return 1;
    const char *tn = argv[1]; bool bt = !strcmp(tn, "btree"); uint64_t n = 1ull << atoi(argv[2]); uint32_t vs = (uint32_t)atoi(argv[3]);
    size_t bud = (size_t)((double)n * (8 + vs) * 2.2) + (1 << 20); cleanup();
    cbt *c[2] = {0}; dbt *b[2] = {0}; uint8_t v[CBT_MAX_VAL]; uint64_t *pm = (uint64_t *)malloc(n * 8); if (!pm) abort();
    for (int r = 0; r < 2; r++) {
        for (uint64_t i = 0; i < n; i++) pm[i] = i;
        for (uint64_t i = n - 1; i > 0; i--) { uint64_t j = rnd() % (i + 1), t = pm[i]; pm[i] = pm[j]; pm[j] = t; }
        if (bt) b[r] = dbt_open(P[r], vs, bud, false, 1, true);
        else { cbt_config k = {0}; k.rule = tn[0] == 'p' ? CBT_PROLLY : CBT_CANON; k.seed = 42; k.max_val = vs; k.pin_inner = true; k.digests = true; if (strchr(tn, ':')) k.prolly_target = (uint32_t)atoi(strchr(tn, ':') + 1); c[r] = cbt_open(P[r], &k, bud, true, NULL); }
        for (uint64_t i = 0; i < n; i++) { val(v, pm[i], 0, vs); if (bt) dbt_put(b[r], pm[i] * 8, v); else cbt_put(c[r], pm[i] * 8, v, vs); }
    }
    uint8_t d[32]; double t0 = now_us(); if (!bt) cbt_root(c[1], d);
    double full = (now_us() - t0) / 1e3, data = (double)n * (8 + vs);
    FILE *f = fopen(argv[4], "a"); if (!f) return 1;
    fseek(f, 0, SEEK_END); if (!ftell(f)) fprintf(f, "tree,n,vsize,changed,found,bytes,leaves_sent,leaves_total,rounds,share_of_data,ms,full_digest_ms\n");
    uint64_t done = 0;
    for (uint64_t k = 0; k <= 10000; k = k ? k * 10 : 1) {
        for (; done < k; done++) { uint64_t x = pm[done]; val(v, x, 1, vs); if (bt) dbt_put(b[1], x * 8, v); else cbt_put(c[1], x * 8, v, vs); }
        double bytes, ms; uint64_t sent, found = 0, tot = 0; int rounds = 2;
        if (bt) {
            size_t na, nb; lf *la = leaves(b[0], n, vs, &na), *lb = leaves(b[1], n, vs, &nb);
            t0 = now_us(); qsort(la, na, sizeof *la, cmp); bytes = 40.0 * (double)nb; sent = 0; tot = nb;
            for (size_t i = 0; i < nb; i++) if (!bsearch(&lb[i], la, na, sizeof *la, cmp)) { sent++; bytes += lb[i].bytes; }
            ms = (now_us() - t0) / 1e3; found = k; free(la); free(lb);
        } else {
            cbt_diff_stats z; t0 = now_us(); cbt_diff(c[0], c[1], NULL, NULL, &z); ms = (now_us() - t0) / 1e3;
            bytes = (double)z.bytes; sent = z.leaves; found = z.keys; rounds = (int)z.rounds; uint64_t in, bl; double fi; cbt_layout(c[1], &tot, &in, &bl, &fi);
            if (found != k) { printf("FAIL: found %llu of %llu\n", (unsigned long long)found, (unsigned long long)k); cleanup(); return 1; }
        }
        printf("%-11s n=%-8llu changed %-6llu: %12.0f bytes (%.4f%% of data), leaves sent %llu of %llu, rounds %d, %.2f ms\n", tn, (unsigned long long)n, (unsigned long long)k, bytes, 100 * bytes / data, (unsigned long long)sent, (unsigned long long)tot, rounds, ms);
        fprintf(f, "%s,%llu,%u,%llu,%llu,%.0f,%llu,%llu,%d,%.6f,%.3f,%.1f\n", tn, (unsigned long long)n, vs, (unsigned long long)k, (unsigned long long)found, bytes, (unsigned long long)sent, (unsigned long long)tot, rounds, bytes / data, ms, full);
    }
    fclose(f); for (int r = 0; r < 2; r++) { if (bt) dbt_close(b[r]); else cbt_close(c[r]); } free(pm); cleanup(); return 0;
}
