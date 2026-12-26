/*
 * nstore.h — a node store on a real file: the storage layer shared by the
 * zip-zip engine (szz) and the disk baselines (B+-tree, 2-Tree).
 *
 *  - Variable-size nodes (Umbra-style), stored as extents of 4 KB blocks.
 *  - A mapping table node id -> current extent, so a node can move on disk
 *    without touching its parent (Bw-tree-style indirection).
 *  - A byte-budgeted node cache with CLOCK eviction. Nodes can be PINNED
 *    resident (the hot tier); their bytes are charged to the same budget.
 *  - Unbuffered direct I/O (FILE_FLAG_NO_BUFFERING / O_DIRECT), so the OS
 *    page cache never hides a read.
 *  - Shadow-paged checkpoints: an extent recorded in the last checkpoint is
 *    never overwritten; a checkpoint writes dirty nodes and the mapping
 *    table to fresh extents, flushes, then flips one of two superblocks.
 *    After a crash the last committed checkpoint is always intact; the
 *    caller replays its redo log on top.
 */
#ifndef NSTORE_H
#define NSTORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifndef NS_BLOCK
#define NS_BLOCK 4096u              /* I/O granularity; must be a multiple of the device sector */
#endif
typedef uint32_t nid_t;                 /* 0 = null */

typedef struct {
    uint64_t reads, writes;             /* node extent I/Os (data + digest) */
    uint64_t read_bytes, write_bytes;
    uint64_t digest_reads, digest_writes; /* subset of reads/writes for F_DIGEST nodes */
    uint64_t digest_read_bytes, digest_write_bytes;
    uint64_t read_ns_total, write_ns_total;
    double   ewma_read_lat_us, ewma_read_bw_b_per_us;
    double   ewma_write_lat_us, ewma_write_bw_b_per_us;
    uint64_t hits, misses, evictions, dirty_evictions, evict_hook_calls;
    uint64_t checkpoints, flushes;
} ns_stats;

typedef struct ns_entry {          /* 32 bytes: the per-node DRAM cost  */
    void    *buf;                        /* resident buffer, or NULL         */
    uint64_t cur_blk : 40, cur_nblk : 24;  /* current extent (blk 0 = none)  */
    uint64_t ck_blk : 40, ck_nblk : 24;    /* extent in the last checkpoint  */
    uint32_t bytes;                      /* node size in bytes               */
    uint32_t ring : 24, flags : 8;       /* resident-ring slot, flags        */
} ns_entry;
#define NS_RING_NONE 0xFFFFFFu

typedef struct nstore nstore;
/* Called with a node's contents just before they are written to disk. It
 * must not call back into the store. */
typedef void (*ns_write_hook)(void *ctx, nid_t id, const void *buf, uint32_t bytes);
/* Called with a node's contents just before it is evicted from DRAM (after any
 * dirty writeback). Must not call back into the store. */
typedef void (*ns_evict_hook)(void *ctx, nid_t id, const void *buf, uint32_t bytes);

/* Open or create. budget = DRAM bytes for resident nodes (pinned + cached).
 * On open, *meta and *meta_len receive the caller's blob from the last
 * checkpoint (malloc'd; caller frees) and *ck_lsn its log position.       */
nstore *ns_open(const char *path, size_t budget, bool create,
                void **meta, size_t *meta_len, uint64_t *ck_lsn);
void    ns_close(nstore *s);             /* no checkpoint: like a crash     */

nid_t   ns_alloc(nstore *s, uint32_t bytes, void **buf);   /* resident+dirty */
void   *ns_fix(nstore *s, nid_t id);     /* make resident, pin, mark used   */
/* Same, with a GCLOCK weight 1..7: the node survives that many sweeps of
 * the clock hand without a hit (use higher weights for inner nodes). */
void   *ns_fix_w(nstore *s, nid_t id, unsigned weight);
void    ns_unfix(nstore *s, nid_t id);
void    ns_unfix_all(nstore *s);         /* release every pin of this op    */
void    ns_dirty(nstore *s, nid_t id);
void   *ns_resize(nstore *s, nid_t id, uint32_t bytes);  /* keeps contents  */
void    ns_free(nstore *s, nid_t id);
void    ns_set_resident(nstore *s, nid_t id, bool on);   /* hot tier pin    */
bool    ns_is_resident_pinned(const nstore *s, nid_t id);
bool    ns_is_cached(const nstore *s, nid_t id);    /* buffer resident (pinned or cached) */
uint32_t ns_bytes(const nstore *s, nid_t id);
size_t  ns_node_slots(const nstore *s);          /* ids are < this          */
/* A uniformly sampled unpinned resident node (0 if none): r is random.  */
nid_t   ns_sample_cached(const nstore *s, uint64_t r);
nid_t   ns_sample_cached_ex(const nstore *s, uint64_t r, uint32_t *bytes_out, unsigned *ref_out);
size_t  ns_cached_count(const nstore *s);        /* unpinned resident nodes */
void    ns_set_clock_weight(nstore *s, nid_t id, unsigned weight);
size_t  ns_evict_id(nstore *s, nid_t id);        /* evict one unpinned, unfixed node; returns freed bytes */

/* Device I/O cost model: L(S) = alpha_us + S / beta_b_per_us. */
void    ns_set_device_model(nstore *s, double alpha_r_us, double beta_r_b_us,
                            double alpha_w_us, double beta_w_b_us);
void    ns_get_device_model(const nstore *s, double *alpha_r_us, double *beta_r_b_us,
                            double *alpha_w_us, double *beta_w_b_us);
void    ns_calibrate_device(nstore *s);

/* Durable checkpoint of every node plus the caller's meta blob; `lsn` is
 * the redo-log position the checkpoint includes.                           */
void    ns_checkpoint(nstore *s, const void *meta, size_t meta_len, uint64_t lsn);

void    ns_set_budget(nstore *s, size_t budget);
void    ns_set_digest_class(nstore *s, nid_t id, bool on);
void    ns_set_digest_budget(nstore *s, size_t d_budget, bool split_on);
void    ns_set_digest_pin_all(nstore *s, bool on);
bool    ns_digest_pin_all(const nstore *s);
size_t  ns_digest_resident_bytes(const nstore *s);
size_t  ns_digest_total_bytes(const nstore *s);
size_t  ns_resident_bytes(const nstore *s);
size_t  ns_pinned_bytes(const nstore *s);
size_t  ns_overhead_bytes(const nstore *s);   /* mapping table              */
uint64_t ns_file_blocks(const nstore *s);
void    ns_set_write_hook(nstore *s, ns_write_hook fn, void *ctx);
void    ns_set_evict_hook(nstore *s, ns_evict_hook fn, void *ctx);
const ns_stats *ns_get_stats(const nstore *s);
void    ns_reset_stats(nstore *s);
/* Drop every unpinned, clean resident node (cold-start a measurement). */
void    ns_drop_clean(nstore *s);
/* Debug: check the allocator and mapping table are consistent. */
bool    ns_validate(const nstore *s);

#endif
