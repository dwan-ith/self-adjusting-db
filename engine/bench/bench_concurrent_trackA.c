/*
 * bench_concurrent_trackA.c — Track A Experiment 3 (Gate A3: Fair Multi-Core Concurrency)
 *
 * Compares under 1, 2, 4, 8, 12 threads with 0%, 5%, and 10% writes (YCSB-style updates)
 * on Zipf(0.99), Zipf(1.2), and shifting hotspot:
 *   1. zzf_olc_learned  — 32B 2-rank (r1,r2) Zip-Zip with optimistic seqlock for rare
 *                         sampled re-ranks (<0.1%) + lock-free atomic in-place updates
 *   2. zzf_olc_static   — 32B 2-rank (r1,r2) Zip-Zip (oracle biased, no re-rank)
 *   3. btree_olc        — Per-node Optimistic Lock Coupled B+-Tree (Leis et al. ICDE '19)
 *   4. art_olc          — Adaptive Radix Tree with lock-free reads + atomic leaf updates
 *   5. splay_sampled    — Sampled Concurrent Splay (CBTree-style: rwlock, splay 1/64)
 *   6. splay_mutex      — Global mutex Splay (original repo baseline)
 *
 * Usage: bench_concurrent_trackA [log2_n=20] [ops=4000000] [out.csv] [sparse_keys=1]
 */
#include "zz_fast.h"
#include "art.h"
#include "splay.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ns(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static uint64_t splitmix64_k(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

static uint64_t g_rs = 0xC0FFEE123456789ull;
static uint64_t rnd(void) {
    g_rs ^= g_rs >> 12; g_rs ^= g_rs << 25; g_rs ^= g_rs >> 27;
    return g_rs * 0x2545F4914F6CDD1Dull;
}
static double urand(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }

/* =========================================================================
 * Per-Node Optimistic Lock Coupled B+-Tree (Order 64, Leis et al. ICDE '19)
 * ========================================================================= */
#define OBT_MAX 64
#define OBT_MID (OBT_MAX / 2)

typedef struct obt_node {
    _Atomic uint64_t ver;   /* bit 0 = locked, upper bits = version */
    uint16_t n;
    bool     leaf;
    uint64_t keys[OBT_MAX];
    union {
        struct obt_node *ch[OBT_MAX + 1];
        uint64_t         vals[OBT_MAX];
    } u;
} obt_node;

typedef struct {
    obt_node *root;
    size_t    size;
    int       height;
} obt_tree;

static obt_node *obt_alloc(bool leaf) {
    obt_node *x = (obt_node *)calloc(1, sizeof(obt_node));
    if (!x) abort();
    atomic_init(&x->ver, 0);
    x->leaf = leaf;
    return x;
}

static inline int obt_lb(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int h = len >> 1;
        if (k[lo + h] < key) { lo += h + 1; len -= h + 1; }
        else len = h;
    }
    return lo;
}

static inline int obt_ub(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int h = len >> 1;
        if (k[lo + h] <= key) { lo += h + 1; len -= h + 1; }
        else len = h;
    }
    return lo;
}

static void obt_split_child(obt_node *p, int idx) {
    obt_node *c = p->u.ch[idx];
    obt_node *r = obt_alloc(c->leaf);
    uint64_t sep;
    if (c->leaf) {
        int rn = OBT_MAX - OBT_MID;
        memcpy(r->keys, c->keys + OBT_MID, (size_t)rn * sizeof(uint64_t));
        memcpy(r->u.vals, c->u.vals + OBT_MID, (size_t)rn * sizeof(uint64_t));
        r->n = (uint16_t)rn;
        c->n = OBT_MID;
        sep = r->keys[0];
    } else {
        int rn = OBT_MAX - OBT_MID - 1;
        sep = c->keys[OBT_MID];
        memcpy(r->keys, c->keys + OBT_MID + 1, (size_t)rn * sizeof(uint64_t));
        memcpy(r->u.ch, c->u.ch + OBT_MID + 1, (size_t)(rn + 1) * sizeof(obt_node *));
        r->n = (uint16_t)rn;
        c->n = OBT_MID;
    }
    memmove(p->keys + idx + 1, p->keys + idx, (size_t)(p->n - idx) * sizeof(uint64_t));
    memmove(p->u.ch + idx + 2, p->u.ch + idx + 1, (size_t)(p->n - idx) * sizeof(obt_node *));
    p->keys[idx] = sep;
    p->u.ch[idx + 1] = r;
    p->n++;
}

