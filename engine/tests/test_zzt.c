/*
 * test_zzt.c — Differential correctness + WAL durability + process-kill crash
 *              recovery tests for zzt (verifying Phase 0 Fix G1).
 */
#include "zzt.h"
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

#define DB  "build/t_zzt"
#define ACK "build/t_zzt.ack"
#define POS "build/t_zzt.pos"
#define N   4000u
enum { VS = 64, OPS = 20000, ROUNDS = 4 };

static void cleanup(void) {
    remove(DB ".db");
    remove(DB ".wal");
    remove(ACK);
    remove(POS);
}

#define CHECK(c, ...) do { \
    if (!(c)) { \
        printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); \
        cleanup(); exit(1); \
    } \
} while (0)

static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

typedef struct { bool on; uint32_t ver; } ref_t;

static void mkval(uint8_t *v, uint64_t k, uint32_t ver) {
    uint64_t x = mix(k * 31ull + ver);
    for (int i = 0; i < VS; i++) v[i] = (uint8_t)((x >> (8 * (i & 7))) + i);
}

static void step(zzt *db, ref_t *r, uint32_t i) {
    uint64_t x = mix(i * 3ull + 1);
    /* Heavily skewed so keys sit in hot Zip-Zip tier and receive dirty hot updates! */
    uint64_t k = (x & 3) ? (mix(x) % 80) * 37 % N : mix(x) % N;
    bool del = (mix(x + 1) % 10) < 2;
    uint8_t v[VS];
    if (r) r[k] = (ref_t){!del, i};
    if (!db) return;
    if (del) zzt_del(db, k);
    else { mkval(v, k, i); zzt_put(db, k, v); }
}

typedef struct { const ref_t *r; uint64_t next; bool ok; } scan_ctx;
static bool scan_cb(void *c, uint64_t k, const void *v) {
    scan_ctx *s = (scan_ctx *)c;
    while (s->next < N && !s->r[s->next].on) s->next++;
    if (s->next != k) { s->ok = false; return false; }
    uint8_t exp[VS];
    mkval(exp, k, s->r[k].ver);
    if (memcmp(exp, v, VS) != 0) { s->ok = false; return false; }
    s->next++;
    return true;
}

static bool same(zzt *db, const ref_t *r) {
    scan_ctx s = {r, 0, true};
    zzt_scan(db, 0, N * 2, scan_cb, &s);
    while (s.next < N && !r[s.next].on) s.next++;
    return s.ok && s.next == N;
}

static void test_differential_and_crash(void) {
    ref_t *r = (ref_t *)calloc(N, sizeof *r);
    size_t budget = 512 * 1024;
    zzt *db = zzt_open(DB, VS, budget, 0.5, true, 16, true, 42);
    CHECK(db != NULL, "zzt_open create failed");

    for (uint32_t i = 0; i < 16000; i++) {
        step(db, r, i);
        for (int q = 0; q < 2; q++) {
            uint64_t k = (mix(i + 77ull * (uint64_t)q) % (q ? N : 80)) * (q ? 1 : 37) % N;
            uint8_t got[VS], exp[VS];
            bool f = zzt_get(db, k, got);
            CHECK(f == r[k].on, "get mismatch at op %u key %llu", i, (unsigned long long)k);
            if (f) {
                mkval(exp, k, r[k].ver);
                CHECK(memcmp(got, exp, VS) == 0, "val mismatch at op %u key %llu", i, (unsigned long long)k);
            }
        }
        if (i == 5000) {
            CHECK(same(db, r), "scan before checkpoint");
            zzt_checkpoint(db);
        }
        /* Crash with dirty updates sitting in the hot Zip-Zip tier! */
        if (i == 10000 || i == 15000) {
            CHECK(zzt_get_stats(db)->hot_hits > 50, "expected hot tier hits before crash");
            CHECK(zzt_wal_bytes(db) > 0, "expected WAL writes for hot updates");
            zzt_commit(db);
            zzt_crash(db);
            db = zzt_open(DB, VS, budget, 0.5, true, 16, false, 42);
            CHECK(same(db, r), "recovered state mismatch after crash at op %u", i);
        }
    }
    printf("  differential + dirty-hot crash recovery: PASS (hot_hits=%llu, dram=%zu/%zu)\n",
           (unsigned long long)zzt_get_stats(db)->hot_hits, zzt_dram_bytes(db), budget);
    zzt_close(db);
    free(r);
    cleanup();
}

