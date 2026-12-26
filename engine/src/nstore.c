/* nstore.c — node store on a real file. See nstore.h. */
#include "nstore.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <malloc.h>
typedef HANDLE fh_t;
#else
   /* POSIX declarations (pread, O_DIRECT, posix_memalign) come from -D_GNU_SOURCE: see build_linux.sh */
#  include <fcntl.h>
#  include <unistd.h>
typedef int fh_t;
#endif

/* ---------------- platform: positional, unbuffered I/O ---------------- */

static void die(const char *what) { fprintf(stderr, "nstore: %s failed\n", what); abort(); }

/* Benchmarks only: NS_COUNT_ONLY=1 goes through the OS cache and skips
 * flushes. Request counts and bytes are unchanged; timings are meaningless
 * and nothing is durable. */
static bool count_only(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("NS_COUNT_ONLY"); v = e && *e == '1'; }
    return v == 1;
}
static fh_t f_open(const char *path, bool create) {
#ifdef _WIN32
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           create ? CREATE_ALWAYS : OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | (count_only() ? 0 : FILE_FLAG_NO_BUFFERING), NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    return h;
#else
    int fl = O_RDWR | (create ? O_CREAT | O_TRUNC : 0);
#  ifdef O_DIRECT
    if (!count_only()) fl |= O_DIRECT;
#  endif
    int fd = open(path, fl, 0644);
    return fd;
#endif
}
static bool f_ok(fh_t f) {
#ifdef _WIN32
    return f != NULL;
#else
    return f >= 0;
#endif
}
static void f_pread(fh_t f, void *buf, size_t len, uint64_t off) {
#ifdef _WIN32
    OVERLAPPED ov; memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)off; ov.OffsetHigh = (DWORD)(off >> 32);
    DWORD got = 0;
    if (!ReadFile(f, buf, (DWORD)len, &got, &ov) || got != len) {
        /* reading past EOF of a never-written extent: treat as zeros */
        if (got < len) memset((char *)buf + got, 0, len - got);
    }
#else
    ssize_t r = pread(f, buf, len, (off_t)off);
    if (r < (ssize_t)len) memset((char *)buf + (r > 0 ? r : 0), 0, len - (size_t)(r > 0 ? r : 0));
#endif
}
static void f_pwrite(fh_t f, const void *buf, size_t len, uint64_t off) {
#ifdef _WIN32
    OVERLAPPED ov; memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)off; ov.OffsetHigh = (DWORD)(off >> 32);
    DWORD put = 0;
    if (!WriteFile(f, buf, (DWORD)len, &put, &ov) || put != len) die("write");
#else
    if (pwrite(f, buf, len, (off_t)off) != (ssize_t)len) die("write");
#endif
}
static void f_sync(fh_t f) {
    if (count_only()) return;
#ifdef _WIN32
    if (!FlushFileBuffers(f)) die("flush");
#else
    if (fsync(f) != 0) die("fsync");
#endif
}
static void f_close(fh_t f) {
#ifdef _WIN32
    CloseHandle(f);
#else
    close(f);
#endif
}
static void *a_alloc(size_t n) {
#ifdef _WIN32
    void *p = _aligned_malloc(n, NS_BLOCK);
#else
    void *p = NULL;
    if (posix_memalign(&p, NS_BLOCK, n) != 0) p = NULL;
#endif
    if (!p) die("aligned alloc");
    return p;
}
static void a_free(void *p) {
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
}

/* ---------------- crc32 ---------------- */

