/* cbt.c — canonical B-tree. See cbt.h and docs/cbt_theory.md. */
#include "cbt.h"
#include "sha256.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAME   (NS_BLOCK - 16u)            /* one block incl. the store header    */
#define MAGIC   0x43425431u                 /* "CBT1" */
#define PD      20                          /* embedded digest bytes (prolly)      */
#define PMIN    512u                        /* prolly chunk bounds                 */
#define PMAX    16384u
#define MAXLVL  16

/* leaf : [hdr][key u64 x n][off u16 x (n+1)][value bytes]
 * inner: [hdr][key u64 x n][child u32 x n]([digest 20 x n] prolly only)
 * An inner page has one key per child: the child's lower bound. The very
 * first child of a level carries key 0, meaning "from the beginning".     */
typedef struct { uint16_t n; uint8_t level, pad; uint32_t side; } phdr;
#define H(x) ((phdr *)(x))
#define K(x) ((uint64_t *)((char *)(x) + sizeof(phdr)))
#define OFF(x) ((uint16_t *)(K(x) + H(x)->n))
#define VALS(x) ((uint8_t *)(OFF(x) + H(x)->n + 1))
#define CH(x) ((nid_t *)(K(x) + H(x)->n))
#define DG(x) ((uint8_t *)(CH(x) + H(x)->n))

typedef struct { uint64_t key; const uint8_t *p; uint32_t len, w; nid_t child; } item;
typedef struct { nid_t id; uint64_t lo; } pref;       /* a page and its lower bound */
typedef struct { nid_t id; uint8_t d[CBT_DIGEST]; } pend;

struct cbt {
    nstore *ns;
    cbt_config cfg;
    nid_t root; int height; size_t size;
    nid_t last_leaf; int last_n;
    /* digests */
    uint8_t *st; size_t cap_st;                       /* per node: 1 stale, 2 pending */
    pend *pt; size_t pt_mask, pt_n;                   /* digests of evicted stale pages */
    uint8_t root_digest[CBT_DIGEST]; bool root_ok;
    cbt_digest_hook dig_hook; void *dig_hook_ctx;
    cbt_stats s;
};
typedef struct {
    uint32_t magic, rule, max_val, target, root, height, digests, pad;
    uint64_t seed, size; uint8_t dig[CBT_DIGEST];
} cmeta;

