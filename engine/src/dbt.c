/* dbt.c — disk B+-tree baseline and 2-Tree re-implementation. See dbt.h. */
#include "dbt.h"
#include "wal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NODE_BYTES (4096u - 16)                 /* 4 KB pages incl. the store header */
#define DBT_MAGIC 0x44425431u

typedef struct { uint16_t n; uint8_t leaf, pad; uint32_t next; } bhdr;

struct dbt {
    nstore *ns;
    wal *w;
    uint32_t vs, lcap, icap;
    nid_t root;
    size_t size;
    int height, unsynced, sync_every;
    bool replaying, pin_inner;
    nid_t last_leaf; int last_n;
};

typedef struct { uint32_t magic, vs; uint32_t root, height; uint64_t size; } dbt_meta;

static inline bhdr *BH(void *x) { return (bhdr *)x; }
static inline uint64_t *BK(void *x) { return (uint64_t *)((char *)x + 8); }
static inline uint8_t *LV(const dbt *t, void *x, int i) { return (uint8_t *)(BK(x) + t->lcap) + (size_t)i * t->vs; }
static inline nid_t *IC(const dbt *t, void *x) { return (nid_t *)(BK(x) + t->icap); }

static inline int lb(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) { int h = len >> 1; if (k[lo + h] < key) { lo += h + 1; len -= h + 1; } else len = h; }
    return lo;
}

static nid_t bnew(dbt *t, bool leaf, void **out) {
    void *x;
    nid_t id = ns_alloc(t->ns, NODE_BYTES, &x);
    BH(x)->n = 0; BH(x)->leaf = leaf; BH(x)->next = 0;
    if (!leaf && t->pin_inner) ns_set_resident(t->ns, id, true);
    *out = x;
    return id;
}

static char *suffixed(const char *p, const char *suf) {
    char *s = (char *)malloc(strlen(p) + strlen(suf) + 1);
    if (!s) abort();
    strcpy(s, p); strcat(s, suf);
    return s;
}

static void replay_apply(void *ctx, int op, uint64_t key, const void *p, uint32_t len) {
    dbt *t = (dbt *)ctx;
    if (op == WAL_PUT && len == t->vs) dbt_put(t, key, p);
    else if (op == WAL_DEL) dbt_del(t, key);
}

dbt *dbt_open(const char *path, uint32_t vsize, size_t budget, bool use_wal, int sync_every, bool create) {
    dbt *t = (dbt *)calloc(1, sizeof *t);
    if (!t) abort();
    char *dp = suffixed(path, ".db"), *wp = suffixed(path, ".wal");
    void *meta = NULL; size_t ml = 0; uint64_t ck = 0;
    t->ns = ns_open(dp, budget, create, &meta, &ml, &ck);
    t->vs = vsize;
    if (meta && ml == sizeof(dbt_meta)) {
        dbt_meta m; memcpy(&m, meta, sizeof m);
        if (m.magic == DBT_MAGIC) { t->root = m.root; t->height = (int)m.height; t->size = m.size; t->vs = m.vs; }
    }
    free(meta);
    t->lcap = (NODE_BYTES - 8) / (8 + t->vs);
    t->icap = (NODE_BYTES - 8 - 4) / 12;
    t->sync_every = sync_every < 1 ? 1 : sync_every;
    if (!t->root) { void *x; t->root = bnew(t, true, &x); t->height = 1; ns_unfix_all(t->ns); }
    if (use_wal) {
        t->w = wal_open(wp, create);
        if (!create) { t->replaying = true; wal_replay(t->w, ck, replay_apply, t); t->replaying = false; }
    }
    free(dp); free(wp);
    ns_reset_stats(t->ns);
    return t;
}

static void logged(dbt *t, int op, uint64_t key, const void *val) {
    if (!t->w || t->replaying) return;
    wal_append(t->w, op, key, val, op == WAL_PUT ? t->vs : 0);
    if (++t->unsynced >= t->sync_every) { wal_commit(t->w); t->unsynced = 0; }
}

