/*
 * bzz.h — rank-band BLOCKED zip-zip tree (Phase 2).
 *
 * Take a biased zip-zip tree (rank r1 = Geometric(1/2) + bias, r2 tie-break)
 * and contract every parent-child edge whose endpoints lie in the same rank
 * band  level(x) = floor(r1(x) / b).  Because ranks are heap-ordered, all
 * keys of one band between two consecutive higher-band keys form ONE
 * connected component, so the contraction is a multiway tree whose node is
 *   "all keys of level L lying between two consecutive keys of level > L",
 * stored as a sorted array (B-skip-list / B-treap style). The node set
 * depends only on (keys, r1) — never on r2 — so the blocked tree is uniquely
 * represented given the ranks.
 *
 * Properties kept from the binary tree:
 *   - heap order on levels: a child's level is strictly below its parent's;
 *   - rank = tier: for any level T, nodes with level >= T form an
 *     ancestor-closed top part of the tree (the DRAM tier);
 *   - biased depth: a heavy key sits ~bias/b levels higher.
 * Expected node size ~ 2^b - 1 keys (b = 5 -> ~31 keys, ~256 B of keys).
 *
 * Learned mode uses Morris log counters with epoch decay (integer only);
 * a lookup writes only when its counter increments, and restructures only
 * when the key's LEVEL (not just its bias) changes.
 */
#ifndef BZZ_H
#define BZZ_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef enum { BZ_STATIC = 0, BZ_LEARNED_LOG = 1 } bz_mode_t;

typedef struct {
    uint8_t  geo;      /* Geometric(1/2) part of r1                      */
    uint8_t  bias;     /* FINE weight part: units of 1/k doublings       */
    uint8_t  lc;       /* Morris counter, base 2^(1/k)                   */
    uint8_t  hot;      /* member of the hot class (DRAM tier)            */
    uint16_t ep;       /* epoch of last counter write                    */
    uint16_t pad2;
} bz_meta;

typedef struct bz_node {
    uint16_t n, cap;   /* keys in use / capacity                         */
    uint8_t  level;
    uint8_t  pad[3];
    /* followed in the same allocation by:
     *   uint64_t keys[cap]; uint64_t vals[cap];
     *   struct bz_node *child[cap + 1]; bz_meta meta[cap];             */
} bz_node;

#define BZ_MAX_LEVELS 64
#define BZ_HOT_BASE   32       /* level offset of the hot class (hot_bias > 0) */
#define BZ_NO_KEY UINT64_MAX   /* "minus infinity" left bound in bz_probe */

typedef struct {
    uint64_t lookups, visited, restructures, counter_writes, sketch_writes;
    uint64_t expert_switches;
    uint64_t level_changes_up, level_changes_down, bias_only_updates, sweeps;
    uint64_t crossings[BZ_MAX_LEVELS]; /* [T]: records that moved across the
                                          boundary between level T-1 and T  */
} bz_stats;

