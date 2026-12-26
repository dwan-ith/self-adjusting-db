/*
 * freq_est.c — Calibrated 8-bit quarter-doubling Morris frequency estimator,
 * per-leaf descriptor table, and lightweight Fixed-Share adaptive decay selector.
 */
#include "freq_est.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FE_SK_ROWS  4u
#define FE_RES_SH   2u           /* quarter-doubling: 4 increments = 2x count */
#define FE_NEXP     3u           /* 3 miniature-sim decay experts: short, med, long */
#define FE_MS_SLOTS 256u         /* miniature-sim capacity per expert */

typedef struct {
    uint64_t keys[FE_MS_SLOTS];
    uint16_t cnt[FE_MS_SLOTS];
    uint32_t used;
    uint64_t half_life;
    uint64_t decay_left;
    double   weight;
    double   block_misses;
} ms_expert;

struct freq_est {
    uint8_t   *sk;      size_t skw;
    uint64_t  *dk;      size_t dkbits;
    leaf_meta *lm;      size_t lm_n;
    uint16_t   epoch;
    uint64_t   epoch_len, epoch_left;
    double     z_mass;                 /* exact decayed observation mass Z_t */
    uint64_t   incr_thr[256];          /* Morris increment thresholds */
    double     count_lut[256];         /* 2^(c/4) - 1 unbiased expectation LUT */
    uint64_t   rng;
    bool       exact;                  /* key counters: exact 0..15 instead of Morris */
    /* optional online adaptive decay selector (miniature simulation + Hedge) */
    bool       adapt_decay;
    ms_expert *exp;
    int        leader;
    uint64_t   ms_sample_mask;
    uint64_t   ms_block_ops;
    uint64_t   decay_switches;
};

static inline uint64_t fe_mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static inline uint64_t fe_rnd(freq_est *fe) { return fe_mix(fe->rng++); }

static void init_luts(freq_est *fe) {
    for (int c = 0; c < 256; c++) {
        double e = (double)c / (double)(1u << FE_RES_SH);
        fe->incr_thr[c] = (e <= 0.0) ? UINT64_MAX
                        : (e >= 63.0) ? 0ull
                        : (uint64_t)ldexp(exp2(-e), 64);
        /* Unbiased Morris count expectation for quarter-doubling step b = 2^(1/4):
         * E[X_c] = (b^c - 1) / (b - 1). Since p_hat = E[X_c] / Z_t and the factor
         * 1/(b-1) cancels in ratios when calibrated, we use exact (2^(c/4) - 1)/(2^(1/4)-1)
         * capped cleanly for large c. */
        double b_m1 = exp2(0.25) - 1.0;
        fe->count_lut[c] = (c == 0) ? 0.0 : (exp2(e) - 1.0) / b_m1;
    }
}

freq_est *fe_create(size_t target_records, double half_life, bool adapt_decay, uint64_t seed) {
    freq_est *fe = (freq_est *)calloc(1, sizeof *fe);
    if (!fe) abort();
    fe->rng = seed ? seed : 0xF3E57123ull;
    init_luts(fe);

    size_t recs = target_records > 64 ? target_records : 64;
    size_t w = 256;
    while (w < 2 * recs && w < (1u << 20)) w <<= 1;
    fe->skw = w;
    fe->sk = (uint8_t *)calloc(FE_SK_ROWS * w, 1);

    size_t bits = 4096;
    while (bits < 32 * recs && bits < (1u << 23)) bits <<= 1;
    fe->dkbits = bits;
    fe->dk = (uint64_t *)calloc(bits / 64, 8);

    fe->lm_n = 1024;
    fe->lm = (leaf_meta *)calloc(fe->lm_n, sizeof(leaf_meta));
    if (!fe->sk || !fe->dk || !fe->lm) abort();

    fe->epoch_len = (half_life >= 1024.0) ? (uint64_t)half_life : (uint64_t)(recs * 8u);
    if (fe->epoch_len < 4096) fe->epoch_len = 4096;
    fe->epoch_left = fe->epoch_len;
    fe->z_mass = 1.0;

    fe->adapt_decay = adapt_decay;
    if (adapt_decay) {
        fe->exp = (ms_expert *)calloc(FE_NEXP, sizeof(ms_expert));
        if (!fe->exp) abort();
        uint64_t base = fe->epoch_len;
        uint64_t hls[FE_NEXP] = { base / 4u > 2048 ? base / 4u : 2048, base, base * 4u };
        fe->leader = 1;
        fe->ms_sample_mask = 511u; /* ~1/512 sampled keys */
        for (unsigned e = 0; e < FE_NEXP; e++) {
            fe->exp[e].half_life = hls[e];
            fe->exp[e].decay_left = hls[e] / 512u > 32 ? hls[e] / 512u : 32;
            fe->exp[e].weight = 1.0 / (double)FE_NEXP;
        }
    }
    return fe;
}

