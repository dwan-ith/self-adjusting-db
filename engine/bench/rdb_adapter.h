/* RocksDB adapter for bench_real (see rdb_adapter.c). */
#ifndef RDB_ADAPTER_H
#define RDB_ADAPTER_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct rdb rdb;
typedef bool (*rdb_scan_fn)(void *ctx, uint64_t key, const void *val);

rdb   *rdb_open(const char *path, uint32_t vsize, size_t budget, int sync_every, bool create);
void   rdb_close(rdb *r);
bool   rdb_get(rdb *r, uint64_t key, void *out);
void   rdb_put(rdb *r, uint64_t key, const void *val);
size_t rdb_scan(rdb *r, uint64_t lo, uint64_t hi, rdb_scan_fn fn, void *ctx);
void   rdb_flush(rdb *r);
void   rdb_compact(rdb *r);
size_t rdb_dram_bytes(rdb *r);
void   rdb_io(rdb *r, uint64_t *reads, uint64_t *read_bytes, uint64_t *writes, uint64_t *write_bytes);
#endif