void dbt_checkpoint(dbt *t) {
    if (t->w) wal_commit(t->w);
    dbt_meta m = {DBT_MAGIC, t->vs, t->root, (uint32_t)t->height, t->size};
    ns_checkpoint(t->ns, &m, sizeof m, t->w ? wal_lsn(t->w) : 0);
    if (t->w) wal_truncate(t->w);
}
void dbt_crash(dbt *t) { ns_close(t->ns); if (t->w) wal_close(t->w); free(t); }
void dbt_close(dbt *t) { dbt_checkpoint(t); dbt_crash(t); }

/* descend to the leaf for key */
static nid_t find_leaf(dbt *t, uint64_t key, void **leaf) {
    nid_t id = t->root;
    void *x = ns_fix(t->ns, id);
    while (!BH(x)->leaf) {
        /* same GCLOCK rule as szz: inner pages outlive leaves */
        ns_fix_w(t->ns, id, 3); ns_unfix(t->ns, id);
        int i = lb(BK(x), BH(x)->n, key);
        if (i < BH(x)->n && BK(x)[i] == key) i++;
        id = IC(t, x)[i];
        x = ns_fix(t->ns, id);
    }
    *leaf = x;
    t->last_leaf = id; t->last_n = BH(x)->n;
    return id;
}
void dbt_last_leaf(const dbt *t, nid_t *id, int *n) { *id = t->last_leaf; *n = t->last_n; }

bool dbt_iter_leaf_buf(const dbt *t, const void *buf, dbt_scan_fn fn, void *ctx) {
    void *x = (void *)buf;
    if (!x || !BH(x)->leaf) return false;
    int n = BH(x)->n;
    for (int i = 0; i < n; i++) {
        if (!fn(ctx, BK(x)[i], LV(t, x, i))) break;
    }
    return true;
}

bool dbt_get(dbt *t, uint64_t key, void *out) {
    void *x;
    find_leaf(t, key, &x);
    int i = lb(BK(x), BH(x)->n, key);
    bool f = i < BH(x)->n && BK(x)[i] == key;
    if (f && out) memcpy(out, LV(t, x, i), t->vs);
    ns_unfix_all(t->ns);
    return f;
}

