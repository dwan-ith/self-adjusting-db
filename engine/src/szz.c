/* szz.c — Stratified Zip-Zip store. See szz.h. */
#include "szz.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOT_BASE   32
#define SK_ROWS    4
#define VICTIMS    8
#define META_MAGIC 0x535A5A31u          /* "SZZ1" */

/* 8 bytes per record. hidx: the key's slot in the hot-key array (hot only) */
typedef struct { uint64_t geo : 6, hot : 1, spare : 1, lc : 8, ep : 16, hidx : 32; } zmeta;
typedef struct { uint16_t n, cap; uint8_t level, pad[3]; } zhdr;

struct szz {
    nstore *ns;
    wal *w;
    szz_config cfg;
    nid_t root;
    size_t size;
    bool replaying;
    int unsynced;
    /* hot class */
    size_t hot_cap, hot_count;
    double hot_share;                               /* of the DRAM left after fixed overheads */
    bool hs_adapt; double hs_dir, hs_last;          /* hill-climbing on the hot share */
    uint64_t hs_ops, hs_reads0;
    uint64_t *hk; size_t nhk, cap_hk;                 /* hot keys, for victim sampling */
    /* frequency */
    uint8_t *sk; size_t skw;
    uint64_t *dk; size_t dkbits;                     /* doorkeeper Bloom filter (TinyLFU) */
    uint16_t sk_epoch, epoch;
    uint64_t epoch_len, epoch_left;
    uint64_t incr_thr[256];
    uint8_t res_shift, floor_est;
    uint64_t rng, ops_since_budget;
    szz_stats st;
};

typedef struct {
    uint32_t magic, vsize, band, leaf_band;
    uint64_t seed, size;
    uint32_t root, pad2;
} szz_meta;

/* ---------------- node layout ---------------- */

static inline zhdr *H(void *x) { return (zhdr *)x; }
static inline uint64_t *KEYS(void *x) { return (uint64_t *)((char *)x + 8); }
static inline zmeta *META(void *x) { return (zmeta *)(KEYS(x) + H(x)->cap); }
static inline nid_t *CHILD(void *x) { return (nid_t *)(META(x) + H(x)->cap); }
static inline uint8_t *VALS(void *x) { return (uint8_t *)(CHILD(x) + H(x)->cap + 1); }
static inline uint32_t nbytes(const szz *db, uint32_t cap) {
    return 8 + cap * 16 + (cap + 1) * 4 + cap * db->cfg.vsize;
}
#define VAL(db, x, i) (VALS(x) + (size_t)(i) * (db)->cfg.vsize)

/* move the arrays of node x from layout(oc) to layout(nc); n entries live */
static void relayout(szz *db, void *x, uint16_t oc, uint16_t nc) {
    uint32_t vs = db->cfg.vsize, n = H(x)->n;
    char *b = (char *)x;
    size_t oM = 8 + 8 * (size_t)oc, oC = 8 + 16 * (size_t)oc, oV = oC + 4 * ((size_t)oc + 1);
    size_t nM = 8 + 8 * (size_t)nc, nC = 8 + 16 * (size_t)nc, nV = nC + 4 * ((size_t)nc + 1);
    if (nc > oc) {                                    /* back to front */
        memmove(b + nV, b + oV, (size_t)n * vs);
        memmove(b + nC, b + oC, ((size_t)n + 1) * 4);
        memmove(b + nM, b + oM, (size_t)n * 8);
    } else {                                          /* front to back */
        memmove(b + nM, b + oM, (size_t)n * 8);
        memmove(b + nC, b + oC, ((size_t)n + 1) * 4);
        memmove(b + nV, b + oV, (size_t)n * vs);
    }
    H(x)->cap = nc;
}

static void *set_cap(szz *db, nid_t id, void *x, uint16_t nc) {
    uint16_t oc = H(x)->cap;
    if (nc == oc) return x;
    if (nc < oc) {
        relayout(db, x, oc, nc);
        return ns_resize(db->ns, id, nbytes(db, nc));
    }
    x = ns_resize(db->ns, id, nbytes(db, nc));
    relayout(db, x, oc, nc);
    return x;
}
static void *reserve(szz *db, nid_t id, void *x, uint32_t need) {
    if (need <= H(x)->cap) return x;
    uint32_t nc = need + need / 8 + 1;
    if (nc > 65535) nc = 65535;
    return set_cap(db, id, x, (uint16_t)nc);
}
static void *fit(szz *db, nid_t id, void *x) {
    uint32_t n = H(x)->n;
    if (H(x)->cap > n + n / 4 + 4) return set_cap(db, id, x, (uint16_t)(n + n / 8 + 1));
    return x;
}

