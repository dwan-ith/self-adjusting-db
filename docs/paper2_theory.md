# Online Frequency-Biased Zip-Zip Trees: Formal Theory and Guarantees (Paper 2)

This note states and proves the theoretical results for Paper 2 (*Online Frequency-Biased Zip-Zip Trees with Bounded Metadata and Sparse Restructuring*), matching the implementations in [`engine/src/zz_fast.c`](../engine/src/zz_fast.c) and [`engine/src/bzz.c`](../engine/src/bzz.c).

We distinguish explicitly between **proved theorems** and **open/empirical gaps** (following the project's review standards).

---

## 1. Model

Let $K$ be a set of $n$ distinct keys. Each key $x \in K$ is assigned a **two-rank pair** at time $t$:
$$r(x, t) = \bigl(r_1(x, t),\, r_2(x)\bigr), \qquad r_1(x, t) = g(x) + b_t(x),$$
where:
- $g(x) \sim \mathrm{Geom}(1/2)$ with $\Pr[g(x) = k] = 2^{-(k+1)}$ for $k \in \{0, 1, 2, \dots\}$, independent across keys;
- $r_2(x) \sim \mathrm{Uniform}\{0, \dots, 2^{24}-1\}$, independent across keys and of $g$ (for `zz_fast.c`; in `bzz.c`, equal-band keys share a sorted node and $r_2$ is dropped — see Proposition 6);
- $b_t(x) \in \{0, 1, \dots, b_{\max}\}$ is an online integer frequency bias computed solely from past access history (independent of $g(x)$ and $r_2(x)$: **oblivious frequency estimation**).

The tree $T_t$ is the unique BST satisfying max-heap order on $r(\cdot, t)$ with ties broken by key order (smaller key above). In `zz_fast.c`, every node packs `(key, val, left, right, rank, meta)` into **32 bytes** (2 nodes per 64 B cache line), where `meta` stores 6-bit `geo`, 6-bit `bias`, 6-bit Morris counter `lc`, and 14-bit epoch timestamp `ep`.

For any fixed bias vector $b_t$ and a sequence of accesses with true (or exponentially decayed) weights $w_t(x) \ge 0$ and total mass $W_t = \sum_{x \in K} w_t(x)$, define the effective virtual weight:
$$u_t(x) = 2^{b_t(x)}, \qquad U_t = \sum_{x \in K} u_t(x).$$

---

## 2. Theorem 1 — Unbiased, Phase-Independent Geometric Skip Sampling

In the earlier implementation (`zz_fast.c` prior to fix), sampling checked `(lookups & ((1 << s) - 1)) == 0`. That deterministic stride $M = 2^s$ misses any periodic hot key receiving fraction $1/M$ of requests in $M - 1$ out of $M$ phase alignments (verified experimentally: 0/10 seeds detected the hot key in 7 of 8 alignments in `reports/zipzip_sampling_probe.csv`).

**Mechanism (fixed `zz_fast.c`).** Draw inter-sample skip distances $S_1, S_2, \dots \stackrel{\text{i.i.d.}}{\sim} \mathrm{Geom}(p)$ on $\{1, 2, \dots\}$ with $p = 2^{-s}$ ($\Pr[S_j = d] = (1-p)^{d-1} p$), decrementing a counter on every lookup and sampling when it reaches zero.

**Theorem 1.** For every deterministic or oblivious access sequence $(x_1, x_2, \dots, x_T)$ and every step $t \ge 1$:
1. The indicator $I_t = \mathbf{1}[\text{step } t \text{ is sampled}]$ is i.i.d. $\mathrm{Bernoulli}(p)$.
2. For every key $x$ with empirical frequency $f_T(x) = \sum_{t=1}^T \mathbf{1}[x_t = x]$, the sampled count $\tilde{f}_T(x) = \sum_{t=1}^T I_t \mathbf{1}[x_t = x]$ is unbiased: $\mathbb{E}[\tilde{f}_T(x)] = p f_T(x)$, with $\mathrm{Var}[\tilde{f}_T(x)] = p(1-p) f_T(x)$.
3. The expected number of RNG invocations is $O(p T)$ (using a 64-bit bit buffer consuming $s$ bits per trial, expected RNG refills per sample is $\frac{s \cdot 2^s}{64}$, which for $s=3$ is $0.375$ RNG calls per sample, or $< 0.05$ per lookup), and non-sampled lookups perform **zero** metadata loads and **zero** RNG calls.

*Proof.* By the memoryless property of the geometric distribution, the renewal process with i.i.d. $\mathrm{Geom}(p)$ inter-arrival times on $\mathbb{N}$ is exactly the i.i.d. $\mathrm{Bernoulli}(p)$ process: at each step $t$, independently of $(I_1, \dots, I_{t-1})$, the remaining skip reaches $0$ with probability $p$ (and redraws $S \sim \mathrm{Geom}(p)$) or decrements by $1$ with probability $1-p$. Linearity of expectation and independence across $t$ yield (2). For (3), the expected number of $s$-bit trials per sample is $1/p = 2^s$, consuming $s \cdot 2^s$ random bits per sample in expectation; refilling a 64-bit word every 64 bits yields $\frac{s \cdot 2^s}{64}$ expected RNG calls per sample ($3 \cdot 8 / 64 = 0.375$ for $s=3$, i.e., $0.047$ per lookup). ∎

---

## 3. Theorem 2 — Expected Search Depth Under Bounded Estimation Error

We prove a completely self-contained bound for the two-rank Zip-Zip tree with arbitrary oblivious integer biases $b_t(x) \ge 0$.

**Lemma 2.1 (Ancestor probability).** Fix $x, y \in K$ with $x \ne y$, and let $I(x, y)$ be the closed key interval between $x$ and $y$. Let $U(x, y) = \sum_{z \in I(x, y)} u_t(z)$. Neglecting the $O(2^{-24})$ collision probability of $r_2$, the probability that $y$ is an ancestor of $x$ in $T_t$ satisfies:
$$\Pr[y \text{ is ancestor of } x] \le \frac{8}{3} \cdot \frac{u_t(y)}{U(x, y)}.$$

*Proof.* Node $y$ is an ancestor of $x$ iff $r(y, t) > r(z, t)$ for all $z \in I(x, y) \setminus \{y\}$. Condition on $g(y) = k \ge 0$, so $r_1(y) = b_t(y) + k$, and let $q = \Pr[r_2(y) \text{ beats } r_2(z)] = 1/2$ (by symmetry, ignoring ties in the 24-bit $r_2$). For any $z \in I(x, y) \setminus \{y\}$, let $m_z = b_t(y) + k - b_t(z)$.
- If $m_z < 0$, then $r_1(z) \ge b_t(z) > r_1(y)$ almost surely (since $g(z) \ge 0$), so $\Pr[r(y) > r(z)] = 0$.
- If $m_z \ge 0$, then:
  $$\Pr[r(z) > r(y)] = \Pr[g(z) > m_z] + \tfrac{1}{2}\Pr[g(z) = m_z] = 2^{-(m_z+1)} + \tfrac{1}{2} 2^{-(m_z+1)} = \frac{3}{4} \cdot 2^{-m_z} = \frac{3}{4} \cdot \frac{u_t(z)}{u_t(y) 2^k}.$$
Since $1 - a \le e^{-a}$ for all $a \in \mathbb{R}$, by independence of $(g(z), r_2(z))$ across $z$:
$$\Pr[y \text{ is ancestor of } x \mid g(y) = k] \le \exp\!\left(-\frac{3}{4} \cdot \frac{A}{2^k}\right), \qquad \text{where } A = \frac{U(x, y) - u_t(y)}{u_t(y)} \ge 0.$$
Notice this upper bound holds for *every* $k \ge 0$ (even when some $m_z < 0$, where the exact probability is $0 \le e^{-3A/(4 \cdot 2^k)}$). Summing over $k \ge 0$ with $\Pr[g(y) = k] = 2^{-(k+1)}$:
$$\Pr[y \text{ is ancestor of } x] \le \sum_{k=0}^{\infty} 2^{-(k+1)} \exp\!\left(-\frac{3A}{4} \cdot 2^{-k}\right).$$
On each dyadic interval $t \in [2^{-(k+1)}, 2^{-k}]$ of length $2^{-(k+1)}$, we have $t \le 2^{-k}$ and thus $e^{-3A/(4 \cdot 2^k)} \le e^{-3At/4}$. Therefore:
$$\Pr[y \text{ is ancestor of } x] \le \int_0^1 e^{-\frac{3A}{4} t}\,dt = \frac{1 - e^{-3A/4}}{3A/4} \le \min\!\left(1, \frac{4}{3A}\right).$$
Now observe $\min(1, 1/x) \le \frac{2}{1+x}$ for all $x \ge 0$ (if $x \le 1$, $1 \le 2/(1+x)$; if $x > 1$, $1/x < 2/(1+x)$). Substituting $x = 3A/4$:
$$\Pr[y \text{ is ancestor of } x] \le \frac{2}{1 + 3A/4} = \frac{8}{4 + 3A} \le \frac{8}{3(1 + A)} = \frac{8}{3} \cdot \frac{u_t(y)}{U(x, y)}. \qquad \square$$

**Theorem 2 (Expected search depth under estimation error).** Suppose at time $t$, every key $z \in K$ has bias:
$$b_t(z) = \max\!\left(0,\, \min\!\left(b_{\max},\, \lfloor \log_2(\hat{w}_t(z) n / W_t) \rfloor - \sigma\right)\right),$$
where $\sigma \ge 0$ is the `slack` parameter, and suppose the multiplicative estimation error satisfies $2^{-\Delta} w_t(z) \le \hat{w}_t(z) \le 2^{+\Delta} w_t(z)$ for all $z$ (with $b_{\max}$ large enough not to clamp $x$). Let $U_{\mathrm{left}} = \sum_{z \le x} u_t(z)$ and $U_{\mathrm{right}} = \sum_{z \ge x} u_t(z)$. Then:
$$\mathbb{E}[D_t(x)] \le 1 + \frac{8}{3}\left(\ln\frac{U_{\mathrm{left}}}{u_t(x)} + \ln\frac{U_{\mathrm{right}}}{u_t(x)}\right) \le 1 + \frac{16 \ln 2}{3}\left(\log_2\frac{W_t}{w_t(x)} + 2\Delta + \sigma + 2\right).$$

*Proof.* By linearity of expectation and Lemma 2.1, order keys strictly greater than $x$ as $y_1 < y_2 < \dots < y_m$, and let $S_j = u_t(x) + \sum_{i=1}^j u_t(y_i)$ with $S_0 = u_t(x)$ and $S_m = U_{\mathrm{right}}$. Using the elementary inequality $1 - \alpha \le -\ln \alpha$ for $\alpha = S_{j-1}/S_j$:
$$\sum_{j=1}^m \frac{u_t(y_j)}{S_j} = \sum_{j=1}^m \left(1 - \frac{S_{j-1}}{S_j}\right) \le \sum_{j=1}^m \ln\frac{S_j}{S_{j-1}} = \ln\frac{U_{\mathrm{right}}}{u_t(x)}.$$
The identical argument holds for keys strictly less than $x$, yielding the first inequality:
$$\mathbb{E}[D_t(x)] \le 1 + \frac{8}{3}\left(\ln\frac{U_{\mathrm{left}}}{u_t(x)} + \ln\frac{U_{\mathrm{right}}}{u_t(x)}\right) \le 1 + \frac{16}{3}\ln\frac{U_t}{u_t(x)}.$$
For the second inequality, note that $u_t(x) \ge 2^{-\sigma-1} \frac{\hat{w}_t(x) n}{W_t} \ge 2^{-\Delta-\sigma-1} \frac{w_t(x) n}{W_t}$, and for every $z \in K$, $u_t(z) \le 1 + 2^{-\sigma} \frac{\hat{w}_t(z) n}{W_t} \le 1 + 2^{\Delta-\sigma} \frac{w_t(z) n}{W_t}$. Summing over all $n$ keys gives $U_t \le n(1 + 2^{\Delta-\sigma}) \le 2 n \cdot 2^{\Delta}$ (for $\sigma \ge 0, \Delta \ge 0$). Dividing:
$$\frac{U_t}{u_t(x)} \le \frac{2 n \cdot 2^{\Delta}}{2^{-\Delta-\sigma-1} w_t(x) n / W_t} = 2^{2\Delta + \sigma + 2} \frac{W_t}{w_t(x)}.$$
Taking $\ln = (\ln 2)\log_2$ completes the proof. ∎

*(Remark on constant.)* $\frac{16 \ln 2}{3} \approx 3.70$ is completely elementary; a tighter integral bound matching the Zip-Zip tree analysis of Gila–Goodrich–Tarjan (WADS 2023) yields the leading constant $\approx 1.386$ for uniform weights ($b_t \equiv 0$). Notice the additive penalty from **slack** is linear ($\propto \sigma$) while the penalty from **log-estimation error** is linear ($\propto \Delta$).

**Corollary 2.2 (Average depth is governed by entropy).** Let keys be accessed with probabilities $p_x = w_t(x)/W_t$ and let $H(p) = \sum_x p_x \log_2(1/p_x)$. Under the assumptions of Theorem 2,
$$\sum_x p_x\,\mathbb{E}[D_t(x)] \;\le\; 1 + \frac{16\ln 2}{3}\bigl(H(p) + 2\Delta + \sigma + 2\bigr).$$
For $p_i \propto i^{-\theta}$ over $n$ keys:
- $\theta > 1$: $H(p) = O(1)$, so the average depth is $O(1)$ in $n$ (for fixed $\Delta, \sigma$);
- $\theta = 1$: $H(p) = \tfrac12 \log_2 n + \log_2 \ln n + O(1)$, so the average depth is $\Theta(\log n)$ and the leading term of the bound is **half** that of uniform access. It is not $O(\log\log n)$;
- $0 \le \theta < 1$: $H(p) = \log_2 n - O(1)$, so for large $n$ skew saves only an additive constant.

*Proof.* Average the second inequality of Theorem 2 over $x \sim p$; the terms $\log_2(W_t/w_t(x))$ average to $H(p)$. For the Zipf cases write $Z = \sum_{i \le n} i^{-\theta}$, so $H(p) = \log_2 Z + \frac{\theta}{Z}\sum_{i\le n} i^{-\theta}\log_2 i$. If $\theta > 1$, both $Z$ and $\sum_i i^{-\theta}\log_2 i$ converge. If $\theta = 1$, $Z = \ln n + O(1)$ and $\sum_{i \le n} \frac{\ln i}{i} = \frac12 \ln^2 n + O(1)$, giving $H = \log_2 \ln n + \frac12\log_2 n + O(1)$. If $\theta < 1$, $Z = \frac{n^{1-\theta}}{1-\theta}(1+o(1))$ and comparing the second sum with $\int_1^n u^{-\theta}\log_2 u\,du$ gives $\frac1Z\sum_i i^{-\theta}\log_2 i = \log_2 n - O(1)$; adding, $H = (1-\theta)\log_2 n + \theta\log_2 n - O(1)$. Any binary search tree has average depth $\Omega(H(p) - \log_2 H(p))$, which supplies the lower bound for $\theta = 1$. ∎

*(Check against measurement, $n = 2^{20}$, dense keys, Experiment 2.)* The proved constant $3.70$ is loose; the oracle-weighted tree tracks entropy with a constant near $1.3$:

| Workload | $H(p)$ (bits) | oracle visits | visits / $H$ | online visits |
|---|---:|---:|---:|---:|
| uniform | 20.00 | 25.64 | 1.28 | 26.41 |
| Zipf 0.99 | 13.69 | 17.00 | 1.24 | 19.49 |
| Zipf 1.2 | 8.64 | 11.23 | 1.30 | 14.09 |

---

## 4. Theorem 3 — Bounded-Metadata Morris Counter Error

In `zz_fast.c`, each node holds a 6-bit counter $C \in \{0, \dots, 60\}$ with base $2$ ($\Pr[C \mapsto C+1] = 2^{-C}$). In `bzz.c`, each counter has base $\alpha = 2^{1/k}$ where $k = 2^{\text{res\_shift}}$ (default $k=4$, quarter-doubling resolution).

**Theorem 3 (Unbiasedness and variance; Morris 1978, Flajolet 1985, Nelson–Yu 2022).** For a stationary stream of $f \ge 1$ arrivals to a single key (with no epoch decay):
1. Define the generalized Morris estimator $\hat{f}_k(C) = \frac{\alpha^C - 1}{\alpha - 1}$ with $\alpha = 2^{1/k}$. Then $\mathbb{E}[\hat{f}_k(C)] = f$.
2. Its variance satisfies $\mathrm{Var}[\hat{f}_k(C)] = \frac{\alpha - 1}{2} f(f - 1) \le \frac{\ln 2}{2k} f^2$ (for base $2$, $k=1$: $\mathrm{Var}[2^C - 1] = \frac{f(f-1)}{2}$).
3. By Chebyshev's inequality, for any constant $\epsilon \in (0, 1)$:
   $$\Pr\bigl[|\hat{f}_k(C) - f| \ge \epsilon f\bigr] \le \frac{\alpha - 1}{2\epsilon^2}.$$
   With $C = \log_\alpha((\alpha-1)\hat{f}_k + 1)$, this bounds the additive log-bias error $|\Delta| = |\log_2(\hat{f}_k / f)| \le \log_2(1 + \epsilon)$ with constant probability; taking $\epsilon = 1/2$ gives $|\Delta| \le 1$ with probability $\ge 1 - 2(\alpha-1)$ (and for $k=4$, $\alpha - 1 \approx 0.189$, so $\Pr[\hat{f}_k \in [f/2, 3f/2]] \ge 0.62$; finer $k$ or Nelson–Yu's $O(\log\log f + \log(1/\epsilon) + \log\log(1/\delta))$ bits tighten the high-probability tail).

*Caveat (epoch decay).* In `zz_fast.c` and `bzz.c`, epoch aging subtracts $1$ (resp. $k$) from $C$ once per half-life $H$, which halves $\alpha^C$ **exactly**, introducing a small floor rounding bias when $C$ approaches $0$ (keys with decayed sampled count $< 2$ are clamped to $b_t = 0$, matching the `c < 2` noise gate in `zz_fast.c`). Under `bzz` with $k=4$, the rounding error per epoch is at most $\pm 1/(2k)$ doublings.

---

## 5. Theorem 4 — Sparse Restructuring (Promotions + Demotions)

Unlike Splay trees (which rotate on $95\text{--}100\%$ of lookups), a frequency-biased Zip-Zip tree changes the tree shape **only** when a key's integer bias $b_t(x)$ crosses a boundary (in `zz_fast.c`) or its rank band $\lfloor (g(x) + \lfloor b_t(x)/k \rfloor)/b \rfloor$ changes (in `bzz.c`).

**Setting.** Bias is a function of the counter, $b = \beta(C)$ with $\beta(C) = 0$ for $C < 2$ and $\beta(C) = \mathrm{clamp}(C + o - \sigma)$ otherwise, where $o$ is `log_offset` (fixed while the tree size and half-life are fixed). A promotion is triggered only by a counter increment and a demotion only by the decay scan. Let $C^\ast$ be the smallest counter value with $\beta(C^\ast) > 0$, i.e. $C^\ast = \max(2, \sigma - o + 1)$.

**Theorem 4 (Total restructuring bound).**
1. *(Promotions, no decay.)* Over $T$ accesses the expected number of promotions is at most $\sum_x \log_2(1 + p f_T(x))$.
2. *(Spurious promotions of cold keys.)* Let a key's counter be at $c_0 < C^\ast$ at the start of a window in which its number of sampled arrivals is Poisson with mean $\mu$, and let $m = C^\ast - c_0$. Then
   $$\Pr[\text{the key is promoted from bias } 0 \text{ in the window}] \;\le\; \frac{\mu^m}{m!}\; 2^{-\sum_{i=c_0}^{C^\ast-1} i}.$$
   From $c_0 = 0$ this is $\frac{\mu^{C^\ast}}{C^\ast!}\,2^{-C^\ast(C^\ast-1)/2}$: for fixed $\mu$ it falls like $2^{-\Theta(\sigma^2)}$ in the slack $\sigma$.
3. *(Demotions.)* While $o$ is fixed, over any prefix that starts from all-zero bias, $\#\text{demotions} \le \#\text{promotions}$, so $\mathrm{TotalRst} \le 2\cdot\mathrm{Promos}$. This does **not** hold for a window that starts later: the window may demote keys promoted before it began.

*Proof.*
1. Each promotion of $x$ uses a distinct increment of its counter, so there are at most $C_T(x)$ of them. With $N$ sampled arrivals $\mathbb{E}[2^{C}\mid N] = N + 1$ (Theorem 3), so $\mathbb{E}[2^{C_T(x)}] = 1 + p f_T(x)$, and Jensen's inequality gives $\mathbb{E}[C_T(x)] \le \log_2(1 + p f_T(x))$.
2. Decay only lowers the counter, so ignoring it can only raise the probability. To reach $C^\ast$ there must be $m$ sampled arrivals at which the counter steps through $c_0, c_0+1, \dots, C^\ast - 1$. For a fixed set of $m$ arrivals the probability that they are exactly these steps is at most $\prod_i 2^{-i}$. Union over the $\binom{N}{m}$ sets and use $\mathbb{E}\binom{N}{m} = \mu^m/m!$ for Poisson $N$.
3. The values of $\beta$ form a chain $0 = \beta_0 < \beta_1 < \dots$ (the first step may be larger than one: with the default setting $\beta$ jumps from $0$ to $2$). Call a key's position its index in this chain. The stored bias is always at least $\beta(C)$, because every increment that raises $\beta(C)$ above the stored bias promotes at once and decay only lowers $C$. An increment moves $\beta(C)$ up by at most one position, so a promotion raises the stored position by exactly one. A demotion lowers it by at least one. Positions start at $0$ and never go negative. ∎

*(Correction, December 2026.)* An earlier version claimed that (2) decays doubly exponentially in $\sigma$, by comparing the **arrival count** with $2^{\sigma+1}$. That is wrong: a Morris counter can reach a high value after only a few arrivals. Simulated from $c_0=0$ with $C^\ast=\sigma+1$ and $\mu=2^{C^\ast-\gamma}$ (400,000 trials):

| $\sigma$ | $\gamma$ | simulated | earlier claim | bound above |
|---:|---:|---:|---:|---:|
| 1 | 2 | 0.154 | 0.013 | 0.250 |
| 2 | 2 | 0.073 | 0.0002 | 0.167 |

4. *(Cost per restructuring.)* Each promotion or demotion performs one `detach` (zip) and one `attach` (unzip) along a single root-to-node path, modifying $O(D_t(x))$ pointers, in expectation bounded by Theorem 2 (no global rebalancing).

---

## 6. Theorem 5 — Adaptation Delay & Tracking Regret (Adaptive Half-Life in `bzz.c`)

When a workload shifts from a stationary distribution to a moving hotspot, a fixed half-life $H$ faces a fundamental trade-off:
- Too large ($H \gg \text{phase length}$): a newly hot key requires $\Theta(H)$ accesses before its decayed bias catches up, while stale keys remain high for $\Theta(H / d_{\text{sweep}})$ ops (in `zz_fast.c`, `incremental_decay` scans `decay_steps` slots per sample = $p \cdot d_{\text{sweep}} \cdot T$ slots, so the **worst-case arena sweep period** is $n / (p \cdot d_{\text{sweep}})$ lookups — at $p=1/8, d_{\text{sweep}}=2$, that is $4n$ lookups! Increasing $d_{\text{sweep}}$ directly cuts hotspot demotion lag!).
- Too small ($H \ll n$): cold keys experience high relative variance and churn.

In `bzz.c`, `bz_enable_adaptive` maintains $K \le 6$ candidate half-lives scored by **miniature simulation** (Waldspurger et al., ATC '17) on a hash-sampled $1/R$ subset of keys, updating weights via **Fixed-Share Hedge** (Herbster & Warmuth, *Machine Learning* 1998) every block of $\beta = 256$ sampled accesses with learning rate $\eta$ and share $\alpha$.

**Theorem 5 (Tracking regret of randomized Fixed-Share Hedge).** If at block $t \in \{1, \dots, T\}$ the active half-life $I_t$ is sampled according to the Fixed-Share weights, then for every switching sequence $(k_1, \dots, k_T) \in [K]^T$ with $S = |\{t : k_t \ne k_{t-1}\}|$ switches:
$$\mathbb{E}\!\left[\sum_{t=1}^T \ell_t(I_t)\right] - \sum_{t=1}^T \ell_t(k_t) \le \frac{(S+1)\ln K + S\ln(1/\alpha) + (T-S-1)\ln(1/(1-\alpha))}{\eta} + \frac{\eta T}{8}.$$
For optimal $\eta = \Theta(\sqrt{((S+1)\ln(KT))/T})$ and $\alpha = S/(T-1)$, the regret is $O(\sqrt{T(S+1)\ln(KT)})$.

**Honest gaps between Theorem 5 and the deployed selector in `bzz.c`:**
1. *Deterministic leader with 5% hysteresis margin:* `bzz.c` chooses $\arg\max_j w_j$ only switching when $w_{\text{lead}} > 1.05\, w_{\text{active}}$ (to prevent flapping), which is a heuristic without a worst-case adversarial guarantee; replacing it with a Shrinking Dartboard sampler (Geulen–Vöcking–Winkler, COLT 2010) would give both the regret bound and bounded expected switches.
2. *Sampled loss error:* Miniature simulation at rate $1/R$ estimates the miss ratio $\ell_t(k)$ with per-block standard error $O(1/\sqrt{R \beta})$.
3. *Post-switch convergence lag:* After switching half-lives, the real tree takes up to one sweep period to converge its hot set; this transient cost is bounded by $O(\#\text{migrations} \cdot \text{cost})$ (Theorem 4).

---

## 7. Proposition 6 — Honest Structural Relationship Between `zz_fast` and `bzz`

- `zz_fast.c` is a **genuine two-rank `(r1, r2)` Zip-Zip Tree** (Gila, Goodrich & Tarjan, WADS 2023) with online Morris-counter bias $b_t(x)$ and 32-byte nodes.
- `bzz.c` contracts parent-child edges sharing the same rank band $\ell(x) = \lfloor r_1(x) / b \rfloor$ into sorted multiway nodes (B-skip-list / B-treap style, Golovin 2009–2010; Safavi & Seybold 2023). Inside a band, keys are stored in sorted array order, so **`r2` has no structural effect** in `bzz.c`.
- Consequently, in Paper 2:
  - Theorems 1–4 apply directly to the **two-rank Zip-Zip Tree** (`zz_fast.c`).
  - `bzz.c` should be presented accurately as a **rank-banded blocked randomized tree** derived from the same biased-rank principle, demonstrating how blocking closes the wall-clock gap with B+-trees while preserving sparse restructuring.

---

## 8. Related Work & Honest Novelty Boundaries

To avoid overclaiming, every component is positioned explicitly against verified prior work:

| Prior Work | What Is Already Established | How Paper 2 Differs |
|---|---|---|
| **Gila, Goodrich & Tarjan** (WADS 2023; arXiv 2307.07660) | Two-rank `(r1, r2)` Zip-Zip trees, static biased Zip-Zip trees ($r_1 = \log w_k + X_k$, expected depth $O(\log(W/w_k))$), $O(\log\log n)$-bit ranks, strong history independence. | Assumes static weights (updates simulated by delete + reinsert). Paper 2 adds online Morris-counter frequency estimation, unbiased geometric skip sampling, incremental $O(1)$ decay, and compact 32 B concurrent execution. |
| **Seidel & Aragon** (Algorithmica 1996) | Randomized weighted treaps with expected depth $O(\log(W/w_k))$. | Requires floating-point / unbounded-precision priorities; static weights. |
| **Lin, Luo & Woodruff** (ICML 2022) & **Chen, Cao, Stepin & Chen** (ICML 2025) | Learning-augmented BSTs/treaps using offline ML or composite priority $-\lfloor\log_2\log_2(1/w_x)\rfloor + U(0,1)$ and B-treap extension. | Assumes an external/offline frequency oracle; no online bounded-memory counters (Morris / sketches) and no wall-clock / concurrent C implementation. |
| **Fu, Nguyen, Seo, Zesch & Zhou** (ICLR 2025) | Learning-augmented skip lists with base level $\max(0, 1+\lfloor\log_2(n p_i)\rfloor) + \mathrm{Geom}(1/2)$. | Static build-time oracle frequencies; skip-list node overhead vs. 32 B single-node Zip-Zip tree. |
| **Aksenov, Alistarh, Drozdova & Mohtashami** (DISC 2020 / DC 2023 — *Splay-List*) & **Afek et al.** (DISC 2012 / DC 2014 — *CBTree*) | Concurrent distribution-adaptive skip-list (`1/c` sampled hit counters with static optimality) and concurrent self-adjusting BST. | Approximate counters inside an index are **not** claimed as novel in isolation. Paper 2 studies **frequency-biased Zip-Zip trees** (exact `r2` ablation, 6-bit Morris counters with epoch decay inside a 32 B node, geometric skip sampling, and rank-banded blocking). |
| **Aksenov, van Bevern & Shilkin** (arXiv 2606.28889, Jun 2026) | Concurrent splay-based AVL tree using 6-bit approximate per-node counters to gate bounded rotations. | Uses AVL rotations rather than randomized rank-based Zip-Zip trees; read-only static optimality analysis. |
| **Golovin** (ICALP 2009 / 2010) & **Safavi & Seybold** (2023) | Rank-banded blocked randomized trees (B-treaps, B-skip-lists). | Blocking `bzz.c` follows this family and is **not** claimed as a new blocking technique; its contribution here is the empirical oracle-gap decomposition and online Morris/adaptive-half-life evaluation. |

