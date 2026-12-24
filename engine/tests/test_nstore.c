/* Stress test for nstore + wal: contents under heavy eviction, checkpoint +
 * crash + reopen returns exactly the checkpointed state, torn WAL tails. */
#include "nstore.h"
#include "wal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint64_t s = 88172645463325252ull;
static uint64_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }

enum { MAXN = 3000 };
typedef struct { nid_t id; uint32_t bytes; uint8_t fill; bool live; } ref;

static void fill_node(uint8_t *b, uint32_t bytes, uint8_t fill, nid_t id) {
    for (uint32_t i = 0; i < bytes; i++) b[i] = (uint8_t)(fill + i * 7 + id);
}
static bool check_node(const uint8_t *b, uint32_t bytes, uint8_t fill, nid_t id) {
    for (uint32_t i = 0; i < bytes; i++) if (b[i] != (uint8_t)(fill + i * 7 + id)) return false;
    return true;
}

static void verify(nstore *st, ref *r, int n, const char *when) {
    int bad = 0;
    for (int i = 0; i < n; i++) {
        if (!r[i].live) continue;
        uint8_t *b = (uint8_t *)ns_fix(st, r[i].id);
        if (ns_bytes(st, r[i].id) != r[i].bytes || !check_node(b, r[i].bytes, r[i].fill, r[i].id)) bad++;
        ns_unfix_all(st);
    }
    CHECK(bad == 0, "%d nodes wrong %s", bad, when);
    CHECK(ns_validate(st), "nstore invariants %s", when);
}

static void test_store(void) {
    const char *path = "build/test_nstore.db";
    static ref r[MAXN], ck[MAXN];
    memset(r, 0, sizeof r);
    nstore *st = ns_open(path, 64 * 1024, true, NULL, NULL, NULL);   /* 64 KB cache */
    CHECK(st != NULL, "open");
    int n = 0;
    for (int op = 0; op < 60000; op++) {
        int k = (int)(rnd() % 10);
        if (k < 3 && n < MAXN) {                       /* allocate */
            void *b;
            uint32_t bytes = 16 + (uint32_t)(rnd() % 12000);
            nid_t id = ns_alloc(st, bytes, &b);
            r[n] = (ref){id, bytes, (uint8_t)rnd(), true};
            fill_node((uint8_t *)b, bytes, r[n].fill, id);
            n++;
        } else if (k < 6 && n) {                       /* rewrite */
            int i = (int)(rnd() % n);
            if (!r[i].live) goto next;
            uint8_t *b = (uint8_t *)ns_fix(st, r[i].id);
            CHECK(check_node(b, r[i].bytes, r[i].fill, r[i].id), "content before rewrite, op %d", op);
            r[i].fill = (uint8_t)rnd();
            fill_node(b, r[i].bytes, r[i].fill, r[i].id);
            ns_dirty(st, r[i].id);
        } else if (k < 8 && n) {                       /* resize */
            int i = (int)(rnd() % n);
            if (!r[i].live) goto next;
            r[i].bytes = 16 + (uint32_t)(rnd() % 20000);
            uint8_t *b = (uint8_t *)ns_resize(st, r[i].id, r[i].bytes);
            fill_node(b, r[i].bytes, r[i].fill, r[i].id);
        } else if (k < 9 && n) {                       /* free */
            int i = (int)(rnd() % n);
            if (!r[i].live) goto next;
            ns_free(st, r[i].id);
            r[i].live = false;
        } else if (n) {                                /* hot pin toggle */
            int i = (int)(rnd() % n);
            if (r[i].live) ns_set_resident(st, r[i].id, rnd() % 4 == 0);
        }
    next:
        ns_unfix_all(st);
        if (op % 7000 == 6999) {
            ns_checkpoint(st, &n, sizeof n, (uint64_t)op);
            memcpy(ck, r, sizeof r);
        }
        if (failures) break;
    }
    verify(st, r, n, "before crash");
    const ns_stats *x = ns_get_stats(st);
    printf("  %llu reads, %llu writes, %llu evictions, file %llu blocks\n",
           (unsigned long long)x->reads, (unsigned long long)x->writes,
           (unsigned long long)x->evictions, (unsigned long long)ns_file_blocks(st));
    ns_close(st);                                      /* crash: no checkpoint */

    void *meta; size_t ml; uint64_t lsn;
    st = ns_open(path, 64 * 1024, false, &meta, &ml, &lsn);
    CHECK(st && meta && ml == sizeof(int), "reopen meta");
    int cn = meta ? *(int *)meta : 0;
    free(meta);
    printf("  recovered checkpoint at op %llu with %d nodes\n", (unsigned long long)lsn, cn);
    verify(st, ck, cn, "after recovery");
    /* keep working after recovery, then checkpoint and reopen once more */
    for (int i = 0; i < cn; i++) if (ck[i].live && rnd() % 2) {
        uint8_t *b = (uint8_t *)ns_fix(st, ck[i].id);
        ck[i].fill = (uint8_t)rnd();
        fill_node(b, ck[i].bytes, ck[i].fill, ck[i].id);
        ns_dirty(st, ck[i].id);
        ns_unfix_all(st);
    }
    ns_checkpoint(st, &cn, sizeof cn, 1);
    ns_close(st);
    st = ns_open(path, 64 * 1024, false, &meta, &ml, &lsn);
    free(meta);
    verify(st, ck, cn, "after second recovery");
    ns_close(st);
}

static int napplied; static uint64_t keysum;
static void apply(void *ctx, int op, uint64_t key, const void *p, uint32_t len) {
    (void)ctx; (void)p; (void)len; napplied++; keysum += key * (uint64_t)op;
}

static void test_wal(void) {
    const char *path = "build/test_wal.log";
    wal *w = wal_open(path, true);
    uint8_t pay[100]; memset(pay, 7, sizeof pay);
    uint64_t sum = 0;
    for (uint64_t k = 1; k <= 1000; k++) { wal_append(w, WAL_PUT, k, pay, sizeof pay); sum += k; }
    wal_commit(w);
    wal_close(w);
    /* tear the tail: chop 37 bytes off the end */
    FILE *f = fopen(path, "r+b"); fseek(f, 0, SEEK_END); long len = ftell(f); fclose(f);
    f = fopen(path, "r+b");
    char *all = (char *)malloc((size_t)len); if (fread(all, 1, (size_t)len, f) != (size_t)len) abort(); fclose(f);
    f = fopen(path, "wb"); fwrite(all, 1, (size_t)len - 37, f); fclose(f); free(all);
    w = wal_open(path, false);
    size_t a = wal_replay(w, 0, apply, NULL);
    CHECK(a == 999 && keysum == sum - 1000, "torn-tail replay: applied %zu", a);
    napplied = 0; keysum = 0;
    wal_append(w, WAL_DEL, 5, NULL, 0); wal_commit(w); wal_close(w);
    w = wal_open(path, false);
    a = wal_replay(w, 500, apply, NULL);
    CHECK(a == 500 && wal_lsn(w) == 1000, "replay after 500: applied %zu lsn %llu", a, (unsigned long long)wal_lsn(w));
    wal_close(w);
}

int main(void) {
    printf("nstore: eviction, checkpoint, crash, recovery\n"); test_store();
    printf("wal: torn tail and partial replay\n");             test_wal();
    if (failures) { printf("%d FAILURE(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