static void *fx(szz *db, nid_t id) {
    bool cached = ns_is_cached(db->ns, id);
    /* GCLOCK weight by level: the weight is only known once the node is in
     * memory, so a miss is fixed with weight 1 and then raised */
    void *x = ns_fix(db->ns, id);
    unsigned lv = H(x)->level;
    if (lv && lv < HOT_BASE) ns_fix_w(db->ns, id, 7), ns_unfix(db->ns, id);
    db->st.nodes_visited++;
    if (!cached) { unsigned l = H(x)->level; db->st.miss_by_level[l < 15 ? l : 15]++; }
    if (H(x)->level >= HOT_BASE && !ns_is_resident_pinned(db->ns, id)) ns_set_resident(db->ns, id, true);
    return x;
}

static nid_t node_new(szz *db, uint8_t level, uint32_t cap, void **out) {
    if (cap < 2) cap = 2;
    void *x;
    nid_t id = ns_alloc(db->ns, nbytes(db, cap), &x);
    H(x)->n = 0; H(x)->cap = (uint16_t)cap; H(x)->level = level;
    CHILD(x)[0] = 0;
    if (level >= HOT_BASE) ns_set_resident(db->ns, id, true);
    *out = x;
    return id;
}

static inline int lower_bound(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) {
        int half = len >> 1;
        if (k[lo + half] < key) { lo += half + 1; len -= half + 1; }
        else len = half;
    }
    return lo;
}

/* ---------------- ranks and counters ---------------- */

static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static uint64_t rnd(szz *db) { return mix(db->rng++); }

/* geometric rank from a hash of the key: deterministic, so never logged */
static uint8_t geo_of(const szz *db, uint64_t key) {
    uint64_t x = mix(key ^ db->cfg.seed);
    uint8_t g = 0;
    while ((x & 1u) && g < 63) { g++; x >>= 1; }
    return g;
}
static inline uint8_t level_for(const szz *db, const zmeta *m) {
    unsigned g = (unsigned)m->geo, lb = db->cfg.leaf_band;
    unsigned l = g < lb ? 0 : 1 + (g - lb) / db->cfg.band;   /* leaf band, then bands of `band` */
    return (uint8_t)(l + (m->hot ? HOT_BASE : 0));
}
static inline uint8_t lc_eff(const szz *db, const zmeta *m) {
    uint32_t dec = (uint32_t)(uint16_t)(db->epoch - m->ep) << db->res_shift;
    return dec >= m->lc ? 0 : (uint8_t)(m->lc - dec);
}

static inline size_t sk_cell(const szz *db, uint64_t key, unsigned row) {
    uint64_t h = key * 0x9E3779B97F4A7C15ull + (row + 1) * 0xD6E8FEB86659FD93ull;
    h ^= h >> 32; h *= 0xD6E8FEB86659FD93ull; h ^= h >> 32;
    return (size_t)row * db->skw + (size_t)(h & (db->skw - 1));
}
static inline unsigned sk_age(const szz *db) {
    return (unsigned)(uint16_t)(db->epoch - db->sk_epoch) << db->res_shift;
}
static uint8_t sk_est(const szz *db, uint64_t key) {
    unsigned m = 255;
    for (unsigned r = 0; r < SK_ROWS; r++) { unsigned v = db->sk[sk_cell(db, key, r)]; if (v < m) m = v; }
    unsigned a = sk_age(db);
    return a >= m ? 0 : (uint8_t)(m - a);
}
static void sk_raise(szz *db, uint64_t key, unsigned c) {
    unsigned raw = c + sk_age(db);
    if (raw > 255) raw = 255;
    for (unsigned r = 0; r < SK_ROWS; r++) {
        uint8_t *v = &db->sk[sk_cell(db, key, r)];
        if (*v < raw) *v = (uint8_t)raw;
    }
}
static void sk_decay(szz *db) {
    unsigned a = sk_age(db);
    if (a) for (size_t i = 0; i < SK_ROWS * db->skw; i++) db->sk[i] = db->sk[i] > a ? (uint8_t)(db->sk[i] - a) : 0;
    db->sk_epoch = db->epoch;
}

/* ---------------- hot key index (victim sampling) ---------------- */