static void *xm(size_t n) { void *p = malloc(n ? n : 1); if (!p) abort(); return p; }
static void *xr(void *q, size_t n) { void *p = realloc(q, n ? n : 1); if (!p) abort(); return p; }
static uint64_t mix(uint64_t z) {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static inline uint64_t hk(const cbt *t, int lvl, uint64_t key) { return mix(key ^ mix(t->cfg.seed + (uint64_t)lvl)); }

/* ---------------- page sizes ---------------- */

static inline bool prolly(const cbt *t) { return t->cfg.rule == CBT_PROLLY; }
static inline uint32_t w_leaf(uint32_t len) { return 10 + len; }
static inline uint32_t w_inner(const cbt *t) { return prolly(t) ? 12 + PD : 12; }
static inline uint32_t cap_of(int lvl) { return FRAME - (uint32_t)sizeof(phdr) - (lvl ? 0 : 2); }
static inline uint32_t minw(const cbt *t, int lvl) {
    return (cap_of(lvl) - (lvl ? w_inner(t) : w_leaf(t->cfg.max_val))) / 2;
}
static inline uint32_t item_w(const cbt *t, int lvl, uint32_t len) { return lvl ? w_inner(t) : w_leaf(len); }

/* ---------------- node state for digests ---------------- */

static void grow_state(cbt *t) {
    size_t n = ns_node_slots(t->ns);
    if (n <= t->cap_st) return;
    size_t c = n + n / 8 + 64;
    t->st = (uint8_t *)xr(t->st, c);
    memset(t->st + t->cap_st, 0, c - t->cap_st);
    t->cap_st = c;
}
static void changed(cbt *t, nid_t id) {
    ns_dirty(t->ns, id);
    if (!t->cfg.digests) return;
    grow_state(t);
    t->st[id] = 1;                                    /* a pending digest is now wrong */
    t->root_ok = false;
}
static void leaf_digest(const void *x, uint8_t d[CBT_DIGEST]) {
    int n = H(x)->n; sha256_ctx c; sha256_init(&c);
    uint32_t tag[2] = {0x4C454146u, (uint32_t)n};
    sha256_add(&c, tag, 8);
    sha256_add(&c, K(x), (size_t)n * 8 + ((size_t)n + 1) * 2 + OFF(x)[n]);
    sha256_end(&c, d);
}
static void inner_digest(int lvl, int n, const uint64_t *k, const uint8_t *dg, size_t dl, uint8_t d[CBT_DIGEST]) {
    sha256_ctx c; sha256_init(&c);
    uint32_t tag[3] = {0x494E4E52u, (uint32_t)lvl, (uint32_t)n};
    sha256_add(&c, tag, 12); sha256_add(&c, k, (size_t)n * 8); sha256_add(&c, dg, (size_t)n * dl);
    sha256_end(&c, d);
}
static size_t pt_slot(const cbt *t, nid_t id) {
    size_t h = (size_t)mix(id) & t->pt_mask;
    while (t->pt[h].id && t->pt[h].id != id) h = (h + 1) & t->pt_mask;
    return h;
}
static void on_write(void *ctx, nid_t id, const void *x, uint32_t bytes) {
    cbt *t = (cbt *)ctx; (void)bytes;
    if (id >= t->cap_st || t->st[id] != 1 || H(x)->level != 0) return;   /* 0xFF marks a sidecar */
    /* When digest memory is explicitly budgeted, keep pending evicted-leaf
     * digests inside half of the digest budget (0 bytes when budget == 0). */
    if (ns_digest_split_enabled(t->ns)) {
        size_t db = ns_digest_budget_bytes(t->ns);
        if (db == 0 || (t->pt_n + 1u) * sizeof(pend) * 2u > db) return;
    }
    if (4 * (t->pt_n + 1) > 3 * (t->pt_mask + 1)) {
        pend *o = t->pt; size_t m = t->pt_mask + 1;
        t->pt = (pend *)calloc(2 * m, sizeof(pend)); if (!t->pt) abort();
        t->pt_mask = 2 * m - 1;
        for (size_t i = 0; i < m; i++) if (o[i].id) t->pt[pt_slot(t, o[i].id)] = o[i];
        free(o);
    }
    size_t h = pt_slot(t, id);
    if (!t->pt[h].id) t->pt_n++;
    t->pt[h].id = id;
    leaf_digest(x, t->pt[h].d);
    t->st[id] = 3;
    t->s.hashed_pages++;
}

/* ---------------- descent ---------------- */

static inline int child_ix(const void *x, uint64_t key) {   /* last i with key[i] <= key */
    const uint64_t *k = K(x); int lo = 0, len = H(x)->n;
    while (len > 1) { int h = len / 2; if (k[lo + h] <= key) { lo += h; len -= h; } else len = h; }
    return lo;
}
static inline int lbound(const uint64_t *k, int n, uint64_t key) {
    int lo = 0, len = n;
    while (len > 0) { int h = len >> 1; if (k[lo + h] < key) { lo += h + 1; len -= h + 1; } else len = h; }
    return lo;
}
typedef struct { nid_t id; uint64_t lo, hi; bool first, last; } loc;
/* The page of `lvl` that covers key, and its bounds; reads only its ancestors. */
static loc locate(cbt *t, int lvl, uint64_t key) {
    loc r = {t->root, 0, 0, true, true};
    for (int l = t->height - 1; l > lvl; l--) {
        void *x = ns_fix_w(t->ns, r.id, 3);
        int i = child_ix(x, key), n = H(x)->n;
        nid_t c = CH(x)[i];
        if (i > 0) { r.first = false; r.lo = K(x)[i]; }
        else if (!r.first) r.lo = K(x)[0];
        if (i + 1 < n) { r.last = false; r.hi = K(x)[i + 1]; }
        ns_unfix(t->ns, r.id);
        r.id = c;
    }
    return r;
}

/* ---------------- the partition ---------------- */

typedef struct { int *v; int n, cap; } ivec;
static void ipush(ivec *a, int x) { if (a->n == a->cap) { a->cap = a->cap ? 2 * a->cap : 16; a->v = (int *)xr(a->v, (size_t)a->cap * sizeof(int)); } a->v[a->n++] = x; }

/* pre[i] = weight of items before i. Cuts of items[a..b), appended in order. */
static void canon_cuts(const uint64_t *h, const uint64_t *pre, int a, int b, uint32_t C, uint32_t L, ivec *out) {
    while (pre[b] - pre[a] > C) {
        int p = -1, i = a + 1;
        while (pre[i] - pre[a] < L) i++;
        for (; i < b && pre[b] - pre[i] >= L; i++) if (p < 0 || h[i] < h[p]) p = i;
        if (p < 0) abort();                            /* impossible while C >= 2L + m */
        canon_cuts(h, pre, a, p, C, L, out);
        ipush(out, p);
        a = p;
    }
}
static double wcdf(const cbt *t, double x) { double r = x / (double)t->cfg.prolly_target; r *= r; r *= r; return -expm1(-r); }
static bool prolly_end(const cbt *t, int lvl, uint64_t key, uint32_t before, uint32_t w) {
    uint32_t now = before + w;
    if (now < PMIN) return false;
    if (now > PMAX) return true;
    double s = wcdf(t, before), e = wcdf(t, now), d = 1 - s;
    double p = d > 0 ? (e - s) / d : 1;
    return (double)(uint32_t)(hk(t, lvl, key) >> 32) < p * 4294967296.0;
}
/* Returns whether the last chunk ended by the rule. */
static bool prolly_cuts(const cbt *t, int lvl, const item *it, int n, ivec *out) {
    uint32_t w = 0; bool end = true;
    for (int i = 0; i < n; i++) {
        end = prolly_end(t, lvl, it[i].key, w, it[i].w);
        w = end ? 0 : w + it[i].w;
        if (end && i + 1 < n) ipush(out, i + 1);
    }
    return end;
}

/* Page certificate. Items [s,e) form one page whose boundary keys hash to hl
 * and hr (0 = the end of the level). A record that beats a boundary it could
 * have replaced proves the page wrong. Returns 1/2 = left/right boundary at
 * fault, 0 = certified. */
static int certify(const uint64_t *h, const uint64_t *pre, int s, int e, uint64_t hl, uint64_t hr, uint32_t L) {
    int bad = 0;
    for (int i = s + 1; i < e; i++) {
        bool l = pre[i] - pre[s] >= L, r = pre[e] - pre[i] >= L;
        uint64_t lim = l == r ? (l ? (hl > hr ? hl : hr) : (hl < hr ? hl : hr)) : l ? hr : hl;
        if (h[i] < lim) { if (h[i] < hl) bad |= 1; if (h[i] < hr) bad |= 2; }
    }
    return bad;
}
/* A boundary with hash hb between pages of weight wa and wb, whose outer
 * boundaries hash to ha and hc, was needed iff the range it cut was heavier
 * than a page. If a neighbour hashes higher, that range had three pages. */
static inline bool needed(uint64_t ha, uint64_t hb, uint64_t hc, uint64_t wa, uint64_t wb, uint32_t C) {
    return ha > hb || hc > hb || wa + wb > C;
}

/* ---------------- building pages ---------------- */

static uint32_t page_bytes(const cbt *t, int lvl, uint32_t w) {
    if (!prolly(t)) return FRAME;
    return (uint32_t)sizeof(phdr) + (lvl ? 0 : 2) + w;           /* chunks are stored at their own size */
}
static void build(const cbt *t, int lvl, const item *it, int n, uint8_t *x, uint32_t bytes, uint32_t side) {
    memset(x, 0, bytes);
    H(x)->n = (uint16_t)n; H(x)->level = (uint8_t)lvl; H(x)->side = side;
    for (int i = 0; i < n; i++) K(x)[i] = it[i].key;
    if (lvl) {
        for (int i = 0; i < n; i++) CH(x)[i] = it[i].child;
        if (prolly(t)) for (int i = 0; i < n; i++) if (it[i].p) memcpy(DG(x) + (size_t)i * PD, it[i].p, PD);
    } else {
        uint32_t o = 0; uint8_t *v = VALS(x);
        for (int i = 0; i < n; i++) { OFF(x)[i] = (uint16_t)o; memcpy(v + o, it[i].p, it[i].len); o += it[i].len; }
        OFF(x)[n] = (uint16_t)o;
    }
}
/* Make page `id` (0 = new) hold these items; returns its id. */
static nid_t put_page(cbt *t, int lvl, nid_t id, const item *it, int n, uint32_t w) {
    static _Thread_local uint8_t tmp[PMAX + 8192];
    uint32_t bytes = page_bytes(t, lvl, w);
    if (bytes > sizeof tmp) abort();
    void *x; bool fresh = !id;
    if (fresh) {
        id = ns_alloc(t->ns, bytes, &x);
        if (lvl && t->cfg.pin_inner) ns_set_resident(t->ns, id, true);
    } else x = ns_fix_w(t->ns, id, lvl ? 3 : 1);
    build(t, lvl, it, n, tmp, bytes, fresh ? 0 : H(x)->side);
    if (!fresh && ns_bytes(t->ns, id) == bytes && !memcmp(x, tmp, bytes)) return id;
    if (ns_bytes(t->ns, id) != bytes) x = ns_resize(t->ns, id, bytes);
    memcpy(x, tmp, bytes);
    changed(t, id);
    if (lvl) t->s.inner_changed++; else t->s.leaf_changed++;
    return id;
}
static void drop_page(cbt *t, nid_t id, int lvl) {
    if (lvl) {
        nid_t sd = H(ns_fix(t->ns, id))->side;
        if (sd) { t->st[sd] = 0; ns_free(t->ns, sd); }
    }
    if (t->cfg.digests && id < t->cap_st) t->st[id] = 0;
    ns_free(t->ns, id);
}

/* ---------------- sidecar digests (canonical rule) ----------------
 * An inner page's child digests live in their own node, so routing pages stay
 * small and the digests need not be in memory for reads:
 * [u32 n][child id u32 x n][digest 32 x n], in the order of the last hashing. */
static size_t side_bytes(int n) { return 4 + (size_t)n * (4 + CBT_DIGEST); }

static const uint8_t *side_find(const uint8_t *s, nid_t id, int hint) {
    uint32_t n; memcpy(&n, s, 4);
    const uint8_t *c = s + 4, *d = c + (size_t)n * 4;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = (uint32_t)hint + k; if (i >= n) i %= n;
        nid_t v; memcpy(&v, c + (size_t)i * 4, 4);
        if (v == id) return d + (size_t)i * CBT_DIGEST;
    }
    return NULL;
}
static void side_write(cbt *t, nid_t inner, const nid_t *ids, const uint8_t *d, int n) {
    void *x = ns_fix_w(t->ns, inner, 3), *s; nid_t sd = H(x)->side; uint32_t b = (uint32_t)side_bytes(n);
    if (!sd) {
        sd = ns_alloc(t->ns, b, &s); H(x)->side = sd; ns_dirty(t->ns, inner);
        grow_state(t); t->st[sd] = 0xFF; ns_set_digest_node(t->ns, sd, true);
    } else { s = ns_fix(t->ns, sd); if (ns_bytes(t->ns, sd) != b) s = ns_resize(t->ns, sd, b); }
    uint32_t nn = (uint32_t)n;
    memcpy(s, &nn, 4); memcpy((uint8_t *)s + 4, ids, (size_t)n * 4); memcpy((uint8_t *)s + 4 + (size_t)n * 4, d, (size_t)n * CBT_DIGEST);
    ns_dirty(t->ns, sd);
    if (t->dig_hook) t->dig_hook(t->dig_hook_ctx, sd, b, true);
}

