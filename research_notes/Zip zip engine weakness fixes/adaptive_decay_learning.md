# Online Selection of Decay Rate / Window Length for Non-Stationary Access-Frequency Estimation (Caches and Learned Data Structures)

Context for the report writer: the engine is a C11 weight-biased zip-zip tree. A key's rank is floor(log2(decayed frequency)), with half-life H. Measured on 2^20 keys: H = n restructures on 2% of uniform lookups but is stale on a shifting hotspot (24.2 visited nodes vs 19.1 for splay). H = n/16 adapts (21.6) but restructures on 69% of uniform lookups. The Python prototype used LeCaR-style Hedge over LRU/LFU experts with ghost lists and called it "RL".

Sourcing note: about 16 tool calls were used. Items marked "(not fetched this session)" are well-known primary sources cited from background knowledge with their canonical URLs. Their exact constants were not re-verified, so check them before quoting numbers.

## 1. Prediction with expert advice under non-stationarity (Hedge, Fixed-Share, adaptive regret, strongly adaptive, AdaNormalHedge), applied to experts = half-lives

### Takeaway
Expert advice with *tracking* or *adaptive* regret is the right theory for choosing H online. All half-life estimators can be updated in parallel, so the problem is full-information, not bandit. Use a loss for which the learning-augmented search-tree literature already proves a depth bound: log-loss / cross-entropy of each expert's normalized frequency on the accessed key. With that loss, a Fixed-Share or AdaNormalHedge mixture over a geometric grid of half-lives has clean, citable guarantees.