static zmeta *hot_meta(szz *db, uint64_t key);
static size_t side_bytes(const szz *db) {
    return ns_overhead_bytes(db->ns) + SK_ROWS * db->skw + db->cap_hk * 8 + db->dkbits / 8;
}
static uint32_t hot_add(szz *db, uint64_t key) {
    if (db->nhk == db->cap_hk) {
        db->cap_hk = db->cap_hk ? 2 * db->cap_hk : 1024;
        db->hk = (uint64_t *)realloc(db->hk, db->cap_hk * sizeof *db->hk);
        if (!db->hk) abort();
    }
    db->hk[db->nhk] = key;
    return (uint32_t)db->nhk++;
}
/* remove slot pos; the last key moves into it and its record is re-pointed */
static void hot_del(szz *db, uint32_t pos) {
    uint64_t last = db->hk[--db->nhk];
    if (pos != db->nhk) {
        db->hk[pos] = last;
        zmeta *m = hot_meta(db, last);
        if (m) m->hidx = pos;
    }
}

/* ---------------- structural core: split / merge (unzip / zip) ---------------- */

static void split(szz *db, nid_t id, uint64_t key, nid_t *L, nid_t *R) {
    if (!id) { *L = *R = 0; return; }
    void *x = fx(db, id);
    int n = H(x)->n;
    int i = lower_bound(KEYS(x), n, key);
    nid_t cl, cr;
    split(db, CHILD(x)[i], key, &cl, &cr);
    if (i == 0) { CHILD(x)[0] = cr; ns_dirty(db->ns, id); *L = cl; *R = id; return; }
    if (i == n) { CHILD(x)[n] = cl; ns_dirty(db->ns, id); *L = id; *R = cr; return; }
    int rn = n - i;
    void *r;
    nid_t rid = node_new(db, H(x)->level, (uint32_t)rn, &r);
    H(r)->n = (uint16_t)rn;
    memcpy(KEYS(r), KEYS(x) + i, (size_t)rn * 8);
    memcpy(META(r), META(x) + i, (size_t)rn * sizeof(zmeta));
    memcpy(VALS(r), VAL(db, x, i), (size_t)rn * db->cfg.vsize);
    CHILD(r)[0] = cr;
    memcpy(CHILD(r) + 1, CHILD(x) + i + 1, (size_t)rn * sizeof(nid_t));
    H(x)->n = (uint16_t)i;
    CHILD(x)[i] = cl;
    ns_dirty(db->ns, id);
    fit(db, id, x);
    *L = id; *R = rid;
}

static nid_t merge(szz *db, nid_t a, nid_t b) {
    if (!a) return b;
    if (!b) return a;
    void *xa = fx(db, a), *xb = fx(db, b);
    if (H(xa)->level > H(xb)->level) {
        nid_t c = merge(db, CHILD(xa)[H(xa)->n], b);
        CHILD(xa)[H(xa)->n] = c; ns_dirty(db->ns, a);
        return a;
    }
    if (H(xb)->level > H(xa)->level) {
        nid_t c = merge(db, a, CHILD(xb)[0]);
        CHILD(xb)[0] = c; ns_dirty(db->ns, b);
        return b;
    }
    nid_t mid = merge(db, CHILD(xa)[H(xa)->n], CHILD(xb)[0]);
    uint16_t an = H(xa)->n, bn = H(xb)->n;
    xa = reserve(db, a, xa, (uint32_t)an + bn);
    memcpy(KEYS(xa) + an, KEYS(xb), (size_t)bn * 8);
    memcpy(META(xa) + an, META(xb), (size_t)bn * sizeof(zmeta));
    memcpy(VAL(db, xa, an), VALS(xb), (size_t)bn * db->cfg.vsize);
    CHILD(xa)[an] = mid;
    memcpy(CHILD(xa) + an + 1, CHILD(xb) + 1, (size_t)bn * sizeof(nid_t));
    H(xa)->n = (uint16_t)(an + bn);
    ns_dirty(db->ns, a);
    ns_free(db->ns, b);
    return a;
}

static void set_slot(szz *db, nid_t owner, int idx, nid_t v) {
    if (!owner) { db->root = v; return; }
    void *o = fx(db, owner);
    CHILD(o)[idx] = v;
    ns_dirty(db->ns, owner);
}