static nid_t ins(dbt *t, nid_t id, uint64_t key, const void *val, uint64_t *sep, bool *dup) {
    void *x = ns_fix(t->ns, id);
    int n = BH(x)->n;
    if (BH(x)->leaf) {
        int i = lb(BK(x), n, key);
        if (i < n && BK(x)[i] == key) {
            memcpy(LV(t, x, i), val, t->vs);
            ns_dirty(t->ns, id);
            t->last_leaf = id; t->last_n = n;
            *dup = true;
            return 0;
        }
        ns_dirty(t->ns, id);
        if ((uint32_t)n < t->lcap) {
            memmove(BK(x) + i + 1, BK(x) + i, (size_t)(n - i) * 8);
            memmove(LV(t, x, i + 1), LV(t, x, i), (size_t)(n - i) * t->vs);
            BK(x)[i] = key; memcpy(LV(t, x, i), val, t->vs); BH(x)->n++;
            t->last_leaf = id; t->last_n = BH(x)->n;
            return 0;
        }
        void *r; nid_t rid = bnew(t, true, &r);
        int left = (n + 1) / 2;
        /* move upper half, then place the key */
        int rn = n - left;
        memcpy(BK(r), BK(x) + left, (size_t)rn * 8);
        memcpy(LV(t, r, 0), LV(t, x, left), (size_t)rn * t->vs);
        BH(r)->n = (uint16_t)rn; BH(x)->n = (uint16_t)left;
        BH(r)->next = BH(x)->next; BH(x)->next = rid;
        void *tgt = i <= left ? x : r;
        int j = i <= left ? i : i - left, m = BH(tgt)->n;
        memmove(BK(tgt) + j + 1, BK(tgt) + j, (size_t)(m - j) * 8);
        memmove(LV(t, tgt, j + 1), LV(t, tgt, j), (size_t)(m - j) * t->vs);
        BK(tgt)[j] = key; memcpy(LV(t, tgt, j), val, t->vs); BH(tgt)->n++;
        t->last_leaf = (i <= left) ? id : rid;
        t->last_n = BH(tgt)->n;
        *sep = BK(r)[0];
        return rid;
    }
    int i = lb(BK(x), n, key);
    if (i < n && BK(x)[i] == key) i++;
    uint64_t cs;
    nid_t cr = ins(t, IC(t, x)[i], key, val, &cs, dup);
    if (!cr) return 0;
    ns_dirty(t->ns, id);
    if ((uint32_t)n < t->icap) {
        memmove(BK(x) + i + 1, BK(x) + i, (size_t)(n - i) * 8);
        memmove(IC(t, x) + i + 2, IC(t, x) + i + 1, (size_t)(n - i) * sizeof(nid_t));
        BK(x)[i] = cs; IC(t, x)[i + 1] = cr; BH(x)->n++;
        return 0;
    }
    /* split a full inner node: build the n+1 keys / n+2 children, push up the middle */
    uint64_t *k = (uint64_t *)malloc(((size_t)n + 1) * 8);
    nid_t *c = (nid_t *)malloc(((size_t)n + 2) * sizeof(nid_t));
    if (!k || !c) abort();
    memcpy(k, BK(x), (size_t)i * 8); k[i] = cs; memcpy(k + i + 1, BK(x) + i, (size_t)(n - i) * 8);
    memcpy(c, IC(t, x), ((size_t)i + 1) * sizeof(nid_t)); c[i + 1] = cr;
    memcpy(c + i + 2, IC(t, x) + i + 1, (size_t)(n - i) * sizeof(nid_t));
    int mid = (n + 1) / 2;
    void *r; nid_t rid = bnew(t, false, &r);
    BH(x)->n = (uint16_t)mid;
    memcpy(BK(x), k, (size_t)mid * 8); memcpy(IC(t, x), c, ((size_t)mid + 1) * sizeof(nid_t));
    BH(r)->n = (uint16_t)(n - mid);
    memcpy(BK(r), k + mid + 1, (size_t)(n - mid) * 8);
    memcpy(IC(t, r), c + mid + 1, ((size_t)(n - mid) + 1) * sizeof(nid_t));
    *sep = k[mid];
    free(k); free(c);
    return rid;
}

void dbt_put(dbt *t, uint64_t key, const void *val) {
    logged(t, WAL_PUT, key, val);
    uint64_t sep; bool dup = false;
    nid_t r = ins(t, t->root, key, val, &sep, &dup);
    if (r) {
        void *x; nid_t nr = bnew(t, false, &x);
        BH(x)->n = 1; BK(x)[0] = sep; IC(t, x)[0] = t->root; IC(t, x)[1] = r;
        t->root = nr; t->height++;
    }
    if (!dup) t->size++;
    ns_unfix_all(t->ns);
}

bool dbt_del(dbt *t, uint64_t key) {
    logged(t, WAL_DEL, key, NULL);
    void *x;
    nid_t id = find_leaf(t, key, &x);
    int n = BH(x)->n, i = lb(BK(x), n, key);
    bool f = i < n && BK(x)[i] == key;
    if (f) {
        memmove(BK(x) + i, BK(x) + i + 1, (size_t)(n - i - 1) * 8);
        memmove(LV(t, x, i), LV(t, x, i + 1), (size_t)(n - i - 1) * t->vs);
        BH(x)->n--;
        ns_dirty(t->ns, id);
        t->size--;
    }
    ns_unfix_all(t->ns);
    return f;
}

