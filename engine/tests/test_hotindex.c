/*
 * test_hotindex.c — Exhaustive differential & invariant tests across ALL 7
 *                   HotIndex implementations (standalone + inside ADSE).
 */
#include "adse.h"
#include "hot_index.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } } while (0)

static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

enum { N = 2000, VS = 64 };
typedef struct { bool on, dirty; uint32_t ver; nid_t leaf; } ref_t;

static void mkv(uint8_t *v, uint64_t k, uint32_t ver) {
    uint64_t x = mix(k * 17 + ver);
    for (int i = 0; i < VS; i++) v[i] = (uint8_t)(x >> (8 * (i & 7)));
}

typedef struct { const ref_t *r; uint64_t lo, hi, prev; size_t cnt; bool ok, has_prev; } rctx;
static bool rcb(void *c, hot_handle h, const hot_hdr *hd, const void *v) {
    (void)h;
    rctx *x = (rctx *)c;
    if (hd->key < x->lo || hd->key > x->hi) { x->ok = false; return false; }
    if (x->has_prev && hd->key <= x->prev) { x->ok = false; return false; }
    if (!x->r[hd->key].on) { x->ok = false; return false; }
    uint8_t exp[VS]; mkv(exp, hd->key, x->r[hd->key].ver);
    if (memcmp(exp, v, VS) != 0) { x->ok = false; return false; }
    x->prev = hd->key; x->has_prev = true; x->cnt++;
    return true;
}

static void test_standalone(hot_kind kind) {
    ref_t *ref = (ref_t *)calloc(N, sizeof *ref);
    hot_index *hi = hot_index_create(kind, VS, 256, 42);
    uint8_t v[VS], ev_v[VS];
    uint64_t rng = 12345;

    for (uint32_t i = 0; i < 15000; i++) {
        uint64_t x = mix(i * 11ull + 3);
        uint64_t k = (x & 3) ? (mix(x) % 200) * 9 % N : mix(x) % N;
        uint64_t op = mix(x + 5) % 10;
        if (op < 4) {
            bool dirty = (op == 0);
            nid_t leaf = (nid_t)(k / 20 + 1);
            mkv(v, k, i);
            hot_handle h = hi_insert(hi, k, v, VS, leaf, (uint8_t)(i % 32), 0, 0, dirty);
            CHECK(h != 0, "%s insert failed", hot_kind_name(kind));
            ref[k] = (ref_t){true, dirty, i, leaf};
        } else if (op < 6) {
            hot_evicted ev = {0};
            bool erased = hi_erase(hi, k, &ev, ev_v);
            CHECK(erased == ref[k].on, "%s erase mismatch op=%u", hot_kind_name(kind), i);
            if (erased) {
                uint8_t exp[VS]; mkv(exp, k, ref[k].ver);
                CHECK(ev.key == k && ev.dirty == ref[k].dirty && memcmp(ev_v, exp, VS) == 0, "evicted val mismatch");
            }
            ref[k].on = false;
        } else {
            hot_handle h = hi_find(hi, k);
            CHECK((h != 0) == ref[k].on, "%s find mismatch op=%u", hot_kind_name(kind), i);
            if (h) {
                uint8_t exp[VS]; mkv(exp, k, ref[k].ver);
                CHECK(memcmp(hi_val(hi, h), exp, VS) == 0, "find val mismatch");
            }
        }
        if (i % 3000 == 2999) {
            CHECK(hi_validate(hi), "%s validate failed at %u", hot_kind_name(kind), i);
            uint64_t lo = mix(i + 9) % (N / 2), hi_k = lo + 250;
            rctx rc = {ref, lo, hi_k, 0, 0, true, false};
            hi_iter_range(hi, lo, hi_k, rcb, &rc);
            size_t exp_c = 0, exp_d = 0;
            for (uint64_t q = lo; q <= hi_k && q < N; q++) {
                if (ref[q].on) { exp_c++; if (ref[q].dirty) exp_d++; }
            }
            CHECK(rc.ok && rc.cnt == exp_c, "%s range mismatch: got %zu exp %zu", hot_kind_name(kind), rc.cnt, exp_c);
            hot_range_agg agg;
            if (hi->vt->range_summary && hi->vt->range_summary(hi, lo, hi_k, &agg)) {
                CHECK(agg.count == exp_c && agg.dirty_count == exp_d,
                      "%s range_summary mismatch: cnt=%llu/%zu dirty=%llu/%zu",
                      hot_kind_name(kind), (unsigned long long)agg.count, exp_c,
                      (unsigned long long)agg.dirty_count, exp_d);
            }
            hot_handle samp[8];
            size_t ns = hi_sample(hi, &rng, samp, 8);
            for (size_t s = 0; s < ns; s++) CHECK(hi_hdr(hi, samp[s])->in_use, "invalid sample");
        }
    }
    /* Drain everything & shrink */
    for (uint64_t k = 0; k < N; k++) if (ref[k].on) CHECK(hi_erase(hi, k, NULL, NULL), "drain");
    if (hi->vt->shrink_if_needed) hi->vt->shrink_if_needed(hi);
    CHECK(hi_count(hi) == 0 && hi_validate(hi), "%s post-drain validate", hot_kind_name(kind));
    printf("  standalone %-12s: PASS (ordered=%d bpr=%zu B)\n",
           hot_kind_name(kind), hi_is_ordered(hi), hi_bytes_per_rec(hi));
    hi_destroy(hi);
    free(ref);
}

