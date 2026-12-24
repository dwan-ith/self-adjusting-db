/* Tests for the disk engine (szz): differential vs a reference map under a
 * tiny DRAM budget and constant tier migration; range scans; crash
 * recovery from WAL alone and from checkpoint + WAL. */
#include "szz.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint64_t s = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }

enum { K = 6000, VS = 40 };
typedef struct { bool present; uint8_t v[VS]; } refrec;

static void mkval(uint8_t *v, uint64_t key, uint64_t salt) {
    for (int i = 0; i < VS; i++) v[i] = (uint8_t)(key * 31 + salt * 7 + (uint64_t)i);
}

typedef struct { uint64_t last; size_t n; bool ordered; const refrec *ref; bool match; } scanctx;
static bool scan_cb(void *c, uint64_t key, const void *val) {
    scanctx *x = (scanctx *)c;
    if (x->n && key <= x->last) x->ordered = false;
    if (!x->ref[key].present || memcmp(val, x->ref[key].v, VS) != 0) x->match = false;
    x->last = key; x->n++;
    return true;
}

static void check_all(szz *db, const refrec *ref, const char *when) {
    int bad = 0;
    uint8_t out[VS];
    for (uint64_t k = 0; k < K; k++) {
        bool f = szz_get(db, k, out);
        if (f != ref[k].present || (f && memcmp(out, ref[k].v, VS) != 0)) bad++;
    }
    CHECK(bad == 0, "%d keys wrong %s", bad, when);
    CHECK(szz_validate(db), "invariants %s", when);
}

static szz_config cfg(bool wal) {
    szz_config c = {0};
    c.vsize = VS; c.band = 3; c.leaf_band = 2; c.budget = 48 * 1024; c.seed = 42;
    c.half_life = 5000; c.sync_every = 1; c.use_wal = wal;
    return c;
}

static void test_differential(void) {
    static refrec ref[K];
    memset(ref, 0, sizeof ref);
    szz_config c = cfg(false);
    szz *db = szz_open("build/t_szz", &c, true);
    szz_set_hot_capacity(db, 150);
    uint8_t v[VS], out[VS];
    for (int op = 0; op < 300000; op++) {
        uint64_t k = (rnd() % 4 == 0) ? rnd() % K : (rnd() % 300) * 17 % K;   /* skewed */
        int o = (int)(rnd() % 20);
        if (o < 6) {
            mkval(v, k, (uint64_t)op);
            szz_put(db, k, v);
            ref[k].present = true; memcpy(ref[k].v, v, VS);
        } else if (o < 8) {
            bool d = szz_del(db, k);
            CHECK(d == ref[k].present, "del ret at op %d", op);
            ref[k].present = false;
        } else if (o < 19) {
            bool f = szz_get(db, k, out);
            CHECK(f == ref[k].present, "get presence at op %d", op);
            if (f && ref[k].present) CHECK(memcmp(out, ref[k].v, VS) == 0, "get value at op %d", op);
        } else {
            uint64_t lo = rnd() % K, hi = lo + rnd() % 400;
            scanctx sc = {0, 0, true, ref, true};
            size_t n = szz_scan(db, lo, hi, scan_cb, &sc);
            size_t expect = 0;
            for (uint64_t q = lo; q <= hi && q < K; q++) expect += ref[q].present;
            CHECK(n == expect && sc.ordered && sc.match, "scan [%llu,%llu]: got %zu want %zu", (unsigned long long)lo, (unsigned long long)hi, n, expect);
        }
        if (op % 25000 == 0) { CHECK(szz_validate(db), "invariants at op %d", op); }
        if (failures) break;
    }
    check_all(db, ref, "end of run");
    const szz_stats *st = szz_get_stats(db);
    const ns_stats *ns = ns_get_stats(szz_store(db));
    printf("  hot %zu/%zu, promotions %llu, demotions %llu, page reads %llu, writes %llu\n",
           szz_hot_count(db), szz_hot_capacity(db), (unsigned long long)st->promotions,
           (unsigned long long)st->demotions, (unsigned long long)ns->reads, (unsigned long long)ns->writes);
    CHECK(st->promotions > 100 && st->demotions > 100, "expected tier migration");
    szz_close(db);
    /* clean reopen */
    db = szz_open("build/t_szz", &c, false);
    szz_set_hot_capacity(db, 150);
    check_all(db, ref, "after clean reopen");
    szz_crash(db);
}

static void test_recovery(void) {
    static refrec ref[K], durable[K];
    memset(ref, 0, sizeof ref);
    szz_config c = cfg(true);
    szz *db = szz_open("build/t_szzr", &c, true);
    szz_set_hot_capacity(db, 100);
    uint8_t v[VS];
    for (int op = 0; op < 40000; op++) {
        uint64_t k = rnd() % K;
        if (rnd() % 5) { mkval(v, k, (uint64_t)op); szz_put(db, k, v); ref[k].present = true; memcpy(ref[k].v, v, VS); }
        else { szz_del(db, k); ref[k].present = false; }
        if (rnd() % 3 == 0) szz_get(db, rnd() % K, NULL);       /* drive migration */
        if (op == 15000) szz_checkpoint(db);                   /* checkpoint mid-way */
    }
    memcpy(durable, ref, sizeof ref);                          /* sync_every = 1: all durable */
    szz_crash(db);
    db = szz_open("build/t_szzr", &c, false);
    szz_set_hot_capacity(db, 100);
    check_all(db, durable, "after crash (checkpoint + log replay)");
    /* more work, crash again with no checkpoint at all since reopen */
    for (int op = 0; op < 10000; op++) {
        uint64_t k = rnd() % K;
        mkval(v, k, 777777u + (uint64_t)op); szz_put(db, k, v); durable[k].present = true; memcpy(durable[k].v, v, VS);
    }
    szz_crash(db);
    db = szz_open("build/t_szzr", &c, false);
    szz_set_hot_capacity(db, 100);
    check_all(db, durable, "after second crash (log only)");
    szz_close(db);
}

int main(void) {
    printf("szz: differential under 48 KB budget with tier migration\n"); test_differential();
    printf("szz: crash recovery\n"); test_recovery();
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