static uint32_t crc_tab[256];
static void crc_init(void) {
    if (crc_tab[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_tab[i] = c;
    }
}
static uint32_t crc32(const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = crc_tab[(c ^ *b++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ---------------- state ---------------- */

enum { F_LIVE = 1, F_DIRTY = 2, F_HOT = 4, F_DIGEST = 8, F_FREED = 16 };
/* GCLOCK (Nicola et al. 1992): a 3-bit reference count in flags bits 5..7.
 * A hit refills it to the caller's weight; the hand decrements it. */
#define REF_SHIFT 5
#define REF_MASK (7u << REF_SHIFT)
static inline unsigned ref_get(const ns_entry *x) { return (x->flags & REF_MASK) >> REF_SHIFT; }
static inline void ref_set(ns_entry *x, unsigned r) { x->flags = (x->flags & ~REF_MASK) | ((r > 7 ? 7 : r) << REF_SHIFT); }
#define NODE_MAGIC 0x5A5A4E44u        /* "ZZND" */
#define SUPER_MAGIC 0x5A5A5342u       /* "ZZSB" */
#define MAP_MAGIC 0x5A5A4D50u         /* "ZZMP" */
#define NCLASS 64                     /* exact free lists for 1..63 blocks */

typedef struct { uint32_t magic, id, bytes, crc; } node_hdr;
typedef struct {
    uint32_t magic, crc;
    uint64_t seq, map_blk, ck_lsn;
    uint32_t map_nblk, map_bytes;
} superblock;
typedef struct { uint64_t blk; uint32_t nblk, bytes; } map_rec;

typedef struct { uint64_t *v; size_t n, cap; } u64vec;
static void vpush(u64vec *a, uint64_t x) {
    if (a->n == a->cap) { a->cap = a->cap ? 2 * a->cap : 64; a->v = (uint64_t *)realloc(a->v, a->cap * sizeof *a->v); if (!a->v) die("realloc"); }
    a->v[a->n++] = x;
}

struct nstore {
    fh_t f;
    ns_entry *e; uint16_t *pinc; size_t ne, cap_e;          /* ids 1..ne-1                   */
    u64vec free_ids;
    uint32_t *ring; size_t nring, cap_ring, hand;
    uint32_t *dring; size_t ndring, cap_dring, dhand; /* separate ring when d_split_on */
    nid_t *oppins; size_t noppins, cap_oppins;
    size_t budget, resident, pinned;
    size_t d_budget, d_resident, d_total;
    bool   d_split_on, d_pin_all;
    /* allocator */
    u64vec freel[NCLASS];                    /* free extents by size          */
    u64vec bigfree;                          /* (blk << 16) | nblk, nblk>=NCLASS */
    uint64_t end;                            /* first never-used block        */
    /* checkpoint */
    uint64_t seq, map_blk; uint32_t map_nblk;
    uint8_t *stage; size_t stage_cap;
    ns_write_hook hook; void *hook_ctx;
    ns_evict_hook evict_hook; void *evict_hook_ctx;
    /* online/override physical device I/O model */
    bool dev_override;
    double dev_alpha_r, dev_beta_r, dev_alpha_w, dev_beta_w;
    ns_stats st;
};

static void *stage(nstore *s, size_t bytes) {
    if (bytes > s->stage_cap) {
        if (s->stage) a_free(s->stage);
        s->stage_cap = (bytes + NS_BLOCK - 1) / NS_BLOCK * NS_BLOCK;
        s->stage = (uint8_t *)a_alloc(s->stage_cap);
    }
    return s->stage;
}

/* ---------------- extent allocator ---------------- */

static uint64_t ext_alloc(nstore *s, uint32_t nblk) {
    if (nblk < NCLASS) {
        if (s->freel[nblk].n) return s->freel[nblk].v[--s->freel[nblk].n];
        for (uint32_t m = nblk + 1; m < NCLASS; m++)
            if (s->freel[m].n) {
                uint64_t b = s->freel[m].v[--s->freel[m].n];
                vpush(&s->freel[m - nblk], b + nblk);
                return b;
            }
    }
    for (size_t i = 0; i < s->bigfree.n; i++) {
        uint64_t b = s->bigfree.v[i] >> 16; uint32_t m = (uint32_t)(s->bigfree.v[i] & 0xFFFF);
        if (m < nblk) continue;
        s->bigfree.v[i] = s->bigfree.v[--s->bigfree.n];
        if (m > nblk) {
            uint32_t r = m - nblk;
            if (r < NCLASS) vpush(&s->freel[r], b + nblk);
            else vpush(&s->bigfree, ((b + nblk) << 16) | r);
        }
        return b;
    }
    uint64_t b = s->end;
    s->end += nblk;
    return b;
}
static void ext_free(nstore *s, uint64_t blk, uint32_t nblk) {
    if (!blk || !nblk) return;
    if (blk + nblk == s->end) { s->end = blk; return; }  /* shrink the tail */
    if (nblk < NCLASS) vpush(&s->freel[nblk], blk);
    else vpush(&s->bigfree, (blk << 16) | nblk);
}

/* ---------------- residency ---------------- */

static void ring_add(nstore *s, nid_t id) {
    if (s->d_split_on && (s->e[id].flags & F_DIGEST)) {
        if (s->ndring == s->cap_dring) {
            s->cap_dring = s->cap_dring ? 2 * s->cap_dring : 256;
            s->dring = (uint32_t *)realloc(s->dring, s->cap_dring * sizeof *s->dring);
            if (!s->dring) die("realloc");
        }
        s->e[id].ring = (uint32_t)s->ndring;
        s->dring[s->ndring++] = id;
        return;
    }
    if (s->nring == s->cap_ring) {
        s->cap_ring = s->cap_ring ? 2 * s->cap_ring : 1024;
        s->ring = (uint32_t *)realloc(s->ring, s->cap_ring * sizeof *s->ring);
        if (!s->ring) die("realloc");
    }
    s->e[id].ring = (uint32_t)s->nring;
    s->ring[s->nring++] = id;
}
static void ring_del(nstore *s, nid_t id) {
    uint32_t i = s->e[id].ring;
    if (i == NS_RING_NONE) return;
    if (s->d_split_on && (s->e[id].flags & F_DIGEST)) {
        nid_t last = s->dring[--s->ndring];
        s->dring[i] = last;
        s->e[last].ring = i;
        s->e[id].ring = NS_RING_NONE;
        if (s->dhand >= s->ndring) s->dhand = 0;
        return;
    }
    nid_t last = s->ring[--s->nring];
    s->ring[i] = last;
    s->e[last].ring = i;
    s->e[id].ring = NS_RING_NONE;
    if (s->hand >= s->nring) s->hand = 0;
}

static uint32_t nblk_for(uint32_t bytes) {
    return (uint32_t)((sizeof(node_hdr) + bytes + NS_BLOCK - 1) / NS_BLOCK);
}

static void init_dev_model(nstore *s) {
    /* Realistic local NVMe defaults until calibrated or overridden */
    s->dev_alpha_r = 30.0;   s->dev_beta_r = 2000.0; /* 30 us, 2 GB/s */
    s->dev_alpha_w = 40.0;   s->dev_beta_w = 1500.0; /* 40 us, 1.5 GB/s */
    s->st.ewma_read_lat_us = s->dev_alpha_r;
    s->st.ewma_read_bw_b_per_us = s->dev_beta_r;
    s->st.ewma_write_lat_us = s->dev_alpha_w;
    s->st.ewma_write_bw_b_per_us = s->dev_beta_w;
}

static void record_io_sample(nstore *s, bool is_write, size_t len, double dt_ns) {
    if (is_write) s->st.write_ns_total += (uint64_t)(dt_ns > 0 ? dt_ns : 0);
    else          s->st.read_ns_total  += (uint64_t)(dt_ns > 0 ? dt_ns : 0);
    if (s->dev_override || count_only() || dt_ns <= 100.0) return;
    double us = dt_ns * 1e-3;
    /* Trimmed EWMA: clamp extreme OS/GC outlier spikes above 20x current latency */
    double *lat = is_write ? &s->st.ewma_write_lat_us : &s->st.ewma_read_lat_us;
    double *bw  = is_write ? &s->st.ewma_write_bw_b_per_us : &s->st.ewma_read_bw_b_per_us;
    if (us > (*lat) * 20.0 && (*lat) > 5.0) us = (*lat) * 20.0;
    double xfer = (double)len / (*bw > 1.0 ? *bw : 1000.0);
    double est_alpha = us > xfer ? (us - xfer) : us * 0.85;
    *lat = 0.98 * (*lat) + 0.02 * est_alpha;
    if (len >= 2u * NS_BLOCK && us > *lat + 0.5) {
        double inst_bw = (double)len / (us - *lat);
        if (inst_bw > 50.0 && inst_bw < 20000.0) *bw = 0.98 * (*bw) + 0.02 * inst_bw;
    }
    if (is_write) { s->dev_alpha_w = *lat; s->dev_beta_w = *bw; }
    else          { s->dev_alpha_r = *lat; s->dev_beta_r = *bw; }
}

static void write_node(nstore *s, nid_t id) {
    ns_entry *x = &s->e[id];
    uint32_t nb = nblk_for(x->bytes);
    if (s->hook) s->hook(s->hook_ctx, id, x->buf, x->bytes);
    if (!(x->cur_blk && x->cur_blk != x->ck_blk && x->cur_nblk == nb)) {
        if (x->cur_blk && x->cur_blk != x->ck_blk) ext_free(s, x->cur_blk, x->cur_nblk);
        x->cur_blk = ext_alloc(s, nb);
        x->cur_nblk = nb;
    }
    size_t len = (size_t)nb * NS_BLOCK;
    uint8_t *b = (uint8_t *)stage(s, len);
    node_hdr h = {NODE_MAGIC, id, x->bytes, crc32(x->buf, x->bytes)};
    memcpy(b, &h, sizeof h);
    memcpy(b + sizeof h, x->buf, x->bytes);
    memset(b + sizeof h + x->bytes, 0, len - sizeof h - x->bytes);
    double t0 = plat_now_ns();
    f_pwrite(s->f, b, len, x->cur_blk * NS_BLOCK);
    record_io_sample(s, true, len, plat_now_ns() - t0);
    s->st.writes++;
    s->st.write_bytes += len;
    if (x->flags & F_DIGEST) { s->st.digest_writes++; s->st.digest_write_bytes += len; }
    x->flags &= (uint8_t)~F_DIRTY;
}

static void read_node(nstore *s, nid_t id) {
    ns_entry *x = &s->e[id];
    if (!x->cur_blk) die("read of node without extent");
    size_t len = (size_t)x->cur_nblk * NS_BLOCK;
    uint8_t *b = (uint8_t *)stage(s, len);
    double t0 = plat_now_ns();
    f_pread(s->f, b, len, x->cur_blk * NS_BLOCK);
    record_io_sample(s, false, len, plat_now_ns() - t0);
    node_hdr h; memcpy(&h, b, sizeof h);
    if (h.magic != NODE_MAGIC || h.id != id || h.bytes != x->bytes ||
        crc32(b + sizeof h, h.bytes) != h.crc) {
        fprintf(stderr, "nstore: corrupt node %u at block %llu\n", id, (unsigned long long)x->cur_blk);
        abort();
    }
    x->buf = malloc(x->bytes ? x->bytes : 1);
    if (!x->buf) die("malloc");
    memcpy(x->buf, b + sizeof h, x->bytes);
    s->resident += x->bytes;
    if (x->flags & F_DIGEST) s->d_resident += x->bytes;
    s->st.reads++;
    s->st.read_bytes += len;
    if (x->flags & F_DIGEST) { s->st.digest_reads++; s->st.digest_read_bytes += len; }
}

static void evict_one(nstore *s, nid_t id) {
    ns_entry *x = &s->e[id];
    if (x->flags & F_DIRTY) { write_node(s, id); s->st.dirty_evictions++; }
    if (s->evict_hook && x->buf && !(x->flags & F_DIGEST)) {
        s->evict_hook(s->evict_hook_ctx, id, x->buf, x->bytes);
        s->st.evict_hook_calls++;
    }
    free(x->buf);
    x->buf = NULL;
    s->resident -= x->bytes;
    if (x->flags & F_DIGEST) s->d_resident -= x->bytes;
    ring_del(s, id);
    s->st.evictions++;
}

/* CLOCK over the unpinned resident ring(s) until resident <= budget */
static void make_room(nstore *s) {
    if (s->d_split_on) {
        size_t dguard = 9 * s->ndring + 2;
        while (s->d_resident > s->d_budget && s->ndring && dguard--) {
            if (s->dhand >= s->ndring) s->dhand = 0;
            nid_t id = s->dring[s->dhand];
            ns_entry *x = &s->e[id];
            if (s->pinc[id]) { s->dhand++; continue; }
            unsigned r = ref_get(x);
            if (r) { ref_set(x, r - 1); s->dhand++; continue; }
            evict_one(s, id);
        }
        size_t data_budget = s->budget > s->d_budget ? (s->budget - s->d_budget) : 0;
        size_t guard = 9 * s->nring + 2;
        while ((s->resident - s->d_resident) > data_budget && s->nring && guard--) {
            if (s->hand >= s->nring) s->hand = 0;
            nid_t id = s->ring[s->hand];
            ns_entry *x = &s->e[id];
            if (s->pinc[id]) { s->hand++; continue; }
            unsigned r = ref_get(x);
            if (r) { ref_set(x, r - 1); s->hand++; continue; }
            evict_one(s, id);
        }
        return;
    }
    size_t guard = 9 * s->nring + 2;
    while (s->resident > s->budget && s->nring && guard--) {
        if (s->hand >= s->nring) s->hand = 0;
        nid_t id = s->ring[s->hand];
        ns_entry *x = &s->e[id];
        if (s->pinc[id]) { s->hand++; continue; }
        unsigned r = ref_get(x);
        if (r) { ref_set(x, r - 1); s->hand++; continue; }
        evict_one(s, id);                    /* swaps another id into hand */
    }
}

/* ---------------- mapping table ---------------- */

static nid_t new_id(nstore *s) {
    if (s->free_ids.n) return (nid_t)s->free_ids.v[--s->free_ids.n];
    if (s->ne == s->cap_e) {
        s->cap_e = s->cap_e ? 2 * s->cap_e : 1024;
        s->e = (ns_entry *)realloc(s->e, s->cap_e * sizeof *s->e);
        s->pinc = (uint16_t *)realloc(s->pinc, s->cap_e * sizeof *s->pinc);
        if (!s->e || !s->pinc) die("realloc");
    }
    memset(&s->e[s->ne], 0, sizeof s->e[0]);
    s->pinc[s->ne] = 0;
    return (nid_t)s->ne++;
}

static void pin_op(nstore *s, nid_t id) {
    if (s->noppins == s->cap_oppins) {
        s->cap_oppins = s->cap_oppins ? 2 * s->cap_oppins : 64;
        s->oppins = (nid_t *)realloc(s->oppins, s->cap_oppins * sizeof *s->oppins);
        if (!s->oppins) die("realloc");
    }
    s->oppins[s->noppins++] = id;
    s->pinc[id]++;
}

nid_t ns_alloc(nstore *s, uint32_t bytes, void **buf) {
    nid_t id = new_id(s);
    ns_entry *x = &s->e[id];
    memset(x, 0, sizeof *x);
    x->ring = NS_RING_NONE;
    x->bytes = bytes;
    x->buf = calloc(1, bytes ? bytes : 1);
    if (!x->buf) die("calloc");
    x->flags = F_LIVE | F_DIRTY;
    ref_set(x, 1);
    s->resident += bytes;
    ring_add(s, id);
    pin_op(s, id);
    make_room(s);
    if (buf) *buf = x->buf;
    return id;
}

void *ns_fix(nstore *s, nid_t id) { return ns_fix_w(s, id, 1); }

void *ns_fix_w(nstore *s, nid_t id, unsigned weight) {
    ns_entry *x = &s->e[id];
    if (x->buf) {
        s->st.hits++;
    } else {
        s->st.misses++;
        read_node(s, id);
        if (!(x->flags & F_HOT)) ring_add(s, id);
    }
    if (ref_get(x) < weight) ref_set(x, weight);
    pin_op(s, id);
    make_room(s);
    return x->buf;
}

void ns_unfix(nstore *s, nid_t id) { if (s->pinc[id]) s->pinc[id]--; }

void ns_unfix_all(nstore *s) {
    for (size_t i = 0; i < s->noppins; i++) {
        nid_t id = s->oppins[i];
        if (id < s->ne && s->pinc[id]) s->pinc[id]--;
    }
    s->noppins = 0;
    make_room(s);
}

void ns_dirty(nstore *s, nid_t id) { s->e[id].flags |= F_DIRTY; }

void *ns_resize(nstore *s, nid_t id, uint32_t bytes) {
    ns_entry *x = &s->e[id];
    if (!x->buf) ns_fix(s, id);
    void *nb = realloc(x->buf, bytes ? bytes : 1);
    if (!nb) die("realloc");
    if (bytes > x->bytes) memset((char *)nb + x->bytes, 0, bytes - x->bytes);
    s->resident += bytes;
    s->resident -= x->bytes;
    if (x->flags & F_DIGEST) {
        s->d_resident += bytes; s->d_resident -= x->bytes;
        s->d_total += bytes;    s->d_total -= x->bytes;
    }
    if (x->flags & F_HOT) { s->pinned += bytes; s->pinned -= x->bytes; }
    x->buf = nb;
    x->bytes = bytes;
    x->flags |= F_DIRTY;
    make_room(s);
    return x->buf;
}

void ns_free(nstore *s, nid_t id) {
    ns_entry *x = &s->e[id];
    if (x->flags & F_DIGEST) {
        if (x->buf) s->d_resident -= x->bytes;
        s->d_total -= x->bytes;
    }
    if (x->buf) {
        free(x->buf);
        x->buf = NULL;
        s->resident -= x->bytes;
        if (x->flags & F_HOT) s->pinned -= x->bytes;
    }
    ring_del(s, id);
    if (x->cur_blk && x->cur_blk != x->ck_blk) ext_free(s, x->cur_blk, x->cur_nblk);
    x->cur_blk = 0; x->cur_nblk = 0;
    x->flags = F_FREED;                       /* ck extent freed at next checkpoint */
    s->pinc[x - s->e] = 0;
}

void ns_set_resident(nstore *s, nid_t id, bool on) {
    ns_entry *x = &s->e[id];
    bool hot = (x->flags & F_HOT) != 0;
    if (on == hot) return;
    if (on) {
        if (!x->buf) { read_node(s, id); s->st.misses++; }
        else ring_del(s, id);
        x->flags |= F_HOT;
        s->pinned += x->bytes;
    } else {
        x->flags &= (uint8_t)~F_HOT;
        s->pinned -= x->bytes;
        if (x->buf) ring_add(s, id);
    }
    make_room(s);
}

bool ns_is_resident_pinned(const nstore *s, nid_t id) { return (s->e[id].flags & F_HOT) != 0; }
bool ns_is_cached(const nstore *s, nid_t id) { return s->e[id].buf != NULL; }
uint32_t ns_bytes(const nstore *s, nid_t id) { return s->e[id].bytes; }
size_t ns_node_slots(const nstore *s) { return s->ne; }
nid_t ns_sample_cached(const nstore *s, uint64_t r) { return s->nring ? s->ring[r % s->nring] : 0; }
nid_t ns_sample_cached_ex(const nstore *s, uint64_t r, uint32_t *bytes_out, unsigned *ref_out) {
    if (!s->nring) return 0;
    nid_t id = s->ring[r % s->nring];
    if (bytes_out) *bytes_out = s->e[id].bytes;
    if (ref_out)   *ref_out   = ref_get(&s->e[id]);
    return id;
}
size_t ns_cached_count(const nstore *s) { return s->nring; }
void ns_set_clock_weight(nstore *s, nid_t id, unsigned weight) {
    if (id && id < s->ne && s->e[id].buf) ref_set(&s->e[id], weight);
}
size_t ns_evict_id(nstore *s, nid_t id) {
    if (!id || id >= s->ne) return 0;
    ns_entry *x = &s->e[id];
    if (!x->buf || (x->flags & F_HOT) || s->pinc[id]) return 0;
    size_t freed = x->bytes;
    evict_one(s, id);
    return freed;
}

/* ---------------- checkpoint ---------------- */

void ns_checkpoint(nstore *s, const void *meta, size_t meta_len, uint64_t lsn) {
    /* 1. write every dirty node to a fresh (non-checkpoint) extent */
    for (size_t id = 1; id < s->ne; id++) {
        ns_entry *x = &s->e[id];
        if ((x->flags & F_LIVE) && (x->flags & F_DIRTY)) write_node(s, (nid_t)id);
    }
    /* 2. mapping table + caller meta into a fresh extent */
    size_t nrec = s->ne;
    size_t bytes = 16 + nrec * sizeof(map_rec) + meta_len;
    uint32_t nb = (uint32_t)((bytes + NS_BLOCK - 1) / NS_BLOCK);
    uint64_t mblk = ext_alloc(s, nb);
    uint8_t *b = (uint8_t *)stage(s, (size_t)nb * NS_BLOCK);
    memset(b, 0, (size_t)nb * NS_BLOCK);
    uint32_t hdr[4] = {MAP_MAGIC, (uint32_t)nrec, (uint32_t)meta_len, 0};
    map_rec *mr = (map_rec *)(b + 16);
    for (size_t id = 0; id < nrec; id++) {
        ns_entry *x = &s->e[id];
        if (id && (x->flags & F_LIVE)) mr[id] = (map_rec){x->cur_blk, x->cur_nblk, x->bytes};
        else mr[id] = (map_rec){0, 0, 0};
    }
    if (meta_len) memcpy(b + 16 + nrec * sizeof(map_rec), meta, meta_len);
    hdr[3] = crc32(b + 16, bytes - 16);
    memcpy(b, hdr, 16);
    f_pwrite(s->f, b, (size_t)nb * NS_BLOCK, mblk * NS_BLOCK);
    s->st.writes++;
    s->st.write_bytes += (size_t)nb * NS_BLOCK;
    f_sync(s->f);
    /* 3. flip the superblock */
    superblock sb = {SUPER_MAGIC, 0, s->seq + 1, mblk, lsn, nb, (uint32_t)bytes};
    sb.crc = crc32(&sb.seq, sizeof sb - 8);
    uint8_t *sbb = (uint8_t *)stage(s, NS_BLOCK);
    memset(sbb, 0, NS_BLOCK);
    memcpy(sbb, &sb, sizeof sb);
    f_pwrite(s->f, sbb, NS_BLOCK, (uint64_t)((s->seq + 1) % 2) * NS_BLOCK);
    f_sync(s->f);
    s->st.flushes += 2;
    s->st.checkpoints++;
    /* 4. committed: extents only the previous checkpoint used become free */
    if (s->map_blk) ext_free(s, s->map_blk, s->map_nblk);
    s->map_blk = mblk; s->map_nblk = nb; s->seq++;
    for (size_t id = 1; id < s->ne; id++) {
        ns_entry *x = &s->e[id];
        if (x->flags & F_LIVE) {
            if (x->ck_blk && x->ck_blk != x->cur_blk) ext_free(s, x->ck_blk, x->ck_nblk);
            x->ck_blk = x->cur_blk; x->ck_nblk = x->cur_nblk;
        } else if (x->flags & F_FREED) {
            if (x->ck_blk) ext_free(s, x->ck_blk, x->ck_nblk);
            memset(x, 0, sizeof *x);
            x->ring = NS_RING_NONE;
            vpush(&s->free_ids, id);
        }
    }
}

/* ---------------- open / close ---------------- */

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

nstore *ns_open(const char *path, size_t budget, bool create,
                void **meta, size_t *meta_len, uint64_t *ck_lsn) {
    crc_init();
    nstore *s = (nstore *)calloc(1, sizeof *s);
    if (!s) die("calloc");
    s->f = f_open(path, create);
    if (!f_ok(s->f)) { free(s); return NULL; }
    s->budget = budget;
    init_dev_model(s);
    s->ne = 1;                               /* id 0 = null */
    s->cap_e = 1024;
    s->e = (ns_entry *)calloc(s->cap_e, sizeof *s->e);
    s->pinc = (uint16_t *)calloc(s->cap_e, sizeof *s->pinc);
    if (!s->e) die("calloc");
    s->end = 2;                              /* blocks 0, 1: superblocks */
    if (meta) *meta = NULL;
    if (meta_len) *meta_len = 0;
    if (ck_lsn) *ck_lsn = 0;
    if (create) return s;

    /* pick the newest valid superblock */
    superblock best = {0};
    for (int i = 0; i < 2; i++) {
        uint8_t *b = (uint8_t *)stage(s, NS_BLOCK);
        f_pread(s->f, b, NS_BLOCK, (uint64_t)i * NS_BLOCK);
        superblock sb; memcpy(&sb, b, sizeof sb);
        if (sb.magic != SUPER_MAGIC || sb.crc != crc32(&sb.seq, sizeof sb - 8)) continue;
        if (sb.seq > best.seq) best = sb;
    }
    if (!best.seq) return s;                 /* never checkpointed: empty */
    size_t len = (size_t)best.map_nblk * NS_BLOCK;
    uint8_t *b = (uint8_t *)stage(s, len);
    f_pread(s->f, b, len, best.map_blk * NS_BLOCK);
    uint32_t hdr[4]; memcpy(hdr, b, 16);
    if (hdr[0] != MAP_MAGIC || hdr[3] != crc32(b + 16, best.map_bytes - 16)) die("mapping table checksum");
    size_t nrec = hdr[1], ml = hdr[2];
    if (nrec > s->cap_e) {
        s->cap_e = nrec;
        s->e = (ns_entry *)realloc(s->e, s->cap_e * sizeof *s->e);
        s->pinc = (uint16_t *)realloc(s->pinc, s->cap_e * sizeof *s->pinc);
        if (!s->e || !s->pinc) die("realloc");
    }
    memset(s->pinc, 0, s->cap_e * sizeof *s->pinc);
    s->ne = nrec ? nrec : 1;
    u64vec used = {0};                       /* (blk << 16) | nblk */
    const map_rec *mr = (const map_rec *)(b + 16);
    for (size_t id = 0; id < s->ne; id++) {
        ns_entry *x = &s->e[id];
        memset(x, 0, sizeof *x);
        x->ring = NS_RING_NONE;
        if (id && mr[id].blk) {
            x->flags = F_LIVE;
            x->cur_blk = x->ck_blk = mr[id].blk;
            x->cur_nblk = x->ck_nblk = mr[id].nblk;
            x->bytes = mr[id].bytes;
            vpush(&used, (mr[id].blk << 16) | mr[id].nblk);
        } else if (id) vpush(&s->free_ids, id);
    }
    if (meta && ml) {
        *meta = malloc(ml);
        if (!*meta) die("malloc");
        memcpy(*meta, b + 16 + nrec * sizeof(map_rec), ml);
        if (meta_len) *meta_len = ml;
    }
    if (ck_lsn) *ck_lsn = best.ck_lsn;
    s->seq = best.seq;
    s->map_blk = best.map_blk; s->map_nblk = best.map_nblk;
    vpush(&used, (best.map_blk << 16) | best.map_nblk);
    /* free space = gaps between used extents */
    qsort(used.v, used.n, sizeof *used.v, cmp_u64);
    uint64_t at = 2;
    for (size_t i = 0; i < used.n; i++) {
        uint64_t blk = used.v[i] >> 16; uint32_t nb = (uint32_t)(used.v[i] & 0xFFFF);
        if (blk > at) {
            uint64_t gap = blk - at;
            while (gap) {
                uint32_t g = gap > 0xFFFF ? 0xFFFF : (uint32_t)gap;
                ext_free(s, at, g);
                at += g; gap -= g;
            }
        }
        if (blk + nb > at) at = blk + nb;
    }
    s->end = at;
    free(used.v);
    return s;
}

void ns_close(nstore *s) {
    if (!s) return;
    for (size_t id = 1; id < s->ne; id++) free(s->e[id].buf);
    free(s->e); free(s->pinc); free(s->ring); free(s->dring); free(s->oppins); free(s->free_ids.v);
    for (int i = 0; i < NCLASS; i++) free(s->freel[i].v);
    free(s->bigfree.v);
    if (s->stage) a_free(s->stage);
    f_close(s->f);
    free(s);
}

/* ---------------- accounting ---------------- */

void ns_set_budget(nstore *s, size_t budget) { s->budget = budget; make_room(s); }
void ns_set_digest_class(nstore *s, nid_t id, bool on) {
    if (!id || id >= s->ne) return;
    ns_entry *x = &s->e[id];
    bool was = (x->flags & F_DIGEST) != 0;
    if (was == on) return;
    bool in_ring = x->buf && !(x->flags & F_HOT);
    if (in_ring) ring_del(s, id);
    if (on) {
        x->flags |= F_DIGEST;
        s->d_total += x->bytes;
        if (x->buf) s->d_resident += x->bytes;
    } else {
        x->flags &= (uint8_t)~F_DIGEST;
        s->d_total -= x->bytes;
        if (x->buf) s->d_resident -= x->bytes;
    }
    if (in_ring) ring_add(s, id);
    if (on && s->d_pin_all) ns_set_resident(s, id, true);
    make_room(s);
}
void ns_set_digest_budget(nstore *s, size_t d_budget, bool split_on) {
    if (s->d_split_on != split_on) {
        /* Migrate resident digest entries between ring and dring. */
        for (size_t id = 1; id < s->ne; id++) {
            ns_entry *x = &s->e[id];
            if ((x->flags & F_DIGEST) && x->buf && !(x->flags & F_HOT)) {
                ring_del(s, (nid_t)id);
                s->d_split_on = split_on;
                ring_add(s, (nid_t)id);
                s->d_split_on = !split_on;
            }
        }
        s->d_split_on = split_on;
    }
    s->d_budget = d_budget;
    make_room(s);
}
void ns_set_digest_pin_all(nstore *s, bool on) {
    s->d_pin_all = on;
    for (size_t id = 1; id < s->ne; id++) {
        if ((s->e[id].flags & F_LIVE) && (s->e[id].flags & F_DIGEST))
            ns_set_resident(s, (nid_t)id, on);
    }
}
bool   ns_digest_pin_all(const nstore *s) { return s->d_pin_all; }
size_t ns_digest_resident_bytes(const nstore *s) { return s->d_resident; }
size_t ns_digest_total_bytes(const nstore *s) { return s->d_total; }
size_t ns_resident_bytes(const nstore *s) { return s->resident; }
size_t ns_pinned_bytes(const nstore *s) { return s->pinned; }
size_t ns_overhead_bytes(const nstore *s) { return s->ne * (sizeof(ns_entry) + sizeof(uint16_t)); }
uint64_t ns_file_blocks(const nstore *s) { return s->end; }
void ns_set_write_hook(nstore *s, ns_write_hook fn, void *ctx) { s->hook = fn; s->hook_ctx = ctx; }
void ns_set_evict_hook(nstore *s, ns_evict_hook fn, void *ctx) { s->evict_hook = fn; s->evict_hook_ctx = ctx; }
const ns_stats *ns_get_stats(const nstore *s) { return &s->st; }
void ns_reset_stats(nstore *s) {
    double ar = s->st.ewma_read_lat_us, br = s->st.ewma_read_bw_b_per_us;
    double aw = s->st.ewma_write_lat_us, bw = s->st.ewma_write_bw_b_per_us;
    memset(&s->st, 0, sizeof s->st);
    s->st.ewma_read_lat_us = ar; s->st.ewma_read_bw_b_per_us = br;
    s->st.ewma_write_lat_us = aw; s->st.ewma_write_bw_b_per_us = bw;
}

void ns_set_device_model(nstore *s, double alpha_r_us, double beta_r_b_us,
                         double alpha_w_us, double beta_w_b_us) {
    s->dev_override = true;
    s->dev_alpha_r = alpha_r_us; s->dev_beta_r = beta_r_b_us > 1.0 ? beta_r_b_us : 1.0;
    s->dev_alpha_w = alpha_w_us; s->dev_beta_w = beta_w_b_us > 1.0 ? beta_w_b_us : 1.0;
    s->st.ewma_read_lat_us = s->dev_alpha_r; s->st.ewma_read_bw_b_per_us = s->dev_beta_r;
    s->st.ewma_write_lat_us = s->dev_alpha_w; s->st.ewma_write_bw_b_per_us = s->dev_beta_w;
}

void ns_get_device_model(const nstore *s, double *alpha_r_us, double *beta_r_b_us,
                         double *alpha_w_us, double *beta_w_b_us) {
    if (alpha_r_us) *alpha_r_us = s->dev_alpha_r;
    if (beta_r_b_us) *beta_r_b_us = s->dev_beta_r;
    if (alpha_w_us) *alpha_w_us = s->dev_alpha_w;
    if (beta_w_b_us) *beta_w_b_us = s->dev_beta_w;
}

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

void ns_calibrate_device(nstore *s) {
    if (s->dev_override || count_only() || s->end < 16) return;
    /* 2-size read probe (4 KB vs 32 KB) over existing blocks to fit L(S) = alpha + S/beta */
    enum { K = 16 };
    double t4[K], t32[K];
    uint8_t *buf = (uint8_t *)a_alloc(8u * NS_BLOCK);
    uint64_t max_blk = s->end > 10 ? s->end - 9 : 2;
    for (int i = 0; i < K; i++) {
        uint64_t blk = 2 + ((uint64_t)i * 7919ull) % (max_blk > 1 ? max_blk : 1);
        double a = plat_now_ns();
        f_pread(s->f, buf, NS_BLOCK, blk * NS_BLOCK);
        t4[i] = (plat_now_ns() - a) * 1e-3;
        a = plat_now_ns();
        f_pread(s->f, buf, 8u * NS_BLOCK, blk * NS_BLOCK);
        t32[i] = (plat_now_ns() - a) * 1e-3;
    }
    a_free(buf);
    qsort(t4, K, sizeof(double), cmp_dbl);
    qsort(t32, K, sizeof(double), cmp_dbl);
    double med4 = t4[K / 2], med32 = t32[K / 2];
    if (med4 > 1.0 && med32 > med4 + 0.5) {
        double beta = (double)(7u * NS_BLOCK) / (med32 - med4);
        double alpha = med4 - (double)NS_BLOCK / beta;
        if (alpha < 1.0) alpha = med4 * 0.8;
        if (beta < 50.0) beta = 50.0;
        if (beta > 20000.0) beta = 20000.0;
        s->dev_alpha_r = alpha;
        s->dev_beta_r  = beta;
        s->dev_alpha_w = alpha * 1.25;
        s->dev_beta_w  = beta * 0.8;
        s->st.ewma_read_lat_us = s->dev_alpha_r;
        s->st.ewma_read_bw_b_per_us = s->dev_beta_r;
        s->st.ewma_write_lat_us = s->dev_alpha_w;
        s->st.ewma_write_bw_b_per_us = s->dev_beta_w;
    }
}

void ns_drop_clean(nstore *s) {
    for (size_t i = 0; i < s->nring;) {
        nid_t id = s->ring[i];
        ns_entry *x = &s->e[id];
        if (!s->pinc[x - s->e] && !(x->flags & F_DIRTY)) {
            free(x->buf); x->buf = NULL; s->resident -= x->bytes;
            ring_del(s, id);                  /* moves the last into i */
        } else i++;
    }
}

bool ns_validate(const nstore *s) {
    size_t res = 0, pin = 0;
    for (size_t id = 1; id < s->ne; id++) {
        const ns_entry *x = &s->e[id];
        if (!(x->flags & F_LIVE)) continue;
        if (x->buf) res += x->bytes;
        if (x->flags & F_HOT) { pin += x->bytes; if (!x->buf || x->ring != NS_RING_NONE) return false; }
        else if (x->buf && (x->ring == NS_RING_NONE || s->ring[x->ring] != id)) return false;
        if (!x->buf && !x->cur_blk) return false;
    }
    return res == s->resident && pin == s->pinned;
}
