#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <assert.h>
#include "zz_fast.h"
#include "art.h"

static uint64_t splitmix64(uint64_t *s) {
    uint64_t z = (*s += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static void test_zz_fast(void) {
    const int N = 20000;
    uint64_t *keys = (uint64_t *)malloc((size_t)N * sizeof(uint64_t));
    uint64_t rng = 0x123456789abcdef0ULL;
    for (int i = 0; i < N; i++) {
        keys[i] = splitmix64(&rng);
    }

    const char *names[4] = {"ZZF_ZIP", "ZZF_ZIPZIP", "ZZF_BIASED", "ZZF_LEARNED"};
    for (int m = 0; m < 4; m++) {
        zzf_tree t;
        zzf_init(&t, (zzf_mode_t)m, (size_t)N, 42 + (uint64_t)m, 2000.0);

        for (int i = 0; i < N; i++) {
            double w = (m == ZZF_BIASED) ? (1.0 / (double)(i + 1)) : 1.0;
            bool ins = zzf_insert(&t, keys[i], keys[i] ^ 0xdeadbeefULL, w);
            assert(ins);
        }
        assert(t.size == (uint32_t)N);
        assert(zzf_validate(&t));

        /* Update existing keys */
        for (int i = 0; i < 1000; i++) {
            bool ins = zzf_insert(&t, keys[i], keys[i] ^ 0xcafebabeULL, 1.0);
            assert(!ins);
        }
        assert(t.size == (uint32_t)N);
        assert(zzf_validate(&t));

        /* Verify lookups */
        for (int i = 0; i < N; i++) {
            uint64_t out = 0;
            bool found = zzf_find(&t, keys[i], &out);
            assert(found);
            uint64_t expected = (i < 1000) ? (keys[i] ^ 0xcafebabeULL) : (keys[i] ^ 0xdeadbeefULL);
            assert(out == expected);
        }

        /* Verify misses */
        for (int i = 0; i < 1000; i++) {
            uint64_t out = 0;
            uint64_t miss_k = splitmix64(&rng);
            bool found = zzf_find(&t, miss_k, &out);
            assert(!found);
        }

        /* Trigger learned promotions and hotspot shift */
        if (m == ZZF_LEARNED) {
            for (int r = 0; r < 40000; r++) {
                int idx = r % 32;
                uint64_t out = 0;
                assert(zzf_find(&t, keys[idx], &out));
            }
            assert(zzf_validate(&t));
            assert(t.st.restructures > 0);

            /* Shift hotspot to another 32 keys */
            for (int r = 0; r < 60000; r++) {
                int idx = 5000 + (r % 32);
                uint64_t out = 0;
                assert(zzf_find(&t, keys[idx], &out));
            }
            assert(zzf_validate(&t));

            /* Verify all keys still intact after promotions/demotions */
            for (int i = 0; i < N; i++) {
                uint64_t out = 0;
                assert(zzf_find_ro(&t, keys[i], &out));
                uint64_t expected = (i < 1000) ? (keys[i] ^ 0xcafebabeULL) : (keys[i] ^ 0xdeadbeefULL);
                assert(out == expected);
            }
        }

        printf("[PASS] %s (n=%u, restruct=%llu, demotions=%llu)\n",
               names[m], t.size,
               (unsigned long long)t.st.restructures,
               (unsigned long long)t.st.demotions);
        zzf_destroy(&t);
    }

    free(keys);
}

static void test_art(void) {
    const int N = 50000;
    uint64_t *keys = (uint64_t *)malloc((size_t)N * sizeof(uint64_t));
    uint64_t rng = 0xfedcba9876543210ULL;

    /* Mix of sequential, clustered, and random 64-bit keys to hit Node4/16/48/256 */
    for (int i = 0; i < 10000; i++) keys[i] = (uint64_t)i;
    for (int i = 10000; i < 20000; i++) keys[i] = (1ULL << 40) + (uint64_t)(i * 17);
    for (int i = 20000; i < N; i++) keys[i] = splitmix64(&rng);

    art_tree t;
    art_init(&t);

    for (int i = 0; i < N; i++) {
        bool ins = art_insert(&t, keys[i], keys[i] ^ 0x1122334455667788ULL);
        assert(ins);
    }
    assert(t.size == (size_t)N);

    /* Update existing */
    for (int i = 0; i < 5000; i++) {
        bool ins = art_insert(&t, keys[i], keys[i] ^ 0x8877665544332211ULL);
        assert(!ins);
    }
    assert(t.size == (size_t)N);

    /* Verify all hits */
    for (int i = 0; i < N; i++) {
        uint64_t out = 0;
        assert(art_find_ro(&t, keys[i], &out));
        uint64_t expected = (i < 5000) ? (keys[i] ^ 0x8877665544332211ULL) : (keys[i] ^ 0x1122334455667788ULL);
        assert(out == expected);

        uint64_t *p = art_find(&t, keys[i]);
        assert(p != NULL && *p == expected);
    }

    /* Verify misses */
    for (int i = 0; i < 5000; i++) {
        uint64_t miss_k = splitmix64(&rng);
        assert(art_find(&t, miss_k) == NULL);
    }

    printf("[PASS] ART (n=%zu, avg_visits=%.2f)\n",
           t.size, (double)t.visited / (double)t.lookups);
    art_destroy(&t);
    free(keys);
}

static void test_zzf_unbiased_sampling_and_api(void) {
    const int N = 4096, HOT = N / 2, OPS = 8 * N;
    int detected = 0;
    for (int pos = 0; pos < 8; pos++) {
        zzf_tree t;
        zzf_init(&t, ZZF_LEARNED, N, 100 + (uint64_t)pos, (double)N);
        for (int k = 0; k < N; k++) assert(zzf_insert(&t, (uint64_t)k, (uint64_t)k, 1.0));
        int cold = 0;
        for (int i = 0; i < OPS; i++) {
            int key = HOT;
            if (i % 8 != pos) { key = cold++ % (N - 1); if (key >= HOT) key++; }
            uint64_t v = 0;
            assert(zzf_find(&t, (uint64_t)key, &v) && v == (uint64_t)key);
        }
        assert(zzf_validate(&t));
        assert(t.st.samples > 0);
        if (t.st.restructures > 0) detected++;
        zzf_destroy(&t);
    }
    assert(detected == 8); /* must detect periodic hot key in ALL 8 phases */

    /* Verify zzf_set_config + zzf_observe_sampled + freeze_learning */
    zzf_tree t;
    zzf_init(&t, ZZF_LEARNED, N, 7, (double)N);
    zzf_set_config(&t, 6, 16, 2);
    for (int k = 0; k < N; k++) assert(zzf_insert(&t, (uint64_t)k, (uint64_t)k, 1.0));
    for (int i = 0; i < 2000; i++) zzf_observe_sampled(&t, (uint64_t)(i % 4), 64);
    assert(zzf_validate(&t));
    assert(t.st.samples == 2000);
    assert(t.st.lookups == 2000 * 64);
    t.freeze_learning = true;
    uint64_t s0 = t.st.samples, r0 = t.st.restructures, out = 0;
    for (int i = 0; i < 1000; i++) assert(zzf_find(&t, (uint64_t)(i % N), &out));
    assert(t.st.samples == s0 && t.st.restructures == r0);
    zzf_destroy(&t);
    printf("[PASS] ZZF unbiased geometric sampling (8/8 phases detected) & observe_sampled/freeze\n");
}

int main(void) {
    test_zz_fast();
    test_zzf_unbiased_sampling_and_api();
    test_art();
    printf("ALL ZZ_FAST & ART TESTS PASSED\n");
    return 0;
}
