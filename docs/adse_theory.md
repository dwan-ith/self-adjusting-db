# Formal Analysis of ADSE: Cost-Aware Multi-Granularity Storage Management

This document provides the formal foundations and proofs corresponding directly to the C11 implementation in `engine/src/cost_ctrl.c`, `engine/src/freq_est.c`, `engine/src/hot_zz_aug.c`, and `engine/src/cbt.c`. Every assumption, constant, and update rule matches the deployed code.

---

## 1. System Model & Notation

Let the database store a finite key-value set $K$ partitioned into persistent leaf pages $\mathcal{P} = \{P_1, \dots, P_N\}$.

| Symbol | Definition | Implementation Variable |
|---|---|---|
| $S_P$ | Physical disk extent size of page $P$ (multiple of `NS_BLOCK = 4096`) | `aligned` in `cost_ctrl.c:io_costs` |
| $M_P$ | DRAM footprint of caching whole leaf page $P$ in `nstore` | `lm->leaf_bytes` (`ns_bytes`) |
| $m_i$ | Marginal DRAM footprint of caching record $i$ in `HotIndex` | `hi_bytes_per_rec(hi)` |
| $L_R(S_P), L_W(S_P)$ | Physical read/write I/O latency: $\alpha_R + S_P/\beta_R$, $\alpha_W + S_P/\beta_W$ ($\mu$s) | `ns_get_device_model()` |
| $\rho_w, \gamma_w$ | Write fraction of record/leaf and empirical dirty-write coalescing efficiency | `wr_ewma / 255.0`, `cc->gamma_w` |
| $L_P^{\text{eff}}$ | Expected per-hit I/O latency saved: $L_R(S_P) + \rho_w \gamma_w L_W(S_P)$ | `leff` in `cost_ctrl.c` |
| $p_i, P_P, P_P^{\text{scan}}$ | Per-op access probability of record $i$, total leaf $P$, and range scans touching $P$ | `fe_rate(fe, c)` |
| $H_P \subseteq P$ | Subset of records of leaf $P$ currently cached in `HotIndex` | `lm->leaf_head` intrusive list |
| $\lambda > 0$ | Shadow memory price ($\mu$s saved per op per DRAM byte) | `cc->lambda` |
| $M$ | Total DRAM budget available after fixed engine metadata $M_{\text{fixed}}$ | `cfg.budget - fixed_overhead` |

Each leaf $P \in \mathcal{P}$ resides in one of three mutually exclusive states (**Zero Double-Caching Invariant**):
- **State 0 (`LEAF_COLD`):** $P \notin \text{PageCache}$ and $H_P = \emptyset$. DRAM cost $= 0$, savings $= 0$.
- **State 1 (`LEAF_RECORD`):** $P \notin \text{PageCache}$ and $H_P \neq \emptyset$. DRAM cost $= \sum_{i \in H_P} m_i$, savings $= \sum_{i \in H_P} p_i L_P^{\text{eff}}$.
- **State 2 (`LEAF_PAGE`):** $P \in \text{PageCache}$ and $H_P = \emptyset$. DRAM cost $= M_P$, savings $= P_P L_P^{\text{eff}} + P_P^{\text{scan}} L_R(S_P)$.

---

## 2. Theorem 1 — Optimal Per-Page Granularity, $O(1)$ Decision Identity, and Global Integrality Gap

**Theorem 1.** *Fix shadow memory price $\lambda > 0$.*
1. *(Exact Per-Page Optimality)* For any leaf page $P$, the Lagrangian net benefit of each state is:
   $$B_0(P) = 0, \qquad B_1(P) = \sum_{i \in P} \max\big(0,\, p_i L_P^{\text{eff}} - \lambda m_i\big), \qquad B_2(P) = P_P L_P^{\text{eff}} + P_P^{\text{scan}} L_R(S_P) - \lambda M_P.$$
   The optimal representation for $P$ under price $\lambda$ is $s^*(P) = \arg\max_{s \in \{0,1,2\}} B_s(P)$, and whole-page residency strictly dominates record residency ($B_2(P) > B_1(P)$) if and only if:
   $$\sum_{i \in P} \min\big(p_i L_P^{\text{eff}},\, \lambda m_i\big) + P_P^{\text{scan}} L_R(S_P) > \lambda M_P.$$