/* ---------------- update: replace a run of items ---------------- */

typedef struct { pref *p; int n; bool first, last; uint64_t hi; } window;
static void add_left(cbt *t, int lvl, window *w) {
    loc l = locate(t, lvl, w->p[0].lo - 1);
    w->p = (pref *)xr(w->p, (size_t)(w->n + 1) * sizeof(pref));
    memmove(w->p + 1, w->p, (size_t)w->n * sizeof(pref));
    w->p[0] = (pref){l.id, l.lo}; w->first = l.first; w->n++;
    t->s.widen_left++;
}
static void add_right(cbt *t, int lvl, window *w) {
    loc l = locate(t, lvl, w->hi);
    w->p = (pref *)xr(w->p, (size_t)(w->n + 1) * sizeof(pref));
    w->p[w->n++] = (pref){l.id, l.lo}; w->last = l.last; w->hi = l.hi;
    t->s.widen_right++;
}
static uint32_t page_weight(cbt *t, nid_t id) {
    void *x = ns_fix_w(t->ns, id, 1);
    return H(x)->level ? H(x)->n * w_inner(t) : H(x)->n * 10u + OFF(x)[H(x)->n];
}

typedef struct { item *it; int n, cap; uint8_t **blk; int nblk; } gathered;
static void gpush(gathered *g, item x) { if (g->n == g->cap) { g->cap = g->cap ? 2 * g->cap : 128; g->it = (item *)xr(g->it, (size_t)g->cap * sizeof(item)); } g->it[g->n++] = x; }
static void gclear(gathered *g) { for (int i = 0; i < g->nblk; i++) free(g->blk[i]); g->nblk = 0; g->n = 0; }
static void gpage(cbt *t, gathered *g, const void *src, uint32_t bytes) {
    uint8_t *x = (uint8_t *)xm(bytes); memcpy(x, src, bytes);
    g->blk = (uint8_t **)xr(g->blk, (size_t)(g->nblk + 1) * sizeof *g->blk); g->blk[g->nblk++] = x;
    int n = H(x)->n, lvl = H(x)->level;
    for (int i = 0; i < n; i++) {
        item it = {K(x)[i], NULL, 0, 0, 0};
        if (lvl) { it.child = CH(x)[i]; if (prolly(t)) it.p = DG(x) + (size_t)i * PD; }
        else { it.p = VALS(x) + OFF(x)[i]; it.len = (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]); }
        it.w = item_w(t, lvl, it.len);
        gpush(g, it);
    }
}

static void replace(cbt *t, int lvl, uint64_t a, uint64_t b, const item *in, int nin);

/* The level below the root was split or replaced: grow or shrink the top. */
static void set_top(cbt *t, int lvl, item *up, int n) {
    while (n > 1) {
        lvl++;
        uint64_t *h = (uint64_t *)xm((size_t)n * 8), *pre = (uint64_t *)xm(((size_t)n + 1) * 8);
        pre[0] = 0;
        for (int i = 0; i < n; i++) { up[i].w = w_inner(t); h[i] = hk(t, lvl, up[i].key); pre[i + 1] = pre[i] + up[i].w; }
        ivec c = {0};
        if (prolly(t)) prolly_cuts(t, lvl, up, n, &c); else canon_cuts(h, pre, 0, n, cap_of(lvl), minw(t, lvl), &c);
        item *nx = (item *)xm(((size_t)c.n + 1) * sizeof(item));
        for (int j = 0, s = 0; j <= c.n; j++) {
            int e = j < c.n ? c.v[j] : n;
            nx[j] = (item){up[s].key, NULL, 0, 0, put_page(t, lvl, 0, up + s, e - s, (uint32_t)(pre[e] - pre[s]))};
            s = e;
        }
        n = c.n + 1; memcpy(up, nx, (size_t)n * sizeof(item));
        free(nx); free(h); free(pre); free(c.v);
    }
    t->root = up[0].child; t->height = lvl + 1;
    while (t->height > 1) {
        void *x = ns_fix_w(t->ns, t->root, 3);
        if (H(x)->n > 1) break;
        nid_t c = CH(x)[0];
        drop_page(t, t->root, t->height - 1);
        t->root = c; t->height--;
    }
    t->root_ok = false;
}

/* The common case of replace(): the result is the same single page. Checks the
 * rule on the merged items without copying the page, then rewrites it. */
static bool replace_one(cbt *t, int lvl, const loc *l, uint64_t a, uint64_t b, const item *in, int nin) {
    enum { MAXI = 2048 };
    static _Thread_local item it[MAXI];
    static _Thread_local uint64_t h[MAXI], pre[MAXI + 1];
    if (!l->last && b >= l->hi) return false;
    void *x = ns_fix_w(t->ns, l->id, lvl ? 3 : 1);
    int n = H(x)->n, i0 = lbound(K(x), n, a), i1 = i0; const uint64_t *k = K(x);
    while (i1 < n && k[i1] <= b) i1++;
    int m = n - (i1 - i0) + nin;
    if (m < 1 || m > MAXI) return false;
    uint64_t wold = 0; pre[0] = 0;
    for (int j = 0; j < m; j++) {
        if (j >= i0 && j < i0 + nin) {
            it[j] = in[j - i0];
            if (lvl && prolly(t)) for (int q = i0; q < i1; q++) if (CH(x)[q] == it[j].child) { it[j].p = DG(x) + (size_t)q * PD; break; }
        } else {
            int o = j < i0 ? j : j - nin + (i1 - i0);
            it[j] = (item){k[o], NULL, 0, 0, 0};
            if (lvl) { it[j].child = CH(x)[o]; if (prolly(t)) it[j].p = DG(x) + (size_t)o * PD; }
            else { it[j].p = VALS(x) + OFF(x)[o]; it[j].len = (uint32_t)(OFF(x)[o + 1] - OFF(x)[o]); }
        }
        it[j].w = item_w(t, lvl, it[j].len); pre[j + 1] = pre[j] + it[j].w;
    }
    if (it[0].key != k[0] && !(l->first && !lvl && !prolly(t))) return false;
    if (prolly(t)) {
        for (int j = 0; j < m; j++) {
            bool e = prolly_end(t, lvl, it[j].key, (uint32_t)pre[j], it[j].w);
            if (j + 1 < m ? e : (!e && !l->last)) return false;
        }
    } else {
        const uint32_t C = cap_of(lvl), L = minw(t, lvl); bool one = l->first && l->last;
        wold = page_weight(t, l->id);
        if (pre[m] > C || (pre[m] < L && !one)) return false;
        if (pre[m] < wold && pre[m] <= C - L && !one) return false;       /* may have to join a neighbour */
        for (int j = 0; j < m; j++) h[j] = hk(t, lvl, it[j].key);
        if (certify(h, pre, 0, m, l->first ? 0 : hk(t, lvl, l->lo), l->last ? 0 : hk(t, lvl, l->hi), L)) return false;
    }
    if (lvl && lvl == t->height - 1 && m < 2) return false;               /* the root must collapse */
    put_page(t, lvl, l->id, it, m, (uint32_t)pre[m]);
    t->s.windows++; t->s.window_pages++;
    return true;
}