size_t dbt_scan(dbt *t, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx) {
    void *x;
    nid_t id = find_leaf(t, lo, &x);
    size_t cnt = 0;
    for (;;) {
        int n = BH(x)->n;
        for (int i = lb(BK(x), n, lo); i < n; i++) {
            if (BK(x)[i] > hi) goto done;
            cnt++;
            if (!fn(ctx, BK(x)[i], LV(t, x, i))) goto done;
        }
        nid_t nx = BH(x)->next;
        ns_unfix(t->ns, id);
        if (!nx) break;
        id = nx;
        x = ns_fix(t->ns, id);
    }
done:
    ns_unfix_all(t->ns);
    return cnt;
}

/* Pin (or unpin) every inner node: the standard configuration of a
 * buffer-managed B+-tree, whose inner levels are ~0.5% of the data and
 * stay resident. Leaves are never touched (depth decides, not a read). */
static void pin_rec(dbt *t, nid_t id, int depth, bool on) {
    void *x = ns_fix(t->ns, id);
    int n = BH(x)->n;
    nid_t *c = (nid_t *)malloc(((size_t)n + 1) * sizeof(nid_t));
    if (!c) abort();
    memcpy(c, IC(t, x), ((size_t)n + 1) * sizeof(nid_t));
    ns_set_resident(t->ns, id, on);
    ns_unfix(t->ns, id);
    if (depth + 2 < t->height)
        for (int i = 0; i <= n; i++) pin_rec(t, c[i], depth + 1, on);
    free(c);
}
void dbt_pin_inner(dbt *t, bool on) {
    t->pin_inner = on;
    if (t->height > 1) pin_rec(t, t->root, 0, on);
    ns_unfix_all(t->ns);
}

void dbt_set_budget(dbt *t, size_t budget) {
    size_t side = ns_overhead_bytes(t->ns);
    ns_set_budget(t->ns, budget > side ? budget - side : 0);
}
size_t dbt_dram_bytes(const dbt *t) { return ns_resident_bytes(t->ns) + ns_overhead_bytes(t->ns); }
size_t dbt_size(const dbt *t) { return t->size; }
nstore *dbt_store(dbt *t) { return t->ns; }

static bool vrec(dbt *t, nid_t id, int depth, bool hl, uint64_t lo, bool hh, uint64_t hi, size_t *cnt) {
    void *x = ns_fix(t->ns, id);
    int n = BH(x)->n;
    bool ok = true;
    for (int i = 0; i < n; i++) {
        if (i && BK(x)[i - 1] >= BK(x)[i]) ok = false;
        if ((hl && BK(x)[i] < lo) || (hh && BK(x)[i] >= hi)) ok = false;
    }
    if (BH(x)->leaf) { *cnt += (size_t)n; ok = ok && depth == t->height; }
    else for (int i = 0; i <= n && ok; i++)
        ok = vrec(t, IC(t, x)[i], depth + 1, i > 0 || hl, i > 0 ? BK(x)[i - 1] : lo, i < n || hh, i < n ? BK(x)[i] : hi, cnt);
    ns_unfix(t->ns, id);
    return ok;
}
bool dbt_validate(dbt *t) {
    size_t cnt = 0;
    bool ok = vrec(t, t->root, 1, false, 0, false, 0, &cnt);
    ns_unfix_all(t->ns);
    return ok && cnt == t->size;
}

/* ======================= 2-Tree ======================= */

struct tt {
    dbt *cold;
    wal *w;
    uint32_t vs;
    size_t cap, used, hand, mask;
    uint64_t *key; uint8_t *val, *ref, *dirty;
    uint64_t *hkey; uint32_t *hpos;              /* key -> slot */
    double p;
    size_t budget;
    uint64_t rng, migrations;
    int unsynced, sync_every;
    nid_t *side; size_t nside;
};

