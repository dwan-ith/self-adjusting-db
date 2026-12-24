/* Differential tests for the disk B+-tree and the 2-Tree baseline. */
#include "dbt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static uint64_t s = 0xC0FFEEull;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }

enum { K = 20000, VS = 100 };
typedef struct { bool present; uint8_t v[VS]; } refrec;
static void mkval(uint8_t *v, uint64_t k, uint64_t salt) { for (int i = 0; i < VS; i++) v[i] = (uint8_t)(k * 13 + salt + (uint64_t)i); }

typedef struct { uint64_t last; size_t n; bool ok; const refrec *ref; } sc;
static bool cb(void *c, uint64_t k, const void *v) {
    sc *x = (sc *)c;
    if (x->n && k <= x->last) x->ok = false;
    if (!x->ref[k].present || memcmp(v, x->ref[k].v, VS)) x->ok = false;
    x->last = k; x->n++;
    return true;
}

static void run(bool two) {
    static refrec ref[K];
    memset(ref, 0, sizeof ref);
    dbt *b = NULL; tt *t = NULL;
    if (two) t = tt_open("build/t_tt", VS, 96 * 1024, 0.5, 0.2, false, 1, true, 3);
    else b = dbt_open("build/t_dbt", VS, 64 * 1024, true, 1, true);
    uint8_t v[VS], out[VS];
    for (int op = 0; op < 200000; op++) {
        uint64_t k = (rnd() % 3) ? (rnd() % 500) * 37 % K : rnd() % K;
        int o = (int)(rnd() % 20);
        if (o < 7) { mkval(v, k, (uint64_t)op); if (two) tt_put(t, k, v); else dbt_put(b, k, v); ref[k].present = true; memcpy(ref[k].v, v, VS); }
        else if (o < 9) { bool d = two ? tt_del(t, k) : dbt_del(b, k); CHECK(d == ref[k].present, "del at %d", op); ref[k].present = false; }
        else if (o < 19) {
            bool f = two ? tt_get(t, k, out) : dbt_get(b, k, out);
            CHECK(f == ref[k].present && (!f || !memcmp(out, ref[k].v, VS)), "get at %d", op);
        } else {
            uint64_t lo = rnd() % K, hi = lo + rnd() % 300;
            sc c = {0, 0, true, ref};
            size_t n = two ? tt_scan(t, lo, hi, cb, &c) : dbt_scan(b, lo, hi, cb, &c);
            size_t e = 0; for (uint64_t q = lo; q <= hi && q < K; q++) e += ref[q].present;
            CHECK(n == e && c.ok, "scan at %d: %zu vs %zu", op, n, e);
        }
        if (!two && op % 50000 == 0) CHECK(dbt_validate(b), "btree invariants at %d", op);
        if (two && op % 60000 == 59999) tt_checkpoint(t);
        if (failures) break;
    }
    const ns_stats *st = ns_get_stats(two ? tt_store(t) : dbt_store(b));
    printf("  %s: page reads %llu, writes %llu%s\n", two ? "2-Tree" : "B+-tree",
           (unsigned long long)st->reads, (unsigned long long)st->writes, "");
    if (two) { printf("  2-Tree migrations %llu\n", (unsigned long long)tt_migrations(t)); tt_close(t); return; }
    /* crash after logging everything (sync_every = 1), recover */
    dbt_checkpoint(b);
    for (int op = 0; op < 5000; op++) { uint64_t k = rnd() % K; mkval(v, k, 999u + (uint64_t)op); dbt_put(b, k, v); ref[k].present = true; memcpy(ref[k].v, v, VS); }
    dbt_crash(b);
    b = dbt_open("build/t_dbt", VS, 64 * 1024, true, 1, false);
    int bad = 0;
    for (uint64_t k = 0; k < K; k++) { bool f = dbt_get(b, k, out); if (f != ref[k].present || (f && memcmp(out, ref[k].v, VS))) bad++; }
    CHECK(bad == 0 && dbt_validate(b), "btree recovery: %d wrong", bad);
    dbt_close(b);
}

int main(void) {
    printf("disk B+-tree: differential + recovery\n"); run(false);
    printf("2-Tree: differential\n"); run(true);
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
