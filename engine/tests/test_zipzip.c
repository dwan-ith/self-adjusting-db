/* Correctness and property tests for the zip-zip core and splay baseline. */
#include "zipzip.h"
#include "splay.h"
#include "bzz.h"
#include "btree.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint64_t rs = 12345;
static uint64_t rnd(void) {           /* xorshift64* */
    rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27;
    return rs * 0x2545F4914F6CDD1Dull;
}

static const char *mode_name[] = {"zip", "zipzip", "biased", "learned", "learned_log"};

static zz_node *node_of(const zz_tree *t, zz_key_t k) {
    zz_node *x = t->root;
    while (x && x->key != k) x = k < x->key ? x->left : x->right;
    return x;
}

/* 1. Differential test vs a dense reference map, all four modes. */
static void test_differential(zz_mode_t mode) {
    enum { K = 4096, OPS = 400000 };
    static bool present[K];
    static uint64_t vals[K];
    memset(present, 0, sizeof present);
    zz_learn_params lp;
    zz_default_learn_params(&lp);
    lp.half_life = 512; lp.sweep_min = 256;      /* exercise sweeps a lot */
    zz_tree t;
    zz_init(&t, mode, 99 + mode, &lp);
    size_t n = 0;
    for (int i = 0; i < OPS; i++) {
        uint64_t k = rnd() % K, op = rnd() % 10;
        if (op < 4) {
            uint64_t v = rnd();
            double w = (double)(rnd() % 5000);
            bool ins = zz_insert(&t, k, v, w);
            CHECK(ins == !present[k], "%s insert ret k=%llu", mode_name[mode], (unsigned long long)k);
            if (!present[k]) n++;
            present[k] = true; vals[k] = v;
        } else if (op < 6) {
            bool er = zz_erase(&t, k);
            CHECK(er == present[k], "%s erase ret", mode_name[mode]);
            if (present[k]) n--;
            present[k] = false;
        } else if (op < 7 && mode == ZZ_MODE_BIASED) {
            bool ok = zz_set_weight(&t, k, (double)(rnd() % 100000));
            CHECK(ok == present[k], "set_weight ret");
        } else {
            zz_val_t *v = zz_find(&t, k);
            CHECK((v != NULL) == present[k], "%s find presence", mode_name[mode]);
            if (v && present[k]) CHECK(*v == vals[k], "%s find value", mode_name[mode]);
        }
        if (i % 2000 == 0) {
            CHECK(zz_validate(&t), "%s invariants broken at op %d", mode_name[mode], i);
            CHECK(t.size == n, "%s size %zu != %zu", mode_name[mode], t.size, n);
            if (failures) break;
        }
    }
    CHECK(zz_validate(&t), "%s final invariants", mode_name[mode]);
    zz_destroy(&t);
}

/* 2. Zip-zip trees remove the zip tree's depth penalty (expected depth
 *    ~1.39 log2 n vs ~1.5 log2 n). Averaged over seeds and all nodes. */
static void test_zipzip_shallower(void) {
    enum { N = 1 << 17, SEEDS = 4 };
    double dz = 0, dzz = 0;
    for (int s = 0; s < SEEDS; s++) {
        zz_tree a, b;
        zz_init(&a, ZZ_MODE_ZIP, 1000 + s, NULL);
        zz_init(&b, ZZ_MODE_ZIPZIP, 1000 + s, NULL);
        for (uint64_t k = 0; k < N; k++) { zz_insert(&a, k, k, 1); zz_insert(&b, k, k, 1); }
        dz += zz_avg_depth(&a); dzz += zz_avg_depth(&b);
        zz_destroy(&a); zz_destroy(&b);
    }
    dz /= SEEDS; dzz /= SEEDS;
    double lg = log2((double)N);
    printf("  avg depth n=2^17: zip %.2f (%.3f lg n), zip-zip %.2f (%.3f lg n)\n",
           dz, dz / lg, dzz, dzz / lg);
    CHECK(dzz < dz, "zip-zip (%.2f) not shallower than zip (%.2f)", dzz, dz);
}