typedef struct { const ref_t *r; uint64_t next; bool ok; } sctx;
static bool adse_scb(void *c, uint64_t k, const void *v, uint32_t len) {
    sctx *s = (sctx *)c;
    while (s->next < N && !s->r[s->next].on) s->next++;
    if (s->next != k || len != VS) { s->ok = false; return false; }
    uint8_t exp[VS]; mkv(exp, k, s->r[k].ver);
    if (memcmp(exp, v, VS) != 0) { s->ok = false; return false; }
    s->next++; return true;
}

static void test_integrated(hot_kind kind) {
    remove("build/t_hi.db"); remove("build/t_hi.wal");
    adse_config c = {0};
    c.disk_tree = DT_BTREE; c.hot_index = kind; c.policy = POL_COST_MODEL;
    c.vsize = VS; c.budget = 256 * 1024; c.seed = 7; c.sync_every = 256;
    c.use_wal = true; c.pin_inner = true;
    adse *db = adse_open("build/t_hi", &c, true);
    ref_t *ref = (ref_t *)calloc(N, sizeof *ref);
    uint8_t v[VS], got[VS];

    for (uint32_t i = 0; i < 6000; i++) {
        uint64_t x = mix(i * 7ull + 1);
        uint64_t k = (x & 3) ? (mix(x) % 80) * 19 % N : mix(x) % N;
        if (mix(x + 2) % 10 < 2) {
            adse_del(db, k); ref[k].on = false;
        } else {
            mkv(v, k, i); adse_put(db, k, v, VS);
            ref[k] = (ref_t){true, false, i, 0};
        }
        uint32_t len = 0;
        bool f = adse_get(db, k, got, &len);
        CHECK(f == ref[k].on, "adse/%s get mismatch", hot_kind_name(kind));
        if (f) { mkv(v, k, ref[k].ver); CHECK(len == VS && memcmp(got, v, VS) == 0, "adse val"); }
    }
    CHECK(adse_validate(db), "adse/%s validate", hot_kind_name(kind));
    sctx sc = {ref, 0, true};
    adse_scan(db, 0, N * 2, adse_scb, &sc);
    while (sc.next < N && !ref[sc.next].on) sc.next++;
    CHECK(sc.ok && sc.next == N, "adse/%s full scan", hot_kind_name(kind));
    printf("  adse + %-14s: PASS (hot=%zu hits=%llu dram=%zu/%zu)\n",
           hot_kind_name(kind), adse_hot_count(db),
           (unsigned long long)adse_get_stats(db)->hot_hits,
           adse_dram_bytes(db), c.budget);
    adse_close(db);
    free(ref);
    remove("build/t_hi.db"); remove("build/t_hi.wal");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("test_hotindex (all 7 HotIndex backends):\n");
    for (int k = 0; k <= HOT_ZZ_AUG; k++) test_standalone((hot_kind)k);
    for (int k = 0; k <= HOT_ZZ_AUG; k++) test_integrated((hot_kind)k);
    printf("ALL 7 HOTINDEX BACKENDS PASSED\n");
    return 0;
}