static void replace(cbt *t, int lvl, uint64_t a, uint64_t b, const item *in, int nin) {
    const uint32_t C = cap_of(lvl), L = minw(t, lvl);
    loc l = locate(t, lvl, a);
    if (replace_one(t, lvl, &l, a, b, in, nin)) return;
    window w = {(pref *)xm(sizeof(pref)), 1, l.first, l.last, l.hi};
    w.p[0] = (pref){l.id, l.lo};
    while (!w.last && w.hi <= b) add_right(t, lvl, &w);
    gathered g = {0}; ivec cut = {0};
    uint64_t *h = NULL, *pre = NULL; int hcap = 0;
    t->s.windows++;
    for (;;) {
        gclear(&g); cut.n = 0;
        bool placed = false;
        gathered old = {0};
        for (int i = 0; i < w.n; i++) {
            void *x = ns_fix_w(t->ns, w.p[i].id, lvl ? 3 : 1);
            gathered pg = {0};
            gpage(t, &pg, x, ns_bytes(t->ns, w.p[i].id));
            for (int j = 0; j < pg.n; j++) {
                uint64_t k = pg.it[j].key;
                if (!placed && k >= a) { for (int q = 0; q < nin; q++) { gpush(&g, in[q]); g.it[g.n - 1].w = item_w(t, lvl, in[q].len); } placed = true; }
                if (k >= a && k <= b) gpush(&old, pg.it[j]); else gpush(&g, pg.it[j]);
            }
            g.blk = (uint8_t **)xr(g.blk, (size_t)(g.nblk + 1) * sizeof *g.blk); g.blk[g.nblk++] = pg.blk[0];
            free(pg.blk); free(pg.it);
        }
        if (!placed) for (int q = 0; q < nin; q++) { gpush(&g, in[q]); g.it[g.n - 1].w = item_w(t, lvl, in[q].len); }
        if (lvl && prolly(t))                      /* children that stay keep their digest */
            for (int i = 0; i < g.n; i++) if (!g.it[i].p) for (int j = 0; j < old.n; j++) if (old.it[j].child == g.it[i].child) { g.it[i].p = old.it[j].p; break; }
        free(old.it);
        int n = g.n;
        if (n == 0) {
            if (!w.first) { add_left(t, lvl, &w); continue; }
            if (!w.last) { add_right(t, lvl, &w); continue; }
            break;                                  /* the database is empty */
        }
        if (prolly(t)) {
            if (!prolly_cuts(t, lvl, g.it, n, &cut) && !w.last) { add_right(t, lvl, &w); continue; }
            break;
        }
        if (!w.first && g.it[0].key != w.p[0].lo) { add_left(t, lvl, &w); continue; }
        if (n + 1 > hcap) { hcap = 2 * n + 64; h = (uint64_t *)xr(h, (size_t)hcap * 8); pre = (uint64_t *)xr(pre, (size_t)hcap * 8); }
        pre[0] = 0;
        for (int i = 0; i < n; i++) { h[i] = hk(t, lvl, g.it[i].key); pre[i + 1] = pre[i] + g.it[i].w; }
        if (pre[n] < L && !(w.first && w.last)) { if (!w.first) add_left(t, lvl, &w); else add_right(t, lvl, &w); continue; }
        canon_cuts(h, pre, 0, n, C, L, &cut);
        uint64_t hl = w.first ? 0 : h[0], hr = w.last ? 0 : hk(t, lvl, w.hi);
        int e0 = cut.n ? cut.v[0] : n, s1 = cut.n ? cut.v[cut.n - 1] : 0;
        int bad = 0;
        for (int j = 0, s = 0; j <= cut.n; j++) {
            int e = j < cut.n ? cut.v[j] : n;
            int f = certify(h, pre, s, e, j ? h[s] : hl, j < cut.n ? h[e] : hr, L);
            if (j) f &= ~1;
            if (j < cut.n) f &= ~2;
            bad |= f; s = e;
        }
        if (!w.first && !(bad & 1) && pre[e0] <= C - L) {
            loc p = locate(t, lvl, w.p[0].lo - 1);
            uint64_t ha = p.first ? 0 : hk(t, lvl, p.lo), hc = cut.n ? h[e0] : hr;
            if (ha < hl && hc < hl && !needed(ha, hl, hc, page_weight(t, p.id), pre[e0], C)) bad |= 1;
        }
        if (!w.last && !(bad & 2) && pre[n] - pre[s1] <= C - L) {
            loc q = locate(t, lvl, w.hi);
            uint64_t ha = cut.n ? h[s1] : hl, hc = q.last ? 0 : hk(t, lvl, q.hi);
            if (ha < hr && hc < hr && !needed(ha, hr, hc, pre[n] - pre[s1], page_weight(t, q.id), C)) bad |= 2;
        }
        if (!bad) break;
        if (bad & 1) add_left(t, lvl, &w);
        if (bad & 2) add_right(t, lvl, &w);
    }
    t->s.window_pages += (uint64_t)w.n;

    /* write the new pages, reusing an old page where the lower bound is kept */
    int m = cut.n + 1;
    item *up = (item *)xm((size_t)m * sizeof(item));
    int *sidx = (int *)xm((size_t)(m + 1) * sizeof(int));
    bool *used = (bool *)calloc((size_t)w.n, 1); if (!used) abort();
    for (int j = 0; j < m; j++) {
        sidx[j] = j ? cut.v[j - 1] : 0;
        uint64_t lo = j == 0 && (w.first || !prolly(t) || !g.n) ? w.p[0].lo : g.it[sidx[j]].key;
        up[j] = (item){lo, NULL, 0, 0, 0};
        for (int i = 0; i < w.n; i++) if (!used[i] && w.p[i].lo == lo) { up[j].child = w.p[i].id; used[i] = true; break; }
    }
    sidx[m] = g.n;
    for (int j = 0; j < m; j++) if (!up[j].child) for (int i = 0; i < w.n; i++) if (!used[i]) { up[j].child = w.p[i].id; used[i] = true; break; }

    /* children that cross inner pages take their stored digests along */
    uint8_t *mv = NULL; bool *have = NULL;
    if (lvl && t->cfg.digests && !prolly(t) && (w.n > 1 || m > 1)) {
        mv = (uint8_t *)xm((size_t)g.n * CBT_DIGEST); have = (bool *)calloc((size_t)g.n + 1, 1); if (!have) abort();
        for (int i = 0; i < w.n; i++) {
            nid_t sd = H(ns_fix_w(t->ns, w.p[i].id, 3))->side;
            if (!sd) continue;
            const uint8_t *s = (const uint8_t *)ns_fix(t->ns, sd);
            for (int q = 0; q < g.n; q++) if (!have[q]) { const uint8_t *d = side_find(s, g.it[q].child, q); if (d) { memcpy(mv + (size_t)q * CBT_DIGEST, d, CBT_DIGEST); have[q] = true; } }
        }
    }
    for (int j = 0; j < m; j++) {
        uint32_t wt = 0; for (int i = sidx[j]; i < sidx[j + 1]; i++) wt += g.it[i].w;
        up[j].child = put_page(t, lvl, up[j].child, g.it + sidx[j], sidx[j + 1] - sidx[j], wt);
        if (mv) {
            nid_t *ids = (nid_t *)xm((size_t)(sidx[j + 1] - sidx[j]) * 4); uint8_t *d = (uint8_t *)xm((size_t)(sidx[j + 1] - sidx[j]) * CBT_DIGEST); int c = 0;
            for (int i = sidx[j]; i < sidx[j + 1]; i++) if (have[i]) { ids[c] = g.it[i].child; memcpy(d + (size_t)c * CBT_DIGEST, mv + (size_t)i * CBT_DIGEST, CBT_DIGEST); c++; }
            side_write(t, up[j].child, ids, d, c);
            free(ids); free(d);
        }
    }
    free(mv); free(have);
    bool same = m == w.n;
    for (int j = 0; j < m && same; j++) same = up[j].child == w.p[j].id && up[j].key == w.p[j].lo;
    bool top = lvl == t->height - 1;
    if (top) { for (int i = 0; i < w.n; i++) if (!used[i]) drop_page(t, w.p[i].id, lvl); set_top(t, lvl, up, m); }
    else if (!same) {
        uint64_t ra = w.p[0].lo, rb = w.p[w.n - 1].lo;
        for (int i = 0; i < w.n; i++) if (!used[i]) drop_page(t, w.p[i].id, lvl);
        replace(t, lvl + 1, ra, rb, up, m);
    }
    gclear(&g); free(g.it); free(g.blk); free(cut.v); free(h); free(pre); free(up); free(sidx); free(used); free(w.p);
}