/* 3. Biased: a heavy key sits near the root. */
static void test_biased_depth(void) {
    enum { N = 1 << 16 };
    double sum = 0;
    for (int s = 0; s < 20; s++) {
        zz_tree t;
        zz_init(&t, ZZ_MODE_BIASED, 7 + s, NULL);
        for (uint64_t k = 0; k < N; k++) zz_insert(&t, k, k, 1.0);
        zz_set_weight(&t, 31337, (double)N * 4);   /* weight = 4 * total of others */
        CHECK(zz_validate(&t), "biased invariants");
        sum += zz_depth_of(&t, 31337);
        zz_destroy(&t);
    }
    printf("  heavy key mean depth (n=2^16): %.2f\n", sum / 20);
    CHECK(sum / 20 <= 3.0, "heavy key too deep: %.2f", sum / 20);
}

/* 4. Learned: a hot key is promoted; after the hotspot moves, the decay
 *    sweep demotes it again. */
static void test_learned_adapts(zz_mode_t mode) {
    enum { N = 1 << 16 };
    zz_learn_params lp;
    zz_default_learn_params(&lp);
    lp.half_life = N; lp.sweep_min = 1024;
    zz_tree t;
    zz_init(&t, mode, 5, &lp);
    for (uint64_t k = 0; k < N; k++) zz_insert(&t, k, k, 1);
    const uint64_t hot = 4242;
    for (int i = 0; i < 20000; i++) {
        zz_find(&t, hot);
        zz_find(&t, rnd() % N);
    }
    zz_node *x = node_of(&t, hot);
    int d_hot = zz_depth_of(&t, hot);
    uint8_t b_hot = x->bias;
    printf("  hot key: bias %u depth %d\n", b_hot, d_hot);
    CHECK(b_hot >= 9, "hot key bias too small: %u", b_hot);
    CHECK(d_hot <= 4, "hot key too deep: %d", d_hot);

    for (int i = 0; i < 15 * N; i++) zz_find(&t, rnd() % N);   /* hotspot gone: 15 half-lives */
    zz_sweep(&t);
    x = node_of(&t, hot);
    printf("  after shift: bias %u depth %d (reranks up %llu, down %llu)\n",
           x->bias, zz_depth_of(&t, hot),
           (unsigned long long)t.st.reranks_up, (unsigned long long)t.st.reranks_down);
    CHECK(x->bias <= 1, "stale hot key not demoted: bias %u", x->bias);
    CHECK(zz_validate(&t), "learned invariants");
    zz_destroy(&t);
}

/* 5. Splay baseline correctness. */
static void test_splay(void) {
    enum { K = 4096 };
    static bool present[K];
    memset(present, 0, sizeof present);
    sp_tree t;
    sp_init(&t);
    for (int i = 0; i < 200000; i++) {
        uint64_t k = rnd() % K;
        if (rnd() % 3 == 0) {
            bool ins = sp_insert(&t, k, k * 3);
            CHECK(ins == !present[k], "splay insert");
            present[k] = true;
        } else {
            uint64_t *v = sp_find(&t, k);
            CHECK((v != NULL) == present[k], "splay find");
            if (v) CHECK(*v == k * 3, "splay value");
        }
    }
    sp_destroy(&t);
}