typedef struct {
    bz_node *root;
    size_t size;
    bz_mode_t mode;
    unsigned band;          /* b: rank bits per level                     */
    uint8_t  max_bias, slack;
    uint8_t  sample_shift;  /* count an access w.p. 2^-sample_shift (default 3) */
    uint8_t  hot_bias;      /* beta (fine units): 0 = off. Hot score = bias
                               (static) or decayed Morris counter (learned);
                               keys with score >= beta join the hot class,
                               ranked above all other keys                   */
    uint8_t  res_shift;     /* k = 2^res_shift bias steps per doubling (2)   */
    uint8_t  hyst;          /* hot keys leave only below beta - hyst          */
    size_t   hot_capacity;  /* >0: hard DRAM budget for the hot class: beta is
                               re-fitted each sweep, hysteresis is narrowed so
                               retained keys fit, and a lookup may promote a
                               key only while #hot < hot_capacity            */
    size_t   hot_count;     /* keys currently in the hot class               */
    /* Cold-key frequency sketch (learned mode, optional). When enabled, cold
     * records are never written by lookups: their accesses go to a decayed
     * count-min sketch of Morris counters in DRAM (BZ_SK_ROWS x sk_width
     * bytes), on the same scale as the in-record counters of hot keys.      */
    uint8_t *sk;
    size_t   sk_width;      /* cells per row (power of two)                  */
    uint16_t sk_epoch;      /* epoch at which cells were last aged           */
    /* Adaptive half-life (online learning, optional; needs hot_capacity).
     * The decay half-life (epoch_len) is chosen online among nexp candidate
     * experts. Each expert is scored by a MINIATURE SIMULATION (Waldspurger
     * et al., ATC'17): a hash-sampled 1/ms_rate of the keys, on which the
     * exact capacity-bounded hot-class policy is replayed with that expert's
     * half-life and capacity hot_capacity/ms_rate. Every expert sees every
     * sampled access (full information); weights follow Hedge with fixed
     * share per block of sampled accesses; the tree adopts the leader's
     * half-life. Memory: ms_cap * (8 + nexp + 1) bytes, all DRAM.          */
    int      nexp, active;
    struct bz_expert {
        uint64_t epoch_len, epoch_left;
        uint8_t  beta;
        size_t   hot;
        double   w;
        uint64_t block_miss, misses, accesses;
    } exp[6];
    uint64_t ms_rate;                /* sample keys with hash % rate == 0    */
    size_t   ms_cap, ms_n, ms_hotcap;
    uint64_t *ms_key;                /* open addressing, UINT64_MAX = empty   */
    uint8_t  *ms_c;                  /* [slot * BZ_MAX_EXPERTS + expert]      */
    uint8_t  *ms_hot;                /* bit j = in expert j's hot set         */
    uint64_t exp_block, exp_left;    /* sampled accesses per weight update    */
    double   exp_eta, exp_share;
    size_t   hist[256];     /* keys per fine bias                            */
    uint64_t incr_thr[256]; /* Morris increment thresholds                   */
    uint64_t rng;
    /* learned-log state */
    uint64_t epoch_len, epoch_left, ops_since_sweep, sweep_min;
    uint64_t sweep_period;  /* lookups between sweeps; 0 = max(size, sweep_min) */
    uint16_t epoch;
    int      log_offset;
    bool     freeze_learning; /* ablation: pure read-only traversal in bz_find */
    bool     no_restruct;     /* ablation: count/write meta, skip rerank       */
    bz_stats st;
} bz_tree;

void bz_init(bz_tree *t, bz_mode_t mode, unsigned band, uint64_t seed, double half_life);
/* Optional, before inserting: access sampling 2^-s and bias resolution 2^r. */
void bz_configure(bz_tree *t, uint8_t sample_shift, uint8_t res_shift);
#define BZ_SK_ROWS 4
/* Learned mode: count cold keys in a sketch with `width` cells per row
 * (rounded up to a power of two); memory = BZ_SK_ROWS * width bytes.       */
void bz_enable_sketch(bz_tree *t, size_t width);
#define BZ_MAX_EXPERTS 6
/* Learned mode + hot_capacity: choose the decay half-life online among k
 * candidates (k <= BZ_MAX_EXPERTS) by miniature simulation on about
 * `sample_keys` hash-sampled keys. Call after the keys are inserted.      */
void bz_enable_adaptive(bz_tree *t, size_t sample_keys, const double *half_lives, int k);
size_t bz_adaptive_bytes(const bz_tree *t);
void bz_destroy(bz_tree *t);
bool bz_insert(bz_tree *t, uint64_t key, uint64_t val, double weight);
bool bz_erase(bz_tree *t, uint64_t key);
/* Lookup; learned mode records the access. Returns true and *out if found. */
bool bz_find(bz_tree *t, uint64_t key, uint64_t *out);
/* Pure read, never writes. */
bool bz_find_ro(const bz_tree *t, uint64_t key, uint64_t *out);
int  bz_level_of(const bz_tree *t, uint64_t key);    /* -1 if absent    */
int  bz_depth_of(const bz_tree *t, uint64_t key);    /* nodes, 0 absent */
void bz_sweep(bz_tree *t);
/* Tier probe (read-only). Returns the level of the node holding `key`
 * (-1 if absent). For each threshold T in 1..tmax, fringe_lo[T] receives the
 * left separator (BZ_NO_KEY = -inf) of the first node on the search path
 * whose level is < T — i.e. it identifies the cold fringe subtree below the
 * tier cut T that the key falls into. Unused when the key's level >= T. */
int  bz_probe(const bz_tree *t, uint64_t key, int tmax, uint64_t *fringe_lo);
bool bz_validate(const bz_tree *t);
/* Shape summary: node count, height, keys in nodes with level >= T, and the
 * number of nodes with level >= T. */
void bz_shape(const bz_tree *t, int T, size_t *nodes, int *height,
              size_t *keys_at_or_above, size_t *nodes_at_or_above);

#endif