static uint64_t tmix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static size_t tfind(const tt *t, uint64_t k) {
    size_t h = (size_t)tmix(k) & t->mask;
    while (t->hkey[h] != UINT64_MAX && t->hkey[h] != k) h = (h + 1) & t->mask;
    return h;
}
static void tdel(tt *t, size_t h) {
    size_t i = h;
    t->hkey[i] = UINT64_MAX;
    for (size_t j = (i + 1) & t->mask; t->hkey[j] != UINT64_MAX; j = (j + 1) & t->mask) {
        size_t home = (size_t)tmix(t->hkey[j]) & t->mask;
        if (((j - home) & t->mask) >= ((j - i) & t->mask)) {
            t->hkey[i] = t->hkey[j]; t->hpos[i] = t->hpos[j]; t->hkey[j] = UINT64_MAX; i = j;
        }
    }
}

static size_t tt_hot_bytes(const tt *t) {
    return t->cap * (8 + (size_t)t->vs + 2) + (t->mask + 1) * 12;
}

tt *tt_open(const char *path, uint32_t vsize, size_t budget, double hot_share, double p,
            bool use_wal, int sync_every, bool create, uint64_t seed) {
    tt *t = (tt *)calloc(1, sizeof *t);
    if (!t) abort();
    t->vs = vsize; t->p = p; t->budget = budget; t->rng = seed ? seed : 7;
    /* the cold tree first: its mapping table is a fixed cost */
    t->cold = dbt_open(path, vsize, budget, false, 1, create);
    size_t fixed = ns_overhead_bytes(dbt_store(t->cold));
    /* largest record capacity whose arrays + hash index fit hot_share of what is left */
    size_t m = 64, target = (size_t)(hot_share * (double)(budget > fixed ? budget - fixed : 0));
    t->cap = 1;
    for (;;) {
        size_t c = target > m * 12 ? (target - m * 12) / (8 + (size_t)vsize + 2) : 0;
        if (c > (m - 16) / 2) c = (m - 16) / 2;
        if (c > t->cap) t->cap = c;
        if (c < (m - 16) / 2 || (m * 2) * 12 > target) break;
        m <<= 1;
    }
    m = 64; while (m < 2 * t->cap + 16) m <<= 1;
    t->mask = m - 1;
    t->key = (uint64_t *)malloc(t->cap * 8);
    t->val = (uint8_t *)malloc(t->cap * (size_t)vsize);
    t->ref = (uint8_t *)calloc(t->cap, 1);
    t->dirty = (uint8_t *)calloc(t->cap, 1);
    t->hkey = (uint64_t *)malloc(m * 8);
    t->hpos = (uint32_t *)malloc(m * 4);
    if (!t->key || !t->val || !t->ref || !t->dirty || !t->hkey || !t->hpos) abort();
    memset(t->hkey, 0xff, m * 8);
    /* the cold tree logs nothing itself: 2-Tree logs at the top level */
    dbt_set_budget(t->cold, budget > tt_hot_bytes(t) ? budget - tt_hot_bytes(t) : 0);
    if (use_wal) {
        char *wp = suffixed(path, ".ttwal");
        t->w = wal_open(wp, create);
        free(wp);
    }
    t->sync_every = sync_every < 1 ? 1 : sync_every;
    return t;
}

static void tlog(tt *t, int op, uint64_t key, const void *val) {
    if (!t->w) return;
    wal_append(t->w, op, key, val, op == WAL_PUT ? t->vs : 0);
    if (++t->unsynced >= t->sync_every) { wal_commit(t->w); t->unsynced = 0; }
}