/* 6. Blocked zip-zip: differential vs reference, both modes, several bands. */
static void test_bzz_differential(bz_mode_t mode, unsigned band, uint8_t hot_bias, size_t hot_cap, size_t sketch) {
    enum { K = 4096, OPS = 400000 };
    static bool present[K];
    static uint64_t vals[K];
    memset(present, 0, sizeof present);
    bz_tree t;
    bz_init(&t, mode, band, 77 + band, 512);
    t.sweep_min = 256;
    t.hot_bias = hot_bias;
    t.hot_capacity = hot_cap;
    if (sketch == (size_t)-1) {                 /* adaptive half-life experts */
        static const double hl[3] = {64, 512, 4096};
        bz_enable_sketch(&t, 128);
        bz_enable_adaptive(&t, 1024, hl, 3);
        t.exp_block = 64;
    } else if (sketch) bz_enable_sketch(&t, sketch);
    size_t n = 0;
    for (int i = 0; i < OPS; i++) {
        uint64_t k = rnd() % K, op = rnd() % 10, out = 0;
        if (op < 4) {
            uint64_t v = rnd();
            bool ins = bz_insert(&t, k, v, (double)(rnd() % 5000));
            CHECK(ins == !present[k], "bzz insert ret (band %u)", band);
            if (!present[k]) n++;
            present[k] = true; vals[k] = v;
        } else if (op < 6) {
            bool er = bz_erase(&t, k);
            CHECK(er == present[k], "bzz erase ret (band %u)", band);
            if (present[k]) n--;
            present[k] = false;
        } else {
            /* skewed finds so learned mode actually promotes */
            uint64_t q = (rnd() % 4 == 0) ? k : (k % 64);
            bool f = bz_find(&t, q, &out);
            CHECK(f == present[q], "bzz find presence (band %u)", band);
            if (f && present[q]) CHECK(out == vals[q], "bzz find value");
        }
        if (i % 2000 == 0) {
            CHECK(bz_validate(&t), "bzz invariants broken at op %d (mode %d band %u)", i, mode, band);
            CHECK(t.size == n, "bzz size");
            if (failures) break;
        }
    }
    CHECK(bz_validate(&t), "bzz final invariants");
    if (mode == BZ_LEARNED_LOG)
        printf("  band %u: level changes up %llu down %llu, bias-only updates %llu\n", band,
               (unsigned long long)t.st.level_changes_up, (unsigned long long)t.st.level_changes_down,
               (unsigned long long)t.st.bias_only_updates);
    bz_destroy(&t);
}

/* 7. Blocked learned: a hot key rises toward the root and comes back down. */
static void test_bzz_learned(void) {
    enum { N = 1 << 16 };
    bz_tree t;
    bz_init(&t, BZ_LEARNED_LOG, 5, 3, N);
    for (uint64_t k = 0; k < N; k++) bz_insert(&t, k, k, 1);
    size_t nodes, kh, nh; int h;
    bz_shape(&t, 0, &nodes, &h, &kh, &nh);
    const uint64_t hot = 4242;
    int d0 = bz_depth_of(&t, hot);
    for (int i = 0; i < 40000; i++) { bz_find(&t, hot, NULL); bz_find(&t, rnd() % N, NULL); }
    int d1 = bz_depth_of(&t, hot);
    printf("  n=2^16 band 5: height %d, %zu nodes (%.1f keys/node); hot key depth %d -> %d\n",
           h, nodes, (double)N / nodes, d0, d1);
    CHECK(d1 <= 2, "hot key not near root: depth %d", d1);
    for (int i = 0; i < 15 * N; i++) bz_find(&t, rnd() % N, NULL);
    bz_sweep(&t);
    int lvl = bz_level_of(&t, hot);
    printf("  after shift: hot key level %d depth %d\n", lvl, bz_depth_of(&t, hot));
    CHECK(bz_validate(&t), "bzz learned invariants");
    bz_destroy(&t);
}

/* 7b. Adaptive half-life: on a hot region that moves every 20k lookups the
 * selector should leave the slowest expert for a faster one, and on a
 * stationary skew it should not end on the fastest one.                     */