static void insert_meta(szz *db, uint64_t key, const void *val, zmeta m) {
    uint8_t lvl = level_for(db, &m);
    nid_t owner = 0, x = db->root; int oidx = 0;
    void *xb = NULL;
    while (x) {
        xb = fx(db, x);
        if (H(xb)->level <= lvl) break;
        int i = lower_bound(KEYS(xb), H(xb)->n, key);
        owner = x; oidx = i;
        x = CHILD(xb)[i];
    }
    if (x && H(xb)->level == lvl) {
        int i = lower_bound(KEYS(xb), H(xb)->n, key);
        nid_t cl, cr;
        split(db, CHILD(xb)[i], key, &cl, &cr);
        xb = reserve(db, x, xb, (uint32_t)H(xb)->n + 1);
        int n = H(xb)->n;
        memmove(KEYS(xb) + i + 1, KEYS(xb) + i, (size_t)(n - i) * 8);
        memmove(META(xb) + i + 1, META(xb) + i, (size_t)(n - i) * sizeof(zmeta));
        memmove(VAL(db, xb, i + 1), VAL(db, xb, i), (size_t)(n - i) * db->cfg.vsize);
        memmove(CHILD(xb) + i + 2, CHILD(xb) + i + 1, (size_t)(n - i) * sizeof(nid_t));
        KEYS(xb)[i] = key; META(xb)[i] = m;
        memcpy(VAL(db, xb, i), val, db->cfg.vsize);
        CHILD(xb)[i] = cl; CHILD(xb)[i + 1] = cr;
        H(xb)->n = (uint16_t)(n + 1);
        ns_dirty(db->ns, x);
        return;
    }
    void *yb;
    nid_t y = node_new(db, lvl, 1, &yb);
    nid_t cl, cr;
    split(db, x, key, &cl, &cr);
    H(yb)->n = 1;
    KEYS(yb)[0] = key; META(yb)[0] = m;
    memcpy(VAL(db, yb, 0), val, db->cfg.vsize);
    CHILD(yb)[0] = cl; CHILD(yb)[1] = cr;
    set_slot(db, owner, oidx, y);
}

static bool erase_meta(szz *db, uint64_t key, void *val, zmeta *mo) {
    nid_t owner = 0, x = db->root; int oidx = 0, i = 0;
    void *xb = NULL;
    while (x) {
        xb = fx(db, x);
        i = lower_bound(KEYS(xb), H(xb)->n, key);
        if (i < H(xb)->n && KEYS(xb)[i] == key) break;
        owner = x; oidx = i;
        x = CHILD(xb)[i];
    }
    if (!x) return false;
    if (val) memcpy(val, VAL(db, xb, i), db->cfg.vsize);
    if (mo) *mo = META(xb)[i];
    nid_t mg = merge(db, CHILD(xb)[i], CHILD(xb)[i + 1]);
    int n = H(xb)->n;
    memmove(KEYS(xb) + i, KEYS(xb) + i + 1, (size_t)(n - i - 1) * 8);
    memmove(META(xb) + i, META(xb) + i + 1, (size_t)(n - i - 1) * sizeof(zmeta));
    memmove(VAL(db, xb, i), VAL(db, xb, i + 1), (size_t)(n - i - 1) * db->cfg.vsize);
    memmove(CHILD(xb) + i + 1, CHILD(xb) + i + 2, (size_t)(n - i - 1) * sizeof(nid_t));
    CHILD(xb)[i] = mg;
    H(xb)->n = (uint16_t)(n - 1);
    ns_dirty(db->ns, x);
    if (H(xb)->n == 0) { nid_t c = CHILD(xb)[0]; ns_free(db->ns, x); set_slot(db, owner, oidx, c); }
    else fit(db, x, xb);
    return true;
}

/* ---------------- tier migration ---------------- */

static void move_tier(szz *db, uint64_t key, uint8_t hot, uint8_t lc) {
    uint8_t *val = (uint8_t *)malloc(db->cfg.vsize);
    zmeta m;
    if (!val) abort();
    if (!erase_meta(db, key, val, &m)) { free(val); return; }
    if (m.hot) hot_del(db, (uint32_t)m.hidx);
    m.hot = hot; m.lc = lc; m.ep = db->epoch; m.hidx = 0;
    if (hot) m.hidx = hot_add(db, key);
    insert_meta(db, key, val, m);
    free(val);
    if (hot) { db->hot_count++; db->st.promotions++; }
    else { db->hot_count--; db->st.demotions++; }
}

/* find the metadata of a hot key: it lives in the DRAM top of the tree */
static zmeta *hot_meta(szz *db, uint64_t key) {
    nid_t x = db->root;
    while (x) {
        void *xb = fx(db, x);
        if (H(xb)->level < HOT_BASE) return NULL;
        int i = lower_bound(KEYS(xb), H(xb)->n, key);
        if (i < H(xb)->n && KEYS(xb)[i] == key) return &META(xb)[i];
        x = CHILD(xb)[i];
    }
    return NULL;
}

