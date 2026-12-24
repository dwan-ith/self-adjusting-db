/*
 * adse_mt.c — Thread-Safe Sharded Concurrent ADSE Storage Engine.
 */
#include "adse_mt.h"
#include "plat.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    plat_rwlock_t lock;
    adse         *eng;
    _Atomic uint64_t fast_hot_hits;
    _Atomic uint64_t gets;
} mt_shard;

struct adse_mt {
    adse_mt_config cfg;
    uint32_t       n_shards;
    uint64_t       shard_span;
    mt_shard      *shards;
};

static inline uint32_t shard_of(const adse_mt *db, uint64_t key) {
    uint64_t idx = key / db->shard_span;
    return idx >= db->n_shards ? (db->n_shards - 1u) : (uint32_t)idx;
}

adse_mt *adse_mt_open(const char *path_prefix, const adse_mt_config *cfg, bool create) {
    adse_mt *db = (adse_mt *)calloc(1, sizeof *db);
    if (!db) abort();
    db->cfg = *cfg;
    db->n_shards = cfg->n_shards ? cfg->n_shards : 16u;
    if (db->n_shards > 64u) db->n_shards = 64u;
    uint64_t kmax = cfg->key_space_max ? cfg->key_space_max : (1ull << 24);
    db->shard_span = (kmax + db->n_shards - 1u) / db->n_shards;
    if (db->shard_span == 0) db->shard_span = 1;

    db->shards = (mt_shard *)calloc(db->n_shards, sizeof(mt_shard));
    if (!db->shards) abort();

    adse_config sc = cfg->base;
    sc.budget = cfg->base.budget / db->n_shards;
    if (sc.budget < 64u * 1024u) sc.budget = 64u * 1024u;

    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_init(&db->shards[i].lock);
        atomic_init(&db->shards[i].fast_hot_hits, 0);
        atomic_init(&db->shards[i].gets, 0);
        char spath[600];
        snprintf(spath, sizeof spath, "%s_s%02u", path_prefix, i);
        sc.seed = (cfg->base.seed ? cfg->base.seed : 42ull) + (uint64_t)i * 131ull;
        db->shards[i].eng = adse_open(spath, &sc, create);
        if (!db->shards[i].eng) {
            for (uint32_t j = 0; j < i; j++) {
                adse_crash(db->shards[j].eng);
                plat_rwlock_destroy(&db->shards[j].lock);
            }
            free(db->shards); free(db);
            return NULL;
        }
    }
    return db;
}

void adse_mt_close(adse_mt *db) {
    if (!db) return;
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_wrlock(&db->shards[i].lock);
        adse_close(db->shards[i].eng);
        plat_rwlock_wrunlock(&db->shards[i].lock);
        plat_rwlock_destroy(&db->shards[i].lock);
    }
    free(db->shards);
    free(db);
}

void adse_mt_crash(adse_mt *db) {
    if (!db) return;
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_wrlock(&db->shards[i].lock);
        adse_crash(db->shards[i].eng);
        plat_rwlock_wrunlock(&db->shards[i].lock);
        plat_rwlock_destroy(&db->shards[i].lock);
    }
    free(db->shards);
    free(db);
}

bool adse_mt_get(adse_mt *db, uint64_t key, void *out, uint32_t *len, uint64_t *tls_rng) {
    mt_shard *sh = &db->shards[shard_of(db, key)];
    atomic_fetch_add_explicit(&sh->gets, 1, memory_order_relaxed);

    /* Fast path: shared reader lock serves hot-tier hits concurrently! */
    plat_rwlock_rdlock(&sh->lock);
    bool hot_hit = adse_hot_get_ro(sh->eng, key, out, len);
    plat_rwlock_rdunlock(&sh->lock);
    if (hot_hit) {
        atomic_fetch_add_explicit(&sh->fast_hot_hits, 1, memory_order_relaxed);
        /* Sampled 1/16 frequency maintenance under non-blocking trywrlock */
        uint64_t r = tls_rng ? (*tls_rng = *tls_rng * 6364136223846793005ull + 1442695040888963407ull) : 0;
        if ((r & 15ull) == 0 && plat_rwlock_trywrlock(&sh->lock)) {
            adse_get(sh->eng, key, NULL, NULL);
            plat_rwlock_wrunlock(&sh->lock);
        }
        return true;
    }

    /* Slow path: cold lookup / disk I/O / controller admission under shard wrlock */
    plat_rwlock_wrlock(&sh->lock);
    bool found = adse_get(sh->eng, key, out, len);
    plat_rwlock_wrunlock(&sh->lock);
    return found;
}

