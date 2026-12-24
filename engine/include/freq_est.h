/*
 * freq_est.h — Calibrated 8-bit quarter-doubling Morris frequency estimator,
 * per-leaf descriptor table, and optional non-stationary decay-horizon selector.
 */
#ifndef FREQ_EST_H
#define FREQ_EST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "nstore.h"
#include "hot_index.h"

enum {
    LEAF_COLD   = 0,  /* State 0: disk-only */
    LEAF_RECORD = 1,  /* State 1: subset of hot records in HotIndex */
    LEAF_PAGE   = 2   /* State 2: whole leaf page favored in nstore page cache */
};

/* Compact per-leaf state & heat descriptor (24 bytes per leaf slot). */
typedef struct {
    uint8_t    c_tot;         /* Morris counter: ALL accesses to leaf (hot + cold) */
    uint8_t    c_scan;        /* Morris counter: range-scan touches to leaf */
    uint8_t    wr_ewma;       /* write fraction EWMA 0..255 */
    uint8_t    state;         /* LEAF_COLD | LEAF_RECORD | LEAF_PAGE */
    uint16_t   hot_count;     /* |H_P|: hot records currently in HotIndex for this leaf */
    uint16_t   leaf_recs;     /* n_P: last observed record count in leaf */
    uint32_t   hot_bytes;     /* M_{H_P}: DRAM bytes spent on H_P */
    uint32_t   leaf_head;     /* head handle of intrusive list in HotIndex (0 = none) */
    uint32_t   leaf_bytes;    /* S_P: last observed physical leaf byte size */
    float      hot_rate_sum;  /* sum_{i in H_P} p_hat(i) (maintained in O(1)) */
} leaf_meta;

typedef struct freq_est freq_est;

freq_est  *fe_create(size_t target_records, double half_life, bool adapt_decay, uint64_t seed);
void       fe_destroy(freq_est *fe);

/* Cold key touch (doorkeeper + 4-row 8-bit Morris CMS). Returns new counter. */
uint8_t    fe_touch_cold(freq_est *fe, uint64_t key, bool *passed_doorkeeper);
uint8_t    fe_est_cold(const freq_est *fe, uint64_t key);
void       fe_raise_cold(freq_est *fe, uint64_t key, uint8_t c);

/* Hot key counter update (in-place Morris increment with epoch decay). */
uint8_t    fe_eff(const freq_est *fe, uint8_t lc, uint16_t ep);
uint8_t    fe_touch_hot(freq_est *fe, uint8_t *lc, uint16_t *ep);

/* Per-leaf metadata access & updates (O(1)). */
leaf_meta *fe_leaf(freq_est *fe, nid_t leaf_id);
const leaf_meta *fe_leaf_ro(const freq_est *fe, nid_t leaf_id);
uint8_t    fe_touch_leaf(freq_est *fe, nid_t leaf_id, bool is_write, bool is_scan);

/* Unbiased rate conversion: expected access probability per op p_hat(c). */
double     fe_rate(const freq_est *fe, uint8_t c);

/* Epoch advance & optional miniature-simulation decay-horizon update. */
void       fe_tick(freq_est *fe, uint64_t key, bool is_hot_hit);
uint16_t   fe_epoch(const freq_est *fe);
uint64_t   fe_epoch_len(const freq_est *fe);
uint64_t   fe_decay_switches(const freq_est *fe);
size_t     fe_dram_bytes(const freq_est *fe);
size_t     fe_leaf_slots(const freq_est *fe);

#endif /* FREQ_EST_H */