static void try_admit(szz *db, uint64_t key, uint8_t c) {
    if (!db->hot_cap || c < 2) return;
    if (db->hot_count < db->hot_cap) { move_tier(db, key, 1, c); return; }
    if (c <= db->floor_est || !db->nhk) return;
    db->st.admission_tests++;
    uint64_t victim = 0; unsigned best = 256;
    for (int v = 0; v < VICTIMS; v++) {
        uint64_t k = db->hk[rnd(db) % db->nhk];
        zmeta *m = hot_meta(db, k);
        unsigned e = m ? lc_eff(db, m) : 0;
        if (e < best) { best = e; victim = k; }
    }
    db->floor_est = (uint8_t)(best > 255 ? 255 : best);
    /* hysteresis: beat the victim by half a doubling, so near-ties do not
     * swap back and forth (each swap rewrites cold nodes, Thm 5) */
    if (c <= best + (1u << db->res_shift) / 2) return;
    zmeta *vm = hot_meta(db, victim);
    uint8_t vc = vm ? lc_eff(db, vm) : 0;
    move_tier(db, victim, 0, 0);
    sk_raise(db, victim, vc);                 /* hand its count back to the sketch */
    move_tier(db, key, 1, c);
}

static void refresh_budget(szz *db) {
    size_t side = side_bytes(db);
    ns_set_budget(db->ns, db->cfg.budget > side ? db->cfg.budget - side : 0);
}

static void demote_weakest(szz *db) {
    uint64_t victim = 0; unsigned best = 256;
    for (int v = 0; v < VICTIMS; v++) {
        uint64_t k = db->hk[rnd(db) % db->nhk];
        zmeta *m = hot_meta(db, k);
        unsigned e = m ? lc_eff(db, m) : 0;
        if (e < best) { best = e; victim = k; }
    }
    move_tier(db, victim, 0, 0);
    sk_raise(db, victim, best > 255 ? 255 : best);
}

/* keep the pinned hot tier within its byte target: the record capacity
 * follows the measured bytes per hot record */
static void rebalance_hot(szz *db) {
    if (db->hot_share <= 0) return;
    size_t side = side_bytes(db);
    size_t avail = db->cfg.budget > side ? db->cfg.budget - side : 0;
    size_t target = (size_t)(db->hot_share * (double)avail);
    size_t pin = ns_pinned_bytes(db->ns);
    if (db->hot_count >= 64 && pin) {
        double per = (double)pin / (double)db->hot_count;
        size_t cap = (size_t)((double)target / per);
        if (cap > db->hot_cap + db->hot_cap / 16 + 1) cap = db->hot_cap + db->hot_cap / 16 + 1;  /* grow slowly */
        db->hot_cap = cap;
    }
    while (db->hot_count > db->hot_cap && db->nhk) demote_weakest(db);
    if (!db->cfg.half_life && db->hot_cap) { db->epoch_len = 10 * db->hot_cap; if (db->epoch_len < 4096) db->epoch_len = 4096; }
}

/* Hill-climb the hot/cold DRAM split on measured cold reads per op. A
 * record-granular hot tier wins when hot keys are scattered; a page cache
 * wins when they are clustered (a hot key range). Every window the share
 * moves one step; if cold reads per op got worse, the direction flips. */
#define HS_STEP 0.1
static void adapt_share(szz *db) {
    uint64_t reads = ns_get_stats(db->ns)->reads;
    double rate = (double)(reads - db->hs_reads0) / (double)db->hs_ops;
    if (db->hs_last >= 0 && rate > db->hs_last * 1.02) db->hs_dir = -db->hs_dir;
    db->hs_last = rate;
    double sh = db->hot_share + db->hs_dir * HS_STEP;
    if (sh < 0.1) { sh = 0.1; db->hs_dir = HS_STEP > 0 ? 1 : -1; }
    if (sh > 0.9) { sh = 0.9; db->hs_dir = -1; }
    db->hot_share = sh;
    db->hs_ops = 0;
    db->hs_reads0 = ns_get_stats(db->ns)->reads;
}

static void tick(szz *db) {
    if (--db->epoch_left == 0) {
        db->epoch++;
        db->epoch_left = db->epoch_len;
        sk_decay(db);
        if (db->dk) memset(db->dk, 0, db->dkbits / 8);
        unsigned k = 1u << db->res_shift;
        db->floor_est = db->floor_est > k ? (uint8_t)(db->floor_est - k) : 0;
    }
    if (db->hs_adapt && ++db->hs_ops >= (db->epoch_len > 65536 ? db->epoch_len : 65536)) adapt_share(db);
    if (++db->ops_since_budget >= 4096) { db->ops_since_budget = 0; rebalance_hot(db); refresh_budget(db); }
}

