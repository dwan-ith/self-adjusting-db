/*
 * zipzip.h — Zip-zip trees (Gila, Goodrich, Tarjan, WADS 2023) in C11.
 *
 * A node's rank is the PAIR (r1, r2):
 *   r1 = Geometric(1/2)                 (the zip-tree rank, Tarjan-Levy-Timmel)
 *   r2 = Uniform 32-bit integer         (tie-breaker; the "second zip")
 * compared lexicographically. Remaining ties fall back to "smaller key above",
 * exactly as in zip trees. Packed into one uint64: (r1 << 32) | r2.
 *
 * Insert = unzip, delete = zip, both iterative and both following the
 * pseudocode of Tarjan, Levy & Timmel (TALG 2021). There is NO auxiliary hash
 * map: every lookup is a root-to-node search in the tree itself.
 *
 * Four rank modes share the same code so they can be compared fairly:
 *   ZZ_MODE_ZIP      r = (geo, 0)                 plain zip tree (baseline)
 *   ZZ_MODE_ZIPZIP   r = (geo, r2)                zip-zip tree
 *   ZZ_MODE_BIASED   r = (geo + floor(log2 w), r2) biased zip-zip, static weights
 *   ZZ_MODE_LEARNED  r = (geo + b(t), r2)          biased zip-zip whose bias
 *                    b(t) = floor(log2(f(t) * n / W(t))) - slack comes from an
 *                    online, exponentially decayed access frequency f(t)
 *                    stored in the node, relative to the total decayed mass W.
 *
 * In LEARNED mode a lookup only restructures the tree when the node's bias
 * INCREASES, i.e. when its decayed frequency crosses a power of two. Demotions
 * happen in a periodic sweep whose cost is amortised O(1) per operation.
 */
#ifndef ZIPZIP_H
#define ZIPZIP_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t zz_key_t;
typedef uint64_t zz_val_t;

typedef enum {
    ZZ_MODE_ZIP = 0,
    ZZ_MODE_ZIPZIP = 1,
    ZZ_MODE_BIASED = 2,
    ZZ_MODE_LEARNED = 3,     /* exact decayed counter (exp2 + write per lookup) */
    ZZ_MODE_LEARNED_LOG = 4  /* Morris log counter + epoch decay: integer only,
                                writes only when the counter increments      */
} zz_mode_t;

typedef struct zz_node {
    zz_key_t key;
    zz_val_t val;
    struct zz_node *left, *right;
    uint64_t rank;      /* packed (r1 << 32) | r2                          */
    double   freq;      /* LEARNED: decayed access count at time `stamp`   */
    uint64_t stamp;     /* LEARNED: logical clock of last freq update      */
    uint32_t r2;        /* uniform tie-breaker rank                        */
    uint8_t  geo;       /* geometric component of r1                       */
    uint8_t  bias;      /* floor(log2 weight) component of r1              */
    uint8_t  lc;        /* LEARNED_LOG: Morris counter ~ log2(f + 1)       */
    uint16_t ep;        /* LEARNED_LOG: epoch of last counter write        */
} zz_node;

typedef struct {
    uint64_t lookups;       /* zz_find calls                               */
    uint64_t visited;       /* nodes visited by zz_find (search cost)      */
    uint64_t restructures;  /* lookups that changed the tree's shape       */
    uint64_t reranks_up;    /* promotions (bias increased on access)       */
    uint64_t reranks_down;  /* demotions done by the decay sweep           */
    uint64_t sweeps;
    uint64_t counter_writes; /* LEARNED_LOG: lookups that wrote a counter  */
} zz_stats;

typedef struct {
    double   half_life;     /* decay half-life, in operations              */
    uint64_t sweep_min;     /* minimum ops between demotion sweeps         */
    uint8_t  max_bias;      /* cap on the bias                             */
    uint8_t  slack;         /* hysteresis: key needs >= 2^(slack+1) x the
                               average rate before it is lifted            */
} zz_learn_params;

typedef struct {
    zz_node *root;
    size_t size;
    zz_mode_t mode;
    uint64_t rng;
    uint64_t clock;
    uint64_t ops_since_sweep;
    double   mass;          /* LEARNED: total decayed access mass W        */
    uint64_t mass_stamp;
    uint64_t epoch_len;     /* LEARNED_LOG: accesses per epoch (= half-life) */
    uint16_t epoch;         /* LEARNED_LOG: current epoch E                */
    uint64_t epoch_left;    /* LEARNED_LOG: accesses until next epoch      */
    int      log_offset;    /* LEARNED_LOG: round(log2(n / 2H))            */
    zz_learn_params lp;
    zz_stats st;
} zz_tree;

void zz_default_learn_params(zz_learn_params *p);

void zz_init(zz_tree *t, zz_mode_t mode, uint64_t seed, const zz_learn_params *lp);
void zz_destroy(zz_tree *t);

/* Insert key. weight is used only in BIASED mode (bias = floor(log2 max(w,1))).
 * Returns true if inserted, false if the key existed (its value is updated). */
bool zz_insert(zz_tree *t, zz_key_t key, zz_val_t val, double weight);

/* Remove key. Returns true if it was present. */
bool zz_erase(zz_tree *t, zz_key_t key);

/* Look up key. In LEARNED mode this records the access (and may promote the
 * node). Returns pointer to the value, or NULL. */
zz_val_t *zz_find(zz_tree *t, zz_key_t key);

/* Pure read: never modifies anything (safe for concurrent readers). */
const zz_val_t *zz_find_ro(const zz_tree *t, zz_key_t key);

/* BIASED mode: change a key's weight (re-ranks the node). */
bool zz_set_weight(zz_tree *t, zz_key_t key, double weight);

/* Depth (root = 1) of key, or 0 if absent. */
int zz_depth_of(const zz_tree *t, zz_key_t key);

int    zz_height(const zz_tree *t);
double zz_avg_depth(const zz_tree *t);

/* Checks BST order, rank-heap order (with zip tie rule) and size.
 * Returns true if all invariants hold. */
bool zz_validate(const zz_tree *t);

/* Force a demotion sweep now (LEARNED mode). */
void zz_sweep(zz_tree *t);

#ifdef __cplusplus
}
#endif
#endif /* ZIPZIP_H */
