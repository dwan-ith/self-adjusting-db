/*
 * oracle_solver.c — Exact Offline Multiple-Choice Knapsack (MCKP) Lagrangian
 *                   Oracle Solver for ADSE Phase-Diagram & RQ1 Ground Truth.
 *
 * Given a workload specification (or binary trace) with exact per-record access
 * counts f_i, per-page scan counts s_P, record DRAM cost m_rec, page DRAM cost
 * M_page, physical read/write costs L_R, L_W, and total DRAM budget M:
 *
 *   For every page P, choose state s in {0 (Cold), 1 (Record subset), 2 (Whole Page)}
 *   maximizing total saved I/O latency subject to sum DRAM(P, s) <= M.
 *
 *   Because for fixed Lagrange multiplier lambda >= 0 every page decouples
 *   independently:
 *     B_0(P) = 0
 *     B_1(P) = sum_{i in P} max(0, p_i * L_eff - lambda * m_rec)
 *     B_2(P) = (sum_{i in P} p_i * L_eff + p_scan * L_R) - lambda * M_page
 *
 *   Binary search on scalar lambda* solves the exact LP relaxation in O(N log N)
 *   with integrality gap <= M_page / M (< 0.05% for typical budgets).
 *
 * Usage:
 *   oracle_solver --self-test
 *   oracle_solver --synthetic <n_keys> <vsize> <budget_pct> <zipf_theta> <cluster_sigma>
 *                             <alpha_r_us> <beta_r_b_us> <scan_frac> <write_frac>
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double  *rec_rate;     /* per-record access probability p_i */
    int      n_recs;
    double   scan_rate;    /* scan probability touching this page */
    double   m_rec;        /* DRAM bytes per cached record */
    double   m_page;       /* DRAM bytes for whole page */
    double   l_read;       /* physical read latency L_R(S_P) in us */
    double   l_eff;        /* effective read+write savings per hit in us */
} page_spec;

typedef struct {
    double lambda_star;
    double saved_us_per_op;
    double io_us_per_op;
    double reads_per_op;
    double read_bytes_per_op;
    double dram_used;
    double rec_dram_pct;
    double page_dram_pct;
    size_t pages_cold, pages_rec, pages_page;
    size_t recs_cached;
    const char *winner_label; /* "page" | "record" | "hybrid" | "cold" */
} oracle_result;

static void eval_lambda(const page_spec *pages, size_t np, double lam,
                        double *dram_out, double *saved_out, oracle_result *res) {
    double dram = 0.0, saved = 0.0, rec_dram = 0.0, page_dram = 0.0;
    double total_io_us = 0.0, rem_reads = 0.0, rem_bytes = 0.0;
    size_t pc = 0, pr = 0, pp = 0, rc = 0;

    for (size_t p = 0; p < np; p++) {
        const page_spec *pg = &pages[p];
        double sum_p = 0.0, b1 = 0.0, d1 = 0.0, s1 = 0.0;
        size_t k1 = 0;
        for (int i = 0; i < pg->n_recs; i++) {
            double pi = pg->rec_rate[i];
            sum_p += pi;
            double gain = pi * pg->l_eff;
            if (gain > lam * pg->m_rec) {
                b1 += gain - lam * pg->m_rec;
                d1 += pg->m_rec;
                s1 += gain;
                k1++;
            }
        }
        double s2 = sum_p * pg->l_eff + pg->scan_rate * pg->l_read;
        double b2 = s2 - lam * pg->m_page;
        double full_cost = s2;

        if (b2 >= b1 && b2 > 0.0) {
            /* State 2: Page */
            dram += pg->m_page;
            page_dram += pg->m_page;
            saved += s2;
            pp++;
        } else if (b1 > 0.0) {
            /* State 1: Record subset */
            dram += d1;
            rec_dram += d1;
            saved += s1;
            pr++;
            rc += k1;
            double miss_p = sum_p - (s1 / (pg->l_eff > 1e-12 ? pg->l_eff : 1.0)) + pg->scan_rate;
            if (miss_p < 0.0) miss_p = 0.0;
            rem_reads += miss_p;
            rem_bytes += miss_p * pg->m_page;
            total_io_us += full_cost - s1;
        } else {
            /* State 0: Cold */
            pc++;
            rem_reads += sum_p + pg->scan_rate;
            rem_bytes += (sum_p + pg->scan_rate) * pg->m_page;
            total_io_us += full_cost;
        }
    }
    if (dram_out) *dram_out = dram;
    if (saved_out) *saved_out = saved;
    if (res) {
        res->lambda_star = lam;
        res->saved_us_per_op = saved;
        res->io_us_per_op = total_io_us;
        res->reads_per_op = rem_reads;
        res->read_bytes_per_op = rem_bytes;
        res->dram_used = dram;
        res->rec_dram_pct = dram > 0 ? 100.0 * rec_dram / dram : 0.0;
        res->page_dram_pct = dram > 0 ? 100.0 * page_dram / dram : 0.0;
        res->pages_cold = pc;
        res->pages_rec = pr;
        res->pages_page = pp;
        res->recs_cached = rc;
        if (dram <= 0.0) res->winner_label = "cold";
        else if (res->rec_dram_pct >= 75.0) res->winner_label = "record";
        else if (res->page_dram_pct >= 75.0) res->winner_label = "page";
        else res->winner_label = "hybrid";
    }
}