void adse_mt_put(adse_mt *db, uint64_t key, const void *val, uint32_t len) {
    mt_shard *sh = &db->shards[shard_of(db, key)];
    plat_rwlock_wrlock(&sh->lock);
    adse_put(sh->eng, key, val, len);
    plat_rwlock_wrunlock(&sh->lock);
}

bool adse_mt_del(adse_mt *db, uint64_t key) {
    mt_shard *sh = &db->shards[shard_of(db, key)];
    plat_rwlock_wrlock(&sh->lock);
    bool ok = adse_del(sh->eng, key);
    plat_rwlock_wrunlock(&sh->lock);
    return ok;
}

typedef struct { dt_scan_fn fn; void *ctx; bool stopped; } mt_scan_wrap;
static bool mt_scan_cb(void *c, uint64_t k, const void *v, uint32_t l) {
    mt_scan_wrap *w = (mt_scan_wrap *)c;
    if (!w->fn(w->ctx, k, v, l)) { w->stopped = true; return false; }
    return true;
}

size_t adse_mt_scan(adse_mt *db, uint64_t lo, uint64_t hi, dt_scan_fn fn, void *ctx) {
    if (lo > hi) return 0;
    uint32_t s0 = shard_of(db, lo), s1 = shard_of(db, hi);
    size_t total = 0;
    mt_scan_wrap w = {fn, ctx, false};
    for (uint32_t s = s0; s <= s1 && !w.stopped; s++) {
        plat_rwlock_wrlock(&db->shards[s].lock);
        total += adse_scan(db->shards[s].eng, lo, hi, mt_scan_cb, &w);
        plat_rwlock_wrunlock(&db->shards[s].lock);
    }
    return total;
}

void adse_mt_checkpoint(adse_mt *db) {
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_wrlock(&db->shards[i].lock);
        adse_checkpoint(db->shards[i].eng);
        plat_rwlock_wrunlock(&db->shards[i].lock);
    }
}

void adse_mt_get_stats(adse_mt *db, adse_mt_stats *out) {
    memset(out, 0, sizeof *out);
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_rdlock(&db->shards[i].lock);
        const adse_stats *as = adse_get_stats(db->shards[i].eng);
        const ns_stats   *ns = ns_get_stats(adse_store(db->shards[i].eng));
        out->gets          += atomic_load_explicit(&db->shards[i].gets, memory_order_relaxed);
        out->fast_hot_hits += atomic_load_explicit(&db->shards[i].fast_hot_hits, memory_order_relaxed);
        out->puts          += as->puts;
        out->dels          += as->dels;
        out->scans         += as->scans;
        out->reads         += ns->reads;
        out->read_bytes    += ns->read_bytes;
        out->writes        += ns->writes;
        out->write_bytes   += ns->write_bytes;
        out->wal_bytes     += adse_wal_bytes(db->shards[i].eng);
        out->wal_commits   += adse_wal_commits(db->shards[i].eng);
        out->dram_bytes    += adse_dram_bytes(db->shards[i].eng);
        plat_rwlock_rdunlock(&db->shards[i].lock);
    }
}

void adse_mt_reset_stats(adse_mt *db) {
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_wrlock(&db->shards[i].lock);
        atomic_store(&db->shards[i].gets, 0);
        atomic_store(&db->shards[i].fast_hot_hits, 0);
        adse_reset_stats(db->shards[i].eng);
        plat_rwlock_wrunlock(&db->shards[i].lock);
    }
}

size_t adse_mt_dram_bytes(adse_mt *db) {
    size_t sum = 0;
    for (uint32_t i = 0; i < db->n_shards; i++) {
        plat_rwlock_rdlock(&db->shards[i].lock);
        sum += adse_dram_bytes(db->shards[i].eng);
        plat_rwlock_rdunlock(&db->shards[i].lock);
    }
    return sum;
}

bool adse_mt_validate(adse_mt *db) {
    bool ok = true;
    for (uint32_t i = 0; i < db->n_shards && ok; i++) {
        plat_rwlock_wrlock(&db->shards[i].lock);
        ok = adse_validate(db->shards[i].eng);
        plat_rwlock_wrunlock(&db->shards[i].lock);
    }
    return ok;
}