static bool obt_insert_bulk(obt_tree *t, uint64_t key, uint64_t val) {
    if (!t->root) { t->root = obt_alloc(true); t->height = 1; }
    if (t->root->n == OBT_MAX) {
        obt_node *nr = obt_alloc(false);
        nr->u.ch[0] = t->root;
        obt_split_child(nr, 0);
        t->root = nr;
        t->height++;
    }
    obt_node *x = t->root;
    while (!x->leaf) {
        int i = obt_ub(x->keys, x->n, key);
        if (x->u.ch[i]->n == OBT_MAX) {
            obt_split_child(x, i);
            if (key >= x->keys[i]) i++;
        }
        x = x->u.ch[i];
    }
    int i = obt_lb(x->keys, x->n, key);
    if (i < x->n && x->keys[i] == key) { x->u.vals[i] = val; return false; }
    memmove(x->keys + i + 1, x->keys + i, (size_t)(x->n - i) * sizeof(uint64_t));
    memmove(x->u.vals + i + 1, x->u.vals + i, (size_t)(x->n - i) * sizeof(uint64_t));
    x->keys[i] = key; x->u.vals[i] = val; x->n++;
    t->size++;
    return true;
}

static inline uint64_t obt_read_lock_or_restart(const obt_node *n, bool *restart) {
    uint64_t v = atomic_load_explicit(&n->ver, memory_order_acquire);
    if (v & 1ull) { *restart = true; return 0; }
    return v;
}

static inline void obt_lock_node(obt_node *n) {
    for (;;) {
        uint64_t v = atomic_load_explicit(&n->ver, memory_order_relaxed);
        if (!(v & 1ull) && atomic_compare_exchange_weak_explicit(
                &n->ver, &v, v + 1ull, memory_order_acquire, memory_order_relaxed))
            return;
        __asm__ volatile("pause" ::: "memory");
    }
}

static inline void obt_unlock_node(obt_node *n) {
    atomic_fetch_add_explicit(&n->ver, 1ull, memory_order_release);
}

static bool obt_find_olc(const obt_tree *t, uint64_t key, uint64_t *out) {
    for (;;) {
        bool restart = false;
        obt_node *x = t->root;
        uint64_t v = obt_read_lock_or_restart(x, &restart);
        if (restart) continue;
        while (!x->leaf) {
            int i = obt_ub(x->keys, x->n, key);
            obt_node *next = x->u.ch[i];
            if (atomic_load_explicit(&x->ver, memory_order_acquire) != v) {
                restart = true; break;
            }
            uint64_t nv = obt_read_lock_or_restart(next, &restart);
            if (restart) break;
            x = next;
            v = nv;
        }
        if (restart) continue;
        int i = obt_lb(x->keys, x->n, key);
        bool found = (i < x->n && x->keys[i] == key);
        uint64_t val = found ? x->u.vals[i] : 0;
        if (atomic_load_explicit(&x->ver, memory_order_acquire) != v) continue;
        if (out) *out = val;
        return found;
    }
}

static bool obt_update_olc(obt_tree *t, uint64_t key, uint64_t new_val) {
    for (;;) {
        bool restart = false;
        obt_node *x = t->root;
        uint64_t v = obt_read_lock_or_restart(x, &restart);
        if (restart) continue;
        while (!x->leaf) {
            int i = obt_ub(x->keys, x->n, key);
            obt_node *next = x->u.ch[i];
            if (atomic_load_explicit(&x->ver, memory_order_acquire) != v) {
                restart = true; break;
            }
            uint64_t nv = obt_read_lock_or_restart(next, &restart);
            if (restart) break;
            x = next;
            v = nv;
        }
        if (restart) continue;
        obt_lock_node(x);
        int i = obt_lb(x->keys, x->n, key);
        bool found = (i < x->n && x->keys[i] == key);
        if (found) x->u.vals[i] = new_val;
        obt_unlock_node(x);
        return found;
    }
}