/* record one access to the key at x[i]; may migrate it */
/* Doorkeeper (Einziger et al., TinyLFU): a key's first access in a window
 * only sets two bits here; the sketch counts from the second access on.
 * One-hit wonders never reach the sketch, so it stays sparse. */
static bool dk_seen_or_set(szz *db, uint64_t key) {
    if (!db->dk) return true;
    uint64_t h = mix(key ^ 0xD00Bull);
    size_t a = (size_t)(h & (db->dkbits - 1)), b = (size_t)((h >> 32) & (db->dkbits - 1));
    bool seen = (db->dk[a >> 6] >> (a & 63) & 1) && (db->dk[b >> 6] >> (b & 63) & 1);
    db->dk[a >> 6] |= 1ull << (a & 63);
    db->dk[b >> 6] |= 1ull << (b & 63);
    return seen;
}

static void access_key(szz *db, nid_t x, void *xb, int i, uint64_t key) {
    zmeta *m = &META(xb)[i];
    uint8_t c;
    uint64_t r = rnd(db);
    if (m->hot) {
        c = lc_eff(db, m);
        if (c < 255 && r < db->incr_thr[c]) { m->lc = (uint8_t)(c + 1); m->ep = db->epoch; ns_dirty(db->ns, x); }
        return;                               /* DRAM write only */
    }
    if (!dk_seen_or_set(db, key)) return;      /* first touch in this window */
    c = sk_est(db, key);
    if (c < 255 && r < db->incr_thr[c]) { c++; sk_raise(db, key, c); }
    try_admit(db, key, c);
}

/* ---------------- public API ---------------- */

bool szz_get(szz *db, uint64_t key, void *out) {
    db->st.gets++;
    nid_t x = db->root;
    bool found = false;
    while (x) {
        void *xb = fx(db, x);
        int i = lower_bound(KEYS(xb), H(xb)->n, key);
        if (i < H(xb)->n && KEYS(xb)[i] == key) {
            if (out) memcpy(out, VAL(db, xb, i), db->cfg.vsize);
            access_key(db, x, xb, i, key);
            found = true;
            break;
        }
        x = CHILD(xb)[i];
    }
    tick(db);
    ns_unfix_all(db->ns);
    return found;
}

static void logged(szz *db, int op, uint64_t key, const void *val) {
    if (!db->w || db->replaying) return;
    wal_append(db->w, op, key, val, op == WAL_PUT ? db->cfg.vsize : 0);
    if (++db->unsynced >= db->cfg.sync_every) { wal_commit(db->w); db->unsynced = 0; }
}

void szz_put(szz *db, uint64_t key, const void *val) {
    db->st.puts++;
    logged(db, WAL_PUT, key, val);
    nid_t x = db->root;
    while (x) {
        void *xb = fx(db, x);
        int i = lower_bound(KEYS(xb), H(xb)->n, key);
        if (i < H(xb)->n && KEYS(xb)[i] == key) {
            memcpy(VAL(db, xb, i), val, db->cfg.vsize);
            ns_dirty(db->ns, x);
            if (!db->replaying) access_key(db, x, xb, i, key);
            tick(db);
            ns_unfix_all(db->ns);
            return;
        }
        x = CHILD(xb)[i];
    }
    zmeta m = {0};
    m.geo = geo_of(db, key); m.ep = db->epoch;
    insert_meta(db, key, val, m);
    db->size++;
    tick(db);
    ns_unfix_all(db->ns);
}

bool szz_del(szz *db, uint64_t key) {
    db->st.dels++;
    logged(db, WAL_DEL, key, NULL);
    zmeta m;
    bool ok = erase_meta(db, key, NULL, &m);
    if (ok) {
        db->size--;
        if (m.hot) { db->hot_count--; hot_del(db, (uint32_t)m.hidx); }
    }
    ns_unfix_all(db->ns);
    return ok;
}

static bool scan_rec(szz *db, nid_t id, uint64_t lo, uint64_t hi, szz_scan_fn fn, void *ctx, size_t *cnt) {
    if (!id) return true;
    void *x = fx(db, id);
    int n = H(x)->n;
    bool go = true;
    for (int i = lower_bound(KEYS(x), n, lo); go; i++) {
        if (!scan_rec(db, CHILD(x)[i], lo, hi, fn, ctx, cnt)) { go = false; break; }
        if (i == n || KEYS(x)[i] > hi) break;
        (*cnt)++;
        if (!fn(ctx, KEYS(x)[i], VAL(db, x, i))) { go = false; break; }
    }
    ns_unfix(db->ns, id);                     /* a long scan must not pin everything */
    return go;
}

