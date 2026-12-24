/* test_cdb.c — the storage engine with log, cache and recovery.
 *   test_cdb            differential test (three trees), then the kill test
 *   test_cdb child T R  internal
 * Kill test: a child applies a fixed stream of puts and deletes, each forced
 * to the log, and acknowledges each. The parent kills it at a random moment,
 * recovers, and requires that the contents equal the stream's state after
 * exactly the acknowledged operations (or one more), and, for the canonical
 * tree, that the recovered tree is identical to one built from those records
 * in sorted order. Deletes its own files. */
#include "cdb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <signal.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif
#define DB "build/t_cdb"
#define DB2 "build/t_cdb2"
#define ACK "build/t_cdb.ack"
#define N 6000u
enum { MAXV = 200, OPS = 40000, ROUNDS = 6 };
static void cleanup(void) { remove(DB ".db"); remove(DB ".wal"); remove(DB2 ".db"); remove(DB2 ".wal"); remove(ACK); }
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); cleanup(); exit(1); } } while (0)
static uint64_t mix(uint64_t z) { z += 0x9E3779B97F4A7C15ull; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return z ^ (z >> 31); }
typedef struct { uint16_t len; bool on; uint32_t ver; } ref;
static void mk(uint8_t *v, uint64_t k, uint32_t ver, uint32_t len) { uint64_t x = mix(k * 31 + ver); for (uint32_t i = 0; i < len; i++) v[i] = (uint8_t)((x >> (8 * (i & 7))) + i); }
static cdb_config conf(int tree, bool cache) {
    cdb_config c = {0}; c.tree = (cdb_tree)tree; c.seed = 7; c.max_val = MAXV; c.budget = 600000; c.cache_share = cache ? 0.6 : 0; c.kappa = 4; c.sync_every = 1; c.digests = true; return c;
}
/* operation i of the stream: skewed keys, 30% deletes */
static void step(cdb *d, ref *r, uint32_t i, int tree) {
    uint64_t x = mix(i * 3ull + 1), k = (x & 1) ? mix(x) % 100 * 37 % N : mix(x) % N;
    bool del = mix(x + 1) % 10 < 3; uint32_t len = tree == CDB_BTREE ? MAXV : 1 + (uint32_t)(mix(x + 2) % MAXV);
    uint8_t v[MAXV];
    if (r) r[k] = (ref){(uint16_t)len, !del, i};
    if (!d) return;
    if (del) cdb_del(d, k); else { mk(v, k, i, len); cdb_put(d, k, v, len); }
}
typedef struct { const ref *r; uint64_t next; bool ok; } sc;
static bool cb(void *c, uint64_t k, const void *v, uint32_t l) {
    sc *s = (sc *)c; while (s->next < N && !s->r[s->next].on) s->next++;
    uint8_t e[MAXV]; if (s->next != k || l != s->r[k].len) return s->ok = false;
    mk(e, k, s->r[k].ver, l); if (memcmp(e, v, l)) return s->ok = false;
    s->next++; return true;
}
static bool same(cdb *d, const ref *r) { sc s = {r, 0, true}; cdb_scan(d, 0, N * 2, cb, &s); while (s.next < N && !r[s.next].on) s.next++; return s.ok && s.next == N; }