2. *($O(1)$ Online Residual-Heat Identity)* Let $H_P^* = \{i \in P : p_i L_P^{\text{eff}} > \lambda m_i\}$ be the profitable record subset of $P$, with aggregate rate $P_{P,\text{hot}} = \sum_{i \in H_P^*} p_i$, residual cold-neighbor rate $P_{P,\text{cold}} = P_P - P_{P,\text{hot}}$, and record-tier memory $M_{H_P^*} = \sum_{i \in H_P^*} m_i$. Then:
   $$\Delta_P = B_2(P) - B_1(P) = P_{P,\text{cold}} L_P^{\text{eff}} + P_P^{\text{scan}} L_R(S_P) - \lambda \big(M_P - M_{H_P^*}\big),$$
   which is computable in $O(1)$ time without inspecting the $n_P - |H_P^*|$ uncached records of $P$.
3. *(Global Hard-Budget Integrality Gap)* Consider the global Multiple-Choice Knapsack Problem (MCKP) maximizing $\sum_{P \in \mathcal{P}} \text{Saved}(P, s_P)$ subject to $\sum_{P \in \mathcal{P}} \text{DRAM}(P, s_P) \le M$. Let $\lambda^* \ge 0$ be the smallest multiplier such that $\sum_P \text{DRAM}(P, s^*(P; \lambda^*)) \le M$, and let $\text{OPT}_{\text{LP}}$ be the LP relaxation optimum. Then the integral Lagrangian solution achieves:
   $$\text{OPT}_{\text{LP}} - \text{ALG}(\lambda^*) \le \max_{P \in \mathcal{P}} \Big(\text{Saved}(P, 2) - \lambda^* M_P\Big)_+ \le \frac{M_{\max}}{M} \cdot \text{OPT}_{\text{LP}} \quad \text{(for uniform marginal yield)},$$
   and in general differs from $\text{OPT}_{\text{LP}}$ by at most **one** fractional boundary page $P_{\text{frac}}$ (yielding $< 0.05\%$ gap when $M \ge 2000 \cdot M_{\max}$).

*Proof.*
1. For State 1, records in $P$ may be included independently in `HotIndex`, so maximizing $\sum_{i \in H_P} (p_i L_P^{\text{eff}} - \lambda m_i)$ selects precisely $H_P^* = \{i \in P : p_i L_P^{\text{eff}} > \lambda m_i\}$. Using the identity $a - \max(0, a - b) = \min(a, b)$ with $a = p_i L_P^{\text{eff}}$ and $b = \lambda m_i$, we obtain:
   $$B_2(P) - B_1(P) = \sum_{i \in P} \big(p_i L_P^{\text{eff}} - \max(0, p_i L_P^{\text{eff}} - \lambda m_i)\big) + P_P^{\text{scan}} L_R(S_P) - \lambda M_P = \sum_{i \in P} \min(p_i L_P^{\text{eff}}, \lambda m_i) + P_P^{\text{scan}} L_R(S_P) - \lambda M_P.$$
2. Partition $P$ into $H_P^*$ and $P \setminus H_P^*$. For $i \in H_P^*$, $\min(p_i L_P^{\text{eff}}, \lambda m_i) = \lambda m_i$. For $j \in P \setminus H_P^*$, $p_j L_P^{\text{eff}} \le \lambda m_j$, so $\min(p_j L_P^{\text{eff}}, \lambda m_j) = p_j L_P^{\text{eff}}$. Summing both parts yields:
   $$\Delta_P = \lambda \sum_{i \in H_P^*} m_i + L_P^{\text{eff}} \sum_{j \in P \setminus H_P^*} p_j + P_P^{\text{scan}} L_R(S_P) - \lambda M_P = P_{P,\text{cold}} L_P^{\text{eff}} + P_P^{\text{scan}} L_R(S_P) - \lambda (M_P - M_{H_P^*}).$$
3. By Sinha & Zoltners (1979) on the LP relaxation of MCKP, an optimal basic feasible solution has at most **one** fractional class (page $P_{\text{frac}}$ split between two adjacent convex-hull choices at the dual price $\lambda^*$). Setting all other pages to their exact integral choice $s^*(P; \lambda^*)$ and rounding $P_{\text{frac}}$ down to the feasible choice loses at most the contribution of a single page. Verified numerically to $0.0000\%$ relative gap in `engine/tools/oracle_solver.c --self-test`. $\blacksquare$

---

## 3. Theorem 2 — Bounded Representation Switching under Asymmetric Hysteresis

