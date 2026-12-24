# Biased, Frequency-Weighted, and Learning-Augmented Randomized Search Structures: Online Self-Adjustment and Memory-Hierarchy Placement

Scope note: research as of Dec 2026. "Verified" = read in primary text (arXiv HTML/abstract or extracted PDF text). "Snippet" = only seen in search-result summary, not in the primary text. "Inferred" = my reasoning, not stated by a source.

## Q1. Biased skip lists and biased zip / zip-zip trees: exact rank formulas

### Takeaway
Biased zip-zip trees (Gila, Goodrich, Tarjan) assign rank pair r = (r1, r2) with r1 = log w_k + X_k (X_k geometric, p = 1/2) and r2 uniform in [1, log^c n], c >= 3, giving expected depth O(log(W/w_k)). Weights are assumed static: a weight change is simulated by delete + reinsert. No memory-hierarchy analysis beyond bits of metadata per node.

### Cited Findings
- Zip-zip trees: Gila, Goodrich, Tarjan, "Zip-zip Trees: Making Zip Trees More Balanced, Biased, Compact, or Persistent", WADS 2023 (DOI 10.1007/978-3-031-38906-1_31); arXiv v2 says "to appear in Algorithmica". Verified — [arXiv 2307.07660](https://arxiv.org/abs/2307.07660)
- Unweighted zip-zip rank: r1 is geometric (as in original zip trees), r2 is uniform; expected depth <= 1.3863 log n - 1 + o(1); O(log log n) bits of rank metadata per node w.h.p.; a "just-in-time" variant uses expected O(1) bits; strongly history independent; partially persistent with O(n) overhead w.h.p. Verified — [arXiv 2307.07660 (PDF text)](https://www.arxiv.org/pdf/2307.07660)
- Biased zip-zip rank (Sec. 5, verified text): "when we insert a key, k, with weight, wk, we now assign k a rank pair, r = (r1, r2), such that r1 is log wk + Xk, where Xk is drawn independently from a geometric distribution with success probability 1/2, and r2 is an integer independently chosen uniformly in the range from 1 to log^c n, where c >= 3." Ranks remain O(log log n) bits w.h.p. assuming polynomial weights. Theorem 7: expected depth O(log(W/w_k)). — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)
- Weights are static in the biased zip-zip paper: "Without loss of generality, we assume that weights don't change, since we can simulate a weight change by deleting and reinserting a key with its new weight." Verified — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)
- The proof of Theorem 7 goes through duality: a biased zip-zip tree is dual to a biased skip list (Bagchi-Buchsbaum-Goodrich) with the same r1 ranks. A biased skip list has an expected 2n + 2·Σ log w_k nodes, versus exactly n nodes for the biased zip-zip tree. Verified — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)
- The paper suggests biased zip-zip trees as the biased auxiliary trees inside Sleator-Tarjan link-cut trees. It notes that zip trees "would similarly work well in a concurrent setting" but does not implement this, and says no non-blocking zip tree implementation exists. Verified — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)
- Its related work lists other biased structures: Bent-Sleator-Tarjan biased search trees (O(log(W/w_k)), not history independent); Seidel-Aragon weighted treaps (expected O(log(W/w_k)), with weight-dependent priorities using "exponentially more bits"); and CBTree (Afek, Kaplan, Korenfeld, Morrison, Tarjan) as a "fast concurrent self-adjusting biased search tree when the weights are access frequencies". Verified — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)
- Biased skip lists: Bagchi, Buchsbaum, Goodrich, Algorithmica 42(1):31-48 (2005), DOI 10.1007/s00453-004-1138-6; ISAAC 2002 conference version. Access to item i costs O(1 + log(W/w_i)); the structure is dynamic; there are worst-case and expected-case (randomized) instantiations. Snippet (abstract via search) — [Springer](https://link.springer.com/doi/10.1007/s00453-004-1138-6); [dblp](https://dblp.dagstuhl.de/rec/journals/algorithmica/BagchiBG05.html)
- A different, earlier "biased skip list": Ergun, Sahinalp, Sharp, Sinha, "Biased Skip Lists for Highly Skewed Access Patterns" (ALENEX 2001). It uses a recency rank r(k) = number of distinct keys accessed since the last access to k, with expected O(log r(k)) search. This is self-adjusting (working-set style), not weight-based. Snippet only — [Springer 3-540-44808-X_18](https://link.springer.com/doi/10.1007/3-540-44808-X_18)
- Zip trees (Tarjan, Levy, Timmel) use geometric ranks with a tie-break that makes them isomorphic to skip lists. That tie-break biases toward smaller keys: expected depth is 0.5 log n for the smallest key versus log n for the largest. Verified — [arXiv 2307.07660 PDF](https://www.arxiv.org/pdf/2307.07660)

### Inferences
- The BBG randomized biased skip list very likely starts key k at a base level of about log w_k (or log_a w_k) and then adds geometric promotions. The zip-zip duality proof states that r1 (log w_k + geometric) is "the same" rank as the dual biased skip list, which implies this. I did not read the BBG text, so this is inferred, not verified.
- "log w_k" in the zip-zip text is presumably floor(log2 w_k), with weights normalised so that ranks are non-negative integers. The extracted text does not show floor brackets.

### Gaps
- I could not access the full text of BBG 2005 to quote its exact level-assignment rule and constants.
- I found no "biased zip tree" (as opposed to biased zip-zip tree) that has a separate formula.
- No source found makes biased zip or zip-zip ranks update online from counters. The paper's model is static weights plus delete/reinsert.

## Q2. Learning-augmented search trees and skip lists: formulas, prediction model, memory model, I/O, online learning

### Takeaway
The learning-augmented treap, B-treap, and skip-list line (2022-2025) all take frequency predictions from an offline oracle: a trained RNN/LSTM, a perfect or noised oracle, or counts from an earlier time window. None of them learns frequencies online with bounded memory (count-min sketch, Morris counters). Chen et al. analyse B-trees in an external-memory sense, but only by counting "nodes touched". Their experiments count comparisons. No paper runs on disk or SSD or measures I/O.

### Cited Findings
**Lin, Luo, Woodruff, "Learning Augmented Binary Search Trees", ICML 2022 (PMLR 162:13431-13440)**
- Venue verified — [PMLR](https://proceedings.mlr.press/v162/lin22f.html); [arXiv 2206.12110](https://arxiv.org/abs/2206.12110)
- Priority formula: "we assign the learned frequency as the priority". With a rank oracle, priority is the predicted frequency rank. No log transform. Verified via ar5iv — [ar5iv 2206.12110](https://ar5iv.arxiv.org/html/2206.12110)
- Analysis assumes Zipfian frequencies f_i = m / (i^α · H_{n,α}). — [ar5iv 2206.12110](https://ar5iv.arxiv.org/html/2206.12110). Chen et al. criticise it for relying on "the strong assumption of the Zipfian distribution" — [arXiv 2211.09251v3](https://arxiv.org/html/2211.09251v3)
- The oracle is the learned frequency predictor of Hsu et al. (2019): an RNN on IP traffic trained on the first 7 minutes, and an LSTM on AOL queries trained on days 1-5. Count-Min and Count-Sketch appear only as motivation. Priority updates cost expected O(log n), but the oracle itself is trained offline. No I/O model. — [ar5iv 2206.12110](https://ar5iv.arxiv.org/html/2206.12110)

**Chen, Cao, Stepin, Chen, "On the Power of Learning-Augmented Search Trees", ICML 2025 (PMLR 267:7739-7762); arXiv 2211.09251 (v1 Nov 2022 titled "On the Power of Learning-Augmented BSTs"; also circulated as "Learning-Augmented B-Trees")**
- Venue and versions — [PMLR](https://proceedings.mlr.press/v267/chen25e.html); [arXiv abs v3](https://arxiv.org/abs/2211.09251v3); [ICML poster](https://icml.cc/virtual/2025/poster/43806)
- Author-list discrepancy: the ICML 2025 version lists Jingbang Chen, Xinyuan Cao, Alicia Stepin, Li Chen. Search snippets for earlier arXiv versions list Xinyuan Cao, Jingbang Chen, Li Chen, Chris Lambert, Richard Peng, Daniel Sleator. Use the PMLR author list for the ICML paper. — [PMLR](https://proceedings.mlr.press/v267/chen25e.html); [ar5iv "Learning-Augmented B-Trees"](https://ar5iv.labs.arxiv.org/html/2211.09251)
- BST composite priority (verified): priority_x = -⌊log2 log2(1/w_x)⌋ + δ_x, with δ_x ~ U(0,1) i.i.d. The integer part is the "tier". Expected depth is O(log2(1/w_x)), and setting w_x to the relative frequency gives static optimality. — [arXiv 2211.09251v3 HTML](https://arxiv.org/html/2211.09251v3)
- B-Treap priority: -⌊log2 log_B(1/w_x)⌋ + δ_x, with branching factor B = Ω(ln^{1/(1-α)} n). Construction (after Golovin 2009): build the binary treap, split it into maximal equal-tier subtrees, build a B-treap on each, and combine. Expected depth is O((1/α)·log_B(1/w_x)). A weight change touches O((1/α)·|log_B(w'/w)|) nodes. W.h.p. bounds hold for B = O(n^{1/2-δ}). — [arXiv 2211.09251v3 HTML](https://arxiv.org/html/2211.09251v3)
- Memory model: external memory only loosely ("a block of B entries costs about as much as O(1) entries"). Costs are counted as nodes touched, with no formal I/O bounds. — [arXiv 2211.09251v3 HTML](https://arxiv.org/html/2211.09251v3)
- Working-set/dynamic: score ω = 1/(1+work)², where work is the working-set size defined by the next access, so it needs future knowledge. The paper says causal proxies (past-only working-set size) or ML predictions can approximate it. Theorem 4.4 assumes the working-set size is known. No mechanism or memory bound is given for tracking timestamps or frequencies. — [arXiv 2211.09251v3 HTML](https://arxiv.org/html/2211.09251v3)
- Experiments: "total access cost is measured by the total number of comparisons". Synthetic Zipfian, adversarial, and uniform workloads with n = 1000 (and n = 5000 for noisy oracles). Noisy predictions are generated with SLSQP to hit a target KL divergence. No disk, I/O, or cache measurements. — [arXiv 2211.09251v3 HTML](https://arxiv.org/html/2211.09251v3)

**Fu, Nguyen, Seo, Zesch, Zhou, "Learning-Augmented Search Data Structures", ICLR 2025 (arXiv 2402.10457; v1 titled "Learning-Augmented Skip Lists", Feb 2024)**
- Venue — [ICLR 2025 PDF](https://proceedings.iclr.cc/paper_files/paper/2025/file/f7e7fabd73b3df96c54a320862afcb78-Paper-Conference.pdf); [arXiv 2402.10457v2](https://arxiv.org/html/2402.10457v2)
- Promotion rule: item i is deterministically promoted to level ℓ if its predicted frequency is at least a threshold. Otherwise standard coin flips with p = 1/2 apply. The paper is internally inconsistent on the threshold: (2^ℓ − 1)/n in Sec. 2 versus 2^(ℓ−1)/n in Algorithm 1 and Lemma B.3. Expected search time is within about a factor of 2 of optimal, and constant for Zipfian queries. — [arXiv 2402.10457v2](https://arxiv.org/html/2402.10457v2)
- Also gives a learning-augmented KD-tree that splits on a dimension where predicted query mass is balanced. — [arXiv 2402.10457v2](https://arxiv.org/html/2402.10457v2)
- Frequencies are static at build time. In the CAIDA experiments the oracle comes from an earlier time window. No count-min sketch in the construction (related work only). No formal memory model. Wall-clock in-memory timings on a laptop with 64 GB RAM. No I/O, disk, or cache measurement. — [arXiv 2402.10457v2](https://arxiv.org/html/2402.10457v2)

**Zeynali, Kamali, Hajiesmaili, "Robust Learning-Augmented Dictionaries" (arXiv 2402.09687, Feb 2024)**
- RobustSL is a skip list built from predicted access frequencies. It is optimally consistent with good predictions and stays logarithmic under adversarial predictions. The abstract page names no venue and does not say whether predictions are updated online. — [arXiv 2402.09687](https://arxiv.org/abs/2402.09687)
- Possibly the "Zeng et al." in the brief: no learning-augmented search-tree paper by an author named Zeng was found. Zeynali et al. is the closest name match (inferred).

**Other**
- Dallot et al., "A Learning-Augmented Overlay Network" (LASLiN, arXiv 2509.11904, revised Mar 2026) applies the idea to skip-list-based distributed overlays, not storage. Snippet only — [arXiv 2509.11904v3](https://arxiv.org/html/2509.11904v3)

### Inferences
- In this literature the bias rule is a log-log tier (Chen et al.), a deterministic threshold-promotion (Fu et al.), or the raw frequency (Lin et al.). Biased zip-zip's log w + geometric is the same family as Fu et al.'s threshold promotion: both set a floor of about log(n·p_i) levels and then add geometric levels (inferred from both formulas).
- Chen et al.'s tier = ⌊log log(1/w)⌋ is coarse enough that small frequency-estimate errors rarely change a node's tier. This makes it a natural fit for approximate online counters (inferred; not claimed by any source).

### Gaps
- No 2024-2026 paper found that learns the frequencies or ranks of a learned treap, skip list, or B-treap online with a count-min sketch or Morris counters.
- No paper in this line found that runs on disk or SSD, or reports I/O, page faults, or cache misses.
- No "LA B-tree" paper found other than Chen et al.'s B-treap section.
- A citation-graph sweep (Semantic Scholar) of Lin-Luo-Woodruff and Chen et al. was not performed, so lesser-known 2025-2026 follow-ups may exist.

## Q3. Self-adjusting randomized and concurrent structures (splay-list, CBTree, splay variants) and approximate counters inside the index

### Takeaway
This is where approximate counters inside an index to drive restructuring are documented. The splay-list (DISC 2020 / Distributed Computing 2023) uses per-node hit counters with probability-1/c sampled updates and proves bounds under approximate counts. A June 2026 arXiv paper (Aksenov, van Bevern, Shilkin) uses a 6-bit approximate per-node counter to drive bounded splay rotations in a concurrent BST. CBTree uses per-node access counts. None of these use the counts for storage-tier placement.

### Cited Findings
- Splay-list: Aksenov, Alistarh, Drozdova, Mohtashami, DISC 2020 (LIPIcs) and Distributed Computing (2023). It is a skip list whose element heights adapt to access frequency. — [arXiv 2008.01009](https://arxiv.org/abs/2008.01009v1); [Dagstuhl DISC 2020](https://drops.dagstuhl.de/entities/document/10.4230/LIPIcs.DISC.2020.3)
- Splay-list counters: m (total hit operations) and per-node selfhits sh_u, plus per-level hits[h] over the height-h subtree. Demote u from h_u to h_u−1 when hits(C_u^{h_u}) + hits(C_v^{h_u}) ≤ m / 2^{k−h_u}, where v is u's predecessor at height ≥ h_u. Promote when the hits summed over u's interval exceed m / 2^{k−h_u−1}. Hit operations cost O(log(M/sh_u)) amortized (static optimality). Verified via ar5iv — [ar5iv 2008.01009](https://ar5iv.labs.arxiv.org/html/2008.01009)
- Approximate-counting splay-list: the counters and rebalancing are updated only with probability 1/c per operation. Expected amortized cost is O(c·log(m/sh_u)) (Theorem 8). The authors call this the first to give bounds when counts are approximate. — [ar5iv 2008.01009](https://ar5iv.labs.arxiv.org/html/2008.01009)
- Splay-list on the memory hierarchy: throughput gains depend on the hot part fitting in cache. The skip-list backbone uses more memory than a tree, and CBTree tends to have better cache behaviour. This is an empirical remark, not a placement policy. — [ar5iv 2008.01009](https://ar5iv.labs.arxiv.org/html/2008.01009)
- CBTree: Afek, Kaplan, Korenfeld, Morrison, Tarjan, "The CB tree: a practical concurrent self-adjusting search tree", Distributed Computing 27(6):393-417 (2014), DOI 10.1007/s00446-014-0229-0 (DISC 2012 conference version). It keeps balance from per-node access statistics, and its practical version delegates rebalancing to one thread. — reference list in [arXiv 2307.07660](https://www.arxiv.org/pdf/2307.07660); description in [ar5iv 2008.01009](https://ar5iv.labs.arxiv.org/html/2008.01009)
- Aksenov, van Bevern, Shilkin, "Concurrent Splay-Based Tree" (arXiv 2606.28889, 27 Jun 2026). Rotations are gated by two depth thresholds derived from static optimality. It has two variants: an exact 64-bit per-node counter and a 6-bit approximate counter. Implemented on Bronson et al.'s concurrent AVL tree. Static optimality proved for the sequential read-only version. No memory-hierarchy or storage discussion. — [arXiv 2606.28889](https://arxiv.org/abs/2606.28889). A search snippet described the counter as Morris-style (increment with probability 1/2^r), but the abstract page does not say this, so treat it as unverified.
- Ergun et al. (ALENEX 2001) biased skip list is a self-adjusting, recency-rank skip list. Snippet — [Springer](https://link.springer.com/doi/10.1007/3-540-44808-X_18)

### Inferences
- Approximate counters already drive restructuring inside an index (splay-list 1/c sampling; the 2026 6-bit counter). A claim of novelty for "approximate counters inside an index" alone would be weak. The open combination is approximate counters + biased zip-zip/treap ranks + storage-tier placement.
- I found no use of TinyLFU or count-min sketches inside a search index to set ranks or heights. Their documented use is cache admission (inferred from absence; a search for count-min-driven tree restructuring returned nothing relevant — [search result: SALSA, unrelated](https://arxiv.org/pdf/2102.12531)).

### Gaps
- No primary text read for "randomized splay trees" (e.g., Albers-Karpinski) or "lazy splaying" (Aksenov et al. / Bronson-style). They are not inventoried here.
- I did not verify whether the splay-list journal version adds anything on memory tiers.

## Q4. Using a node's priority, rank, or height to decide memory-hierarchy placement (DRAM / cache / NVM / disk)

### Takeaway
The closest prior art is Choe, Moreshet, Herlihy, Bahar's "hybrid biased skiplist" (MICRO 2019 SRC). It places upper skip-list levels in host-cache-resident memory and lower levels in near-data-processing memory, and promotes popular nodes one level at a time until they cross into the host portion. That is frequency-driven, height-based tier placement, but it uses timestamp logs (not sketches), has no rank formula or proofs, and was only simulated. The full SPAA 2022 HybriDS paper drops the biased variant and lists biased skip lists, splay-lists, and CBTree as future work for skewed workloads. Height-split DRAM/NVM designs (NV-Skiplist, FPTree) split by structural level, not access frequency. No paper uses a weight-biased treap or zip rank to decide DRAM vs disk placement in a real storage system.

### Cited Findings
- Choe, Moreshet, Herlihy, Bahar, "Hybrid Skiplist: Combining the Best of Near-Data-Processing and Lock-Free Algorithms" (MICRO 2019 Student Research Competition abstract). The upper levels are a lock-free skiplist in host memory, with the number of levels set "based on the cache and total skiplist size; this 'pins' the high-level nodes in cache". The lower levels are in NDP vaults. Verified PDF text — [Brown PDF](https://cs.brown.edu/people/rbahar/papers/micro19_SRC-hybrid-skiplist.pdf)
- "Hybrid biased skiplist" (named after BBG): "popular nodes in the NDP-based portion are promoted one level at a time, until reaching the lock-free portion. After a node is promoted, the predecessor node at the promoted level is demoted... Popularity is determined by a short log of operation timestamps on each node." Evaluated in gem5 (Brown-SMCSim) on a 0.5 GB skiplist (2^22 nodes): 2.1x throughput over a lock-free skiplist under Zipfian (100 hot keys, skew 0.99) and 17% under uniform. — [Brown PDF](https://cs.brown.edu/people/rbahar/papers/micro19_SRC-hybrid-skiplist.pdf)
- HybriDS: Choe, Crotty, Moreshet, Herlihy, Bahar, SPAA 2022, DOI 10.1145/3490148.3538591. The hybrid skiplist and hybrid B+ tree are split at a level chosen so that the host portion fits in the last-level cache (the top-ℓ levels of a skiplist are about 2^ℓ·sizeof(Node)). Limitation stated: under high skew, forcing lower-level nodes into NMP memory hurts. The proposed fix is to "enhance hybrid data structures with self-adjusting algorithms (e.g., biased skiplists [7], splay-lists [5], CBTree [1]) to dynamically push frequently accessed nodes to the host-managed region" (future work). Verified PDF text — [NSF PAR PDF](https://par.nsf.gov/servlets/purl/10346864)
- HybriDS cites FPTree (Oukid et al., SIGMOD 2016): leaves in SCM/NVM and inner nodes in DRAM. That is a structural-level split, not a frequency one. — [NSF PAR PDF (related work)](https://par.nsf.gov/servlets/purl/10346864)
- NV-Skiplist: bottom layer in NVM for persistence and range scans, upper layers in DRAM. Placement is by structural level with random heights. Snippet only — [Cluster Computing, s10586-019-02925-1](https://link.springer.com/article/10.1007/s10586-019-02925-1)
- PIM-tree: skip list split horizontally. The upper part is replicated to all PIM modules and the lower part is distributed. With p = 1/2 and H_low = log P, a 1/P fraction of keys reach the upper part. Random heights, not weight-biased. Snippet — [arXiv 2211.10516](https://arxiv.org/pdf/2211.10516)
- Frequency-driven tiering exists at the record or KV-store level, not inside a biased randomized index: HotRAP (RocksDB, ATC 2025) promotes hot records from slow to fast storage using an exponentially-smoothed hotness score tracked in an auxiliary LSM-tree (RALT). F2 separates hot and cold indexes and logs. Snippet — [HotRAP arXiv 2402.02070](https://arxiv.org/html/2402.02070v3); [F2 arXiv 2305.01516](https://arxiv.org/html/2305.01516v2)

### Inferences
- The idea "biased rank or height ⇒ fast tier" has been suggested and prototyped (hybrid biased skiplist; HybriDS future work). The specific design is unclaimed in what I found: an approximate-counter-driven, weight-biased zip-zip or treap rank whose rank threshold sets the DRAM vs disk or SSD boundary in a real storage engine, with an I/O-model analysis. A novelty claim should be framed against Choe et al. 2019/2022, splay-list, and Chen et al.'s B-treap, not as "first frequency-aware tiered skip list".
- In Chen et al.'s B-treap, tiers already correspond to B-tree levels. Mapping the top tiers to DRAM and the rest to disk would be a natural extension that the paper itself does not make (inferred).

### Gaps
- I found no paper that uses treap priorities or zip ranks (biased or learned) to decide DRAM vs disk, NVM, or SSD placement, and none implemented in a real storage system (database, KV store, file system).
- I could not verify whether Choe et al. published a full paper on the hybrid biased skiplist beyond the 2-page MICRO SRC abstract. HybriDS (2022) does not include it.
- NV-Skiplist details came from a search snippet only, and the paper was not read.