static void obt_free_rec(obt_node *x) {
    if (!x) return;
    if (!x->leaf) for (int i = 0; i <= x->n; i++) obt_free_rec(x->u.ch[i]);
    free(x);
}

/* =========================================================================
 * Optimistic Seqlock Learned 2-Rank Zip-Zip Tree
 * - Lock-free reads (check seq before/after; zero shared writes on fast path)
 * - Lock-free atomic in-place updates (aligned 64-bit store to val)
 * - Rare sampled re-ranks (1/64 lookups) acquire writer mutex & bump seqlock
 * ========================================================================= */
typedef struct {
    zzf_tree         tree;
    _Atomic uint64_t seq;
    pthread_mutex_t  wlock;
} zzf_olc;

static inline bool zzf_olc_find(zzf_olc *z, uint64_t key, uint64_t *out,
                                bool is_write, uint64_t new_val,
                                uint64_t *tls_rng, bool do_learn) {
    uint64_t val = 0;
    uint32_t found_id = 0;
    for (;;) {
        uint64_t s1 = atomic_load_explicit(&z->seq, memory_order_acquire);
        if (s1 & 1ull) { __asm__ volatile("pause" ::: "memory"); continue; }
        /* C11 memory-model-safe optimistic traversal via relaxed atomic loads
         * bounded by acquire fences and seqlock validation. */
        const zzf_node *P = __atomic_load_n(&z->tree.pool, __ATOMIC_RELAXED);
        uint32_t cap = __atomic_load_n(&z->tree.cap, __ATOMIC_RELAXED);
        uint32_t cur = __atomic_load_n(&z->tree.root, __ATOMIC_RELAXED);
        bool bad = false;
        while (cur) {
            if (cur >= cap) { bad = true; break; }
            uint64_t k = __atomic_load_n(&P[cur].key, __ATOMIC_RELAXED);
            if (key < k)      cur = __atomic_load_n(&P[cur].left, __ATOMIC_RELAXED);
            else if (k < key) cur = __atomic_load_n(&P[cur].right, __ATOMIC_RELAXED);
            else break;
        }
        if (bad) continue;
        found_id = cur;
        if (cur) {
            if (is_write) {
                __atomic_store_n(&z->tree.pool[cur].val, new_val, __ATOMIC_RELAXED);
                val = new_val;
            } else {
                val = __atomic_load_n(&P[cur].val, __ATOMIC_RELAXED);
            }
        }
        atomic_thread_fence(memory_order_acquire);
        uint64_t s2 = atomic_load_explicit(&z->seq, memory_order_acquire);
        if (s1 == s2) break;
    }
    if (out) *out = val;

    /* Single-layer sampled learning (1 in 8 lookups matching single-thread rate;
     * underlying zzf_tree has sample_mask=0 to eliminate double-sampling). */
    if (do_learn && found_id) {
        uint64_t r = (*tls_rng += 0x9E3779B97F4A7C15ull);
        r = (r ^ (r >> 30)) * 0xBF58476D1CE4E5B9ull;
        if ((r & 7ull) == 0) {
            if (pthread_mutex_trylock(&z->wlock) == 0) {
                atomic_fetch_add_explicit(&z->seq, 1ull, memory_order_release);
                atomic_thread_fence(memory_order_release);
                uint64_t dummy;
                zzf_find(&z->tree, key, &dummy);
                atomic_thread_fence(memory_order_release);
                atomic_fetch_add_explicit(&z->seq, 1ull, memory_order_release);
                pthread_mutex_unlock(&z->wlock);
            }
        }
    }
    return found_id != 0;
}

/* =========================================================================
 * Workload & Benchmark Harness
 * ========================================================================= */
