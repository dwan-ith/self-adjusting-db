/* wal.c — logical redo log. See wal.h. */
#include "wal.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  include <io.h>
#  define fsync_file(f) _commit(_fileno(f))
#else
#  include <unistd.h>
#  define fsync_file(f) fsync(fileno(f))
#endif

struct wal {
    FILE *f;
    char *path;
    uint8_t *buf; size_t n, cap;
    uint64_t lsn, commits, bytes, appends, sync_ns;
};

static uint32_t tab[256];
static uint32_t crc(const void *p, size_t n) {
    if (!tab[1]) for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        tab[i] = c;
    }
    const uint8_t *b = (const uint8_t *)p;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = tab[(c ^ *b++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

wal *wal_open(const char *path, bool create) {
    wal *w = (wal *)calloc(1, sizeof *w);
    if (!w) abort();
    w->path = (char *)malloc(strlen(path) + 1);
    strcpy(w->path, path);
    w->f = fopen(path, create ? "w+b" : "r+b");
    if (!w->f && !create) w->f = fopen(path, "w+b");
    if (!w->f) { free(w->path); free(w); return NULL; }
    return w;
}

void wal_close(wal *w) {
    if (!w) return;
    fclose(w->f);
    free(w->buf); free(w->path); free(w);
}

uint64_t wal_append(wal *w, int op, uint64_t key, const void *payload, uint32_t len) {
    size_t need = 8 + 8 + 1 + 8 + len;
    if (w->n + need > w->cap) {
        w->cap = (w->n + need) * 2;
        w->buf = (uint8_t *)realloc(w->buf, w->cap);
        if (!w->buf) abort();
    }
    uint8_t *r = w->buf + w->n;
    uint32_t body = (uint32_t)(8 + 1 + 8 + len);
    uint64_t lsn = ++w->lsn;
    memcpy(r + 8, &lsn, 8);
    r[16] = (uint8_t)op;
    memcpy(r + 17, &key, 8);
    if (len) memcpy(r + 25, payload, len);
    uint32_t c = crc(r + 8, body);
    memcpy(r, &body, 4);
    memcpy(r + 4, &c, 4);
    w->n += need;
    w->appends++;
    return lsn;
}

static bool wal_count_only(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("NS_COUNT_ONLY"); v = e && *e == '1'; }
    return v == 1;
}

void wal_commit(wal *w) {
    if (!w->n) return;
    double t0 = plat_now_ns();
    if (fwrite(w->buf, 1, w->n, w->f) != w->n) abort();
    fflush(w->f);
    if (!wal_count_only()) fsync_file(w->f);
    double dt = plat_now_ns() - t0;
    if (dt > 0) w->sync_ns += (uint64_t)dt;
    w->bytes += w->n;
    w->n = 0;
    w->commits++;
}

size_t wal_replay(wal *w, uint64_t after_lsn, wal_apply_fn fn, void *ctx) {
    fseek(w->f, 0, SEEK_SET);
    size_t applied = 0, cap = 0;
    uint8_t *rec = NULL;
    uint64_t last = after_lsn;
    long good_end = 0;
    for (;;) {
        uint32_t hdr[2];
        if (fread(hdr, 4, 2, w->f) != 2) break;
        if (hdr[0] < 17 || hdr[0] > (1u << 24)) break;
        if (hdr[0] > cap) { cap = hdr[0]; rec = (uint8_t *)realloc(rec, cap); if (!rec) abort(); }
        if (fread(rec, 1, hdr[0], w->f) != hdr[0]) break;
        if (crc(rec, hdr[0]) != hdr[1]) break;          /* torn tail */
        good_end = ftell(w->f);
        uint64_t lsn; memcpy(&lsn, rec, 8);
        if (lsn > last) last = lsn;
        if (lsn <= after_lsn) continue;
        uint64_t key; memcpy(&key, rec + 9, 8);
        fn(ctx, rec[8], key, rec + 17, hdr[0] - 17);
        applied++;
    }
    free(rec);
    w->lsn = last;
    /* drop a torn tail so new appends follow the last good record */
    fflush(w->f);
#ifdef _WIN32
    _chsize_s(_fileno(w->f), good_end);
#else
    if (ftruncate(fileno(w->f), good_end) != 0) abort();
#endif
    fseek(w->f, 0, SEEK_END);
    return applied;
}

void wal_truncate(wal *w) {
    wal_commit(w);
    fflush(w->f);
#ifdef _WIN32
    _chsize_s(_fileno(w->f), 0);
#else
    if (ftruncate(fileno(w->f), 0) != 0) abort();
#endif
    fseek(w->f, 0, SEEK_SET);
    if (!wal_count_only()) fsync_file(w->f);
}

uint64_t wal_lsn(const wal *w) { return w->lsn; }
uint64_t wal_commits(const wal *w) { return w->commits; }
uint64_t wal_bytes(const wal *w) { return w->bytes; }
uint64_t wal_appends(const wal *w) { return w->appends; }
uint64_t wal_sync_ns(const wal *w) { return w->sync_ns; }
void     wal_reset_stats(wal *w) { w->commits = 0; w->bytes = 0; w->appends = 0; w->sync_ns = 0; }