### Cited Findings
- **Hedge / static regret.** Standard regret compares against the single best fixed expert. Hazan & Seshadhri argue this pushes algorithms toward the static optimum, which they call "clearly a suboptimal behavior in changing environments". They propose *adaptive regret*: the maximum regret over any contiguous interval. — [Hazan & Seshadhri, Princeton TR 2007](https://www.cs.princeton.edu/techreports/2007/798.pdf); [ICML 2009 "Efficient learning algorithms for changing environments"](https://icml.cc/imls/conferences/2009/papers/75.pdf)
- **Hazan & Seshadhri guarantees.** A reduction (Follow-the-Leading-History, FLH) turns any low-regret algorithm into a low-adaptive-regret one, using streaming-style pruning with only poly-logarithmic overhead. O(log T) adaptive regret is attainable and tight for exp-concave losses, but the exact version costs poly(n, T) time. — [ICML 2009](https://icml.cc/imls/conferences/2009/papers/75.pdf); [Zhang, Woodruff & Hazan summary, arXiv 2401.09278](https://arxiv.org/pdf/2401.09278.pdf)
- **Fixed-Share / tracking the best expert (Herbster & Warmuth, Machine Learning 1998).** Fixed share and projection update are multiplicative-weights variants. Both have tracking regret O(√(S·T·log(K·T/S))) against the best sequence with S switches among K experts. Herbster & Warmuth (1998, Cor. 1) also give a bound for mixable losses with a finite number of experts. — secondary statement in [JMLR vol. 17 paper 13-533](https://jmlr2020.csail.mit.edu/papers/volume17/13-533/13-533.pdf); original listed at [Warmuth publications](https://mwarmuth.bitbucket.io/pubs/J52.pdf)
- **Strongly adaptive online learning (Daniely, Gonen, Shalev-Shwartz, ICML 2015).** Strongly adaptive means SA-Regret(T, τ) = O(poly(log T) · R(τ)) for every interval length τ, where R(τ) is the minimax static regret over τ rounds. The meta-algorithm SAOL wraps any black-box learner B. Its per-round runtime is at most log(t+1) times B's. They prove strong adaptivity is **impossible under bandit feedback**, which matters for the RL-versus-experts question below. — [PMLR v37](https://proceedings.mlr.press/v37/daniely15.html); [arXiv 1502.07073](https://arxiv.org/pdf/1502.07073)
- **Improved strongly adaptive (Jun, Orabona, Wright, Willett, AISTATS 2017, coin betting "CBCE").** Tightens the SAOL interval bound. The search surfaced this arXiv ID; the bound was not re-fetched. — [arXiv 1610.04578](https://arxiv.org/pdf/1610.04578.pdf)
- **Dynamic regret of strongly adaptive methods** (Zhang et al. 2017/2018) connects interval regret to dynamic regret. — [arXiv 1701.07570](https://arxiv.org/pdf/1701.07570.pdf)
- **AdaNormalHedge (Luo & Schapire, COLT 2015).** It is "truly parameter-free": no learning rate and no prior knowledge of T or the number of switches. It achieves optimal shifting regret for adversarial and stochastic losses and adaptive regret on arbitrary intervals (the Hazan–Seshadhri notion). AdaNormalHedge.TV covers tracking, and the paper also handles sleeping experts. — [PMLR v40](https://proceedings.mlr.press/v40/Luo15.html); [arXiv 1502.05934](https://arxiv.org/pdf/1502.05934)
- **Bandit/delayed version used in caching.** EXP4-DFDC (Yusuf, Stebliankin, Vietri, Narasimhan, arXiv 2020; listed as JMLR vol. 21) shows **LeCaR is an instance of a non-stochastic multi-armed bandit with delayed feedback and decaying costs**. It derives a learning rate with vanishing expected regret and the adaptive variant OLeCaR. It names LeCaR's fixed learning rate as a primary shortcoming. — [arXiv 2009.11330](https://arxiv.org/abs/2009.11330)
- **Exact depth/loss link for treap-like trees (Chen, Cao, Stepin, Chen, ICML 2025).** With priority −⌊log2 log2(1/w_x)⌋ + U(0,1), an item's expected depth is O(log2(1/w_x)) (Thm 2.4). If priorities come from predicted distribution q while true access frequencies are p, total access time over m accesses is O(m·Ent(p, q)), the cross-entropy (Thm 2.13). The excess over optimal is m·D_KL(p‖q). — [arXiv 2211.09251v3](https://arxiv.org/html/2211.09251v3); [PMLR v267](https://proceedings.mlr.press/v267/chen25e.html)

### Inferences
- **Experts = half-lives, full information.** Run K decayed counters per key in parallel, for example H ∈ {n/64, n/16, n/4, n, 4n}, so K ≈ 4–6. The only extra state per key is K counters (lazily decayed with a timestamp), plus one global decayed total per expert. Every expert's prediction is observable on every access. That is full information, so the stronger Fixed-Share / SAOL / AdaNormalHedge guarantees apply, unlike LeCaR's ghost-hit (bandit/delayed) feedback.
- **Recommended loss: log-loss on the accessed key.** For expert h and access x_t, set ℓ_h(t) = −log2 ŵ_h(x_t), where ŵ_h(x) = f_h(x) / F_h and F_h is expert h's global decayed mass. By Chen et al. Thm 2.4/2.13, Σ_t ℓ_h(t) is, up to constants, the access cost of a tree ranked by expert h. So minimizing cumulative log-loss is minimizing a provable upper bound on visited depth. No counterfactual tree is needed, which avoids "visited depth for non-chosen experts", a quantity that is not observable.
- **Mixture rather than selection.** Log-loss is mixable (exp-concave), so prediction can be the weighted mixture ŵ(x) = Σ_h π_h ŵ_h(x) instead of a sampled expert. The classical Bayes-mixture bound is regret ≤ log2 K bits per sequence against the best fixed H. The Fixed-Share mixture pays roughly S·(log K + log(T/S)) bits against the best H-sequence with S switches. These are classical Herbster–Warmuth / Vovk mixable-loss results; the exact constants were not re-fetched this session. Rank becomes floor(log2 ŵ(x)·scale). This gives a *continuous* interpolation between the stable H = n and the adaptive H = n/16.
- **Restructuring cost must be in the objective.** Chen et al. Cor. 2.7: changing w → w′ costs O(|log2(w′/w)|) rotations in expectation. The 69% restructure rate under H = n/16 is noise in the low-order bits crossing floor boundaries. Two fixes: (a) hysteresis, promoting only if the log-rank moves by ≥ 1 + margin; (b) charging λ·|Δrank| in the loss, which is online learning with switching costs. Weight-sharing over a mixture also changes ŵ smoothly, which damps flapping.
- **Parameter-free is the reviewer-friendly choice.** AdaNormalHedge has no learning rate to tune. A fixed-η Hedge invites the same criticism EXP4-DFDC levelled at LeCaR.

### Gaps
- Exact constants of the Fixed-Share theorem and of discounted-regret (exponentially discounted Hedge) results were not fetched.
- No source found applying expert-tracking specifically to choosing an EWMA half-life for per-key frequency. The proposal above is a synthesis, not prior art; reviewers may want that stated.
- Online-learning-with-switching-costs results (e.g., "lazy" or Shrinking-Dartboard algorithms) were not retrieved this session.

## 2. Change/drift detection (ADWIN, Page-Hinkley, CUSUM, BOCPD): cost and use in caches

### Takeaway
Drift detectors can trigger a switch between a long and a short half-life on one scalar stream, such as the per-access log-loss of the long-H expert, at O(log W) memory and O(1) amortized time (ADWIN) or O(1) (Page–Hinkley/CUSUM). They complement, rather than replace, an expert mixture. Their guarantees are false-positive/false-negative rates, not regret.

### Cited Findings
- **ADWIN / ADWIN2 (Bifet & Gavaldà, SIAM SDM 2007).** Keeps a variable-length window W that shrinks when two sub-windows have significantly different means. ADWIN2 uses exponential-histogram-style buckets for O(log W) memory and update time "while keeping essentially the same performance guarantees". The guarantees are bounds on false-positive and false-negative rates, with δ the false-positive confidence parameter. — [paper (typeset mirror)](https://typeset.io/pdf/learning-from-time-changing-data-with-adaptive-windowing-1fikekz41a.pdf); [IP Paris record](https://researchportal.ip-paris.fr/en/publications/learning-from-time-changing-data-with-adaptive-windowing/)
- Implementations use a Hoeffding cut, e.g. ε = sqrt((1/2m)·ln(4/δ′)) with δ′ = δ/ln(width). This is an implementation choice to check against the paper. — [irithyll-core ADWIN source](https://docs.rs/irithyll-core/0.6.0/src/irithyll_core/drift/adwin.rs.html)
- **Critique of ADWIN.** It makes multiple passes over the window and produces false positives on noisy data. — [arXiv 1709.02457](https://arxiv.org/pdf/1709.02457)
- **Bayesian Online Change-Point Detection (Adams & MacKay 2007).** Maintains a run-length posterior. Exact cost is O(t) per step, typically pruned to O(R_max). (not fetched this session) — [arXiv 0710.3742](https://arxiv.org/abs/0710.3742)
- **Expert-tracking as change-point detection.** Fixed-share-style tracking of "infinitely many experts" has been used directly as a score-based change-point detector. This supports framing H-selection and drift detection as one mechanism. — [arXiv 2408.14073](https://arxiv.org/pdf/2408.14073)
- **Fixed Share and switching HMMs.** Fixed Share equals Bayesian inference in a switching HMM, which ties BOCPD-style and Fixed-Share-style approaches together. — [Koolen & de Rooij, arXiv 1008.4532](https://arxiv.org/pdf/1008.4532)

### Inferences
- A cheap design is Page–Hinkley or CUSUM on the difference in per-access log-loss between the H = n and H = n/16 experts. Switch the effective H when the cumulative difference crosses a threshold. This costs O(1) state and is essentially a two-expert tracking algorithm with a hard switch.
- BOCPD per key is too expensive for 2^20 keys. Global BOCPD on an aggregate statistic is feasible but adds little over Fixed Share, which the switching-HMM view above shows is the same model family.

### Gaps
- No primary source was found using ADWIN, CUSUM or BOCPD inside a production cache replacement policy. They are common in stream-mining (MOA) but not in the cache papers surveyed.
- Page (1954) CUSUM and Page–Hinkley primary sources were not fetched.

## 3. Multi-timescale estimators (multiple EWMAs, exponential histograms, sliding-window counting, time-decayed sketches)

### Takeaway
Keeping several decay rates at once is standard in streaming. Exponential histograms give (1±ε) sliding-window counts in O((1/ε)·log² N) bits. Time-decayed sketches extend this to frequency estimation, and recent work adds learning augmentation in time-decay models.

### Cited Findings
- **Exponential histograms (Datar, Gionis, Indyk, Motwani, SIAM J. Comput. 2002).** Basic counting over a sliding window of N items with (1+ε) relative error using O((1/ε)·log² N) bits. This is the bucket-merging technique ADWIN2 reuses. (not fetched this session) — [DOI 10.1137/S0097539701398363](https://doi.org/10.1137/S0097539701398363)
- ADWIN2's O(log W) memory comes from merging the two oldest same-size buckets into one of the next order, so capacity doubles. — [AdaptiveWindows.jl](https://github.com/maarten-keijzer/AdaptiveWindows.jl/blob/master/)
- **Learning-augmented streaming in time-decay models (2026 preprint).** Covers frequency estimation and norm/moment estimation under time decay with learned oracles. — [arXiv 2603.02488](https://arxiv.org/html/2603.02488v1)
- **Learning-augmented frequency estimation background.** Jiang, Li, Lin, Ruan, Woodruff, "Learning-Augmented Data Stream Algorithms", ICLR 2020, uses a heavy-hitter oracle. — [ICLR 2020](https://iclr.cc/virtual/2020/poster/1757)

### Inferences
- Exponential decay makes K parallel EWMAs cheap. Store (count, last_tick) per expert and decay lazily on access by 2^(−Δt/H_h). Global mass per expert is one scalar with a closed form. A shared timestamp plus K 16-bit log-domain counters per key is likely enough, because rank only uses floor(log2).
- Per-key memory can be cut with only two counters (H_min, H_max) plus intermediate experts reconstructed approximately. Another option keeps full K-expert counters only for a sampled shadow set of keys, which is enough to estimate expert losses, as LRB and HALP do with sampling.

### Gaps
- No source found on "adaptive-window frequency sketches" that pick the window per key online with a regret bound. This looks open or unpublished.

## 4. Cache literature: LeCaR, CACHEUS, ARC, LRB, GL-Cache, Baleen, HALP, Parrot/DeepCache: what worked, overheads, critiques

### Takeaway
The deployed or widely cited successes are either expert/bandit weighting over a few heuristics (ARC, LeCaR, CACHEUS) or supervised and imitation learning toward Belady's oracle (LRB, Parrot, HALP). None of the robust ones is a full MDP-based RL agent. Throughput overhead of per-object ML is the main systems critique (GL-Cache vs LRB), and production systems keep a heuristic in the loop (HALP).

### Cited Findings
- **LeCaR (Vietri et al., HotStorage 2018).** Uses regret minimization over two experts, LRU and LFU. Weights are updated from "wrong decisions" detected via ghost (history) lists. It beats ARC with only these two experts, especially when the cache is small relative to the working set. — [USENIX](https://www.usenix.org/conference/hotstorage18/presentation/vietri); [paper PDF](https://www-users.cselabs.umn.edu/Spring-2020/csci5980/papers/AI&ML/leCaR.pdf); [code](https://github.com/sylab/LeCaR)
- **LeCaR formally analyzed as a bandit.** EXP4-DFDC (2020) gives a regret guarantee and fixes its static learning rate (OLeCaR). — [arXiv 2009.11330](https://arxiv.org/abs/2009.11330)
- **CACHEUS (Rodriguez et al., FAST 2021).** A LeCaR-derived meta-policy that is "completely adaptive", with all statically chosen hyperparameters removed. Its experts include ARC, LIRS, LFU and the new SR-LRU (scan-resistant) and CR-LFU (churn-resistant). It was evaluated on 329 workloads × 6 cache sizes, and the SR-LRU + CR-LFU pair was the most consistent. — [USENIX FAST'21](https://www.usenix.org/conference/fast21/presentation/rodriguez); [NSF PAR PDF](https://par.nsf.gov//servlets/purl/10251571); [project page](https://sylab-srv.cs.fiu.edu/projects/cacheus)
- **ARC (Megiddo & Modha, FAST 2003).** Adapts a single target size p between recency list T1 and frequency list T2. Ghost lists B1 and B2 drive p up or down, with no tunable parameter. This is directly analogous to adapting H with ghost evidence. (not fetched this session) — [USENIX FAST'03](https://www.usenix.org/conference/fast-03/arc-self-tuning-low-overhead-replacement-cache)
- **LRB (Song, Berger, Li, Lloyd, NSDI 2020).** Supervised learning (gradient boosted trees) to imitate *relaxed* Belady, using the "Belady boundary". Predictions run on a sampled candidate set (e.g., 64 objects). The authors report small CPU and memory overhead and deployability on CDN servers. — [USENIX NSDI'20](https://www.usenix.org/conference/nsdi20/presentation/song); [paper](https://www.cs.princeton.edu/~wlloyd/papers/lrb-nsdi20.pdf)
- **GL-Cache (Yang et al., FAST 2023).** Learns at group level instead of object level. Versus LRB it reports **228× higher throughput** and 7% higher average hit ratio, with 25% at P90, across 118 production traces. Its intro table puts LRB at 0.001–0.01× FIFO throughput versus 0.3–0.8× for GL-Cache. The authors' slides note the 228× figure depends on the variant (GL-Cache-T vs -E). — [USENIX FAST'23](https://www.usenix.org/conference/fast23/presentation/yang-juncheng); [PDF](https://www.pdl.cmu.edu/PDL-FTP/BigLearning/2023_FAST_GL_Cache.pdf); [slides](https://junchengyang.com/slides/fast23-glcache.pdf)
- **HALP (Song et al., Google, NSDI 2023).** Augments a heuristic with a learned preference model. It has run in YouTube CDN production as DRAM eviction since early 2022, cutting peak byte misses by 9.1% on average at 1.8% CPU overhead. — [Google Research](https://research.google/pubs/pub52311)
- **Parrot (Liu et al., ICML 2020).** **Imitation learning** of Belady's optimal policy, not reward-driven RL. It reports >20% hit-rate gains over the state of the art on memory-intensive CPU benchmarks and 61% over LRU on a web-search workload. It released a Gym environment. — [PMLR v119](https://proceedings.mlr.press/v119/liu20f.html); [arXiv 2006.16239](https://arxiv.org/abs/2006.16239)
- **Baleen (Wong et al., FAST 2024).** Flash-cache admission and prefetching trained against an "episodes"-based optimal admission policy. (not fetched this session) — [USENIX FAST'24](https://www.usenix.org/conference/fast24/presentation/wong)

### Inferences
- The closest analogues to this engine's problem are ARC's p and CACHEUS/LeCaR's expert weights: a single global knob adapted online from counterfactual (ghost) evidence. In the tree setting the counterfactual is cheaper, because log-loss under each H is computable exactly, with no ghost lists.
- GL-Cache's lesson is to keep learning off the per-access fast path. Update mixture weights per batch (e.g., every 2^10 accesses) using accumulated per-expert loss sums. Per-access work then stays at K counter updates.
- Reviewers will compare against ARC-style parameter-free adaptation. A two-expert version (H_long, H_short) with AdaNormalHedge is the minimal defensible baseline.

### Gaps
- DeepCache (Narayanan et al., NetAI 2018) and specific deep-RL cache papers were not retrieved, so their overheads are not sourced here.
- No quantitative LRB CPU-overhead number was retrieved, only the authors' qualitative claim and GL-Cache's relative-throughput table.

## 5. Learned index / learning-augmented search tree adaptation under prediction drift (ALEX, LIPP, Lin–Luo–Woodruff 2022, Chen et al. 2025)

### Takeaway
The learning-augmented BST line gives the engine its strongest theoretical anchor. Depth is O(log 1/w). Mis-prediction costs exactly m·KL(p‖q). A dynamic working-set bound degrades additively by Σ|log ω − log ω̃|. A weight change w → w′ costs O(|log(w′/w)|) rotations. These yield a principled loss (log-loss) and a principled restructuring cost (|Δ log w|) for any online H-selector.

### Cited Findings
- **Lin, Luo, Woodruff (ICML 2022), "Learning Augmented Binary Search Trees".** A treap with predicted-frequency priorities, the first learning-augmented structure supporting range and successor queries. The analysis covers only Zipfian frequencies. — [PMLR v162](https://proceedings.mlr.press/v162/lin22f.html); [arXiv 2206.12110](https://arxiv.org/pdf/2206.12110)
- **Chen, Cao, Stepin, Chen (ICML 2025, PMLR 267:7739–7762), arXiv 2211.09251 v3 "On the Power of Learning-Augmented Search Trees".** Generalizes to arbitrary distributions with composite priority −⌊log2 log2(1/w_x)⌋ + U(0,1). The same floor-of-log structure appears as the engine's floor(log2 f) rank. It also extends to B-Trees via B-Treaps. — [arXiv abs v3](https://arxiv.org/abs/2211.09251v3); [PMLR](https://proceedings.mlr.press/v267/chen25e.html)
  - Thm 2.4: expected depth O(log2(1/w_x)).
  - Thm 2.13: with predicted q, total access time O(m·Ent(p, q)); the overhead versus optimal is m·D_KL(p‖q) (Def. 2.12).
  - Cor. 2.7: changing a score w → w′ needs O(|log2(w′/w)|) expected rotations. B-Treap: O((1/α)|log_B(w′/w)|) nodes touched (Thm 3.1).
  - Def. 4.2–4.3, Thm 4.4: with working-set score ω(i,x) = 1/(1+work(i,x))², expected depth is O(log2(1+work(i,x))), giving the working-set property.
  - Thm 4.5 (dynamic robustness): with predicted scores ω̃, expected total cost = cost(X, ω) + O(Σ_i |log_B ω_{i,x(i)} − log_B ω̃_{i,x(i)}|).
  - work(i,x) depends on future accesses, so the paper suggests causal proxies or learned predictions in practice.
  — all from [arXiv html v3](https://arxiv.org/html/2211.09251v3)
- **ALEX (Ding et al., SIGMOD 2020) and LIPP (Wu et al., VLDB 2021).** Learned indexes handle drift *structurally*, through node splits/expansions and model retraining triggered by cost or density thresholds, not by online learning with regret. (not fetched this session) — [ALEX arXiv 1905.08898](https://arxiv.org/abs/1905.08898); [LIPP arXiv 2104.05520](https://arxiv.org/abs/2104.05520)

### Inferences
- **Theorem 4.5 is the engine's guarantee template.** An exponentially decayed frequency is a causal proxy for the working-set score. The additive penalty Σ|log ω − log ω̃| is the per-access log-ratio error of the chosen H. An online learner over H minimizing per-access log-ratio error (or cross-entropy) therefore inherits *cost ≤ working-set cost + learner's cumulative loss*. Combine with the learner's tracking regret: cost ≤ working-set cost + (best H-sequence loss) + O(regret). That is a composable, reviewer-defensible bound. It is a synthesis and needs a proof in the zip-zip setting, because zip-zip ranks are not exactly Chen et al.'s treap priorities.
- Cor. 2.7 justifies counting restructuring as |Δ floor(log2 w)|. That explains the flapping at H = n/16: per-access noise in log w on near-uniform keys crosses floor boundaries. Hysteresis or mixture smoothing directly reduces that sum.
- The learned-index line (ALEX/LIPP) offers no regret theory for drift; cite it as a contrast, not a foundation.

### Gaps
- Chen et al.'s remaining ~39k characters (experiments, any explicit decay/causal-proxy experiments) were not read.
- No paper found that proves regret bounds for choosing the *prediction update rate* (e.g., EWMA half-life) inside a learning-augmented BST. This appears to be an open, publishable gap.

## 6. Is a true RL (MDP) formulation justified, versus bandits/experts? How should the method be labeled for reviewers?

### Takeaway
It is not justified as the primary framing. Choosing H, or mixing H's, where every candidate's loss is observable each step and the action does not change future access keys, is **online learning with full-information expert advice**, not RL. The prototype's ghost-list Hedge is formally a **non-stochastic bandit with delayed feedback** (EXP4-DFDC shows LeCaR is one). Calling it RL invites reviewer objection; "online learning / regret minimization" is the accurate, accepted label, and it is how LeCaR and CACHEUS describe themselves.

### Cited Findings
- LeCaR describes itself as using "regret minimization, a machine learning technique", not RL. — [USENIX HotStorage'18](https://www.usenix.org/conference/hotstorage18/presentation/vietri)
- LeCaR is formally an instance of EXP4-DFDC, a non-stochastic multi-armed bandit with delayed feedback and decaying costs. — [arXiv 2009.11330](https://arxiv.org/abs/2009.11330)
- Strong adaptivity is achievable with full information but **provably impossible under bandit feedback** (Daniely et al. 2015). This is a concrete technical reason to prefer the full-information formulation the engine can afford. — [PMLR v37](https://proceedings.mlr.press/v37/daniely15.html)
- The best-known "learned" cache policies are supervised or imitation learning toward Belady: Parrot is explicitly imitation learning, and LRB is supervised approximation of relaxed Belady. — [Parrot, PMLR v119](https://proceedings.mlr.press/v119/liu20f.html); [LRB, NSDI'20](https://www.usenix.org/conference/nsdi20/presentation/song)
- Production deployment (HALP) kept a heuristic in the loop and reported low overhead (1.8% CPU). — [Google Research](https://research.google/pubs/pub52311)

### Inferences
- An MDP is warranted only if the action changes the future observations or costs beyond the current step in a way experts cannot capture. Example: restructuring state carrying over so that the cost of an H choice depends on past H choices. That is partly true here: the tree shape is state, and rotations have switching cost. The standard theory for this is online learning with switching costs, or "metrical task systems / online learning with memory", not deep RL. A reviewer-safe phrasing: "online learning with expert advice (full information), with a switching-cost term; LeCaR/CACHEUS-style regret minimization".
- Recommended labels: "regret-minimizing online learning (Fixed-Share/AdaNormalHedge) over decay-rate experts". If keeping ghost-list feedback: "adversarial bandit with delayed feedback (EXP4-DFDC)". Avoid "RL" unless an MDP with state, transition and reward is defined and a policy-gradient or TD method is actually used.
- Concrete proposal for the paper:
  - K = 5 half-lives on a geometric grid {n/64, n/16, n/4, n, 4n}.
  - Lazily decayed per-key counters plus global masses.
  - Per-access log-loss ℓ_h = −log2(f_h(x)/F_h), accumulated per batch.
  - AdaNormalHedge (parameter-free) or Fixed-Share weights over the experts.
  - Rank from the mixture ŵ, with hysteresis of ±1 log-unit before re-ranking.
  - Report the guarantee as tracking/adaptive regret in cross-entropy. Link it to tree cost via Chen et al. Thm 2.13/4.5, with the caveat that zip-zip ≠ treap priority, so the link needs its own lemma.
  - Ablate against fixed H = n and H = n/16, a two-expert CUSUM switcher, and ARC-like ghost adaptation.
  - Measure both visited nodes and restructure rate, i.e. Σ|Δ rank|.

### Gaps
- No published reviewer comment or paper was found that explicitly criticizes a cache or data-structure paper for labeling a bandit/experts method "RL". The argument above rests on the formal classification (EXP4-DFDC) and the methods' own self-descriptions, not on a documented reviewer critique.
- No survey on "RL vs. online learning" terminology in systems venues was retrieved.