size_t szz_scan(szz *db, uint64_t lo, uint64_t hi, szz_scan_fn fn, void *ctx) {
    db->st.scans++;
    size_t cnt = 0;
    scan_rec(db, db->root, lo, hi, fn, ctx, &cnt);
    ns_unfix_all(db->ns);
    return cnt;
}

/* ---------------- open / close / checkpoint ---------------- */

static void build_incr(szz *db) {
    for (int c = 0; c < 256; c++) {
        double e = (double)c / (double)(1u << db->res_shift);
        db->incr_thr[c] = e <= 0 ? UINT64_MAX : e >= 63 ? 0 : (uint64_t)ldexp(exp2(-e), 64);
    }
}

static void replay_apply(void *ctx, int op, uint64_t key, const void *p, uint32_t len) {
    szz *db = (szz *)ctx;
    if (op == WAL_PUT && len == db->cfg.vsize) szz_put(db, key, p);
    else if (op == WAL_DEL) szz_del(db, key);
}

/* rebuild the hot-key index from the hot (top) part of the tree */
static void rebuild_hot(szz *db, nid_t id) {
    if (!id) return;
    void *x = fx(db, id);
    if (H(x)->level < HOT_BASE) return;
    for (int i = 0; i <= H(x)->n; i++) {
        rebuild_hot(db, CHILD(x)[i]);
        if (i < H(x)->n && META(x)[i].hot) { db->hot_count++; META(x)[i].hidx = hot_add(db, KEYS(x)[i]); }
    }
}

static char *suffixed(const char *p, const char *suf) {
    char *s = (char *)malloc(strlen(p) + strlen(suf) + 1);
    if (!s) abort();
    strcpy(s, p); strcat(s, suf);
    return s;
}

szz *szz_open(const char *path, const szz_config *cfg, bool create) {
    szz *db = (szz *)calloc(1, sizeof *db);
    if (!db) abort();
    db->cfg = *cfg;
    if (!db->cfg.band) db->cfg.band = 5;
    if (!db->cfg.leaf_band) db->cfg.leaf_band = db->cfg.band;
    if (db->cfg.sync_every < 1) db->cfg.sync_every = 1;
    db->res_shift = 2;
    build_incr(db);
    db->rng = cfg->seed ? cfg->seed : 0x5EEDull;
    char *dp = suffixed(path, ".db"), *wp = suffixed(path, ".wal");
    void *meta = NULL; size_t ml = 0; uint64_t ck_lsn = 0;
    db->ns = ns_open(dp, cfg->budget, create, &meta, &ml, &ck_lsn);
    if (!db->ns) { free(dp); free(wp); free(db); return NULL; }
    if (meta && ml == sizeof(szz_meta)) {
        szz_meta zm; memcpy(&zm, meta, sizeof zm);
        if (zm.magic == META_MAGIC) {
            db->root = zm.root; db->size = zm.size;
            db->cfg.vsize = zm.vsize; db->cfg.band = zm.band; db->cfg.seed = zm.seed;
            db->cfg.leaf_band = zm.leaf_band ? zm.leaf_band : zm.band;
        }
    }
    free(meta);
    db->skw = 64;
    db->sk = (uint8_t *)calloc(SK_ROWS * db->skw, 1);
    db->epoch_len = cfg->half_life >= 1 ? (uint64_t)cfg->half_life : 1u << 20;
    db->epoch_left = db->epoch_len;
    rebuild_hot(db, db->root);
    ns_unfix_all(db->ns);
    if (cfg->use_wal) {
        db->w = wal_open(wp, create);
        if (!create && db->w) {
            db->replaying = true;
            wal_replay(db->w, ck_lsn, replay_apply, db);
            db->replaying = false;
        }
    }
    free(dp); free(wp);
    szz_reset_stats(db);
    return db;
}

void szz_set_hot_capacity(szz *db, size_t records) {
    db->hot_cap = records;
    size_t w = 64;
    while (w < 2 * records) w <<= 1;
    if (w != db->skw) {
        free(db->sk);
        db->skw = w;
        db->sk = (uint8_t *)calloc(SK_ROWS * w, 1);
        if (!db->sk) abort();
        db->sk_epoch = db->epoch;
    }
    /* doorkeeper: ~40 bits per hot record (a window of 10 x capacity accesses) */
    size_t bits = 4096;
    while (bits < 40 * (records ? records : 1)) bits <<= 1;
    if (bits != db->dkbits) {
        free(db->dk);
        db->dkbits = bits;
        db->dk = (uint64_t *)calloc(bits / 64, 8);
        if (!db->dk) abort();
    }
    /* default decay window = 10 x capacity accesses (TinyLFU's sample size) */
    if (!db->cfg.half_life) {
        db->epoch_len = 10 * (records ? records : 1);
        if (db->epoch_len < 4096) db->epoch_len = 4096;
        db->epoch_left = db->epoch_len;
    }
    refresh_budget(db);
}