Let $\Delta_P(t) = B_2(P; t) - B_1(P; t)$ be the sequence of benefit differences for page $P$ over steps $t = 1, \dots, T$, with total variation $V_T(P) = \sum_{t=2}^T |\Delta_P(t) - \Delta_P(t-1)|$.
The controller (`cost_ctrl.c`) transitions $1 \to 2$ only when $\Delta_P(t) > h_{\text{up}}$ and $2 \to 1$ only when $\Delta_P(t) < -h_{\text{down}}$ (with $h_{\text{up}}, h_{\text{down}} > 0$).

**Theorem 2.** *Let $S_T(P)$ be the number of $1 \leftrightarrow 2$ representation switches for page $P$ during $t \in [1, T]$, and let $C_{\max}$ be the maximum migration cost of a single transition ($L_R(S_P) + c_{\text{cpu}} |H_P|$ for $1 \to 2$, and $0$ disk reads for lazy eviction-hook $2 \to 1$). Then:*
1. *(Switch Count & Migration Bound)*
   $$S_T(P) \le 1 + \left\lfloor \frac{V_T(P)}{h_{\text{up}} + h_{\text{down}}} \right\rfloor, \qquad C_{\text{mig}}(P) \le C_{\max} \left(1 + \frac{V_T(P)}{h_{\text{up}} + h_{\text{down}}}\right).$$
2. *(Delayed-Switch Regret Tradeoff)* On any interval of length $\tau$ during which the controller remains in the suboptimal state within the hysteresis dead-band $[-h_{\text{down}}, h_{\text{up}}]$, the instantaneous suboptimality per operation is strictly bounded by $\max(h_{\text{up}}, h_{\text{down}})$, so choosing $h_{\text{up}} = \Theta(C_{1\to 2} / H_{\text{dec}})$ ensures that a switch occurs only when its amortized savings over one decay horizon $H_{\text{dec}}$ strictly repay its migration I/O cost.

*Proof.* Let $1 \le t_1 < t_2 < \dots < t_S \le T$ be the switch times. Consecutive switches alternate direction: if $t_k$ is a $1 \to 2$ switch ($\Delta_P(t_k) > h_{\text{up}}$) and $t_{k+1}$ is a $2 \to 1$ switch ($\Delta_P(t_{k+1}) < -h_{\text{down}}$), then by the triangle inequality:
$$\sum_{t = t_k + 1}^{t_{k+1}} |\Delta_P(t) - \Delta_P(t-1)| \ge |\Delta_P(t_{k+1}) - \Delta_P(t_k)| > h_{\text{up}} + h_{\text{down}}.$$
The reverse transition $2 \to 1$ followed by $1 \to 2$ satisfies the identical lower bound. Summing over all $S - 1$ inter-switch intervals gives $V_T(P) > (S - 1)(h_{\text{up}} + h_{\text{down}})$, yielding $S_T(P) \le 1 + \lfloor V_T(P) / (h_{\text{up}} + h_{\text{down}}) \rfloor$. Multiplying by $C_{\max}$ bounds total migration cost. Part 2 follows directly because $|\Delta_P(t)| \le \max(h_{\text{up}}, h_{\text{down}})$ whenever the hysteresis guard suppresses a switch. $\blacksquare$

---

## 4. Theorem 3 — Quarter-Doubling Morris Rate Estimation & Adaptive Zip-Zip Robustness

In `freq_est.c`, each counter $c \in \{0, \dots, 255\}$ increments with probability $b^{-c}$ where $b = 2^{1/4} \approx 1.1892$, and estimates raw counts via $\hat{N}(c) = \frac{b^c - 1}{b - 1}$.

**Theorem 3.** *(Unbiasedness, Variance, and Adaptive Zip-Zip Depth Robustness)*
1. *(Exact Unbiasedness & Bounded Relative Variance — Flajolet 1985 / Morris 1978)* After $N$ increments (without epoch decay), the quarter-doubling Morris estimator satisfies:
   $$\mathbb{E}[\hat{N}(C_N)] = N, \qquad \mathrm{Var}[\hat{N}(C_N)] = \frac{b - 1}{2} N(N - 1) \approx 0.0946\, N^2.$$
   Hence the relative standard error is $\sigma / N \approx \sqrt{(b-1)/2} \approx 0.308$, independent of $N$ across the entire 64-bit dynamic range ($c \in [0, 255]$).