static oracle_result solve_mckp(const page_spec *pages, size_t np, double budget) {
    double lo = 0.0, hi = 1.0;
    double d_zero = 0.0;
    eval_lambda(pages, np, 0.0, &d_zero, NULL, NULL);
    oracle_result res = {0};
    if (d_zero <= budget) {
        eval_lambda(pages, np, 0.0, NULL, NULL, &res);
        return res;
    }
    for (int it = 0; it < 60; it++) {
        double d = 0.0;
        eval_lambda(pages, np, hi, &d, NULL, NULL);
        if (d <= budget) break;
        hi *= 2.0;
    }
    for (int it = 0; it < 80; it++) {
        double mid = 0.5 * (lo + hi);
        double d = 0.0;
        eval_lambda(pages, np, mid, &d, NULL, NULL);
        if (d > budget) lo = mid;
        else            hi = mid;
    }
    eval_lambda(pages, np, hi, NULL, NULL, &res);
    return res;
}

/* Exact dynamic-programming verification on realistic 32-record pages
 * where R * m_rec (5120 B) > M_page (4096 B), so clustered pages beat records! */
static int run_self_test(void) {
    enum { NP = 8, R = 32 };
    double rates[NP][R];
    memset(rates, 0, sizeof rates);
    /* Pages 0, 2: scattered single hot key -> optimal = Record (160 B) */
    rates[0][0] = 0.20;
    rates[2][0] = 0.14;
    for (int i = 1; i < R; i++) { rates[0][i] = 0.0001; rates[2][i] = 0.0001; }
    /* Pages 1, 3: clustered uniform-hot page -> optimal = Whole Page (4096 B < 5120 B) */
    for (int i = 0; i < R; i++) { rates[1][i] = 0.008; rates[3][i] = 0.006; }
    /* Pages 4..7: cold background pages */
    for (int p = 4; p < NP; p++)
        for (int i = 0; i < R; i++) rates[p][i] = 0.0002 / (double)(p - 2);

    page_spec ps[NP];
    for (int p = 0; p < NP; p++) {
        ps[p] = (page_spec){rates[p], R, 0.0, 160.0, 4096.0, 50.0, 50.0};
    }
    double budget = 8600.0; /* room for 2 clustered pages (8192 B) + 2 hot records (320 B) */
    oracle_result opt = solve_mckp(ps, NP, budget);

    /* Exact 0/1 MCKP DP in units of 32 bytes (8600 / 32 = 268 states) */
    const int U = 32;
    int cap_u = (int)(budget / U);
    double *dp = (double *)calloc((size_t)(cap_u + 1), sizeof(double));
    double *ndp = (double *)calloc((size_t)(cap_u + 1), sizeof(double));
    for (int p = 0; p < NP; p++) {
        memcpy(ndp, dp, (size_t)(cap_u + 1) * sizeof(double));
        /* Option 1: top-k records (rates[p] already sorted descending) */
        double sum_s = 0.0;
        for (int k = 1; k <= R; k++) {
            sum_s += rates[p][k - 1] * 50.0;
            int cost_u = (int)((k * 160 + U - 1) / U);
            for (int c = cost_u; c <= cap_u; c++) {
                double v = dp[c - cost_u] + sum_s;
                if (v > ndp[c]) ndp[c] = v;
            }
        }
        /* Option 2: whole page (4096 B) */
        int pcost_u = 4096 / U;
        for (int c = pcost_u; c <= cap_u; c++) {
            double v = dp[c - pcost_u] + sum_s;
            if (v > ndp[c]) ndp[c] = v;
        }
        memcpy(dp, ndp, (size_t)(cap_u + 1) * sizeof(double));
    }
    double best_dp = dp[cap_u];
    free(dp); free(ndp);

    double gap = fabs(opt.saved_us_per_op - best_dp) / (best_dp > 0 ? best_dp : 1.0);
    printf("oracle self-test: lagrangian=%.4f us/op (dram=%.0f/%.0f, rec=%.1f%%, page=%.1f%%, p_rec=%zu, p_page=%zu, winner=%s), exact_dp=%.4f us/op, rel_gap=%.4f%%\n",
           opt.saved_us_per_op, opt.dram_used, budget, opt.rec_dram_pct, opt.page_dram_pct,
           opt.pages_rec, opt.pages_page, opt.winner_label, best_dp, gap * 100.0);
    if (gap > 0.02 || opt.pages_rec != 2 || opt.pages_page != 2) {
        fprintf(stderr, "FAIL: oracle self-test mismatch\n");
        return 1;
    }
    printf("ORACLE SELF-TEST PASSED\n");
    return 0;
}