void szz_set_adaptive_share(szz *db, bool on) {
    db->hs_adapt = on; db->hs_dir = -1; db->hs_last = -1; db->hs_ops = 0;
    db->hs_reads0 = ns_get_stats(db->ns)->reads;
}
double szz_hot_share(const szz *db) { return db->hot_share; }

void szz_set_hot_share(szz *db, double share, double est_per_record) {
    db->hot_share = share;
    size_t side = side_bytes(db);
    size_t avail = db->cfg.budget > side ? db->cfg.budget - side : 0;
    szz_set_hot_capacity(db, (size_t)(share * (double)avail / est_per_record));
    rebalance_hot(db);
}

void szz_checkpoint(szz *db) {
    if (db->w) wal_commit(db->w);
    szz_meta zm = {META_MAGIC, db->cfg.vsize, db->cfg.band, db->cfg.leaf_band, db->cfg.seed, db->size, db->root, 0};
    ns_checkpoint(db->ns, &zm, sizeof zm, db->w ? wal_lsn(db->w) : 0);
    if (db->w) wal_truncate(db->w);
}

void szz_commit(szz *db) { if (db->w) { wal_commit(db->w); db->unsynced = 0; } }

static void free_db(szz *db) {
    ns_close(db->ns);
    if (db->w) wal_close(db->w);
    free(db->hk); free(db->sk); free(db->dk);
    free(db);
}
void szz_close(szz *db) { szz_checkpoint(db); free_db(db); }
void szz_crash(szz *db) { free_db(db); }   /* uncommitted log records are lost */

size_t szz_hot_capacity(const szz *db) { return db->hot_cap; }
size_t szz_hot_count(const szz *db) { return db->hot_count; }
size_t szz_size(const szz *db) { return db->size; }
size_t szz_dram_bytes(const szz *db) {
    return ns_resident_bytes(db->ns) + side_bytes(db);
}
const szz_stats *szz_get_stats(const szz *db) { return &db->st; }
nstore *szz_store(szz *db) { return db->ns; }
void szz_reset_stats(szz *db) { memset(&db->st, 0, sizeof db->st); ns_reset_stats(db->ns); }

/* ---------------- validation (test only: reads every page) ---------------- */

typedef struct { bool ok; size_t keys, hot; } vstate;

static void vrec(szz *db, nid_t id, bool has_lo, uint64_t lo, bool has_hi, uint64_t hi, unsigned plevel, vstate *v) {
    if (!id) return;
    void *x = fx(db, id);
    int n = H(x)->n;
    if (n == 0 || n > H(x)->cap || H(x)->level >= plevel) v->ok = false;
    if ((H(x)->level >= HOT_BASE) != ns_is_resident_pinned(db->ns, id)) v->ok = false;
    for (int i = 0; i < n; i++) {
        uint64_t k = KEYS(x)[i];
        if (i && KEYS(x)[i - 1] >= k) v->ok = false;
        if ((has_lo && k <= lo) || (has_hi && k >= hi)) v->ok = false;
        if (level_for(db, &META(x)[i]) != H(x)->level) v->ok = false;
        if (META(x)[i].geo != geo_of(db, k)) v->ok = false;
        if (META(x)[i].hot) {
            v->hot++;
            if (META(x)[i].hidx >= db->nhk || db->hk[META(x)[i].hidx] != k) v->ok = false;
        }
    }
    v->keys += (size_t)n;
    unsigned lvl = H(x)->level;
    for (int i = 0; i <= n; i++) {
        nid_t c = CHILD(x)[i];
        bool hl = i > 0, hh = i < n;
        uint64_t l = hl ? KEYS(x)[i - 1] : lo, h = hh ? KEYS(x)[i] : hi;
        vrec(db, c, hl || has_lo, hl ? l : lo, hh || has_hi, hh ? h : hi, lvl, v);
    }
    ns_unfix(db->ns, id);
}

bool szz_validate(szz *db) {
    vstate v = {true, 0, 0};
    vrec(db, db->root, false, 0, false, 0, 1u << 30, &v);
    ns_unfix_all(db->ns);
    return v.ok && v.keys == db->size && v.hot == db->hot_count && v.hot == db->nhk
           && db->hot_count <= (db->hot_cap ? db->hot_cap : db->hot_count) && ns_validate(db->ns);
}