static void differential(int tree, bool cache) {
    ref *r = (ref *)calloc(N, sizeof *r); cdb_config c = conf(tree, cache); c.sync_every = 1000000;
    cdb *d = cdb_open(DB, &c, true);
    for (uint32_t i = 0; i < 30000; i++) {
        step(d, r, i, tree);
        for (int q = 0; q < 2; q++) { uint64_t k = mix(i + 77ull * (uint64_t)q) % (q ? N : 60) * (q ? 1 : 37) % N; uint8_t g[MAXV], e[MAXV]; uint32_t l = 0; bool f = cdb_get(d, k, g, &l); CHECK(f == r[k].on, "tree %d get", tree); if (f) { mk(e, k, r[k].ver, r[k].len); CHECK(l == r[k].len && !memcmp(e, g, l), "tree %d value of %llu", tree, (unsigned long long)k); } }
        if (i % 7000 == 6999) { CHECK(same(d, r), "scan"); cdb_checkpoint(d); }
        if (i % 9000 == 8999) { cdb_commit(d); cdb_crash(d); d = cdb_open(DB, &c, false); CHECK(same(d, r), "tree %d after crash", tree); }
    }
    CHECK(!cache || cdb_get_stats(d)->hits > 1000, "cache unused");
    printf("  tree %d cache %d: ok (%zu cached, %llu hits, %llu write-backs, dram %zu of %zu)\n", tree, cache, cdb_cached(d), (unsigned long long)cdb_get_stats(d)->hits, (unsigned long long)cdb_get_stats(d)->writebacks, cdb_dram_bytes(d), c.budget);
    cdb_crash(d); free(r); cleanup();
}
static int child(int tree, int round) {
    cdb_config c = conf(tree, true); cdb *d = cdb_open(DB, &c, round == 0); FILE *a = fopen(ACK, "ab"); if (!a) return 2;
    fseek(a, 0, SEEK_END);
    FILE *s = fopen(DB2 ".wal", "rb"); uint32_t i = 0; if (s) { if (fread(&i, 4, 1, s) != 1) i = 0; fclose(s); }   /* where the parent says to resume */
    for (; i < OPS; i++) {
        step(d, NULL, i, tree); uint32_t done = i + 1; fwrite(&done, 4, 1, a); fflush(a);
        cdb_get(d, mix(i) % 100 * 37 % N, NULL, NULL);
        if (i % 700 == 699) cdb_checkpoint(d);
    }
    fclose(a); cdb_crash(d); return 0;
}
static void spawn_kill(const char *self, int tree, int round, int ms) {
#ifdef _WIN32
    char cmd[600]; snprintf(cmd, sizeof cmd, "\"%s\" child %d %d", self, tree, round);
    STARTUPINFOA si; PROCESS_INFORMATION pi; memset(&si, 0, sizeof si); si.cb = sizeof si;
    CHECK(CreateProcessA(NULL, cmd, NULL, NULL, FALSE, IDLE_PRIORITY_CLASS, NULL, NULL, &si, &pi), "spawn");
    Sleep((DWORD)ms); TerminateProcess(pi.hProcess, 9); WaitForSingleObject(pi.hProcess, INFINITE); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
#else
    pid_t p = fork(); if (!p) { char a[8], b[8]; snprintf(a, 8, "%d", tree); snprintf(b, 8, "%d", round); execl(self, self, "child", a, b, (char *)0); _exit(3); }
    usleep((useconds_t)ms * 1000); kill(p, SIGKILL); waitpid(p, NULL, 0);
#endif
}
static void kills(const char *self, int tree) {
    uint32_t base = 0, rng = 12345; int in_ck = 0; uint32_t total = 0;
    for (int round = 0; round < ROUNDS; round++) {
        FILE *f = fopen(DB2 ".wal", "wb"); fwrite(&base, 4, 1, f); fclose(f); remove(ACK);
        rng = rng * 1103515245u + 12345u;
        spawn_kill(self, tree, round, 700 + (int)(rng >> 16) % 1500);
        uint32_t acked = base, v; f = fopen(ACK, "rb"); if (f) { while (fread(&v, 4, 1, f) == 1) acked = v; fclose(f); }
        if (round == 0 && acked == 0) { round--; cleanup(); continue; }
        cdb_config c = conf(tree, true); cdb *d = cdb_open(DB, &c, false);
        ref *r = (ref *)calloc(N, sizeof *r); for (uint32_t i = 0; i < acked; i++) step(NULL, r, i, tree);
        bool ok = same(d, r);
        if (!ok) { step(NULL, r, acked, tree); ok = same(d, r); if (ok) { acked++; in_ck++; } }
        CHECK(ok, "tree %d round %d: contents are not the acknowledged prefix (%u)", tree, round, acked);
        if (tree != CDB_BTREE) {
            CHECK(cbt_validate(cdb_cbt(d)), "layout after recovery"); uint8_t a[32], b[32]; cdb_root(d, a);
            remove(DB2 ".wal"); c.cache_share = 0; c.sync_every = 1000000; cdb *e = cdb_open(DB2, &c, true); uint8_t val[MAXV];
            for (uint64_t k = 0; k < N; k++) if (r[k].on) { mk(val, k, r[k].ver, r[k].len); cdb_put(e, k, val, r[k].len); }
            cdb_root(e, b); CHECK(!memcmp(a, b, 32) && cbt_shape(cdb_cbt(d)) == cbt_shape(cdb_cbt(e)), "recovered tree differs from a fresh one"); cdb_crash(e);
        }
        cdb_close(d); free(r); total = acked; base = acked;
        if (base >= OPS) break;
    }
    printf("  tree %d: %d kills, %u operations, every acknowledged one kept (%d in-flight kept)\n", tree, ROUNDS, total, in_ck);
    cleanup();
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "child")) return child(atoi(argv[2]), atoi(argv[3]));
    cleanup();
    for (int t = 0; t < 3; t++) for (int c = 0; c < 2; c++) differential(t, c);
    for (int t = 0; t < 3; t++) kills(argv[0], t);
    printf("ALL TESTS PASSED\n"); return 0;
}
