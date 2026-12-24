/* rdb_adapter.c — RocksDB (C API) behind the same interface as szz/dbt/tt,
 * for bench_real. Built only with -DHAVE_ROCKSDB (Linux/WSL, -lrocksdb).
 *
 * Fairness settings:
 *   - direct I/O for reads, flushes and compaction (no OS page cache);
 *   - the DRAM budget M covers block cache + memtables: memtable = M/8
 *     (min 256 KB), block cache = the rest, with index and filter blocks
 *     charged to the cache (cache_index_and_filter_blocks);
 *   - 10-bit Bloom filters; 4 KB blocks; big-endian keys so scans are ordered;
 *   - the log is synced every `sync_every` writes, like the other engines;
 *   - "checkpoint" = memtable flush.
 * I/O is counted from statistics tickers: block-cache misses (one 4 KB block
 * read each), compaction reads, and flush + compaction writes.
 */
#ifdef HAVE_ROCKSDB
#include "rdb_adapter.h"

#include <rocksdb/c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct rdb {
    rocksdb_t *db;
    rocksdb_options_t *opt;
    rocksdb_block_based_table_options_t *bbo;
    rocksdb_cache_t *cache;
    rocksdb_writeoptions_t *wo, *wo_sync;
    rocksdb_readoptions_t *ro;
    uint32_t vs;
    int sync_every, unsynced;
};

static void die_if(char *err, const char *what) {
    if (err) { fprintf(stderr, "rocksdb %s: %s\n", what, err); free(err); exit(1); }
}
static void be(uint64_t k, char *o) { for (int i = 7; i >= 0; i--) { o[i] = (char)(k & 0xff); k >>= 8; } }
static uint64_t unbe(const char *o) { uint64_t k = 0; for (int i = 0; i < 8; i++) k = k << 8 | (uint8_t)o[i]; return k; }

rdb *rdb_open(const char *path, uint32_t vsize, size_t budget, int sync_every, bool create) {
    rdb *r = (rdb *)calloc(1, sizeof *r);
    r->vs = vsize;
    r->sync_every = sync_every < 1 ? 1 : sync_every;
    size_t mem = budget / 8;
    if (mem < 256 * 1024) mem = 256 * 1024;
    size_t cache = budget > mem ? budget - mem : 64 * 1024;
    r->opt = rocksdb_options_create();
    rocksdb_options_set_create_if_missing(r->opt, create);
    rocksdb_options_set_use_direct_reads(r->opt, 1);
    rocksdb_options_set_use_direct_io_for_flush_and_compaction(r->opt, 1);
    rocksdb_options_set_write_buffer_size(r->opt, mem / 2);
    rocksdb_options_set_max_write_buffer_number(r->opt, 2);
    rocksdb_options_set_compression(r->opt, rocksdb_no_compression);
    rocksdb_options_set_max_open_files(r->opt, -1);
    rocksdb_options_enable_statistics(r->opt);
    r->bbo = rocksdb_block_based_options_create();
    r->cache = rocksdb_cache_create_lru(cache);
    rocksdb_block_based_options_set_block_cache(r->bbo, r->cache);
    rocksdb_block_based_options_set_block_size(r->bbo, 4096);
    rocksdb_block_based_options_set_cache_index_and_filter_blocks(r->bbo, 1);
    rocksdb_block_based_options_set_pin_l0_filter_and_index_blocks_in_cache(r->bbo, 1);
    rocksdb_block_based_options_set_filter_policy(r->bbo, rocksdb_filterpolicy_create_bloom(10));
    rocksdb_options_set_block_based_table_factory(r->opt, r->bbo);
    char *err = NULL;
    r->db = rocksdb_open(r->opt, path, &err);
    die_if(err, "open");
    r->wo = rocksdb_writeoptions_create();
    r->wo_sync = rocksdb_writeoptions_create();
    rocksdb_writeoptions_set_sync(r->wo_sync, 1);
    r->ro = rocksdb_readoptions_create();
    return r;
}