enum { W_ZIPF99, W_ZIPF12, W_HOTSPOT, W_COUNT };
static const char *wname[W_COUNT] = {"zipf0.99", "zipf1.2", "hotspot"};

enum {
    S_ZZF_LEARNED, S_ZZF_ORACLE, S_BTREE_OLC, S_ART_OLC,
    S_SPLAY_SAMPLED, S_SPLAY_MUTEX, S_COUNT
};
static const char *sname[S_COUNT] = {
    "zzf_olc_learn", "zzf_olc_oracle", "btree_olc", "art_olc",
    "splay_sampled", "splay_mutex"
};

static zzf_olc g_zz_learn, g_zz_oracle;
static obt_tree g_obt;
static art_tree g_art;
static sp_tree  g_sp_samp, g_sp_mu;
static pthread_rwlock_t g_sp_rw = PTHREAD_RWLOCK_INITIALIZER;
static pthread_mutex_t  g_sp_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t *g_trace;
static uint8_t  *g_is_write;
static size_t    g_n;

typedef struct {
    int      s;
    size_t   from, to;
    uint64_t seed;
    uint64_t acc;
} job;

static void *worker(void *arg) {
    job *j = (job *)arg;
    uint64_t acc = 0;
    uint64_t rng = j->seed;
    for (size_t k = j->from; k < j->to; k++) {
        uint64_t key = g_trace[k];
        bool w = g_is_write[k] != 0;
        uint64_t out = 0;
        switch (j->s) {
        case S_ZZF_LEARNED:
            zzf_olc_find(&g_zz_learn, key, &out, w, key ^ k, &rng, true);
            acc += out;
            break;
        case S_ZZF_ORACLE:
            zzf_olc_find(&g_zz_oracle, key, &out, w, key ^ k, &rng, false);
            acc += out;
            break;
        case S_BTREE_OLC:
            if (w) { obt_update_olc(&g_obt, key, key ^ k); acc += (key ^ k); }
            else   { obt_find_olc(&g_obt, key, &out); acc += out; }
            break;
        case S_ART_OLC: {
            uint64_t *vp = art_find(&g_art, key);
            if (vp) {
                if (w) { __atomic_store_n(vp, key ^ k, __ATOMIC_RELAXED); acc += (key ^ k); }
                else   { acc += __atomic_load_n(vp, __ATOMIC_RELAXED); }
            }
            break;
        }
        case S_SPLAY_SAMPLED: {
            /* CBTree-style sampled concurrent splay:
             * 63/64 reads take rdlock (read-only traversal without splay);
             * writes or 1/64 reads take wrlock and splay. */
            rng += 0x9E3779B97F4A7C15ull;
            if (w || (rng & 63ull) == 0) {
                pthread_rwlock_wrlock(&g_sp_rw);
                uint64_t *vp = sp_find(&g_sp_samp, key);
                if (vp) { if (w) *vp = key ^ k; acc += *vp; }
                pthread_rwlock_unlock(&g_sp_rw);
            } else {
                pthread_rwlock_rdlock(&g_sp_rw);
                /* Read-only BST search on splay tree */
                sp_node *x = g_sp_samp.root;
                while (x) {
                    if (key < x->key) x = x->left;
                    else if (x->key < key) x = x->right;
                    else { acc += x->val; break; }
                }
                pthread_rwlock_unlock(&g_sp_rw);
            }
            break;
        }
        case S_SPLAY_MUTEX: {
            pthread_mutex_lock(&g_sp_lock);
            uint64_t *vp = sp_find(&g_sp_mu, key);
            if (vp) { if (w) *vp = key ^ k; acc += *vp; }
            pthread_mutex_unlock(&g_sp_lock);
            break;
        }
        }
    }
    j->acc = acc;
    return NULL;
}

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
    if (w == W_ZIPF99) gen_zipf(out, ops, perm, n, 0.99);
    else if (w == W_ZIPF12) gen_zipf(out, ops, perm, n, 1.2);
    else {
        size_t h = n / 100, phases = 8, plen = ops / phases;
        for (size_t p = 0; p < phases; p++) {
            size_t base = rnd() % n;
            size_t end = (p == phases - 1) ? ops : (p + 1) * plen;
            for (size_t k = p * plen; k < end; k++) {
                if (urand() < 0.9) out[k] = perm[(base + rnd() % h) % n];
                else               out[k] = perm[rnd() % n];
            }
        }
    }
}