static int child_proc(int round) {
    size_t budget = 512 * 1024;
    zzt *db = zzt_open(DB, VS, budget, 0.5, true, 1, round == 0, 42);
    FILE *a = fopen(ACK, "ab");
    if (!a) return 2;
    uint32_t i = 0;
    FILE *p = fopen(POS, "rb");
    if (p) { if (fread(&i, 4, 1, p) != 1) i = 0; fclose(p); }
    for (; i < OPS; i++) {
        step(db, NULL, i);
        uint32_t done = i + 1;
        fwrite(&done, 4, 1, a);
        fflush(a);
        /* Read hot keys to drive promotions so subsequent updates hit hot tier */
        zzt_get(db, (mix(i) % 80) * 37 % N, NULL);
        if (i % 500 == 499) zzt_checkpoint(db);
    }
    fclose(a);
    zzt_crash(db);
    return 0;
}

static void spawn_kill(const char *self, int round, int ms) {
#ifdef _WIN32
    char cmd[600];
    snprintf(cmd, sizeof cmd, "\"%s\" child %d", self, round);
    STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    CHECK(CreateProcessA(NULL, cmd, NULL, NULL, FALSE, IDLE_PRIORITY_CLASS, NULL, NULL, &si, &pi), "spawn");
    Sleep((DWORD)ms);
    TerminateProcess(pi.hProcess, 9);
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
#else
    pid_t pid = fork();
    if (!pid) {
        char rs[16]; snprintf(rs, sizeof rs, "%d", round);
        execl(self, self, "child", rs, (char *)0);
        _exit(3);
    }
    usleep((useconds_t)ms * 1000);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
#endif
}

static void test_kills(const char *self) {
    uint32_t base = 0, rng = 98765u, total = 0;
    int in_flight = 0;
    for (int round = 0; round < ROUNDS; round++) {
        FILE *f = fopen(POS, "wb"); fwrite(&base, 4, 1, f); fclose(f);
        remove(ACK);
        rng = rng * 1103515245u + 12345u;
        spawn_kill(self, round, 350 + (int)(rng >> 16) % 600);
        uint32_t acked = base, v = 0;
        f = fopen(ACK, "rb");
        if (f) { while (fread(&v, 4, 1, f) == 1) acked = v; fclose(f); }
        if (round == 0 && acked == 0) { round--; cleanup(); continue; }
        zzt *db = zzt_open(DB, VS, 512 * 1024, 0.5, true, 1, false, 42);
        ref_t *r = (ref_t *)calloc(N, sizeof *r);
        for (uint32_t i = 0; i < acked; i++) step(NULL, r, i);
        bool ok = same(db, r);
        if (!ok) {
            step(NULL, r, acked);
            ok = same(db, r);
            if (ok) { acked++; in_flight++; }
        }
        CHECK(ok, "round %d: recovered state != acknowledged prefix (%u)", round, acked);
        zzt_close(db);
        free(r);
        total = acked;
        base = acked;
        if (base >= OPS) break;
    }
    printf("  process-kill durability: PASS (%d kills, %u ops, %d in-flight)\n",
           ROUNDS, total, in_flight);
    cleanup();
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "child")) return child_proc(atoi(argv[2]));
    cleanup();
    printf("test_zzt:\n");
    test_differential_and_crash();
    test_kills(argv[0]);
    printf("ALL ZZT TESTS PASSED\n");
    return 0;
}