/* ---------------- in-place inserts and deletes ----------------
 * Most updates move no boundary. Decide that from the one leaf and its
 * bounds, and edit the leaf where it is; otherwise return false. */
#define MAXREC (FRAME / 10)
static bool leaf_edit(cbt *t, const loc *l, void *x, int i, uint64_t key, const void *val, uint32_t len, bool del) {
    int n = H(x)->n, m = del ? n - 1 : n + 1; uint32_t wold = 10u * (uint32_t)n + OFF(x)[n];
    uint32_t vl = del ? (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]) : len, wx = 10 + vl, wnew = del ? wold - wx : wold + wx;
    if (m < 1 || m > (int)MAXREC) return false;
    if (del && i == 0 && !(l->first && !prolly(t))) return false;     /* the page's boundary record */
    uint64_t *k = K(x);
    if (prolly(t)) {
        uint32_t w = 0;
        for (int j = 0; j < m; j++) {
            int o = del ? j + (j >= i) : j - (j > i); bool isnew = !del && j == i;
            uint32_t iw = isnew ? wx : 10u + OFF(x)[o + 1] - OFF(x)[o];
            bool e = prolly_end(t, 0, isnew ? key : k[o], w, iw);
            if (j + 1 < m ? e : (!e && !l->last)) return false;
            w += iw;
        }
    } else {
        const uint32_t C = cap_of(0), L = minw(t, 0);
        if (wnew > C || (wnew < L && !(l->first && l->last))) return false;
        uint64_t h[MAXREC + 1], pre[MAXREC + 2]; pre[0] = 0;
        const uint64_t salt = mix(t->cfg.seed);
        for (int j = 0; j < m; j++) {
            int o = del ? j + (j >= i) : j - (j > i); bool isnew = !del && j == i;
            h[j] = mix((isnew ? key : k[o]) ^ salt);
            pre[j + 1] = pre[j] + (isnew ? wx : 10u + OFF(x)[o + 1] - OFF(x)[o]);
        }
        uint64_t hl = l->first ? 0 : mix(l->lo ^ salt), hr = l->last ? 0 : mix(l->hi ^ salt);
        if (certify(h, pre, 0, m, hl, hr, L)) return false;
        if (del && wnew <= C - L && !(l->first && l->last)) return false;   /* a neighbour may have to join: general path */
    }
    uint32_t bytes = page_bytes(t, 0, wnew);
    if (bytes > ns_bytes(t->ns, l->id)) { x = ns_resize(t->ns, l->id, bytes); k = K(x); }
    uint16_t off[MAXREC + 2]; memcpy(off, OFF(x), ((size_t)n + 1) * 2);
    uint8_t *v = VALS(x), *nv = (uint8_t *)(k + m) + ((size_t)m + 1) * 2;
    if (del) {
        memmove(k + i, k + i + 1, (size_t)(n - i - 1) * 8);
        memmove(nv, v, off[i]); memmove(nv + off[i], v + off[i + 1], (size_t)(off[n] - off[i + 1]));
        for (int j = i; j < n; j++) off[j] = (uint16_t)(off[j + 1] - vl);
    } else {
        memmove(nv + off[i] + vl, v + off[i], (size_t)(off[n] - off[i])); memmove(nv, v, off[i]); memcpy(nv + off[i], val, vl);
        memmove(k + i + 1, k + i, (size_t)(n - i) * 8); k[i] = key;
        for (int j = n; j >= i; j--) off[j + 1] = (uint16_t)(off[j] + vl);
    }
    H(x)->n = (uint16_t)m; memcpy(OFF(x), off, ((size_t)m + 1) * 2);
    uint32_t used = (uint32_t)sizeof(phdr) + 2 + wnew;
    if (bytes < ns_bytes(t->ns, l->id)) ns_resize(t->ns, l->id, bytes);
    else if (bytes > used) memset((uint8_t *)x + used, 0, bytes - used);
    changed(t, l->id);
    t->s.leaf_changed++; t->s.windows++; t->s.window_pages++;
    return true;
}

/* ---------------- operations ---------------- */

static void fold(cbt *t);
static void op_end(cbt *t) {
    ns_unfix_all(t->ns);
    if (t->cfg.digests && t->pt_n > 1024) fold(t);
}