void fe_destroy(freq_est *fe) {
    if (!fe) return;
    free(fe->exp);
    free(fe->sk);
    free(fe->dk);
    free(fe->lm);
    free(fe);
}

static inline size_t sk_cell(const freq_est *fe, uint64_t key, unsigned row) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull + (uint64_t)(row + 1u) * 0xD6E8FEB86659FD93ull;
    h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32;
    return (size_t)row * fe->skw + (size_t)(h & (fe->skw - 1u));
}

static bool dk_check_set(freq_est *fe, uint64_t key) {
    uint64_t h = fe_mix(key ^ 0xD00Bull);
    size_t a = (size_t)(h & (fe->dkbits - 1u));
    size_t b = (size_t)((h >> 32) & (fe->dkbits - 1u));
    bool seen = ((fe->dk[a >> 6] >> (a & 63)) & 1ull) && ((fe->dk[b >> 6] >> (b & 63)) & 1ull);
    fe->dk[a >> 6] |= 1ull << (a & 63);
    fe->dk[b >> 6] |= 1ull << (b & 63);
    return seen;
}

/* Cell access: whole bytes for Morris counters, nibbles for exact ones. */
static inline unsigned sk_get(const freq_est *fe, size_t i) {
    return fe->exact ? (fe->sk[i >> 1] >> ((i & 1u) * 4u)) & 15u : fe->sk[i];
}
static inline void sk_set(freq_est *fe, size_t i, unsigned v) {
    if (!fe->exact) { fe->sk[i] = (uint8_t)v; return; }
    unsigned sh = (unsigned)(i & 1u) * 4u;
    fe->sk[i >> 1] = (uint8_t)((fe->sk[i >> 1] & ~(15u << sh)) | (v << sh));
}
static inline size_t sk_bytes(const freq_est *fe) {
    return FE_SK_ROWS * fe->skw / (fe->exact ? 2u : 1u);
}

uint8_t fe_est_cold(const freq_est *fe, uint64_t key) {
    unsigned m = 255;
    for (unsigned r = 0; r < FE_SK_ROWS; r++) {
        unsigned v = sk_get(fe, sk_cell(fe, key, r));
        if (v < m) m = v;
    }
    return (uint8_t)m;
}

void fe_raise_cold(freq_est *fe, uint64_t key, uint8_t c) {
    for (unsigned r = 0; r < FE_SK_ROWS; r++) {
        size_t i = sk_cell(fe, key, r);
        if (sk_get(fe, i) < c) sk_set(fe, i, c);
    }
}

uint8_t fe_touch_cold(freq_est *fe, uint64_t key, bool *passed_doorkeeper) {
    bool seen = dk_check_set(fe, key);
    if (passed_doorkeeper) *passed_doorkeeper = seen;
    if (!seen) return 0;
    uint8_t c = fe_est_cold(fe, key);
    if (fe->exact ? c < 15 : (c < 255 && fe_rnd(fe) < fe->incr_thr[c])) {
        c++;
        fe_raise_cold(fe, key, c);
    }
    return c;
}

