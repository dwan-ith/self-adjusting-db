/* test_cbt.c — canonical B-tree: certificate, canonicity, contents, digests, diff.
 * Usage: test_cbt [ops per run]. Deletes its own database files. */
#include "../src/cbt.c"      /* white-box: the partition and certificate are static */

static uint64_t rs = 88172645463325252ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); cleanup(); exit(1); } } while (0)
static const char *F[] = {"build/t_cbt_a", "build/t_cbt_b"};
static void cleanup(void) { char b[64]; for (int i = 0; i < 2; i++) { snprintf(b, 64, "%s.db", F[i]); remove(b); } }

static void vec(void) {
    uint8_t d[32]; sha256_ctx c; char hex[65];
    sha256_init(&c); sha256_add(&c, "abc", 3); sha256_end(&c, d);
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", d[i]);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "sha abc %s", hex);
    sha256_init(&c); for (int i = 0; i < 1000000; i++) sha256_add(&c, "a", 1);
    sha256_end(&c, d);
    for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", d[i]);
    CHECK(!strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"), "sha million a %s", hex);
}

/* Enumerate every partition of small random inputs: exactly one may pass the
 * per-page certificates, and it must be the recursive one. */
static void brute(void) {
    long parts = 0;
    for (int trial = 0; trial < 20000; trial++) {
        int n = 4 + (int)(rnd() % 13); uint32_t C = 24 + (uint32_t)(rnd() % 40), m = 1 + (uint32_t)(rnd() % (C / 4));
        uint32_t L = (C - m) / 2; uint64_t h[20], pre[21]; pre[0] = 0;
        for (int i = 0; i < n; i++) { h[i] = 1 + rnd() % 1000000007ull; pre[i + 1] = pre[i] + 1 + rnd() % m; }
        if (trial & 1) for (int i = 0; i < n; i++) pre[i + 1] = pre[i] + m;
        ivec c = {0}; canon_cuts(h, pre, 0, n, C, L, &c);
        uint32_t want = 0; for (int i = 0; i < c.n; i++) want |= 1u << c.v[i];
        free(c.v);
        int pass = 0; uint32_t got = 0;
        for (uint32_t mask = 0; mask < (1u << n); mask += 2) {
            int st[21], k = 0; st[k++] = 0; for (int i = 1; i < n; i++) if (mask >> i & 1) st[k++] = i;
            st[k] = n; bool ok = true;
            for (int j = 0; j < k && ok; j++) { uint64_t w = pre[st[j + 1]] - pre[st[j]]; ok = w <= C && (k == 1 || w >= L); }
            if (!ok) continue;
            parts++;
            for (int j = 0; j < k && ok; j++) {
                uint64_t hl = j ? h[st[j]] : 0, hr = j + 1 < k ? h[st[j + 1]] : 0;
                if (certify(h, pre, st[j], st[j + 1], hl, hr, L)) ok = false;
                if (ok && j && !needed(j > 1 ? h[st[j - 1]] : 0, hl, hr, pre[st[j]] - pre[st[j - 1]], pre[st[j + 1]] - pre[st[j]], C)) ok = false;
            }
            if (ok) { pass++; got = mask; }
        }
        CHECK(pass == 1 && got == want, "trial %d: %d partitions certified", trial, pass);
    }
    printf("  certificate: 20000 inputs, %ld legal partitions tried, exactly one certified each time\n", parts);
}

typedef struct { bool on; uint16_t len; uint32_t ver; } ref;
static void mk(uint8_t *v, uint64_t k, uint32_t ver, uint32_t len) { uint64_t x = mix(k * 31 + ver); for (uint32_t i = 0; i < len; i++) v[i] = (uint8_t)(x >> (8 * (i & 7))) ^ (uint8_t)i; }
static void apply(cbt *t, ref *r, uint64_t k, int del, uint32_t ver, uint32_t len) {
    uint8_t v[CBT_MAX_VAL];
    if (del) { CHECK(cbt_del(t, k * 7 + 3) == r[k].on, "del %llu", (unsigned long long)k); r[k].on = false; return; }
    mk(v, k, ver, len); cbt_put(t, k * 7 + 3, v, len); r[k] = (ref){true, (uint16_t)len, ver};
}
typedef struct { const ref *r; uint64_t next, n; bool ok; } sc;
static bool scb(void *c, uint64_t key, const void *v, uint32_t len) {
    sc *s = (sc *)c; while (s->next < s->n && !s->r[s->next].on) s->next++;
    uint8_t e[CBT_MAX_VAL]; if (s->next >= s->n || key != s->next * 7 + 3 || len != s->r[s->next].len) { s->ok = false; return false; }
    mk(e, s->next, s->r[s->next].ver, len); if (memcmp(e, v, len)) { s->ok = false; return false; }
    s->next++; return true;
}
static void contents(cbt *t, const ref *r, uint64_t n) {
    sc s = {r, 0, n, true}; cbt_scan(t, 0, UINT64_MAX - 1, scb, &s);
    while (s.next < n && !r[s.next].on) s.next++;
    CHECK(s.ok && s.next == n, "scan contents at %llu", (unsigned long long)s.next);
    for (int i = 0; i < 200; i++) { uint64_t k = rnd() % n; uint8_t g[CBT_MAX_VAL], e[CBT_MAX_VAL]; uint32_t l;
        bool f = cbt_get(t, k * 7 + 3, g, &l); CHECK(f == r[k].on, "get"); if (f) { mk(e, k, r[k].ver, r[k].len); CHECK(l == r[k].len && !memcmp(g, e, l), "value"); } }
}
static long ndiff; static void dcb(void *c, uint64_t k, const void *a, uint32_t al, const void *b, uint32_t bl) { (void)c; (void)k; (void)a; (void)al; (void)b; (void)bl; ndiff++; }

static void run(cbt_rule rule, uint64_t n, int ops, uint32_t maxv, bool var, size_t budget, bool dig, bool pin) {
    cbt_config c = {0}; c.rule = rule; c.seed = 42; c.max_val = maxv; c.digests = dig; c.pin_inner = pin;
    ref *r = (ref *)calloc(n, sizeof *r), *q = (ref *)calloc(n, sizeof *q);
    cbt *a = cbt_open(F[0], &c, budget, true, NULL), *b = cbt_open(F[1], &c, budget, true, NULL);
    int every = ops / 60 + 1;
    for (int i = 0; i < ops; i++) {
        /* phases: mostly inserts, churn, mostly deletes, churn */
        int ph = i * 4 / ops, del = (int)(rnd() % 100) < (ph == 0 ? 10 : ph == 2 ? 80 : 45);
        uint64_t k = (rnd() & 7) ? rnd() % n : (n / 3 + (uint64_t)i % 50) % n;
        uint32_t len = var ? 1 + (uint32_t)(rnd() % maxv) : maxv;
        apply(a, r, k, del, (uint32_t)i, len);
        if (n <= 300 || i % every == 0) CHECK(cbt_validate(a) && cbt_certify(a), "op %d: not the canonical partition", i);
        if (dig && i % 977 == 0) { uint8_t d[32]; cbt_root(a, d); }
        if (i == ops / 2) { cbt_checkpoint(a, 0); cbt_close(a); a = cbt_open(F[0], &c, budget, false, NULL); }
    }
    contents(a, r, n);
    /* same records by another route: descending, wrong values first, extra keys removed */
    for (uint64_t k = n; k-- > 0;) if (r[k].on || (rnd() & 1)) apply(b, q, k, 0, 999999, var ? 1 + (uint32_t)(rnd() % maxv) : maxv);
    for (uint64_t i = 0; i < 3 * n; i++) { uint64_t k = rnd() % n; if (r[k].on) apply(b, q, k, 0, r[k].ver, r[k].len); else if (q[k].on) apply(b, q, k, 1, 0, 0); }
    for (uint64_t k = 0; k < n; k++) { if (r[k].on) apply(b, q, k, 0, r[k].ver, r[k].len); else if (q[k].on) apply(b, q, k, 1, 0, 0); }
    CHECK(cbt_validate(b), "B layout"); contents(b, r, n);
    CHECK(cbt_size(a) == cbt_size(b) && cbt_shape(a) == cbt_shape(b), "histories disagree");
    if (dig) {
        uint8_t da[32], db[32]; cbt_root(a, da); cbt_root(b, db);
        CHECK(!memcmp(da, db, 32), "root digests disagree");
        cbt_diff_stats z; ndiff = 0; cbt_diff(a, b, dcb, NULL, &z); CHECK(ndiff == 0 && z.bytes == 32, "diff of equal replicas");
        for (int round = 0; round < 12; round++) {
            int m = 1 + (int)(rnd() % 20);
            for (int i = 0; i < m; i++) { uint64_t k = rnd() % n; apply(b, q, k, (int)(rnd() & 1), 7000000u + (uint32_t)(round * 100 + i), var ? 1 + (uint32_t)(rnd() % maxv) : maxv); }
            long want = 0; for (uint64_t k = 0; k < n; k++) want += r[k].on != q[k].on || (r[k].on && (r[k].ver != q[k].ver || r[k].len != q[k].len));
            ndiff = 0; cbt_diff(a, b, dcb, NULL, &z); CHECK(ndiff == want, "diff found %ld of %ld", ndiff, want);
        }
        /* an incrementally kept digest equals one computed from nothing */
        cbt_root(b, db); for (size_t i = 1; i < b->cap_st; i++) if (b->st[i] == 0) b->st[i] = 0;
        cbt_checkpoint(b, 0); cbt_close(b); b = cbt_open(F[1], &c, budget, false, NULL);
        for (uint64_t k = 0; k < n; k++) if (q[k].on) { uint8_t v[CBT_MAX_VAL]; mk(v, k, q[k].ver, q[k].len); cbt_put(b, k * 7 + 3, v, q[k].len); }
        b->root_ok = false; cbt_root(b, da); CHECK(!memcmp(da, db, 32), "digest is not a function of the contents");
    }
    const cbt_stats *s = cbt_get_stats(a);
    printf("  %s n=%-6llu val<=%-4u %s budget=%-7zu digests=%d: ok (height %d, %.2f pages per window)\n", rule ? "prolly" : "canon ", (unsigned long long)n, maxv, var ? "var  " : "fixed", budget, dig, cbt_height(a), (double)s->window_pages / (double)(s->windows + !s->windows));
    cbt_close(a); cbt_close(b); free(r); free(q);
}
int main(int argc, char **argv) {
    int ops = argc > 1 ? atoi(argv[1]) : 6000;
    cleanup(); vec(); brute();
    for (int rule = 0; rule < 2; rule++) {
        run((cbt_rule)rule, 60, ops / 3, 1000, true, 1 << 20, true, true);
        run((cbt_rule)rule, 300, ops / 3, 120, false, 1 << 20, true, false);
        run((cbt_rule)rule, 300, ops / 3, 400, true, 40000, true, true);
        run((cbt_rule)rule, 2000, ops / 2, 120, false, 120000, true, true);        /* with eviction */
        run((cbt_rule)rule, 2000, ops / 2, 1000, true, 400000, true, false);
        run((cbt_rule)rule, 5000, 4 * ops, 1000, true, 16 << 20, true, true);      /* in memory */
        run((cbt_rule)rule, 40000, 20 * ops, 8, false, 16 << 20, true, true);
        run((cbt_rule)rule, 40000, 20 * ops, 60, true, 16 << 20, false, true);
    }
    cleanup(); printf("ALL TESTS PASSED\n"); return 0;
}