static void *find_leaf(cbt *t, uint64_t key, nid_t *id) {
    nid_t c = t->root;
    for (int l = t->height - 1; l > 0; l--) { void *x = ns_fix_w(t->ns, c, 3); c = CH(x)[child_ix(x, key)]; }
    void *x = ns_fix(t->ns, c);
    *id = t->last_leaf = c; t->last_n = H(x)->n;
    return x;
}
bool cbt_get(cbt *t, uint64_t key, void *out, uint32_t *len) {
    t->s.gets++;
    nid_t id; void *x = find_leaf(t, key, &id);
    int n = H(x)->n, i = lbound(K(x), n, key);
    bool f = i < n && K(x)[i] == key;
    if (f) { uint32_t o = OFF(x)[i], l = OFF(x)[i + 1] - o; if (out) memcpy(out, VALS(x) + o, l); if (len) *len = l; }
    op_end(t);
    return f;
}
void cbt_put(cbt *t, uint64_t key, const void *val, uint32_t len) {
    if (len > t->cfg.max_val) { fprintf(stderr, "cbt: value of %u bytes exceeds max_val\n", len); abort(); }
    t->s.puts++;
    loc l = locate(t, 0, key); void *x = ns_fix(t->ns, l.id);
    int n = H(x)->n, i = lbound(K(x), n, key);
    t->last_leaf = l.id; t->last_n = n;
    bool f = i < n && K(x)[i] == key;
    if (f && (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]) == len) {
        memcpy(VALS(x) + OFF(x)[i], val, len);
        changed(t, l.id);
    } else {
        if (!f) t->size++;
        if (f || !leaf_edit(t, &l, x, i, key, val, len, false)) { item it = {key, (const uint8_t *)val, len, 0, 0}; replace(t, 0, key, key, &it, 1); }
    }
    op_end(t);
}
bool cbt_del(cbt *t, uint64_t key) {
    t->s.dels++;
    loc l = locate(t, 0, key); void *x = ns_fix(t->ns, l.id);
    int n = H(x)->n, i = lbound(K(x), n, key);
    bool f = i < n && K(x)[i] == key;
    if (f) { t->size--; if (!leaf_edit(t, &l, x, i, key, NULL, 0, true)) replace(t, 0, key, key, NULL, 0); }
    op_end(t);
    return f;
}
size_t cbt_scan(cbt *t, uint64_t lo, uint64_t hi, cbt_scan_fn fn, void *ctx) {
    t->s.scans++;
    size_t c = 0; bool go = true;
    while (go) {
        loc l = locate(t, 0, lo);
        void *x = ns_fix(t->ns, l.id); int n = H(x)->n;
        for (int i = lbound(K(x), n, lo); i < n && go; i++) {
            if (K(x)[i] > hi) { go = false; break; }
            c++;
            go = fn(ctx, K(x)[i], VALS(x) + OFF(x)[i], (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]));
        }
        ns_unfix_all(t->ns);
        if (l.last || l.hi > hi) break;
        lo = l.hi;
    }
    return c;
}
void cbt_last_leaf(const cbt *t, nid_t *id, int *n) { *id = t->last_leaf; *n = t->last_n; }

/* ---------------- digests of the whole tree ---------------- */

static void digest_of_leaf(cbt *t, nid_t id, uint8_t d[CBT_DIGEST]) {
    if (t->st[id] == 3) { memcpy(d, t->pt[pt_slot(t, id)].d, CBT_DIGEST); return; }
    void *x = ns_fix(t->ns, id);
    leaf_digest(x, d); t->s.hashed_pages++;
    ns_unfix(t->ns, id);
}
/* Refresh the subtree; true (and its digest) if anything below changed. */
static bool rehash(cbt *t, nid_t id, int lvl, uint8_t out[CBT_DIGEST]) {
    if (lvl == 0) { if (!(t->st[id] & 1)) return false; digest_of_leaf(t, id, out); t->st[id] = 0; return true; }
    void *x = ns_fix_w(t->ns, id, 3);
    int n = H(x)->n; size_t dl = prolly(t) ? PD : CBT_DIGEST;
    uint8_t *nd = NULL; bool *got = NULL; bool any = t->st[id] == 1;
    for (int i = 0; i < n; i++) {
        uint8_t d[CBT_DIGEST];
        if (!rehash(t, CH(x)[i], lvl - 1, d)) continue;
        if (!nd) { nd = (uint8_t *)xm((size_t)n * CBT_DIGEST); got = (bool *)calloc((size_t)n, 1); if (!got) abort(); }
        memcpy(nd + (size_t)i * CBT_DIGEST, d, CBT_DIGEST); got[i] = true; any = true;
    }
    if (!any) { ns_unfix(t->ns, id); return false; }
    if (prolly(t)) {
        if (nd) { for (int i = 0; i < n; i++) if (got[i]) memcpy(DG(x) + (size_t)i * PD, nd + (size_t)i * CBT_DIGEST, PD); ns_dirty(t->ns, id); }
        inner_digest(lvl, n, K(x), DG(x), dl, out);
    } else {
        if (!nd) { nd = (uint8_t *)xm((size_t)n * CBT_DIGEST); got = (bool *)calloc((size_t)n, 1); if (!got) abort(); }
        nid_t sd = H(x)->side;
        const uint8_t *s = sd ? (const uint8_t *)ns_fix(t->ns, sd) : NULL;
        if (s) {
            t->s.side_reads++;
            if (t->dig_hook) t->dig_hook(t->dig_hook_ctx, sd, ns_bytes(t->ns, sd), false);
        }
        for (int i = 0; i < n; i++) if (!got[i]) {
            const uint8_t *d = s ? side_find(s, CH(x)[i], i) : NULL;
            if (d) memcpy(nd + (size_t)i * CBT_DIGEST, d, CBT_DIGEST);
            else {                                  /* never hashed: compute it */
                t->st[CH(x)[i]] = 1;
                if (!rehash(t, CH(x)[i], lvl - 1, nd + (size_t)i * CBT_DIGEST)) abort();
            }
        }
        side_write(t, id, CH(x), nd, n);
        inner_digest(lvl, n, K(x), nd, dl, out);
        if (H(x)->side) ns_unfix(t->ns, H(x)->side);
    }
    t->st[id] = 0; t->s.hashed_pages++;
    free(nd); free(got);
    ns_unfix(t->ns, id);
    return true;
}
static void fold(cbt *t) {
    if (t->root_ok) return;
    grow_state(t);
    uint8_t d[CBT_DIGEST];
    if (rehash(t, t->root, t->height - 1, d)) memcpy(t->root_digest, d, CBT_DIGEST);
    else {                                          /* only the height changed: rehash the top page */
        t->st[t->root] = 1;
        if (rehash(t, t->root, t->height - 1, d)) memcpy(t->root_digest, d, CBT_DIGEST);
    }
    memset(t->pt, 0, (t->pt_mask + 1) * sizeof(pend)); t->pt_n = 0;
    t->root_ok = true; t->s.folds++;
    ns_unfix_all(t->ns);
}
void cbt_root(cbt *t, uint8_t out[CBT_DIGEST]) {
    if (!t->cfg.digests) { memset(out, 0, CBT_DIGEST); return; }
    fold(t);
    memcpy(out, t->root_digest, CBT_DIGEST);
}
void cbt_set_digest_hook(cbt *t, cbt_digest_hook fn, void *ctx) {
    t->dig_hook = fn;
    t->dig_hook_ctx = ctx;
}

/* ---------------- diff ---------------- */

