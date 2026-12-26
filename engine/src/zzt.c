/*
 * zzt.c — Track A Disk Engine: True 2-Rank (r1, r2) Biased Zip-Zip DRAM Core
 *         over 4 KB Disk B+-Tree Leaves (dbt + nstore + wal)
 */
#include "zzt.h"
#include "zz_fast.h"
#include "wal.h"

#include <stdlib.h>
#include <string.h>

/* 4-row 4-bit Count-Min Sketch (TinyLFU style) */
#define SK_ROWS 4

typedef struct {
    uint8_t *cells;       /* 2 counters per byte (4 bits each) */
    uint32_t mask;        /* width - 1 (power of 2) */
    uint64_t ops;
    uint64_t reset_every;
} cms4;

static inline uint64_t mix64(uint64_t x, uint64_t s) {
    x ^= s;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

static void cms_init(cms4 *c, size_t width_pow2, uint64_t reset_every) {
    if (width_pow2 < 1024) width_pow2 = 1024;
    c->mask = (uint32_t)(width_pow2 - 1);
    c->cells = (uint8_t *)calloc((size_t)SK_ROWS * (width_pow2 / 2), 1);
    if (!c->cells) abort();
    c->ops = 0;
    c->reset_every = reset_every < 4096 ? 4096 : reset_every;
}

static void cms_free(cms4 *c) { free(c->cells); c->cells = NULL; }

static inline uint32_t cms_get(const cms4 *c, uint64_t key) {
    static const uint64_t seeds[4] = {
        0x243f6a8885a308d3ull, 0x13198a2e03707344ull,
        0xa4093822299f31d0ull, 0x082efa98ec4e6c89ull
    };
    uint32_t mn = 15;
    size_t row_bytes = (size_t)(c->mask + 1) >> 1;
    for (int r = 0; r < SK_ROWS; r++) {
        uint32_t idx = (uint32_t)mix64(key, seeds[r]) & c->mask;
        uint8_t b = c->cells[(size_t)r * row_bytes + (idx >> 1)];
        uint32_t v = (idx & 1u) ? (b >> 4) : (b & 0x0Fu);
        if (v < mn) mn = v;
    }
    return mn;
}

static inline uint32_t cms_inc(cms4 *c, uint64_t key) {
    static const uint64_t seeds[4] = {
        0x243f6a8885a308d3ull, 0x13198a2e03707344ull,
        0xa4093822299f31d0ull, 0x082efa98ec4e6c89ull
    };
    size_t row_bytes = (size_t)(c->mask + 1) >> 1;
    uint32_t mn = 15;
    for (int r = 0; r < SK_ROWS; r++) {
        uint32_t idx = (uint32_t)mix64(key, seeds[r]) & c->mask;
        uint8_t *bp = &c->cells[(size_t)r * row_bytes + (idx >> 1)];
        uint32_t v = (idx & 1u) ? (*bp >> 4) : (*bp & 0x0Fu);
        if (v < 15) {
            v++;
            if (idx & 1u) *bp = (uint8_t)((*bp & 0x0Fu) | (v << 4));
            else          *bp = (uint8_t)((*bp & 0xF0u) | v);
        }
        if (v < mn) mn = v;
    }
    if (++c->ops >= c->reset_every) {
        c->ops = 0;
        size_t total = (size_t)SK_ROWS * row_bytes;
        for (size_t i = 0; i < total; i++)
            c->cells[i] = (uint8_t)((c->cells[i] >> 1) & 0x77u);
    }
    return mn;
}

struct zzt {
    dbt      *cold;
    wal      *w;
    bool      replaying;
    int       sync_every;
    int       unsynced;
    zzf_tree  hot;
    uint32_t  vs;
    size_t    total_budget;
    size_t    hot_cap;
    size_t    hot_bytes_per_rec;
    uint8_t  *vals;          /* payload slab: hot_cap * vs */
    uint8_t  *dirty;         /* hot_cap bytes: 1 if dirty */
    uint32_t *free_slots;    /* stack of free payload slot indices */
    size_t    free_top;
    cms4      sk;
    size_t    sk_bytes;
    uint64_t  rng;
    zzt_stats st;
};

static inline uint64_t next_rng(uint64_t *s) {
    uint64_t z = (*s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static size_t next_pow2(size_t x) {
    size_t p = 1024;
    while (p < x && p < (1u << 22)) p <<= 1;
    return p;
}

static char *zzt_suffixed(const char *p, const char *suf) {
    char *s = (char *)malloc(strlen(p) + strlen(suf) + 1);
    if (!s) abort();
    strcpy(s, p); strcat(s, suf);
    return s;
}

static void zzt_logged(zzt *db, int op, uint64_t key, const void *val) {
    if (!db->w || db->replaying) return;
    wal_append(db->w, op, key, val, op == WAL_PUT ? db->vs : 0);
    if (++db->unsynced >= db->sync_every) {
        wal_commit(db->w);
        db->unsynced = 0;
    }
}

static void zzt_replay_apply(void *ctx, int op, uint64_t key, const void *p, uint32_t len) {
    zzt *db = (zzt *)ctx;
    if (op == WAL_PUT && len == db->vs) zzt_put(db, key, p);
    else if (op == WAL_DEL) zzt_del(db, key);
}

zzt *zzt_open(const char *path, uint32_t vsize, size_t budget, double hot_share,
              bool use_wal, int sync_every, bool create, uint64_t seed) {
    zzt *db = (zzt *)calloc(1, sizeof *db);
    if (!db) abort();
    db->vs = vsize;
    db->total_budget = budget;
    db->rng = seed ? seed : 0x5EED1234ull;
    db->sync_every = sync_every < 1 ? 1 : sync_every;

    /* Open cold dbt with use_wal=false: zzt owns the top-level logical WAL so
     * hot-tier updates are logged identically to szx/cdb/dbt and writebacks
     * never double-log. */
    db->cold = dbt_open(path, vsize, budget, false, 1, create);
    dbt_pin_inner(db->cold, true);
    /* Force inner nodes into cache by doing 1 lookup or querying pinned bytes;
     * dbt_pin_inner pins all inner nodes synchronously inside dbt.c. */
    size_t fixed_cold = dbt_dram_bytes(db->cold);
    size_t avail = (budget > fixed_cold + 65536) ? (budget - fixed_cold) : 0;

    size_t hot_bytes = (size_t)((double)avail * hot_share);
    /* Each hot record costs: 32B zzf_node (rounded up to pow2 arena!) + vsize + 5B */
    db->hot_bytes_per_rec = sizeof(zzf_node) + (size_t)vsize + 5u;

    /* Reserve ~10% of hot_bytes for TinyLFU 4-bit sketch */
    size_t sk_budget = hot_bytes / 10;
    size_t sk_width = next_pow2(sk_budget / 2); /* 4 rows * 0.5B = 2B per column */
    db->sk_bytes = (size_t)SK_ROWS * (sk_width / 2);
    if (db->sk_bytes > hot_bytes / 3) {
        sk_width = 1024;
        db->sk_bytes = (size_t)SK_ROWS * (sk_width / 2);
    }

    size_t usable_hot = (hot_bytes > db->sk_bytes) ? (hot_bytes - db->sk_bytes) : 0;
    /* Account for zzf_init's power-of-2 arena cap (worst-case 2x sizeof(zzf_node)) */
    db->hot_cap = usable_hot / (2 * sizeof(zzf_node) + (size_t)vsize + 5u);
    if (db->hot_cap < 32 && usable_hot >= 32 * db->hot_bytes_per_rec) db->hot_cap = 32;

    cms_init(&db->sk, sk_width, (uint64_t)(db->hot_cap ? db->hot_cap : 64) * 10ull);
    zzf_init(&db->hot, ZZF_LEARNED, db->hot_cap ? db->hot_cap : 16, db->rng,
             (double)(db->hot_cap ? db->hot_cap : 64) * 4.0);

    size_t alloc_cap = db->hot_cap ? db->hot_cap : 1;
    db->vals = (uint8_t *)calloc(alloc_cap, (size_t)vsize);
    db->dirty = (uint8_t *)calloc(alloc_cap, 1);
    db->free_slots = (uint32_t *)malloc(alloc_cap * sizeof(uint32_t));
    if (!db->vals || !db->dirty || !db->free_slots) abort();
    for (size_t i = 0; i < db->hot_cap; i++)
        db->free_slots[i] = (uint32_t)(db->hot_cap - 1 - i);
    db->free_top = db->hot_cap;

    /* Strict DRAM budget: subtract actual hot tier allocation from cold page cache */
    size_t hot_alloc = (size_t)db->hot.cap * sizeof(zzf_node)
                     + db->hot_cap * ((size_t)vsize + 5u)
                     + db->sk_bytes;
    size_t cold_budget = (budget > hot_alloc + 65536) ? (budget - hot_alloc) : 65536;
    dbt_set_budget(db->cold, cold_budget);

    if (use_wal) {
        char *wp = zzt_suffixed(path, ".wal");
        db->w = wal_open(wp, create);
        free(wp);
        if (!create && db->w) {
            db->replaying = true;
            wal_replay(db->w, 0, zzt_replay_apply, db);
            db->replaying = false;
        }
    }
    ns_reset_stats(dbt_store(db->cold));
    zzt_reset_stats(db);
    return db;
}

static void flush_dirty_hot(zzt *db) {
    /* Walk arena and flush dirty hot records to cold dbt */
    for (uint32_t id = 1; id < db->hot.used; id++) {
        if (db->hot.pool[id].rank == 0 && db->hot.pool[id].key == 0) continue;
        uint32_t slot = (uint32_t)db->hot.pool[id].val;
        if (slot < db->hot_cap && db->dirty[slot]) {
            dbt_put(db->cold, db->hot.pool[id].key, db->vals + (size_t)slot * db->vs);
            db->dirty[slot] = 0;
            db->st.writebacks++;
        }
    }
}

void zzt_commit(zzt *db) {
    if (db->w) {
        wal_commit(db->w);
        db->unsynced = 0;
    }
}

void zzt_checkpoint(zzt *db) {
    zzt_commit(db);
    flush_dirty_hot(db);
    dbt_checkpoint(db->cold);
    if (db->w) wal_truncate(db->w);
}

void zzt_crash(zzt *db) {
    dbt_crash(db->cold);
    if (db->w) wal_close(db->w);
    zzf_destroy(&db->hot);
    cms_free(&db->sk);
    free(db->vals);
    free(db->dirty);
    free(db->free_slots);
    free(db);
}

void zzt_close(zzt *db) {
    zzt_checkpoint(db);
    zzt_crash(db);
}

/* Try to admit (key, val, is_dirty) into the 2-rank Zip-Zip DRAM tier. */
static void maybe_admit(zzt *db, uint64_t key, const void *val, bool is_dirty, uint32_t cand_freq) {
    if (db->hot_cap == 0) return;
    if (db->free_top > 0) {
        uint32_t slot = db->free_slots[--db->free_top];
        memcpy(db->vals + (size_t)slot * db->vs, val, db->vs);
        db->dirty[slot] = is_dirty ? 1 : 0;
        zzf_insert(&db->hot, key, (uint64_t)slot, 1.0);
        db->st.promotions++;
        return;
    }

    /* Full: sample 8 active slots in Zip-Zip arena, pick lowest (r1, r2) rank victim */
    uint32_t best_id = 0;
    uint32_t best_rank = UINT32_MAX;
    uint32_t used = db->hot.used;
    if (used <= 1) return;
    for (int s = 0; s < 8; s++) {
        uint32_t id = 1u + (uint32_t)(next_rng(&db->rng) % (used - 1u));
        if (db->hot.pool[id].rank == 0 && db->hot.pool[id].key == 0) continue;
        uint32_t rk = db->hot.pool[id].rank;
        if (rk < best_rank) {
            best_rank = rk;
            best_id = id;
        }
    }
    if (!best_id) return;

    uint64_t vkey = db->hot.pool[best_id].key;
    uint32_t vfreq = cms_get(&db->sk, vkey);
    /* TinyLFU + hysteresis: admit only if candidate beats victim */
    if (cand_freq <= vfreq) {
        db->st.admission_rejects++;
        return;
    }

    uint64_t vslot_u64 = 0;
    if (!zzf_delete(&db->hot, vkey, &vslot_u64)) return;
    uint32_t slot = (uint32_t)vslot_u64;
    if (db->dirty[slot]) {
        dbt_put(db->cold, vkey, db->vals + (size_t)slot * db->vs);
        db->dirty[slot] = 0;
        db->st.writebacks++;
    }
    db->st.demotions++;

    /* Reuse slot for new hot key */
    memcpy(db->vals + (size_t)slot * db->vs, val, db->vs);
    db->dirty[slot] = is_dirty ? 1 : 0;
    zzf_insert(&db->hot, key, (uint64_t)slot, 1.0);
    db->st.promotions++;
}

bool zzt_get(zzt *db, uint64_t key, void *out) {
    db->st.gets++;
    uint32_t freq = cms_inc(&db->sk, key);
    uint64_t slot_u64 = 0;
    if (zzf_find(&db->hot, key, &slot_u64)) {
        db->st.hot_hits++;
        if (out) memcpy(out, db->vals + (size_t)slot_u64 * db->vs, db->vs);
        return true;
    }
    uint8_t buf[512];
    void *dst = out ? out : (db->vs <= sizeof(buf) ? (void *)buf : malloc(db->vs));
    bool found = dbt_get(db->cold, key, dst);
    if (found && freq >= 2) {
        maybe_admit(db, key, dst, false, freq);
    }
    if (!out && dst != (void *)buf) free(dst);
    return found;
}

static void zzt_enforce_budget(zzt *db);

void zzt_put(zzt *db, uint64_t key, const void *val) {
    db->st.puts++;
    /* Log BEFORE mutating hot or cold tier for strict WAL durability parity. */
    zzt_logged(db, WAL_PUT, key, val);
    uint32_t freq = cms_inc(&db->sk, key);
    uint64_t slot_u64 = 0;
    if (zzf_find(&db->hot, key, &slot_u64)) {
        db->st.hot_hits++;
        memcpy(db->vals + (size_t)slot_u64 * db->vs, val, db->vs);
        db->dirty[slot_u64] = 1;
        return;
    }
    /* Write to cold dbt, and if hot enough, also cache clean copy in Zip-Zip tier */
    dbt_put(db->cold, key, val);
    if ((db->st.puts & 63u) == 0) zzt_enforce_budget(db);
    if (!db->replaying && freq >= 2) {
        maybe_admit(db, key, val, false, freq);
    }
}

bool zzt_del(zzt *db, uint64_t key) {
    db->st.dels++;
    zzt_logged(db, WAL_DEL, key, NULL);
    uint64_t slot_u64 = 0;
    if (zzf_delete(&db->hot, key, &slot_u64)) {
        uint32_t slot = (uint32_t)slot_u64;
        db->dirty[slot] = 0;
        db->free_slots[db->free_top++] = slot;
    }
    return dbt_del(db->cold, key);
}

typedef struct {
    zzt        *db;
    dbt_scan_fn fn;
    void       *ctx;
} scan_wrap;

static bool scan_cb(void *c, uint64_t key, const void *val) {
    scan_wrap *w = (scan_wrap *)c;
    uint64_t slot_u64 = 0;
    if (zzf_find_ro(&w->db->hot, key, &slot_u64) && w->db->dirty[slot_u64]) {
        return w->fn(w->ctx, key, w->db->vals + (size_t)slot_u64 * w->db->vs);
    }
    return w->fn(w->ctx, key, val);
}

size_t zzt_scan(zzt *db, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx) {
    db->st.scans++;
    scan_wrap w = {db, fn, ctx};
    return dbt_scan(db->cold, lo, hi, scan_cb, &w);
}

size_t zzt_dram_bytes(const zzt *db) {
    size_t hot_alloc = (size_t)db->hot.cap * sizeof(zzf_node)
                     + db->hot_cap * ((size_t)db->vs + 5u)
                     + db->sk_bytes;
    return dbt_dram_bytes(db->cold) + hot_alloc;
}

static size_t zzt_hot_alloc_bytes(const zzt *db) {
    return (size_t)db->hot.cap * sizeof(zzf_node)
         + db->hot_cap * ((size_t)db->vs + 5u)
         + db->sk_bytes;
}

static void zzt_shrink_hot(zzt *db, size_t new_cap) {
    if (new_cap >= db->hot_cap) return;
    /* Flush dirty hot records first, then rebuild the hot tier with new_cap. */
    flush_dirty_hot(db);
    zzf_destroy(&db->hot);
    zzf_init(&db->hot, ZZF_LEARNED, new_cap ? new_cap : 16, db->rng,
             (double)(new_cap ? new_cap : 64) * 4.0);
    db->hot_cap = new_cap;
    size_t alloc_cap = new_cap ? new_cap : 1;
    free(db->vals); free(db->dirty); free(db->free_slots);
    db->vals = (uint8_t *)calloc(alloc_cap, (size_t)db->vs);
    db->dirty = (uint8_t *)calloc(alloc_cap, 1);
    db->free_slots = (uint32_t *)malloc(alloc_cap * sizeof(uint32_t));
    if (!db->vals || !db->dirty || !db->free_slots) abort();
    for (size_t i = 0; i < new_cap; i++)
        db->free_slots[i] = (uint32_t)(new_cap - 1 - i);
    db->free_top = new_cap;
}

static void zzt_enforce_budget(zzt *db) {
    size_t hot_alloc = zzt_hot_alloc_bytes(db);
    if (dbt_dram_bytes(db->cold) + hot_alloc <= db->total_budget) return;
    /* 1. Try evicting unpinned cold pages first. */
    size_t cold_budget = db->total_budget > hot_alloc ? (db->total_budget - hot_alloc) : 0;
    dbt_set_budget(db->cold, cold_budget);
    if (dbt_dram_bytes(db->cold) + hot_alloc <= db->total_budget) return;
    /* 2. Pinned inner nodes + nstore overhead grew: shrink hot tier strictly to fit. */
    nstore *ns = dbt_store(db->cold);
    size_t floor_cold = ns_pinned_bytes(ns) + ns_overhead_bytes(ns) + 16384u;
    size_t avail = db->total_budget > (floor_cold + db->sk_bytes)
                 ? (db->total_budget - floor_cold - db->sk_bytes) : 0;
    size_t per_rec = 2u * sizeof(zzf_node) + (size_t)db->vs + 5u;
    size_t new_cap = avail / per_rec;
    if (new_cap < db->hot_cap) {
        size_t target = new_cap > 0 ? (new_cap * 95u / 100u) : 0;
        zzt_shrink_hot(db, target);
        hot_alloc = zzt_hot_alloc_bytes(db);
        cold_budget = db->total_budget > hot_alloc ? (db->total_budget - hot_alloc) : 0;
        dbt_set_budget(db->cold, cold_budget);
    }
}

nstore *zzt_store(zzt *db) { return dbt_store(db->cold); }
uint64_t zzt_wal_bytes(const zzt *db) { return db->w ? wal_bytes(db->w) : 0; }
uint64_t zzt_wal_commits(const zzt *db) { return db->w ? wal_commits(db->w) : 0; }
const zzt_stats *zzt_get_stats(const zzt *db) { return &db->st; }
void zzt_reset_stats(zzt *db) { memset(&db->st, 0, sizeof db->st); }
