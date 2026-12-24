/* Kill test for szx: a child process inserts keys 0,1,2,... with every put
 * committed (sync_every = 1), checkpointing every few thousand puts, and
 * appends each acknowledged key to an ack file. The parent kills it at a
 * random moment (TerminateProcess / SIGKILL: no atexit, no flush), then
 * reopens the database and checks prefix consistency:
 *   every acknowledged key is present with the right value, and
 *   no key beyond (last acknowledged + 1) is present.
 * Repeated over several rounds on the same database, so recovery is also
 * tested on top of earlier recoveries. Gets drive tier migration so hot
 * records and splits are in flight when the kill lands.
 *
 *   test_crashx            run the test (parent)
 *   test_crashx child R    internal: child for round R
 */
#include "szx.h"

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

enum { VS = 64, PER_ROUND = 60000, ROUNDS = 6 };
static const char *DB = "build/t_crashx", *ACK = "build/t_crashx.ack";

static void mkval(uint8_t *v, uint64_t k) { for (int i = 0; i < VS; i++) v[i] = (uint8_t)(k * 2654435761u >> (i % 24)); }

static szx_config cfg(void) {
    szx_config c = {0};
    c.vsize = VS; c.band = 6; c.kappa = 8; c.budget = 2u << 20; c.seed = 7;
    c.half_life = 20000; c.sync_every = 1; c.use_wal = true;
    return c;
}

static int child(int round) {
    szx_config c = cfg();
    szx *db = szx_open(DB, &c, round == 0);
    if (!db) return 2;
    szx_set_hot_capacity(db, 500);
    FILE *ack = fopen(ACK, "ab");
    uint64_t start = (uint64_t)round * PER_ROUND;
    uint8_t v[VS];
    uint64_t s = 0x1234 + (uint64_t)round;
    for (uint64_t k = start; k < start + PER_ROUND; k++) {
        mkval(v, k);
        szx_put(db, k, v);                                   /* committed on return */
        fwrite(&k, 8, 1, ack); fflush(ack);
        for (int g = 0; g < 2; g++) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; szx_get(db, (s % 64) * 97 % (k + 1), NULL); }
        if (k % 5000 == 4999) szx_checkpoint(db);
    }
    fclose(ack);
    szx_close(db);
    return 0;
}

/* verification by one ordered scan: keys must be exactly 0,1,2,...,m-1 with
 * correct values (no holes, no strays), and m-1 must be the last acknowledged
 * key or the one after it (committed but not yet acknowledged) */
typedef struct { uint64_t next, bad; } vctx;
static bool vcb(void *c, uint64_t key, const void *val) {
    vctx *x = (vctx *)c;
    uint8_t v[VS];
    mkval(v, key);
    if (key != x->next || memcmp(val, v, VS)) x->bad++;
    x->next = key + 1;
    return true;
}

static uint64_t last_ack(void) {
    FILE *f = fopen(ACK, "rb");
    uint64_t k = UINT64_MAX, x;
    if (!f) return k;
    while (fread(&x, 8, 1, f) == 1) k = x;
    fclose(f);
    return k;
}

static int run_and_kill(const char *self, int round, unsigned ms) {
#ifdef _WIN32
    char cmd[512];
    snprintf(cmd, sizeof cmd, "\"%s\" child %d", self, round);
    STARTUPINFOA si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return -1;
    DWORD w = WaitForSingleObject(pi.hProcess, ms);
    int killed = w == WAIT_TIMEOUT;
    if (killed) { TerminateProcess(pi.hProcess, 9); WaitForSingleObject(pi.hProcess, INFINITE); }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return killed;
#else
    pid_t p = fork();
    if (p == 0) { char r[16]; snprintf(r, sizeof r, "%d", round); execl(self, self, "child", r, (char *)NULL); _exit(3); }
    usleep(ms * 1000);
    int killed = kill(p, SIGKILL) == 0;
    waitpid(p, NULL, 0);
    return killed;
#endif
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "child")) return child(atoi(argv[2]));
    setvbuf(stdout, NULL, _IONBF, 0);
    char p[300];
    snprintf(p, sizeof p, "%s.db", DB); remove(p);
    snprintf(p, sizeof p, "%s.wal", DB); remove(p);
    remove(ACK);
    int failures = 0;
    unsigned delays[ROUNDS] = {1500, 2300, 900, 3100, 1700, 2600};
    for (int r = 0; r < ROUNDS; r++) {
        int killed = run_and_kill(argv[0], r, delays[r]);
        uint64_t la = last_ack();
        szx_config c = cfg();
        szx *db = szx_open(DB, &c, false);
        if (!db) { printf("round %d: reopen failed\n", r); return 1; }
        szx_set_hot_capacity(db, 500);
        uint8_t v[VS];
        uint64_t hi = (uint64_t)(r + 1) * PER_ROUND;
        vctx vc = {0, 0};
        szx_scan(db, 0, UINT64_MAX, vcb, &vc);
        uint64_t have = vc.next;                         /* keys 0..have-1 present */
        uint64_t bad = vc.bad, extra = 0;
        if (la != UINT64_MAX && have < la + 1) bad += la + 1 - have;     /* lost acknowledged keys */
        if (la != UINT64_MAX && have > la + 2) extra = have - (la + 2);  /* keys beyond the prefix */
        bool ok = szx_validate(db);
        printf("round %d: %s after %u ms, last ack %llu, size %zu, missing/wrong %llu, beyond-prefix %llu, invariants %s\n",
               r, killed ? "killed" : "finished", delays[r], (unsigned long long)la, szx_size(db),
               (unsigned long long)bad, (unsigned long long)extra, ok ? "ok" : "BROKEN");
        if (bad || extra || !ok) failures++;
        /* next round starts from the recovered state; keys continue from this round's range */
        szx_close(db);
        /* the next child's keys start at the next round's range: fill the ack gap so the prefix stays contiguous */
        FILE *f = fopen(ACK, "ab");
        szx_config cf = c; cf.sync_every = 100000;       /* the refill is setup, not under test */
        db = szx_open(DB, &cf, false);
        for (uint64_t k = (la == UINT64_MAX ? 0 : la + 1); k < hi; k++) { mkval(v, k); szx_put(db, k, v); fwrite(&k, 8, 1, f); }
        fclose(f);
        szx_close(db);
    }
    if (failures) { printf("%d FAILED ROUND(S)\n", failures); return 1; }
    printf("ALL TESTS PASSED\n");
    return 0;
}