uint8_t fe_eff(const freq_est *fe, uint8_t lc, uint16_t ep) {
    if (fe->exact) {
        uint32_t age = (uint16_t)(fe->epoch - ep);
        return age > 7 ? 0 : (uint8_t)(lc >> age);
    }
    uint32_t dec = (uint32_t)(uint16_t)(fe->epoch - ep) << FE_RES_SH;
    return dec >= lc ? 0 : (uint8_t)(lc - dec);
}

uint8_t fe_touch_hot(freq_est *fe, uint8_t *lc, uint16_t *ep) {
    uint8_t c = fe_eff(fe, *lc, *ep);
    if (fe->exact ? c < 15 : (c < 255 && fe_rnd(fe) < fe->incr_thr[c])) {
        c++;
        *lc = c;
        *ep = fe->epoch;
    } else if (*ep != fe->epoch) {
        *lc = c;
        *ep = fe->epoch;
    }
    return c;
}

leaf_meta *fe_leaf(freq_est *fe, nid_t leaf_id) {
    if (leaf_id >= fe->lm_n) {
        /* 1/16 headroom, not doubling: this table is charged to the DRAM budget. */
        size_t nn = (size_t)leaf_id + leaf_id / 16u + 64u;
        leaf_meta *nlm = (leaf_meta *)realloc(fe->lm, nn * sizeof(leaf_meta));
        if (!nlm) abort();
        memset(nlm + fe->lm_n, 0, (nn - fe->lm_n) * sizeof(leaf_meta));
        fe->lm = nlm;
        fe->lm_n = nn;
    }
    return &fe->lm[leaf_id];
}

const leaf_meta *fe_leaf_ro(const freq_est *fe, nid_t leaf_id) {
    return (leaf_id < fe->lm_n) ? &fe->lm[leaf_id] : NULL;
}

uint8_t fe_touch_leaf(freq_est *fe, nid_t leaf_id, bool is_write, bool is_scan) {
    leaf_meta *m = fe_leaf(fe, leaf_id);
    if (is_scan) {
        if (m->c_scan < 255 && fe_rnd(fe) < fe->incr_thr[m->c_scan]) m->c_scan++;
    } else {
        if (m->c_tot < 255 && fe_rnd(fe) < fe->incr_thr[m->c_tot]) m->c_tot++;
        uint32_t target = is_write ? 255u : 0u;
        m->wr_ewma = (uint8_t)((m->wr_ewma * 7u + target + 4u) >> 3);
    }
    return m->c_tot;
}

double fe_key_rate(const freq_est *fe, uint8_t c) {
    if (!fe->exact) return fe_rate(fe, c);
    double p = (double)c / (fe->z_mass > 1.0 ? fe->z_mass : 1.0);
    return p > 1.0 ? 1.0 : p;
}

double fe_rate(const freq_est *fe, uint8_t c) {
    double z = fe->z_mass > 1.0 ? fe->z_mass : 1.0;
    double p = fe->count_lut[c] / z;
    return p > 1.0 ? 1.0 : p;
}