typedef struct { uint64_t key; nid_t id; uint8_t d[CBT_DIGEST]; } dent;
typedef struct { dent *v; size_t n, cap; } dvec;
static void dpush(dvec *a, dent e) { if (a->n == a->cap) { a->cap = a->cap ? 2 * a->cap : 64; a->v = (dent *)xr(a->v, a->cap * sizeof(dent)); } a->v[a->n++] = e; }
static void expand(cbt *t, dvec *v, cbt_diff_stats *st) {        /* pages -> their children */
    dvec o = {0}; size_t dl = prolly(t) ? PD : CBT_DIGEST;
    for (size_t i = 0; i < v->n; i++) {
        void *x = ns_fix_w(t->ns, v->v[i].id, 3); int n = H(x)->n;
        const uint8_t *s = prolly(t) ? NULL : (const uint8_t *)ns_fix(t->ns, H(x)->side);
        for (int j = 0; j < n; j++) {
            dent e; memset(&e, 0, sizeof e); e.key = K(x)[j]; e.id = CH(x)[j];
            const uint8_t *d = s ? side_find(s, e.id, j) : DG(x) + (size_t)j * PD;
            if (!d) abort();
            memcpy(e.d, d, dl); dpush(&o, e);
        }
        if (st) { st->bytes += 16 + (uint64_t)n * (8 + dl); st->pages++; }
        ns_unfix_all(t->ns);
    }
    free(v->v); *v = o;
}
static void prune(dvec *a, dvec *b) {
    size_t i = 0, j = 0, x = 0, y = 0;
    while (i < a->n || j < b->n) {
        if (i < a->n && j < b->n && a->v[i].key == b->v[j].key) {
            if (memcmp(a->v[i].d, b->v[j].d, CBT_DIGEST)) { a->v[x++] = a->v[i]; b->v[y++] = b->v[j]; }
            i++; j++;
        } else if (j >= b->n || (i < a->n && a->v[i].key < b->v[j].key)) a->v[x++] = a->v[i++];
        else b->v[y++] = b->v[j++];
    }
    a->n = x; b->n = y;
}
void cbt_diff(cbt *a, cbt *b, cbt_diff_fn fn, void *ctx, cbt_diff_stats *st) {
    cbt_diff_stats z = {0}; uint8_t ra[CBT_DIGEST], rb[CBT_DIGEST];
    cbt_root(a, ra); cbt_root(b, rb);
    z.bytes = CBT_DIGEST; z.rounds = 1;
    if (memcmp(ra, rb, CBT_DIGEST)) {
        dvec va = {0}, vb = {0}; dent e; memset(&e, 0, sizeof e);
        e.id = a->root; dpush(&va, e); e.id = b->root; dpush(&vb, e);
        int la = a->height - 1, lb = b->height - 1;
        while (la > 0 || lb > 0) {
            int hi = la > lb ? la : lb;
            if (la == hi) { expand(a, &va, NULL); la--; }
            if (lb == hi) { expand(b, &vb, &z); lb--; z.rounds++; }
            if (la == lb) prune(&va, &vb);
        }
        gathered ga = {0}, gb = {0};
        for (size_t i = 0; i < va.n; i++) { gpage(a, &ga, ns_fix(a->ns, va.v[i].id), ns_bytes(a->ns, va.v[i].id)); ns_unfix_all(a->ns); }
        for (size_t i = 0; i < vb.n; i++) { gpage(b, &gb, ns_fix(b->ns, vb.v[i].id), ns_bytes(b->ns, vb.v[i].id)); ns_unfix_all(b->ns); }
        z.leaves = vb.n; z.rounds++;
        for (int i = 0; i < gb.n; i++) z.bytes += gb.it[i].w;
        int i = 0, j = 0;
        while (i < ga.n || j < gb.n) {
            const item *p = i < ga.n ? &ga.it[i] : NULL, *q = j < gb.n ? &gb.it[j] : NULL;
            if (p && q && p->key == q->key) {
                if (p->len != q->len || memcmp(p->p, q->p, p->len)) { z.keys++; if (fn) fn(ctx, p->key, p->p, p->len, q->p, q->len); }
                i++; j++;
            } else if (!q || (p && p->key < q->key)) { z.keys++; if (fn) fn(ctx, p->key, p->p, p->len, NULL, 0); i++; }
            else { z.keys++; if (fn) fn(ctx, q->key, NULL, 0, q->p, q->len); j++; }
        }
        gclear(&ga); gclear(&gb); free(ga.it); free(ga.blk); free(gb.it); free(gb.blk); free(va.v); free(vb.v);
    }
    if (st) *st = z;
}

/* ---------------- open / checkpoint / close ---------------- */

static void pin_rec(cbt *t, nid_t id, int lvl) {
    if (lvl == 0) return;
    ns_set_resident(t->ns, id, true);
    void *x = ns_fix_w(t->ns, id, 3);
    if (lvl > 1) for (int i = 0; i < H(x)->n; i++) pin_rec(t, CH(x)[i], lvl - 1);
    ns_unfix(t->ns, id);
}
static void mark_sides(cbt *t, nid_t id, int lvl) {
    if (lvl == 0) return;
    void *x = ns_fix_w(t->ns, id, 3);
    if (H(x)->side) { t->st[H(x)->side] = 0xFF; ns_set_digest_node(t->ns, H(x)->side, true); }
    if (lvl > 1) for (int i = 0; i < H(x)->n; i++) mark_sides(t, CH(x)[i], lvl - 1);
    ns_unfix(t->ns, id);
}
cbt *cbt_open(const char *path, const cbt_config *cfg, size_t budget, bool create, uint64_t *ck_lsn) {
    cbt *t = (cbt *)calloc(1, sizeof *t); if (!t) abort();
    void *meta = NULL; size_t ml = 0; uint64_t ck = 0;
    char *dp = (char *)xm(strlen(path) + 4); strcpy(dp, path); strcat(dp, ".db");
    t->ns = ns_open(dp, budget, create, &meta, &ml, &ck);
    free(dp);
    t->cfg = *cfg;
    if (meta && ml == sizeof(cmeta)) {
        cmeta m; memcpy(&m, meta, sizeof m);
        if (m.magic != MAGIC) { fprintf(stderr, "cbt: not a cbt database\n"); abort(); }
        t->cfg.rule = (cbt_rule)m.rule; t->cfg.max_val = m.max_val; t->cfg.prolly_target = m.target; t->cfg.seed = m.seed;
        t->root = m.root; t->height = (int)m.height; t->size = m.size;
        if (m.digests && cfg->digests) { memcpy(t->root_digest, m.dig, CBT_DIGEST); t->root_ok = true; }
    }
    free(meta);
    if (!t->cfg.max_val || t->cfg.max_val > CBT_MAX_VAL) { fprintf(stderr, "cbt: max_val must be 1..%u\n", CBT_MAX_VAL); abort(); }
    if (!t->cfg.prolly_target) t->cfg.prolly_target = 4096;
    t->pt_mask = 63; t->pt = (pend *)calloc(64, sizeof(pend)); if (!t->pt) abort();
    if (t->cfg.digests) ns_set_write_hook(t->ns, on_write, t);
    if (!t->root) { t->root = put_page(t, 0, 0, NULL, 0, 0); t->height = 1; }
    grow_state(t);
    if (t->cfg.pin_inner) pin_rec(t, t->root, t->height - 1);
    if (t->cfg.digests) {
        mark_sides(t, t->root, t->height - 1);
        /* If reopened after a lazy checkpoint (m.digests == 0), mark non-sidecar
         * nodes stale so a subsequent cbt_root() computes exact digests safely. */
        if (!create && !t->root_ok) {
            size_t slots = ns_node_slots(t->ns);
            for (size_t id = 1; id < slots; id++)
                if (t->st[id] != 0xFF) t->st[id] = 1;
        }
    }
    ns_unfix_all(t->ns);
    cbt_set_budget(t, budget);
    ns_reset_stats(t->ns);
    if (ck_lsn) *ck_lsn = ck;
    return t;
}
void cbt_checkpoint(cbt *t, uint64_t lsn) {
    /* Defer fold() during checkpoints when digest pool is explicitly 0 and no
     * digest has been requested yet; m.digests=0 ensures crash-safe rehash on reopen. */
    bool lazy_skip = t->cfg.digests && ns_digest_split_enabled(t->ns)
                     && ns_digest_budget_bytes(t->ns) == 0 && t->s.folds == 0 && !t->root_ok;
    if (t->cfg.digests && !lazy_skip) fold(t);
    cmeta m; memset(&m, 0, sizeof m);
    m.magic = MAGIC; m.rule = t->cfg.rule; m.max_val = t->cfg.max_val; m.target = t->cfg.prolly_target;
    m.root = t->root; m.height = (uint32_t)t->height; m.digests = (t->cfg.digests && t->root_ok) ? 1u : 0u;
    m.seed = t->cfg.seed; m.size = t->size;
    memcpy(m.dig, t->root_digest, CBT_DIGEST);
    ns_checkpoint(t->ns, &m, sizeof m, lsn);
}
void cbt_close(cbt *t) { ns_close(t->ns); free(t->st); free(t->pt); free(t); }