/* move a record from the cold tree into the hot store (evicting by CLOCK) */
static void promote(tt *t, uint64_t key, const void *val) {
    size_t slot;
    if (t->used < t->cap) slot = t->used++;
    else {
        while (t->ref[t->hand]) { t->ref[t->hand] = 0; t->hand = (t->hand + 1) % t->cap; }
        slot = t->hand;
        t->hand = (t->hand + 1) % t->cap;
        uint64_t vk = t->key[slot];
        tdel(t, tfind(t, vk));
        bool saved = t->cold->replaying; t->cold->replaying = true;
        dbt_put(t->cold, vk, t->val + slot * t->vs);      /* demote: back into the cold tree */
        t->cold->replaying = saved;
        t->migrations++;
    }
    bool saved = t->cold->replaying; t->cold->replaying = true;
    dbt_del(t->cold, key);
    t->cold->replaying = saved;
    t->key[slot] = key; memcpy(t->val + slot * t->vs, val, t->vs);
    t->ref[slot] = 1; t->dirty[slot] = 0;
    size_t h = tfind(t, key);
    t->hkey[h] = key; t->hpos[h] = (uint32_t)slot;
    t->migrations++;
}

bool tt_get(tt *t, uint64_t key, void *out) {
    size_t h = tfind(t, key);
    if (t->hkey[h] != UINT64_MAX) {
        size_t s = t->hpos[h];
        t->ref[s] = 1;
        if (out) memcpy(out, t->val + s * t->vs, t->vs);
        return true;
    }
    uint8_t *buf = (uint8_t *)malloc(t->vs);
    bool f = dbt_get(t->cold, key, buf);
    if (f) {
        if (out) memcpy(out, buf, t->vs);
        if ((double)(tmix(t->rng++) >> 11) * 0x1.0p-53 < t->p) promote(t, key, buf);
    }
    free(buf);
    return f;
}

void tt_put(tt *t, uint64_t key, const void *val) {
    tlog(t, WAL_PUT, key, val);
    size_t h = tfind(t, key);
    if (t->hkey[h] != UINT64_MAX) {
        size_t s = t->hpos[h];
        memcpy(t->val + s * t->vs, val, t->vs);
        t->ref[s] = 1; t->dirty[s] = 1;
        return;
    }
    bool saved = t->cold->replaying; t->cold->replaying = true;
    dbt_put(t->cold, key, val);
    t->cold->replaying = saved;
}

bool tt_del(tt *t, uint64_t key) {
    tlog(t, WAL_DEL, key, NULL);
    size_t h = tfind(t, key);
    if (t->hkey[h] != UINT64_MAX) {
        size_t s = t->hpos[h];
        tdel(t, h);
        /* fill the hole with the last slot */
        size_t last = --t->used;
        if (s != last) {
            t->key[s] = t->key[last]; memcpy(t->val + s * t->vs, t->val + last * t->vs, t->vs);
            t->ref[s] = t->ref[last]; t->dirty[s] = t->dirty[last];
            t->hpos[tfind(t, t->key[s])] = (uint32_t)s;
        }
        if (t->hand >= t->used) t->hand = 0;
        return true;
    }
    bool saved = t->cold->replaying; t->cold->replaying = true;
    bool f = dbt_del(t->cold, key);
    t->cold->replaying = saved;
    return f;
}

/* Range scan = streaming merge of the cold B+-tree cursor with the hot
 * records, stopping as soon as the caller stops (as 2-Tree's ordered hot
 * tree allows). Hot keys in a gap between consecutive cold keys are found by
 * probing each key of a short gap, or by one pass over the hot store for a
 * long gap; this costs CPU only, never I/O. */
typedef struct { uint64_t k; size_t s; } hk;
static int hkcmp(const void *a, const void *b) {
    uint64_t x = ((const hk *)a)->k, y = ((const hk *)b)->k;
    return x < y ? -1 : x > y;
}
typedef struct { tt *t; dbt_scan_fn fn; void *ctx; uint64_t next; size_t cnt; bool stop, more; } mctx;

