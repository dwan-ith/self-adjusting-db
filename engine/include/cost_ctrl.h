/*
 * cost_ctrl.h — Device-calibrated 3-state Lagrangian cost controller for ADSE.
 *
 * Manages:
 *   - State 0 (Cold / Disk-Only)
 *   - State 1 (Record-Tier in HotIndex)
 *   - State 2 (Page-Cache in nstore, zero double-caching)
 *   - Online primal-dual shadow memory price lambda_t (us / op / byte)
 *   - O(1) per-leaf Delta_P = B_page(P) - B_rec(P) with asymmetric hysteresis
 *   - Zero-I/O State 2 -> 1 hot-record extraction via nstore eviction hook
 */
#ifndef COST_CTRL_H
#define COST_CTRL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "adse.h"
#include "disk_tree.h"
#include "hot_index.h"
#include "freq_est.h"

typedef struct cost_ctrl cost_ctrl;

cost_ctrl *cc_create(const adse_config *cfg, disk_tree *dt, hot_index *hi, freq_est *fe,
                     adse_stats *stats);
void       cc_destroy(cost_ctrl *cc);

/* Notify controller of a HotIndex hit (read or write). */
void       cc_on_hot_hit(cost_ctrl *cc, hot_handle h, bool is_write);

/* Notify controller of a cold DiskTree access; may admit to State 1 or promote to State 2. */
void       cc_on_cold_access(cost_ctrl *cc, const dt_leaf_info *info, uint64_t key,
                             const void *val, uint32_t len, bool is_write);

/* Notify controller of a range scan touching a leaf. */
void       cc_on_scan_leaf(cost_ctrl *cc, nid_t leaf_id);

/* WP3: notify 3-way controller of digest sidecar I/Os on a root-digest sweep. */
void       cc_on_digest_sweep(cost_ctrl *cc, double d_reads, double d_writes);

/* Remove a record cleanly from HotIndex + per-leaf intrusive list (writes back if dirty). */
bool       cc_evict_handle(cost_ctrl *cc, hot_handle h, bool writeback);
bool       cc_evict_key(cost_ctrl *cc, uint64_t key, bool writeback);

/* nstore eviction callback (re-entrancy safe: queues profitable records to pending buffer). */
void       cc_on_page_evict_hook(void *ctx, nid_t id, const void *buf, uint32_t bytes);

/* Drain pending zero-I/O extractions after nstore operation completes. */
void       cc_drain_pending(cost_ctrl *cc);

/* Periodic tick: epoch advance, primal-dual lambda_t update, budget refresh. */
void       cc_tick(cost_ctrl *cc, uint64_t key, bool is_hot_hit);

/* Flush all dirty records in HotIndex back into DiskTree (ordered by key). */
void       cc_flush_dirty(cost_ctrl *cc);

/* Enforce strict DRAM budget on nstore after HotIndex or metadata changes. */
void       cc_refresh_budget(cost_ctrl *cc);

/* Diagnostics & validation */
size_t     cc_dram_bytes(const cost_ctrl *cc);
void       cc_print_sim(const cost_ctrl *cc);
bool       cc_validate(const cost_ctrl *cc);

#endif /* COST_CTRL_H */