/* Lightweight miniature-simulation step for online decay-horizon selection. */
static void ms_step(freq_est *fe, uint64_t key) {
    if ((fe_mix(key ^ 0x5A17ull) & fe->ms_sample_mask) != 0) return;
    for (unsigned e = 0; e < FE_NEXP; e++) {
        ms_expert *ex = &fe->exp[e];
        int hit = -1;
        for (uint32_t i = 0; i < ex->used; i++) {
            if (ex->keys[i] == key) { hit = (int)i; break; }
        }
        if (hit >= 0) {
            if (ex->cnt[hit] < 65000) ex->cnt[hit]++;
        } else {
            ex->block_misses += 1.0;
            if (ex->used < FE_MS_SLOTS) {
                ex->keys[ex->used] = key;
                ex->cnt[ex->used] = 1;
                ex->used++;
            } else {
                /* Replace weakest of 4 sampled slots */
                uint32_t best = 0; uint16_t bc = 65535;
                for (int s = 0; s < 4; s++) {
                    uint32_t idx = (uint32_t)(fe_rnd(fe) % FE_MS_SLOTS);
                    if (ex->cnt[idx] < bc) { bc = ex->cnt[idx]; best = idx; }
                }
                ex->keys[best] = key;
                ex->cnt[best] = 1;
            }
        }
        if (--ex->decay_left == 0) {
            ex->decay_left = ex->half_life / (fe->ms_sample_mask + 1u);
            if (ex->decay_left < 32) ex->decay_left = 32;
            for (uint32_t i = 0; i < ex->used; i++) ex->cnt[i] >>= 1;
        }
    }
    if (++fe->ms_block_ops >= 256) {
        double eta = 3.0, alpha = 0.02;
        double sum = 0.0;
        for (unsigned e = 0; e < FE_NEXP; e++) {
            double loss = fe->exp[e].block_misses / 256.0;
            fe->exp[e].block_misses = 0.0;
            fe->exp[e].weight *= exp(-eta * loss);
            sum += fe->exp[e].weight;
        }
        if (sum > 0.0) {
            for (unsigned e = 0; e < FE_NEXP; e++)
                fe->exp[e].weight = (1.0 - alpha) * (fe->exp[e].weight / sum) + alpha / (double)FE_NEXP;
        }
        int best = fe->leader;
        for (unsigned e = 0; e < FE_NEXP; e++) {
            if (fe->exp[e].weight > fe->exp[best].weight + 0.05) best = (int)e;
        }
        if (best != fe->leader) {
            fe->leader = best;
            fe->epoch_len = fe->exp[best].half_life;
            if (fe->epoch_left > fe->epoch_len) fe->epoch_left = fe->epoch_len;
            fe->decay_switches++;
        }
        fe->ms_block_ops = 0;
    }
}

void fe_tick(freq_est *fe, uint64_t key, bool is_hot_hit) {
    (void)is_hot_hit;
    fe->z_mass += 1.0;
    if (fe->adapt_decay) ms_step(fe, key);
    if (--fe->epoch_left == 0) {
        fe->epoch++;
        fe->epoch_left = fe->epoch_len;
        fe->z_mass = fe->z_mass * 0.5 + 1.0;
        const unsigned k = 1u << FE_RES_SH; /* halve counts */
        for (size_t i = 0, e = sk_bytes(fe); i < e; i++)
            fe->sk[i] = fe->exact ? (uint8_t)((fe->sk[i] >> 1) & 0x77u) : fe->sk[i] > k ? (uint8_t)(fe->sk[i] - k) : 0;
        for (size_t i = 0; i < fe->lm_n; i++) {
            fe->lm[i].c_tot  = fe->lm[i].c_tot  > k ? (uint8_t)(fe->lm[i].c_tot  - k) : 0;
            fe->lm[i].c_scan = fe->lm[i].c_scan > k ? (uint8_t)(fe->lm[i].c_scan - k) : 0;
        }
        memset(fe->dk, 0, fe->dkbits / 8);
    }
}

void fe_set_saturating(freq_est *fe, bool on) {
    if (on == fe->exact) return;
    /* Two 4-bit cells per byte: twice the columns in the same memory. Call before use. */
    fe->skw = on ? fe->skw * 2 : fe->skw / 2;
    fe->exact = on;
}

uint16_t fe_epoch(const freq_est *fe)          { return fe->epoch; }
uint64_t fe_epoch_len(const freq_est *fe)      { return fe->epoch_len; }
uint64_t fe_decay_switches(const freq_est *fe) { return fe->decay_switches; }
size_t   fe_leaf_slots(const freq_est *fe)     { return fe->lm_n; }

size_t fe_dram_bytes(const freq_est *fe) {
    return sizeof(freq_est) + (fe->exp ? FE_NEXP * sizeof(ms_expert) : 0)
         + sk_bytes(fe) + fe->dkbits / 8 + fe->lm_n * sizeof(leaf_meta);
}
