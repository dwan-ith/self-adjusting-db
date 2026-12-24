/*
 * bench_concurrent.c — read scalability on a skewed (zipf 0.99) trace.
 *
 * Zip-zip lookups (zz_find_ro) never write, so readers share the tree with
 * no lock. A splay tree rotates on EVERY lookup, so it needs exclusive
 * access (global mutex). The sorted array is the read-only static reference.
 *
 * usage: bench_concurrent [log2_n=20] [total_ops=8000000] [max_threads=8] [out.csv]
 */
#include "zipzip.h"
#include "splay.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t rs = 0xC0FFEEull;
static uint64_t rnd(void) {
    rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1Dull;
}
static double urand(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }
static double now_ns(void) {
    struct timespec ts; timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

enum { S_ZIPZIP, S_BIASED, S_SPLAY, S_ARRAY, S_COUNT };
static const char *sname[S_COUNT] = {"zipzip", "biased_oracle", "splay_mutex", "sorted_array"};

static zz_tree g_zz, g_bz;
static sp_tree g_sp;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t *g_arr, *g_trace;
static size_t g_n;

typedef struct { int s; size_t from, to; uint64_t acc; } job;

static void *worker(void *p) {
    job *j = (job *)p;
    uint64_t acc = 0;
    for (size_t k = j->from; k < j->to; k++) {
        uint64_t key = g_trace[k];
        switch (j->s) {
        case S_ZIPZIP: acc += *zz_find_ro(&g_zz, key); break;
        case S_BIASED: acc += *zz_find_ro(&g_bz, key); break;
        case S_SPLAY:
            pthread_mutex_lock(&g_mu);
            acc += *sp_find(&g_sp, key);
            pthread_mutex_unlock(&g_mu);
            break;
        case S_ARRAY: {
            size_t lo = 0, hi = g_n;
            while (lo < hi) {
                size_t m = (lo + hi) / 2;
                if (g_arr[m] < key) lo = m + 1; else if (g_arr[m] > key) hi = m; else { lo = m; break; }
            }
            acc += g_arr[lo];
            break;
        }
        }
    }
    j->acc = acc;
    return NULL;
}

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 20;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 8000000;
    int maxt = argc > 3 ? atoi(argv[3]) : 8;
    const char *out = argc > 4 ? argv[4] : "results/bench_concurrent.csv";
    size_t n = (size_t)1 << lg;
    g_n = n;

    uint64_t *perm = malloc(n * sizeof *perm);
    for (size_t i = 0; i < n; i++) perm[i] = i;
    for (size_t i = n - 1; i > 0; i--) { size_t j = rnd() % (i + 1); uint64_t t = perm[i]; perm[i] = perm[j]; perm[j] = t; }

    /* zipf(0.99) trace over scattered keys */
    double *cdf = malloc(n * sizeof *cdf), s = 0;
    for (size_t i = 0; i < n; i++) { s += 1.0 / pow((double)(i + 1), 0.99); cdf[i] = s; }
    g_trace = malloc(ops * sizeof *g_trace);
    uint32_t *counts = calloc(n, sizeof *counts);
    for (size_t k = 0; k < ops; k++) {
        double u = urand() * s; size_t lo = 0, hi = n - 1;
        while (lo < hi) { size_t m = (lo + hi) / 2; if (cdf[m] < u) lo = m + 1; else hi = m; }
        g_trace[k] = perm[lo]; counts[perm[lo]]++;
    }

    zz_init(&g_zz, ZZ_MODE_ZIPZIP, 1, NULL);
    zz_init(&g_bz, ZZ_MODE_BIASED, 1, NULL);
    sp_init(&g_sp);
    g_arr = malloc(n * sizeof *g_arr);
    for (size_t i = 0; i < n; i++) {
        uint64_t k = perm[i];                        /* random insertion order */
        zz_insert(&g_zz, k, k, 1);
        zz_insert(&g_bz, k, k, (double)counts[k] * (double)n / (double)ops);
        sp_insert(&g_sp, k, k);
        g_arr[k] = k;                                /* keys are 0..n-1: sorted */
    }

    FILE *f = fopen(out, "w");
    if (!f) { perror(out); return 1; }
    fprintf(f, "structure,threads,n,ops,mops_per_s\n");
    printf("zipf(0.99), n = 2^%d, %zu lookups per point (Mlookups/s)\n", lg, ops);
    printf("  %-14s", "threads");
    for (int t = 1; t <= maxt; t *= 2) printf("%9d", t);
    printf("\n");
    for (int st = 0; st < S_COUNT; st++) {
        printf("  %-14s", sname[st]);
        for (int T = 1; T <= maxt; T *= 2) {
            pthread_t th[64]; job jobs[64];
            double t0 = now_ns();
            for (int i = 0; i < T; i++) {
                jobs[i] = (job){st, ops * i / T, ops * (i + 1) / T, 0};
                pthread_create(&th[i], NULL, worker, &jobs[i]);
            }
            for (int i = 0; i < T; i++) pthread_join(th[i], NULL);
            double mops = (double)ops / ((now_ns() - t0) / 1e3);
            printf("%9.2f", mops);
            fprintf(f, "%s,%d,%zu,%zu,%.3f\n", sname[st], T, n, ops, mops);
        }
        printf("\n");
    }
    fclose(f);
    return 0;
}
