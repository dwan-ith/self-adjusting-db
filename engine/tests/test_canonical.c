/* Is the szx tree canonical? Build the same logical database along very
 * different histories (order, overwrites, delete/re-insert, foreign keys that
 * come and go, different hot sets, budgets and tier settings, crashes) and
 * compare the digest of the whole logical tree. */
#include "szx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VS = 24 };
static int failures;
static uint64_t s;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
static uint64_t keyof(uint64_t i) { return i * 3 + 1; }          /* others are "foreign" */
static void val(uint8_t *v, uint64_t k, uint64_t salt) { for (int i = 0; i < VS; i++) v[i] = (uint8_t)(k * 131 + salt * 29 + (uint64_t)i * 7 + (k >> 9)); }
static void put(szx *d, uint64_t k, uint64_t salt) { uint8_t v[VS]; val(v, k, salt); szx_put(d, k, v); }

static szx *mk(const char *p, size_t budget, bool pin, bool rt, double kappa, bool create) {
    szx_config c = {0};
    c.vsize = VS; c.band = 3; c.leaf_band = 3; c.budget = budget; c.seed = 42; c.kappa = kappa;
    c.half_life = 20000; c.sync_every = 64; c.use_wal = true; c.pin_inner = pin; c.rank_tier = rt;
    szx *d = szx_open(p, &c, create);
    if (!d) { printf("open failed\n"); exit(1); }
    return d;
}
static void expect(const char *what, uint64_t want, szx *d, uint64_t n) {
    uint64_t h = szx_shape_hash(d);
    bool ok = h == want && szx_size(d) == n && szx_validate(d);
    printf("  %-58s %016llx %s\n", what, (unsigned long long)h, ok ? "same" : "DIFFERENT");
    if (!ok) failures++;
}

static void run(uint64_t n) {
    printf("n = %llu\n", (unsigned long long)n);
    size_t base = 64u * 1024 + (size_t)n * 12;                  /* ~ a third of the data */
    uint64_t *perm = malloc(n * 8);
    for (uint64_t i = 0; i < n; i++) perm[i] = i;
    s = 0x1234567 + n;

    /* A: ascending bulk insert, no hot tier */
    szx *a = mk("build/t_canA", base * 4, false, false, 0, true);
    for (uint64_t i = 0; i < n; i++) put(a, keyof(i), 0);
    uint64_t want = szx_shape_hash(a);
    expect("A ascending inserts", want, a, n);
    szx_close(a);
    a = mk("build/t_canA", base, true, false, 8, false);
    expect("A reopened, inner nodes pinned", want, a, n);
    szx_close(a);

    /* B: random order, skewed reads over one hot set, 20% deleted + re-inserted */
    for (uint64_t i = n - 1; i; i--) { uint64_t j = rnd() % (i + 1), t = perm[i]; perm[i] = perm[j]; perm[j] = t; }
    szx *b = mk("build/t_canB", base, false, false, 2, true);
    szx_set_hot_capacity(b, n / 50 + 10);
    for (uint64_t i = 0; i < n; i++) {
        put(b, keyof(perm[i]), 0);
        szx_get(b, keyof(perm[rnd() % (i / 40 + 1)]), NULL);
    }
    for (uint64_t i = 0; i < n / 5; i++) szx_del(b, keyof(perm[i * 3]));
    if (szx_shape_hash(b) == want) { printf("  digest did not notice deletions\n"); failures++; }
    for (uint64_t i = 0; i < n / 5; i++) put(b, keyof(perm[i * 3]), 0);
    expect("B random order, hot set, delete + re-insert", want, b, n);
    printf("    (hot records %zu, promotions %llu)\n", szx_hot_count(b), (unsigned long long)szx_get_stats(b)->promotions);
    if (!szx_get_stats(b)->promotions) { printf("  no tier activity: weak test\n"); failures++; }
    szx_close(b);

    /* C: descending, wrong values first, foreign keys come and go, record tier
     * full of dirty copies, rank_tier on, then crash and recover from the log */
    szx *c = mk("build/t_canC", base * 2, true, true, 2, true);
    szx_set_hot_share(c, 0.9);
    for (uint64_t i = n; i-- > 0;) { put(c, keyof(i), 5); if (i % 4 == 0) put(c, keyof(i) + 1, 9); }
    for (uint64_t i = 0; i < 2 * n; i++) szx_get(c, keyof(perm[rnd() % (n / 30 + 1)]), NULL);
    szx_checkpoint(c);
    for (uint64_t i = 0; i < n; i++) put(c, keyof(perm[i]), 0);
    for (uint64_t i = 0; i < n; i += 4) szx_del(c, keyof(i) + 1);
    expect("C descending, overwrites, foreign keys, dirty hot copies", want, c, n);
    szx_commit(c);
    szx_crash(c);
    c = mk("build/t_canC", base * 2, true, false, 8, false);
    expect("C after crash: checkpoint + logical redo", want, c, n);
    put(c, keyof(n / 2), 1);
    if (szx_shape_hash(c) == want) { printf("  digest did not notice a value change\n"); failures++; }
    szx_close(c);
    free(perm);
}

int main(int argc, char **argv) {
    uint64_t top = argc > 1 ? (uint64_t)atoll(argv[1]) : 100000;
    for (uint64_t n = 1000; n <= top; n *= 10) run(n);
    const char *f[] = {"build/t_canA", "build/t_canB", "build/t_canC"};
    for (int i = 0; i < 3; i++) { char p[64]; snprintf(p, 64, "%s.db", f[i]); remove(p); snprintf(p, 64, "%s.wal", f[i]); remove(p); }
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