void rdb_close(rdb *r) {
    rocksdb_close(r->db);
    rocksdb_writeoptions_destroy(r->wo); rocksdb_writeoptions_destroy(r->wo_sync);
    rocksdb_readoptions_destroy(r->ro);
    rocksdb_block_based_options_destroy(r->bbo);
    rocksdb_cache_destroy(r->cache);
    rocksdb_options_destroy(r->opt);
    free(r);
}

bool rdb_get(rdb *r, uint64_t key, void *out) {
    char k[8]; be(key, k);
    char *err = NULL;
    rocksdb_pinnableslice_t *p = rocksdb_get_pinned(r->db, r->ro, k, 8, &err);
    die_if(err, "get");
    if (!p) return false;
    size_t n; const char *v = rocksdb_pinnableslice_value(p, &n);
    if (out) memcpy(out, v, n < r->vs ? n : r->vs);
    rocksdb_pinnableslice_destroy(p);
    return true;
}

void rdb_put(rdb *r, uint64_t key, const void *val) {
    char k[8]; be(key, k);
    char *err = NULL;
    bool sync = ++r->unsynced >= r->sync_every;
    if (sync) r->unsynced = 0;
    rocksdb_put(r->db, sync ? r->wo_sync : r->wo, k, 8, (const char *)val, r->vs, &err);
    die_if(err, "put");
}

size_t rdb_scan(rdb *r, uint64_t lo, uint64_t hi, rdb_scan_fn fn, void *ctx) {
    char k[8]; be(lo, k);
    rocksdb_iterator_t *it = rocksdb_create_iterator(r->db, r->ro);
    size_t cnt = 0;
    for (rocksdb_iter_seek(it, k, 8); rocksdb_iter_valid(it); rocksdb_iter_next(it)) {
        size_t kl, vl;
        const char *kk = rocksdb_iter_key(it, &kl);
        uint64_t key = unbe(kk);
        if (key > hi) break;
        const char *v = rocksdb_iter_value(it, &vl);
        cnt++;
        if (!fn(ctx, key, v)) break;
    }
    rocksdb_iter_destroy(it);
    return cnt;
}

void rdb_flush(rdb *r) {
    rocksdb_flushoptions_t *fo = rocksdb_flushoptions_create();
    rocksdb_flushoptions_set_wait(fo, 1);
    char *err = NULL;
    rocksdb_flush(r->db, fo, &err);
    die_if(err, "flush");
    rocksdb_flushoptions_destroy(fo);
}

void rdb_compact(rdb *r) { rocksdb_compact_range(r->db, NULL, 0, NULL, 0); }

static uint64_t prop(rdb *r, const char *name) {
    uint64_t v = 0;
    if (rocksdb_property_int(r->db, name, &v) != 0) v = 0;
    return v;
}
size_t rdb_dram_bytes(rdb *r) {
    return rocksdb_cache_get_usage(r->cache) + (size_t)prop(r, "rocksdb.cur-size-all-mem-tables")
         + (size_t)prop(r, "rocksdb.estimate-table-readers-mem");
}

/* parse "<name> COUNT : <n>" out of the statistics dump */
static uint64_t ticker(const char *dump, const char *name) {
    const char *p = strstr(dump, name);
    if (!p) return 0;
    p = strstr(p, "COUNT : ");
    return p ? strtoull(p + 8, NULL, 10) : 0;
}
void rdb_io(rdb *r, uint64_t *reads, uint64_t *read_bytes, uint64_t *writes, uint64_t *write_bytes) {
    char *s = rocksdb_options_statistics_get_string(r->opt);
    if (!s) { *reads = *read_bytes = *writes = *write_bytes = 0; return; }
    /* data-structure I/O only (the logs of all engines are excluded alike):
     * user-read block misses plus compaction reads; flush + compaction writes */
    uint64_t cr = ticker(s, "rocksdb.compact.read.bytes ");
    uint64_t fw = ticker(s, "rocksdb.flush.write.bytes "), cw = ticker(s, "rocksdb.compact.write.bytes ");
    *reads = ticker(s, "rocksdb.block.cache.miss ") + cr / 4096;
    *read_bytes = ticker(s, "rocksdb.block.cache.miss ") * 4096 + cr;
    *writes = (fw + cw) / 4096;
    *write_bytes = fw + cw;
    rocksdb_free(s);
}
#endif