static size_t side_dram(const cbt *t) {
    return ns_overhead_bytes(t->ns) + (t->cfg.digests ? t->cap_st + (t->pt_mask + 1) * sizeof(pend) : 0);
}
void cbt_set_budget(cbt *t, size_t b) { size_t s = side_dram(t); ns_set_budget(t->ns, b > s ? b - s : 0); }
size_t cbt_dram_bytes(const cbt *t) { return ns_resident_bytes(t->ns) + side_dram(t); }
size_t cbt_size(const cbt *t) { return t->size; }
int cbt_height(const cbt *t) { return t->height; }
nstore *cbt_store(cbt *t) { return t->ns; }
const cbt_stats *cbt_get_stats(const cbt *t) { return &t->s; }
void cbt_reset_stats(cbt *t) { memset(&t->s, 0, sizeof t->s); ns_reset_stats(t->ns); }

/* ---------------- tests ---------------- */

typedef struct { uint64_t key; uint32_t w; } kw;
typedef struct { kw *k; size_t n, cap; uint64_t *start; size_t np, cp; } level_dump;
static void dump(cbt *t, nid_t id, int lvl, int want, uint64_t lo, level_dump *o, bool *ok) {
    void *x = ns_fix_w(t->ns, id, lvl ? 3 : 1); int n = H(x)->n;
    if (H(x)->level != lvl) *ok = false;
    for (int i = 1; i < n; i++) if (K(x)[i - 1] >= K(x)[i]) *ok = false;
    if (lvl && n && K(x)[0] != lo) *ok = false;
    if (lvl == want) {
        if (o->np == o->cp) { o->cp = o->cp ? 2 * o->cp : 256; o->start = (uint64_t *)xr(o->start, o->cp * 8); }
        o->start[o->np++] = o->n;
        for (int i = 0; i < n; i++) {
            if (o->n == o->cap) { o->cap = o->cap ? 2 * o->cap : 1024; o->k = (kw *)xr(o->k, o->cap * sizeof(kw)); }
            o->k[o->n++] = (kw){K(x)[i], item_w(t, lvl, lvl ? 0 : (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]))};
        }
    } else for (int i = 0; i < n; i++) dump(t, CH(x)[i], lvl - 1, want, K(x)[i], o, ok);
    ns_unfix(t->ns, id);
}
static bool check(cbt *t, bool certs_only) {
    bool ok = true;
    ns_unfix_all(t->ns);
    for (int lvl = 0; lvl < t->height && ok; lvl++) {
        level_dump d = {0};
        dump(t, t->root, t->height - 1, lvl, 0, &d, &ok);
        ns_unfix_all(t->ns);
        if (lvl == 0 && d.n != t->size) ok = false;
        if (lvl == t->height - 1 && (d.np != 1 || (lvl && d.n < 2))) ok = false;
        int n = (int)d.n; ivec c = {0};
        uint64_t *h = (uint64_t *)xm(((size_t)n + 1) * 8), *pre = (uint64_t *)xm(((size_t)n + 1) * 8);
        pre[0] = 0; for (int i = 0; i < n; i++) { h[i] = hk(t, lvl, d.k[i].key); pre[i + 1] = pre[i] + d.k[i].w; }
        if (certs_only && !prolly(t)) {
            uint32_t C = cap_of(lvl), L = minw(t, lvl);
            for (size_t j = 0; j < d.np && ok; j++) {
                int s = (int)d.start[j], e = j + 1 < d.np ? (int)d.start[j + 1] : n;
                uint64_t hl = j ? h[s] : 0, hr = j + 1 < d.np ? h[e] : 0;
                if (pre[e] - pre[s] > C || (d.np > 1 && pre[e] - pre[s] < L)) ok = false;
                if (certify(h, pre, s, e, hl, hr, L)) ok = false;
                if (j) { int s0 = (int)d.start[j - 1]; if (!needed(j > 1 ? h[s0] : 0, h[s], hr, pre[s] - pre[s0], pre[e] - pre[s], C)) ok = false; }
            }
        } else {
            if (prolly(t)) { item *it = (item *)xm((size_t)n * sizeof(item)); for (int i = 0; i < n; i++) it[i] = (item){d.k[i].key, NULL, 0, d.k[i].w, 0}; prolly_cuts(t, lvl, it, n, &c); free(it); }
            else canon_cuts(h, pre, 0, n, cap_of(lvl), minw(t, lvl), &c);
            if ((size_t)c.n + 1 != d.np) ok = false;
            for (int i = 0; i < c.n && ok; i++) if ((uint64_t)c.v[i] != d.start[i + 1]) ok = false;
        }
        free(h); free(pre); free(c.v); free(d.k); free(d.start);
    }
    return ok && ns_validate(t->ns);
}
bool cbt_validate(cbt *t) { return check(t, false); }
bool cbt_certify(cbt *t) { return check(t, true); }

static uint64_t shape_rec(cbt *t, nid_t id, int lvl) {
    void *x = ns_fix_w(t->ns, id, lvl ? 3 : 1); int n = H(x)->n;
    uint64_t h = mix(((uint64_t)lvl << 32) + (uint64_t)n);
    for (int i = 0; i < n; i++) {
        h = mix(h ^ K(x)[i]);
        if (lvl) h = mix(h ^ shape_rec(t, CH(x)[i], lvl - 1));
        else { const uint8_t *v = VALS(x) + OFF(x)[i]; int l = OFF(x)[i + 1] - OFF(x)[i]; h = mix(h ^ (uint64_t)l); for (int j = 0; j < l; j++) h = (h ^ v[j]) * 1099511628211ull; }
    }
    ns_unfix(t->ns, id);
    return h;
}
uint64_t cbt_shape(cbt *t) { uint64_t h = shape_rec(t, t->root, t->height - 1); ns_unfix_all(t->ns); return h; }

static void lay_rec(cbt *t, nid_t id, int lvl, uint64_t *lf, uint64_t *in, uint64_t *bl, uint64_t *w) {
    if (!lvl) { *w += page_weight(t, id); (*lf)++; *bl += (ns_bytes(t->ns, id) + 16 + NS_BLOCK - 1) / NS_BLOCK; ns_unfix(t->ns, id); return; }
    void *x = ns_fix_w(t->ns, id, 3); (*in)++;
    for (int i = 0; i < H(x)->n; i++) lay_rec(t, CH(x)[i], lvl - 1, lf, in, bl, w);
    ns_unfix(t->ns, id);
}
void cbt_layout(cbt *t, uint64_t *lf, uint64_t *in, uint64_t *bl, double *fill) {
    uint64_t w = 0; *lf = *in = *bl = 0;
    lay_rec(t, t->root, t->height - 1, lf, in, bl, &w);
    *fill = (double)w / ((double)*bl * NS_BLOCK);
    ns_unfix_all(t->ns);
}

bool cbt_iter_leaf_buf(const cbt *t, const void *buf, cbt_scan_fn fn, void *ctx) {
    (void)t;
    void *x = (void *)buf;
    if (!x || H(x)->level != 0) return false;
    int n = H(x)->n;
    for (int i = 0; i < n; i++) {
        uint32_t len = (uint32_t)(OFF(x)[i + 1] - OFF(x)[i]);
        if (!fn(ctx, K(x)[i], VALS(x) + OFF(x)[i], len)) break;
    }
    return true;
}