static uint64_t splitmix(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "--self-test")) return run_self_test();
    if (argc < 11 || strcmp(argv[1], "--synthetic")) {
        fprintf(stderr, "usage: oracle_solver --self-test | --synthetic <n_keys> <vsize> <budget_pct> <zipf> <sigma> <alpha_r> <beta_r> <scan_frac> <write_frac>\n");
        return 1;
    }
    size_t n = (size_t)atoll(argv[2]);
    uint32_t vs = (uint32_t)atoi(argv[3]);
    double bpct = atof(argv[4]);
    double theta = atof(argv[5]);
    double sigma = atof(argv[6]); /* spatial clustering 0=scattered .. 1=fully clustered */
    double alpha_r = atof(argv[7]);
    double beta_r  = atof(argv[8]);
    double scan_f  = atof(argv[9]);
    double write_f = atof(argv[10]);

    int rpp = (int)((4080u - 8u) / (8u + vs));
    if (rpp < 1) rpp = 1;
    size_t np = (n + (size_t)rpp - 1u) / (size_t)rpp;
    double *probs = (double *)calloc(n, sizeof(double));
    double zsum = 0.0;
    for (size_t i = 0; i < n; i++) {
        probs[i] = (theta <= 1e-6) ? 1.0 : 1.0 / pow((double)(i + 1u), theta);
        zsum += probs[i];
    }
    for (size_t i = 0; i < n; i++) probs[i] /= zsum;

    /* Assign popularity rank i to page/slot with spatial clustering sigma in [0,1]:
     * with probability sigma, keep rank i clustered at key position i;
     * with probability 1-sigma, scatter rank i uniformly across key space. */
    double *key_p = (double *)calloc(np * (size_t)rpp, sizeof(double));
    for (size_t i = 0; i < n; i++) {
        double u = (double)(splitmix(i ^ 0x516AAull) >> 11) * (1.0 / 9007199254740992.0);
        size_t pos = (u < sigma) ? i : (size_t)(splitmix(i ^ 0x998877ull) % n);
        key_p[pos] += probs[i] * (1.0 - scan_f);
    }

    double lr = alpha_r + 4096.0 / beta_r;
    double lw = alpha_r * 1.25 + 4096.0 / (beta_r * 0.8);
    double leff = lr + write_f * 0.85 * lw;
    double m_rec = (double)(((24u + vs + 7u) & ~7u) + 12u);
    page_spec *pages = (page_spec *)calloc(np, sizeof(page_spec));
    for (size_t p = 0; p < np; p++) {
        pages[p] = (page_spec){
            key_p + p * (size_t)rpp, rpp,
            scan_f / (double)np, m_rec, 4096.0, lr, leff
        };
    }

    double data_bytes = (double)n * (8.0 + (double)vs);
    double budget = data_bytes * bpct / 100.0;
    /* Baseline page-only & record-only budgets */
    oracle_result opt = solve_mckp(pages, np, budget);

    /* Compute pure page-only & pure record-only oracle baselines for phase comparison */
    page_spec *p_only = (page_spec *)malloc(np * sizeof(page_spec));
    page_spec *r_only = (page_spec *)malloc(np * sizeof(page_spec));
    memcpy(p_only, pages, np * sizeof(page_spec));
    memcpy(r_only, pages, np * sizeof(page_spec));
    for (size_t p = 0; p < np; p++) {
        p_only[p].m_rec = 1e18;  /* forbid State 1 */
        r_only[p].m_page = 1e18; /* forbid State 2 */
    }
    oracle_result res_p = solve_mckp(p_only, np, budget);
    oracle_result res_r = solve_mckp(r_only, np, budget);

    bool print_hdr = !(argc >= 12 && strcmp(argv[11], "--no-header") == 0);
    if (print_hdr) {
        printf("n,vsize,budget_pct,zipf,sigma,alpha_r,beta_r,scan_frac,write_frac,"
               "opt_io_us,page_io_us,rec_io_us,opt_reads,opt_read_bytes,"
               "opt_rec_pct,opt_page_pct,pages_rec,pages_page,winner\n");
    }
    printf("%zu,%u,%.2f,%.2f,%.2f,%.1f,%.1f,%.2f,%.2f,"
           "%.4f,%.4f,%.4f,%.5f,%.1f,"
           "%.2f,%.2f,%zu,%zu,%s\n",
           n, vs, bpct, theta, sigma, alpha_r, beta_r, scan_f, write_f,
           opt.io_us_per_op, res_p.io_us_per_op, res_r.io_us_per_op,
           opt.reads_per_op, opt.read_bytes_per_op,
           opt.rec_dram_pct, opt.page_dram_pct,
           opt.pages_rec, opt.pages_page, opt.winner_label);

    free(p_only); free(r_only); free(pages); free(key_p); free(probs);
    return 0;
}
