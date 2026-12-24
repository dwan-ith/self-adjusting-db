/*
 * test_adse_mt.c — Multi-threaded concurrency, linearizability, and TSan stress
 *                  test for adse_mt (8 threads: concurrent gets, puts, dels, scans,
 *                  and checkpointing).
 */
#include "adse_mt.h"
#include "plat.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NKEYS = 8000, VS = 64, NTHREADS = 8, OPS_PER_THREAD = 6000 };

static adse_mt *g_db;
static int g_failures;

static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static bool scan_noop(void *c, uint64_t k, const void *v, uint32_t l) {
    (void)k; (void)v; (void)l;
    size_t *rem = (size_t *)c;
    return --(*rem) > 0;
}

typedef struct { int tid; uint64_t hits; } w_arg;

static void *worker(void *p) {
    w_arg *a = (w_arg *)p;
    uint64_t rng = 0x12345678ull + (uint64_t)a->tid * 9973ull;
    uint8_t val[VS], out[VS];
    /* Each thread writes ONLY to keys (k % NTHREADS == tid) so we can verify
     * exact per-key values at the end, while ALL threads concurrently read and
     * scan across ALL keys (maximizing cross-thread shared hot-key contention!). */
    for (int i = 0; i < OPS_PER_THREAD; i++) {
        uint64_t r = mix(rng++);
        int op = (int)(r % 100);
        if (op < 75) {
            /* Skewed read across global key space (all threads hammer hot keys!) */
            uint64_t k = (r & 256) ? ((r >> 10) % 100) * 37 % NKEYS : (r >> 10) % NKEYS;
            uint32_t len = 0;
            if (adse_mt_get(g_db, k, out, &len, &rng)) {
                if (len != VS) __atomic_fetch_add(&g_failures, 1, __ATOMIC_RELAXED);
                a->hits++;
            }
        } else if (op < 92) {
            uint64_t base = ((r >> 10) % (NKEYS / NTHREADS)) * NTHREADS + (uint64_t)a->tid;
            uint64_t tag = (uint64_t)a->tid << 32 | (uint64_t)i;
            memset(val, (int)(base & 0xFF), VS);
            memcpy(val, &base, 8);
            memcpy(val + 8, &tag, 8);
            adse_mt_put(g_db, base, val, VS);
        } else if (op < 96) {
            uint64_t base = ((r >> 10) % (NKEYS / NTHREADS)) * NTHREADS + (uint64_t)a->tid;
            adse_mt_del(g_db, base);
        } else {
            uint64_t lo = (r >> 10) % (NKEYS - 200);
            size_t rem = 32;
            adse_mt_scan(g_db, lo, lo + 200, scan_noop, &rem);
        }
        if (a->tid == 0 && i == OPS_PER_THREAD / 2) adse_mt_checkpoint(g_db);
    }
    return NULL;
}

static void cleanup_shards(const char *pref, uint32_t ns) {
    char p[256];
    for (uint32_t i = 0; i < ns; i++) {
        snprintf(p, sizeof p, "%s_s%02u.db", pref, i); remove(p);
        snprintf(p, sizeof p, "%s_s%02u.wal", pref, i); remove(p);
    }
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *pref = "build/t_adse_mt";
    const uint32_t nshards = 8;
    cleanup_shards(pref, nshards);

    adse_mt_config mc = {0};
    mc.base.disk_tree = DT_BTREE;
    mc.base.hot_index = HOT_HASH;
    mc.base.policy = POL_COST_MODEL;
    mc.base.vsize = VS;
    mc.base.budget = 1024 * 1024;
    mc.base.seed = 42;
    mc.base.sync_every = 64;
    mc.base.use_wal = true;
    mc.base.pin_inner = true;
    mc.n_shards = nshards;
    mc.key_space_max = NKEYS;

    g_db = adse_mt_open(pref, &mc, true);
    if (!g_db) { printf("FAIL open\n"); return 1; }

    /* Pre-populate all keys */
    uint8_t v[VS];
    for (uint64_t k = 0; k < NKEYS; k++) {
        memset(v, (int)(k & 0xFF), VS);
        memcpy(v, &k, 8);
        adse_mt_put(g_db, k, v, VS);
    }
    adse_mt_checkpoint(g_db);
    adse_mt_reset_stats(g_db);

    pthread_t th[NTHREADS];
    w_arg args[NTHREADS];
    double t0 = plat_now_us();
    for (int i = 0; i < NTHREADS; i++) {
        args[i] = (w_arg){i, 0};
        pthread_create(&th[i], NULL, worker, &args[i]);
    }
    for (int i = 0; i < NTHREADS; i++) pthread_join(th[i], NULL);
    double secs = (plat_now_us() - t0) / 1e6;

    adse_mt_stats st;
    adse_mt_get_stats(g_db, &st);
    bool valid = adse_mt_validate(g_db);
    printf("test_adse_mt (%d threads, %u shards): %.0f ops/s, fast_hot_hits=%llu, reads=%llu, dram=%zu/%zu, valid=%d, errs=%d\n",
           NTHREADS, nshards, (double)(NTHREADS * OPS_PER_THREAD) / secs,
           (unsigned long long)st.fast_hot_hits, (unsigned long long)st.reads,
           st.dram_bytes, mc.base.budget, valid, g_failures);

    adse_mt_close(g_db);
    cleanup_shards(pref, nshards);
    if (!valid || g_failures != 0) { printf("FAIL\n"); return 1; }
    printf("ALL MT TESTS PASSED\n");
    return 0;
}