static int adaptive_leader(bool shifting) {
    enum { N = 1 << 14, CAP = 200, OPS = 600000 };
    static const double hl[4] = {N / 16.0, N / 4.0, N, 4.0 * N};
    bz_tree t;
    bz_init(&t, BZ_LEARNED_LOG, 5, 9, N);
    for (uint64_t k = 0; k < N; k++) bz_insert(&t, k, k, 1);
    t.hot_capacity = CAP;
    t.sweep_period = N / 2;
    bz_configure(&t, 0, 2);
    bz_enable_sketch(&t, 2 * CAP);
    bz_enable_adaptive(&t, N, hl, 4);         /* sample every key at this size */
    uint64_t base = 0;
    for (int i = 0; i < OPS; i++) {
        if (shifting && i % 20000 == 0) base = rnd() % N;
        uint64_t k;
        if (shifting) k = (rnd() % 10 < 9) ? (base + rnd() % (N / 100)) % N : rnd() % N;
        else {   /* power-law-ish: key = floor(N * u^4) */
            double u = (double)(rnd() >> 11) / 9007199254740992.0;
            k = (uint64_t)((double)N * u * u * u * u) % N;
        }
        bz_find(&t, k, NULL);
    }
    CHECK(bz_validate(&t), "adaptive invariants");
    CHECK(t.hot_count <= CAP, "adaptive capacity");
    printf("  %s: leader half-life %.0f (n=%d), switches %llu, weights",
           shifting ? "shifting  " : "stationary", hl[t.active], N,
           (unsigned long long)t.st.expert_switches);
    for (int j = 0; j < 4; j++) printf(" %.2f", t.exp[j].w);
    printf("\n");
    int a = t.active;
    bz_destroy(&t);
    return a;
}
static void test_bzz_adaptive(void) {
    int s = adaptive_leader(true);
    CHECK(s <= 1, "shifting hotspot: expected a short half-life, got expert %d", s);
    int st = adaptive_leader(false);
    CHECK(st >= 1, "stationary skew: ended on the fastest-decay expert");
}

/* 8. B+-tree baseline correctness. */
static void test_btree(void) {
    enum { K = 200000 };
    static bool present[K];
    memset(present, 0, sizeof present);
    bt_tree t;
    bt_init(&t);
    for (int i = 0; i < 600000; i++) {
        uint64_t k = rnd() % K;
        if (rnd() % 2) {
            bool ins = bt_insert(&t, k, k * 7);
            CHECK(ins == !present[k], "btree insert");
            present[k] = true;
        } else {
            uint64_t *v = bt_find(&t, k);
            CHECK((v != NULL) == present[k], "btree find");
            if (v) CHECK(*v == k * 7, "btree value");
        }
        if (failures) break;
    }
    bt_destroy(&t);
}

int main(void) {
    for (int m = 0; m < 5; m++) {
        printf("differential: %s\n", mode_name[m]);
        test_differential((zz_mode_t)m);
    }
    printf("zip-zip vs zip depth\n");   test_zipzip_shallower();
    printf("biased depth\n");           test_biased_depth();
    printf("learned adaptation (exact)\n");    test_learned_adapts(ZZ_MODE_LEARNED);
    printf("learned adaptation (log)\n");      test_learned_adapts(ZZ_MODE_LEARNED_LOG);
    printf("splay baseline\n");         test_splay();
    for (unsigned b = 1; b <= 6; b += 2) {
        printf("blocked zip-zip differential: static, band %u\n", b);
        test_bzz_differential(BZ_STATIC, b, 0, 0, 0);
        printf("blocked zip-zip differential: learned_log, band %u\n", b);
        test_bzz_differential(BZ_LEARNED_LOG, b, 0, 0, 0);
    }
    printf("blocked zip-zip differential: hot class (beta=3), static + learned\n");
    test_bzz_differential(BZ_STATIC, 5, 3, 0, 0);
    test_bzz_differential(BZ_LEARNED_LOG, 5, 3, 0, 0);
    printf("blocked zip-zip differential: learned hot class, capacity 40\n");
    test_bzz_differential(BZ_LEARNED_LOG, 5, 3, 40, 0);
    printf("blocked zip-zip differential: learned hot class, capacity 40, cold sketch\n");
    test_bzz_differential(BZ_LEARNED_LOG, 5, 3, 40, 128);
    printf("blocked zip-zip differential: adaptive half-life experts, capacity 40\n");
    test_bzz_differential(BZ_LEARNED_LOG, 5, 0, 40, (size_t)-1);
    printf("blocked learned adaptation\n"); test_bzz_learned();
    printf("adaptive half-life selection\n"); test_bzz_adaptive();
    printf("b+tree baseline\n");            test_btree();
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