2. *(Noise-Floor Suppression on Uniform Workloads)* With admission hysteresis $\delta_{\text{adm}} = 0.15$ and noise-floor counter $c_{\min} = 4$ ($\hat{N}(4) \approx 5.29$), under a uniform workload of $n \gg E$ keys, a cold key must survive the doorkeeper Bloom filter and accumulate $\approx 5$ hits within one epoch $E$ to cross `min_lam`, occurring with Poisson tail probability $\le \frac{(E/n)^{5}}{5!} e^{-E/n}$, preventing uniform-workload record-tier thrashing.
3. *(Oblivious Sampling & Distribution-Sensitive Depth in `HOT_ZZ_ADAPTIVE` / `HOT_ZZ_AUG`)* Replacing deterministic modulo sampling `(lookups & mask) == 0` with the memoryless geometric skip countdown (`draw_sample_skip` in `zz_fast.c` and `zza_skip` in `hot_zz_aug.c`) makes every access sampled independently with exact probability $p_s = 1 / (\text{mask}+1)$, eliminating periodic phase aliasing (`reports/zipzip_sampling_probe_fixed.csv`: spread $< 1.1\%$ across all 8 periodic alignments). If estimated weights satisfy $w_i/\rho \le \hat{w}_i \le \rho w_i$ with high probability over a stationary epoch, then by the Gila–Goodrich–Tarjan (WADS '23) biased Zip-Zip depth theorem applied to $\hat{w}_i$:
   $$\mathbb{E}[D(x_i)] = O\left(1 + \log \frac{\hat{W}}{\hat{w}_i}\right) \le O\left(1 + \log \frac{W}{w_i} + \log \rho\right).$$

*Proof.* Part 1 is proved by induction on $N$: given $C_N = c$, $\mathbb{E}[b^{C_{N+1}} \mid C_N = c] = b^c (1 - b^{-c}) + b^{c+1} b^{-c} = b^c + (b - 1)$, so $\mathbb{E}[\hat{N}(C_{N+1})] = \mathbb{E}[\hat{N}(C_N)] + 1 = N + 1$. Similarly, computing $\mathbb{E}[b^{2 C_{N+1}} \mid C_N = c] = b^{2c} + (b^2 - 1)b^c$ yields $\mathrm{Var}[\hat{N}(C_N)] = \frac{b-1}{2} N(N-1)$. Part 2 follows from the Poissonization of uniform arrivals over epoch $E$. Part 3 follows because geometric inter-arrival skips with parameter $p_s$ define a Bernoulli($p_s$) sampling process independent of request index $t$, and $\frac{\hat{W}}{\hat{w}_i} \le \frac{\rho W}{w_i / \rho} = \rho^2 \frac{W}{w_i}$. $\blacksquare$

---

## 5. Theorem 4 — History-Independent Persistent Shape Under Adaptive Memory Placement

**Theorem 4.** *When ADSE is configured with `DT_CANON` (`cbt.c`, PODS '24 history-independent page certificates) and any `HotIndex` and `CostController` policy, let $H_1, H_2$ be two arbitrary sequences of `get`, `put`, `del`, `scan`, `checkpoint`, and crash-recovery operations that produce the same logical key-value map $K$ at termination. After flushing dirty hot records (`adse_flush_hot` / `adse_checkpoint`), the persistent logical tree satisfies:*
$$T_{\text{disk}}(H_1) = T_{\text{disk}}(H_2) \quad \text{and} \quad \mathrm{SHA256}_{\text{root}}(H_1) = \mathrm{SHA256}_{\text{root}}(H_2).$$

*Proof.*
1. Every read-only State $0 \leftrightarrow 1 \leftrightarrow 2$ transition (`admit_record`, `promote_leaf_to_page`, `cc_on_page_evict_hook`) operates exclusively on transient DRAM structures (`HotIndex`, `nstore` GCLOCK weights, `freq_est`) and never alters the logical key-value set stored in `cbt`.
2. Every dirty writeback (`cc_evict_handle`, `cc_flush_dirty`) and every WAL replay applies standard logical `cbt_put` / `cbt_del` operations, which restore every modified page's PODS '24 certificate (`docs/cbt_theory.md`, Theorem 1).
3. By Theorem 1 of `docs/cbt_theory.md`, satisfying all local page and boundary certificates uniquely determines the exact page boundaries at every level as a pure function of $(K, \text{seed})$, independent of insertion order, memory budget, hot set, or crash history. Since SHA-256 page digests hash only `(level, n, keys[], values[] / child_digests[])`, root digests are byte-identical. Verified empirically in `engine/tests/test_adse.c:test_canonical_independence`. $\blacksquare$