/* emit hot records with key in [m->next, upto) in order */
static bool emit_hot(mctx *m, uint64_t upto) {
    tt *t = m->t;
    if (upto <= m->next) return true;
    if (upto - m->next <= 64) {
        for (uint64_t k = m->next; k < upto; k++) {
            size_t h = tfind(t, k);
            if (t->hkey[h] == UINT64_MAX) continue;
            size_t sl = t->hpos[h];
            t->ref[sl] = 1; m->cnt++;
            if (!m->fn(m->ctx, k, t->val + sl * t->vs)) return false;
        }
        return true;
    }
    hk *a = NULL; size_t n = 0, cap = 0;
    for (size_t sl = 0; sl < t->used; sl++)
        if (t->key[sl] >= m->next && t->key[sl] < upto) {
            if (n == cap) { cap = cap ? 2 * cap : 64; a = (hk *)realloc(a, cap * sizeof *a); }
            a[n++] = (hk){t->key[sl], sl};
        }
    qsort(a, n, sizeof *a, hkcmp);
    bool go = true;
    for (size_t i = 0; i < n && go; i++) { t->ref[a[i].s] = 1; m->cnt++; go = m->fn(m->ctx, a[i].k, t->val + a[i].s * t->vs); }
    free(a);
    return go;
}
static bool merge_cb(void *c, uint64_t key, const void *val) {
    mctx *m = (mctx *)c;
    if (!emit_hot(m, key)) { m->stop = true; return false; }
    m->cnt++;
    if (!m->fn(m->ctx, key, val)) { m->stop = true; return false; }
    m->next = key + 1;
    return key != UINT64_MAX;
}

size_t tt_scan(tt *t, uint64_t lo, uint64_t hi, dbt_scan_fn fn, void *ctx) {
    mctx m = {t, fn, ctx, lo, 0, false, true};
    dbt_scan(t->cold, lo, hi, merge_cb, &m);
    if (!m.stop) {
        if (hi == UINT64_MAX) { if (emit_hot(&m, UINT64_MAX)) { size_t h = tfind(t, UINT64_MAX); if (t->hkey[h] != UINT64_MAX) { m.cnt++; fn(ctx, UINT64_MAX, t->val + t->hpos[h] * t->vs); } } }
        else emit_hot(&m, hi + 1);
    }
    return m.cnt;
}

void tt_checkpoint(tt *t) {
    if (t->w) wal_commit(t->w);
    /* write the dirty hot records out, packed into blocks (their cost is
     * real; they are kept in a side extent that the next checkpoint frees) */
    size_t per = (NODE_BYTES) / (8 + t->vs), nd = 0;
    for (size_t s = 0; s < t->used; s++) nd += t->dirty[s];
    nstore *ns = dbt_store(t->cold);
    for (size_t i = 0; i < t->nside; i++) ns_free(ns, t->side[i]);
    t->nside = (nd + per - 1) / per;
    t->side = (nid_t *)realloc(t->side, (t->nside ? t->nside : 1) * sizeof *t->side);
    size_t at = 0;
    for (size_t i = 0; i < t->nside; i++) {
        void *x; t->side[i] = ns_alloc(ns, NODE_BYTES, &x);
        size_t k = 0;
        while (at < t->used && k < per) {
            if (t->dirty[at]) { memcpy((uint8_t *)x + k * (8 + t->vs), &t->key[at], 8);
                                memcpy((uint8_t *)x + k * (8 + t->vs) + 8, t->val + at * t->vs, t->vs); k++; t->dirty[at] = 0; }
            at++;
        }
        ns_unfix_all(ns);
    }
    dbt_checkpoint(t->cold);
    if (t->w) wal_truncate(t->w);
}

void tt_close(tt *t) {
    dbt_crash(t->cold);
    if (t->w) wal_close(t->w);
    free(t->side);
    free(t->key); free(t->val); free(t->ref); free(t->dirty); free(t->hkey); free(t->hpos);
    free(t);
}
size_t tt_dram_bytes(const tt *t) { return tt_hot_bytes(t) + dbt_dram_bytes(t->cold); }
nstore *tt_store(tt *t) { return dbt_store(t->cold); }
uint64_t tt_migrations(const tt *t) { return t->migrations; }