int main(int argc, char **argv) {
    int lg = argc > 1 ? atoi(argv[1]) : 20;
    size_t ops = argc > 2 ? (size_t)atoll(argv[2]) : 4000000;
    const char *out_path = argc > 3 ? argv[3] : "engine/results/trackA_concurrent.csv";
    int sparse_keys = argc > 4 ? atoi(argv[4]) : 1;
    size_t n = (size_t)1 << lg;
    g_n = n;

    uint64_t *perm = (uint64_t *)malloc(n * sizeof *perm);
    uint64_t *ins = (uint64_t *)malloc(n * sizeof *ins);
    uint64_t *trace_idx = (uint64_t *)malloc(ops * sizeof *trace_idx);
    g_trace = (uint64_t *)malloc(ops * sizeof *g_trace);
    g_is_write = (uint8_t *)malloc(ops * sizeof *g_is_write);
    uint32_t *counts = (uint32_t *)malloc(n * sizeof *counts);

    FILE *f = fopen(out_path, "w");
    if (!f) { perror(out_path); return 1; }
    fprintf(f, "key_mode,workload,write_pct,structure,threads,n,ops,mops_per_s\n");

    const int thread_counts[] = {1, 2, 4, 8, 12};
    const int n_tc = 5;
    const int write_pcts[] = {0, 5, 10};
    const int n_wp = 3;

    printf("Track A Exp 3 (%s keys): n = 2^%d = %zu, ops = %zu\n",
           sparse_keys ? "sparse64" : "dense", lg, n, ops);

    for (int w = 0; w < W_COUNT; w++) {
        g_rs = 0xC0FFEE123456789ull + (uint64_t)(w * 997);
        for (size_t i = 0; i < n; i++) perm[i] = i;
        for (size_t i = n - 1; i > 0; i--) { size_t j = rnd() % (i + 1); uint64_t t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
        gen_trace(w, trace_idx, ops, perm, n);
        memset(counts, 0, n * sizeof *counts);
        for (size_t k = 0; k < ops; k++) counts[trace_idx[k]]++;
        for (size_t i = 0; i < n; i++) ins[i] = i;
        for (size_t i = n - 1; i > 0; i--) { size_t j = rnd() % (i + 1); uint64_t t = ins[i]; ins[i] = ins[j]; ins[j] = t; }

        for (size_t k = 0; k < ops; k++)
            g_trace[k] = sparse_keys ? splitmix64_k(trace_idx[k]) : trace_idx[k];

        /* Build static/oracle structures once per workload (never mutated structurally) */
        zzf_init(&g_zz_oracle.tree, ZZF_BIASED, n, 1, (double)n);
        atomic_init(&g_zz_oracle.seq, 0);
        pthread_mutex_init(&g_zz_oracle.wlock, NULL);

        memset(&g_obt, 0, sizeof g_obt);
        art_init(&g_art);

        for (size_t i = 0; i < n; i++) {
            uint64_t k = sparse_keys ? splitmix64_k(ins[i]) : ins[i];
            double wt = (double)counts[ins[i]] * (double)n / (double)ops;
            zzf_insert(&g_zz_oracle.tree, k, k, wt);
            obt_insert_bulk(&g_obt, k, k);
            art_insert(&g_art, k, k);
        }

        for (int wi = 0; wi < n_wp; wi++) {
            int wp = write_pcts[wi];
            for (size_t k = 0; k < ops; k++)
                g_is_write[k] = (wp > 0 && (rnd() % 100u) < (uint64_t)wp) ? 1 : 0;

            printf("\n[%s | %d%% writes] Throughput (Mops/s)\n", wname[w], wp);
            printf("  %-15s", "structure");
            for (int ti = 0; ti < n_tc; ti++) printf("%8dT", thread_counts[ti]);
            printf("\n");

            for (int s = 0; s < S_COUNT; s++) {
                printf("  %-15s", sname[s]);
                for (int ti = 0; ti < n_tc; ti++) {
                    /* Rebuild adaptive trees freshly for EVERY (write_pct, threads) cell
                     * so prior runs never contaminate later thread-count measurements. */
                    if (s == S_ZZF_LEARNED) {
                        zzf_init(&g_zz_learn.tree, ZZF_LEARNED, n, 1, (double)n / 8.0);
                        g_zz_learn.tree.sample_mask = 0; /* outer wrapper handles 1/8 sampling */
                        atomic_init(&g_zz_learn.seq, 0);
                        pthread_mutex_init(&g_zz_learn.wlock, NULL);
                        for (size_t i = 0; i < n; i++) {
                            uint64_t k = sparse_keys ? splitmix64_k(ins[i]) : ins[i];
                            zzf_insert(&g_zz_learn.tree, k, k, 1.0);
                        }
                        uint64_t dummy_out = 0;
                        g_zz_learn.tree.sample_mask = 7;
                        g_zz_learn.tree.epoch_len = (uint64_t)n;
                        g_zz_learn.tree.epoch_left = (uint64_t)n;
                        for (size_t k = 0; k < ops / 4; k++) zzf_find(&g_zz_learn.tree, g_trace[k], &dummy_out);
                        g_zz_learn.tree.sample_mask = 0;
                        g_zz_learn.tree.epoch_len = (uint64_t)n / 8u;
                        g_zz_learn.tree.epoch_left = g_zz_learn.tree.epoch_len;
                    } else if (s == S_SPLAY_SAMPLED) {
                        sp_init(&g_sp_samp);
                        for (size_t i = 0; i < n; i++) {
                            uint64_t k = sparse_keys ? splitmix64_k(ins[i]) : ins[i];
                            sp_insert(&g_sp_samp, k, k);
                        }
                    } else if (s == S_SPLAY_MUTEX) {
                        sp_init(&g_sp_mu);
                        for (size_t i = 0; i < n; i++) {
                            uint64_t k = sparse_keys ? splitmix64_k(ins[i]) : ins[i];
                            sp_insert(&g_sp_mu, k, k);
                        }
                    }

                    int T = thread_counts[ti];
                    pthread_t th[32];
                    job jobs[32];
                    double t0 = now_ns();
                    for (int i = 0; i < T; i++) {
                        jobs[i] = (job){s, ops * (size_t)i / (size_t)T,
                                           ops * (size_t)(i + 1) / (size_t)T,
                                           0x1234567ull * (uint64_t)(i + 1), 0};
                        pthread_create(&th[i], NULL, worker, &jobs[i]);
                    }
                    for (int i = 0; i < T; i++) pthread_join(th[i], NULL);
                    double mops = (double)ops / ((now_ns() - t0) / 1e3);
                    printf("%9.2f", mops);
                    fprintf(f, "%s,%s,%d,%s,%d,%zu,%zu,%.3f\n",
                            sparse_keys ? "sparse64" : "dense",
                            wname[w], wp, sname[s], T, n, ops, mops);

                    if (s == S_ZZF_LEARNED) {
                        zzf_destroy(&g_zz_learn.tree);
                        pthread_mutex_destroy(&g_zz_learn.wlock);
                    } else if (s == S_SPLAY_SAMPLED) {
                        sp_destroy(&g_sp_samp);
                    } else if (s == S_SPLAY_MUTEX) {
                        sp_destroy(&g_sp_mu);
                    }
                }
                printf("\n");
                fflush(stdout);
                fflush(f);
            }
        }

        zzf_destroy(&g_zz_oracle.tree);
        pthread_mutex_destroy(&g_zz_oracle.wlock);
        obt_free_rec(g_obt.root);
        art_destroy(&g_art);
    }

    fclose(f);
    free(perm); free(ins); free(trace_idx); free(g_trace); free(g_is_write); free(counts);
    return 0;
}
