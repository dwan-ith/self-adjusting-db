# Emergent theory of combining heap-ordered random ranks, weight bias, hash ranks, rank-band blocking, and decayed frequencies

Scope note. 15 tool calls were used. Primary sources verified this session are the abstract or full-text pages of Zip Trees (arXiv 1806.06726), Zip-zip Trees (arXiv 2307.07660 v2 HTML), the Splay-List (arXiv 2008.01009), the Safavi-Seybold WADS 2025 HTML, and the Bender et al. PODS 2016 abstract via search. Items marked **[training knowledge, unverified]** come from memory and were not re-checked here. They carry no URL and must be checked before anything cites them. The project note `docs/szz_theory.md` was read in full, and the audit of it is folded into each section ("szz audit").

## Q1. Ancestor closure of {x : rank(x) >= tau}, the pinned top subtree, and cold-lookup I/O

### Takeaway
Ancestor closure is a direct consequence of heap order. It holds for any heap-ordered rank with ties resolved inside one node, and szz's Lemma 2 is correct. The claimed cold lookup cost of O(log_B |gap|) holds in expectation for a fixed key under the obliviousness assumption A1. However, the corollary that a cold lookup costs "about one I/O once C ≳ n/B" depends on how the gaps are distributed. When hot keys cluster in key order, a random cold key lands in a size-biased gap that can be Θ(n), so the cost reverts to log_B n. No paper states this exact "hot top + gap" theorem. It is new, but it is an easy result.

### Cited Findings
- Zip trees are max-heap-ordered by rank with ties broken toward smaller keys. Ranks are geometric rather than uniform, and zip trees are isomorphic to skip lists — [Zip Trees, arXiv 1806.06726](https://arxiv.org/abs/1806.06726)
- In zip-zip trees, the rank is a pair (r1, r2): r1 ~ Geometric(1/2), r2 ~ Uniform{1..log^c n} with c >= 3, compared lexicographically. Lemma 2 bounds r1-rank group sizes by 2 log n w.h.p. — [Zip-zip Trees v2 HTML](https://arxiv.org/html/2307.07660v2)
- Expected node depth in an unbiased zip-zip tree is about 1.3863 log n − 1 + o(1), the same as treaps — [Zip-zip Trees abstract](https://arxiv.org/abs/2307.07660)
- An HI external-memory skip list achieves O(log_B N) point queries w.h.p. and O(log_B N + k/B) range queries — [Bender et al., PODS 2016, NSF PAR record](https://par.nsf.gov/biblio/10027800)

### Inferences (proved here, not taken from the literature)
- **Ancestor closure (general).** Suppose levels strictly decrease along every root-to-leaf path. Then a node's level is at most every ancestor's level, so the nodes with level >= tau form a subtree containing the root. This needs no randomness. In a binary zip tree with ties, a child can have the same rank as its parent: ties go into the right spine. The closure still holds with ">=", but the band-tau nodes form a set of paths rather than a single node. szz avoids this by putting all equal-level keys of an interval into one node. szz Lemma 2 is **correct**.
- **First cold node = root of T(G_x).** The interval below the last hot node on x's path contains no hot key: every hot key in that interval would outrank every cold key there and so sit in an ancestor. The interval is therefore exactly the cold gap G_x between consecutive hot keys. szz Theorem 3's decomposition is **correct**.
- **Expected cold I/O for one fixed key.** The number of cold nodes on the path is at most the number of distinct bands present in G_x, which is 1 + floor(max_{y in G_x} g(y)/b). Since E[max of m Geom(1/2)] <= log2 m + O(1), this gives E <= log_B |G_x| + O(1). Under A1 (H independent of the hash), G_x is fixed before the ranks are revealed, so the bound applies. A sharper small-gap fact: P[cold path has >= 2 nodes] = 1 − (1 − 1/B)^{|G_x|} ≈ |G_x|/B. A gap of size B/2 therefore still needs a second I/O about 40% of the time, unless the gap root is cached.
- **szz audit: the Corollary overstates.** "Once C ≳ n/B a typical gap holds fewer than B keys" is a statement about the *mean* gap n/C. The relevant quantity for a lookup is the access-weighted gap. For a uniformly random cold key it is the size-biased gap: E[log_B |G|] <= log_B(Σ_i |G_i|^2 / n_cold) by Jensen. If hot keys cluster in key space (time-ordered keys, "latest" workloads, tenant prefixes), one gap can hold Θ(n) cold keys, and cold lookups cost log_B n with no benefit from the hot tier. A precise corollary should be stated in terms of Σ_x p_x log_B |G_x|, or assume hot keys spread in key order (true for hashed key order under Zipf, false for range-correlated workloads).
- **Pinned-top depth.** The hot top has at most 1 + floor(max_{y in H} g(y)/b) levels, so E <= log_B C + O(1). This is CPU cost, not I/O, and each node costs O(log B) comparisons. The total is O(log C) comparisons in expectation.
- **Clean "rank = tier" statement.** Under an independent reference model (IRM) with probabilities p, take the static placement H* = top-C keys by p. This is the offline optimum for record-granular DRAM miss count under IRM **[training knowledge, unverified: classical A0 / LFU optimality under IRM]**. Then:
  - (a) the DRAM footprint is exactly Σ_{x in H}(record_x) + O(#hot nodes · node overhead);
  - (b) E[I/O per lookup] <= Σ_{x not in H} p_x (log_B |G_x(H)| + O(1));
  - (c) because H is in the root band, no non-hot record is ever pinned.

  The term in (b) depends on H's key-order geometry, so "rank = tier" is optimal for *miss count* but not necessarily for *I/O count*. A placement that spreads hot keys to shrink gaps can beat top-C on total I/O. This trade-off appears to be new. I found no paper that states it.

### Gaps
- I found no paper analysing "ancestor-closed top band pinned in DRAM, gap trees on disk" as a unit. The decomposition theorem and its gap-weighted I/O bound are new to the project, though elementary.
- I did not check the exact constant in E[max of m geometrics] (log2 m + ~1.33 + small oscillation) against a source.

## Q2. Do biased or learned ranks preserve history independence?

### Takeaway
History independence (HI) is defined relative to an abstract state. Strong HI (SHI) is essentially equivalent to a canonical representation of that state once the initial random bits are fixed (Hartline et al.). Biased or learned ranks keep canonicity **only relative to the augmented state (key set, weights)**. If the weights come from access history, the structure is *not* HI relative to the key set: the layout reveals the hot set, which is a function of past reads. szz's Lemma 1 is correctly stated as canonical in (K, H), but its "strong history independence" label is misleading. The recovery and replica-identity benefit survives as long as H is treated as explicit, logged or checkpointed state, or as a soft hint. Stronger separation is possible: a cold structure canonical in K alone, plus a rebuildable hot cache. That design is not what szz does today, because in szz hot keys split cold gaps, so the cold node partition depends on H.

### Cited Findings
- Hartline et al.: for the most part, SHI data structures have canonical representations. As later restated: when the state graph is strongly connected, SHI holds iff each logical state has a unique canonical representation after the initial random bits are fixed. Weak HI protects against an observer who sees memory once; strong HI against one who sees it multiple times — [Hartline et al., Algorithmica 2005](https://link.springer.com/doi/10.1007/s00453-004-1140-z); restatement in [History-Independent Concurrent Objects, arXiv 2403.14445](https://ar5iv.labs.arxiv.org/html/2403.14445) (secondary; theorem hypotheses not re-verified against the original)
- Zip-zip trees can be strongly history independent, whereas treaps are generally only weakly HI. SHI is defined as equality of the distribution over representations after any two operation sequences that reach the same state. SHI follows from each r1-group being a uniform zip tree on r2 ranks, **with static r2 ranks**. The just-in-time (JIT) variant is *not* HI — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)
- Biased zip-zip trees use r1 = floor(log w_k) + Geom(1/2). Weights are assumed fixed, and a weight change is simulated by delete + reinsert — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)
- "Uniquely represented" (UR) = strong history independence. UR structures reveal nothing about deleted keys or the insertion sequence. RBST shape comes from a uniformly random permutation, not hashes. Search trees with deterministic rebalancing are not UR — [Safavi & Seybold, WADS 2025](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- Bender et al.'s EM skip list has a weaker HI notion than UR — [Safavi & Seybold, WADS 2025](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- B-skip-list (Golovin): depth O(log_B n), linear space w.h.p., usable for SHI index structures and filesystems — [Golovin, arXiv 1005.0662](https://arxiv.org/abs/1005.0662)

### Inferences
- **Hash ranks make the representation canonical (deterministic), not merely equal in distribution.** With a fixed seed, T is a deterministic function of the abstract state. This is the "fixed initial random bits" case of Hartline et al. Cost: an adversary who learns the seed can choose keys with bad ranks. A1-type assumptions must then cover adversarial key choice too, not just admission.
- **Weights as state.** If the abstract data type (ADT) is "weighted dictionary" with an explicit reweight operation, a biased zip-zip tree with hash-derived r1 and r2 is canonical in (K, w). That is SHI for that ADT. If w is a decayed access count, the reads themselves are state-changing operations. A memory snapshot then reveals approximate access frequencies, so the structure is **not** HI for the plain dictionary ADT. The textbook example of this failure is self-adjusting structures (splay trees, splay-lists) **[training knowledge, unverified: Naor & Teague STOC 2001 framing]**.
- **szz audit, consequence 3.** "Strong HI with respect to layout" should be restated as "canonical in (K, H, seed)". Node ids and addresses also depend on history, as the note admits. Moreover, H leaks the access pattern. If HI is meant as a security property, the claim fails. If it is meant as a recovery and replica-identity property, it holds conditionally on agreeing on H.
- **Can the benefit be restored by separating structures? Yes, with two designs:**
  - (i) **Inclusive design.** Keep every key in a cold tree whose shape is T(K) under hash ranks only, which is canonical in K. Keep the hot class as a separate, rebuildable soft index or cache over it, the classic buffer-pool split. Recovery and replica identity are then exact in K. The cost is losing szz's "hot tier is also the cold index" gap-shortening effect.
  - (ii) **Exclusive design (current szz).** Canonical in (K, H). Correctness is unaffected by losing H (szz's Lemma 1, consequence 2 is right), but the *physical* layout of two replicas matches only if their H matches. For byte-identical replicas, H must be replicated deterministically, e.g. as logged "promote/demote" records or a checkpointed H. The migration log need not be physical, since (K, H) determines the layout.
- After any demotion, szz's layout returns exactly to what it would have been had the key never been hot ("fragmentation is reversible"). This follows from canonicity and is correct.

### Gaps
- Naor & Teague (STOC 2001) and Blelloch & Golovin (FOCS 2007, SHI hashing) were not fetched this session. Their exact definitions are **[training knowledge, unverified]**: Naor-Teague define weak and strong HI; Blelloch-Golovin give SHI hash tables with expected O(1) operations and UR structures in the RAM model.
- I found no literature result on HI for structures whose layout depends on read frequencies, beyond the generic observation that such structures leak.

## Q3. Restructuring and migration cost when ranks follow decayed frequency

### Takeaway
The literature bounds the cost of an individual reweight as delete + reinsert, which is O(log) in the biased depth. It bounds *amortized* access cost for frequency-adaptive skip lists (the Splay-List, which also handles approximate counts). I found no result that bounds the *total* migration volume under a decaying-frequency rank, and no competitive analysis of a structure whose layout follows LFU-with-decay. That bound would be new. szz's Theorem 5 is essentially right in expectation, but its "only nodes on x's search path change" sentence is inaccurate.

### Cited Findings
- Biased skip lists: access time O(1 + log(W/w_i)), dynamic; one deterministic (worst-case) and one randomized (expected) instantiation — [Bagchi, Buchsbaum, Goodrich, Algorithmica 2005 (DOI page)](https://link.springer.com/doi/10.1007/s00453-004-1138-6). The reweight bound in the full text could not be retrieved (paywall redirect).
- Ergun et al. (ALENEX 2001) biased skip lists use r(k) = number of distinct keys accessed since the last access to k, a recency rank — as summarized in search results about [Bagchi et al.](https://portal.mardi4nfdi.de/wiki/Publication:1777273) (secondary)
- Biased zip-zip: expected depth O(log(W/w_k)). Reweight = delete + reinsert, with no separate analysis — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)
- Splay-List: amortized search and delete O(log(m/f(x))), where f(x) is the number of previous searches for x; insert O(log m). Promotion and demotion are threshold checks of subtree hit counts against m/2^(k−h). Height is always log m. A relaxed variant rebalances with probability 1/c and gives expected amortized O(c · log(m/sh_u)) *with approximate counters*; the authors claim they are "the first to provide bounds even when the access count values are approximate". Counters are cumulative, with **no decay or sliding window** — [Splay-List, arXiv 2008.01009](https://ar5iv.labs.arxiv.org/html/2008.01009)
- Zip-zip partial persistence: total pointer changes bounded by the sum of geometric r1 ranks, at most 12n w.h.p. — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)

### Inferences
- **Reweighting a biased rank r1 = floor(log w) + X.** If X is hash-derived, the rank changes only when w crosses a power of 2 (or of B, in banded form). Each crossing is a delete + reinsert costing O(log_B of the relevant gap), as in szz Theorem 5. With exponential decay of half-life h, a key with steady rate λ has decayed weight about λh/ln2. Its band changes only when λ changes by a factor of B (banded) or 2 (unbanded). Migrations are therefore driven by *rate changes*, not by individual accesses. Hysteresis (separate promote and demote thresholds) bounds flapping at threshold crossings. No source formalizes this.
- **szz's 1-bit weight collapses biased ranks into two tiers.** The O(log(W/w)) biased-depth bound does not apply. szz instead gets log_B C for hot keys and log_B C + log_B |G_x| for cold keys, which is the pinned-top decomposition from Q1, not a biased-tree bound.
- **szz audit, Theorem 5.** Deleting x from its cold node zips the *facing spines* of x's two child gap trees. Those nodes lie on the search paths of x's predecessor and successor, not on x's own path. "Only nodes on x's search path change" should read "only nodes on the search paths of x and its two neighbours". The count bound O(levels) still holds, so the write bound is fine in expectation. It inherits the size bias of Q1: migrations of keys in large gaps cost more.
- **Approximate counters (Morris).** The Splay-List's Theorem 8 is the closest published evidence that rank-by-approximate-count keeps amortized bounds up to a constant factor. For szz, counter error only perturbs *which* keys are in H. Structural correctness is untouched (Lemma 1 holds for any H), and performance degrades through misclassification. A bound needs a margin assumption: keys whose true decayed weights lie within the counter's relative error of the C-th largest are indistinguishable.
- **Competitive analysis.** In the paging literature, LFU has no bounded competitive ratio, while LRU is k-competitive **[training knowledge, unverified: Sleator & Tarjan 1985]**. A layout that follows decayed LFU therefore cannot be worst-case competitive against offline optimal *dynamic* placement. Defensible guarantees are (a) IRM optimality in the limit of long half-life, or (b) regret against the best fixed or best switching half-life, which is what szz §6 claims via Herbster-Warmuth. Including migration cost requires online learning with switching costs; szz §6 already notes this correctly.

### Gaps
- Bagchi et al.'s reweight bound: I could not retrieve the full text, so I do not assert a figure (commonly recalled as O(log) in old and new weight, **unverified**).
- TinyLFU (Einziger, Friedman, Manes, TOS 2017) and Morris (1978) or Flajolet (1985) were not fetched. Statements about TinyLFU's aging ("reset" halving) and Morris counter variance are **[training knowledge, unverified]**.
- I found no paper giving migration-volume bounds for any rank-derived-from-decayed-frequency structure.
- I did not verify the exact form of szz §6's Herbster-Warmuth fixed-share bound against the 1998 paper.

## Q4. O(log log n)-bit rank representation and biased ranks

### Takeaway
Zip trees and zip-zip trees store ranks in O(log log n) bits w.h.p. Zip-zip trees claim the same holds for biased ranks *assuming polynomially bounded weights*. In a hash-ranked, banded design like szz, the question is moot: ranks are recomputed from the key hash (zero stored bits), and the learned part is one hot bit. Only a multi-level learned weight would need stored bits, about log log W per key.

### Cited Findings
- Zip trees need O(log log n) bits w.h.p. to store the largest rank, versus O(log n) bits for prior structures — [Zip Trees](https://arxiv.org/abs/1806.06726)
- Zip-zip trees use O(log log n) bits of metadata per node w.h.p., versus Θ(log n) for treaps. A JIT variant uses expected O(1) bits — [Zip-zip Trees abstract](https://arxiv.org/abs/2307.07660)
- Biased zip-zip trees "still represent each such rank" in O(log log n) bits w.h.p., assuming polynomial weights — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)
- The JIT variant is not history independent — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)

### Inferences
- **szz audit.** szz is described as "the blocked form of a zip-zip tree". It does **not** use the zip-zip secondary rank r2. Ties within a band go into one node in array order. The structure is closer to a blocked zip tree, or a skip list with promotion probability 1/B per band (Golovin's B-skip-list or the folklore B-skip list). This naming affects which theorems carry over. The zip-zip depth constant of 1.3863 log n concerns *binary* nodes and does not apply. The relevant theory is blocked skip lists (Q5).
- floor(log w) needs log log W bits. With a decayed weight in a fixed-point counter of W_max = poly(n), the stored rank part is O(log log n) bits, consistent with Gila et al. Hash-derived X needs no storage.

### Gaps
- None beyond what is stated; the claim for biased ranks is from the paper text (as summarized by the fetch tool), not re-derived here.

## Q5. Node-size tails in blocked external-memory randomized structures

### Takeaway
Blocking a skip list or zip tree by rank band (promotion probability 1/B) gives geometric node sizes with mean about B. That yields good *expected* bounds, but Bender et al. show the folklore B-skip list has Θ(log N) I/O per insert w.h.p. szz *is* that folklore structure, so it inherits the poor high-probability bound. Golovin (B-treaps, B-skip-lists) and Safavi-Seybold (RBST) use additional mechanisms (block-size assumptions, buffers, two-layer designs) to get w.h.p. or high-load bounds.

### Cited Findings
- "The best possible high-probability bounds for inserting into the folklore B-skip list, which promotes elements with probability 1/B, is just Θ(log N) I/Os." The HI EM skip list in that paper achieves O(log_B N) queries w.h.p. and amortized O(log_B N) inserts and deletes — [Bender et al., PODS 2016](https://par.nsf.gov/biblio/10027800), [talk slides](https://www.cs.stonybrook.edu/~bender/talks/2016-BenderBeJo-PODS-hipma-talk.pdf) (abstract-level; proof not read)
- Golovin's B-Treap (ICALP 2009): requires block size α = Ω((ln n)^{1/(1−δ)}); expected O((1/δ) log_α n) block writes per update; O(n/α) blocks, with an experimental load factor close to 1/3; the update algorithm is "rather involved" — [Safavi & Seybold, WADS 2025](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- (α,ε)-RBST: expected O(ε^-1 + log_α n) block reads per search; expected O(ε^-1 + log_α(n)/α) block writes per update; expected size <= (1+ε)n/α blocks (load >= 1−ε); buffers of Θ(α²/ε). The B-Skip-List has only an O(log n) depth bound w.h.p. (as characterized by Safavi & Seybold) — [Safavi & Seybold, WADS 2025](https://drops.dagstuhl.de/storage/00lipics/lipics-vol349-wads2025/html/LIPIcs.WADS.2025.47/LIPIcs.WADS.2025.47.html)
- Safavi & Seybold do not discuss zip trees or G-trees — same source.

### Inferences
- **szz audit, Lemma 4.** The computation is correct. For a cold node at level ℓ (not the gap root), conditioned on level >= ℓ, P(level > ℓ) = 2^-b = 1/B, so the node size is Geometric with mean B − 1 and P[size >= k] <= e^{−k/B}. The size-biased landing node has mean about 2B, also correct. Two additions are needed:
  - (a) the gap-root node (top band of each gap) is not covered by this argument;
  - (b) the maximum node size over the structure is Θ(B log n) w.h.p.

  Point (b) is the source of the Bender et al. high-probability lower bound when nodes must fit fixed blocks. szz's variable-size extents turn this into a byte-transfer tail rather than a block-count tail. The expected I/O count stays O(1) per node, but read and write *bytes* have an exponential tail, matching the measured 7–9 KB average miss read at b = 7.
- The "hot top + gap trees" design does not change these tails. It only changes *which* set each gap tree is built from.
- Mitigation options from the literature, as described above: buffered or two-layer nodes (RBST) and minimum-block-size assumptions (B-treap). Only RBST-style buffering is known to give load >= 1 − ε. Whether buffering preserves szz's ancestor-closed hot band is untested: buffers hold keys of mixed levels, so they would break the clean band to node correspondence.

### Gaps
- G-trees / k-zip trees (g-trees.github.io) were not fetched. I make no claim about them.
- I could not read the B-skip-list full text for its promotion rule or the exact high-probability update bound.

## Q6. Concurrency

### Takeaway
No non-blocking zip tree or zip-zip tree is known. Timmel's senior thesis gave a preliminary *lock-based* concurrent zip tree, and the zip-zip paper says "there remains no known non-blocking implementation". Distribution-adaptive skip lists (Splay-List) get lock-free searches with lock-based updates, but their rebalancing runs on reads. szz's design choice that reads only bump counters while a background migrator restructures fits optimistic or lock-free reader schemes in principle. That it actually works for zip and unzip of multi-node paths is unproven.

### Cited Findings
- The zip tree authors state that the third author developed a preliminary lock-based concurrent zip tree in his senior thesis, and that they plan a non-blocking version — [Zip Trees, arXiv 1806.06726v5](https://arxiv.org/pdf/1806.06726v5.pdf) (via search snippet; the thesis itself was not found)
- Zip-zip trees "would similarly work well in a concurrent setting" because updates mostly touch the bottom of the tree, but this was "not explored". Future work: "no known non-blocking implementation" — [Zip-zip Trees v2](https://arxiv.org/html/2307.07660v2)
- Splay-List: update operations are lock-based ("this limitation could be removed"), and the search phase is lock-free. Balancing writes hit counters and restructures nodes; forward-pass balancing uses hand-over-hand locking. Linearizability is claimed, but amortized bounds are proven only sequentially and relaxed-sequentially — [Splay-List](https://ar5iv.labs.arxiv.org/html/2008.01009)
- A general technique for non-blocking trees exists (Brown et al.) — [arXiv 1712.06687](https://arxiv.org/pdf/1712.06687) (title only; not read, no claim about applicability)

### Inferences
- **Path-locality.** In zip trees, the expected rank of a random node is O(1), so inserts and deletes touch O(1) expected nodes near the bottom. This is the basis of the zip-zip concurrency remark. In szz, a *migration* touches O(log_B |G|) nodes on one or two paths (Q3). That is local but multi-node, and it needs either multi-node atomic replace (copy-on-write subpath plus a single pointer swing at the topmost changed node) or per-node version locks.
- **"Reads never restructure."** If reads only increment approximate counters (which tolerate races, cf. Splay-List approximate-count bounds) and all restructuring is done by a writer or migrator, readers can use optimistic version validation. Optimistic lock coupling (Leis et al. 2016) and lock-free skip lists (Herlihy-Shavit; Fraser) are **[training knowledge, unverified]**. The *canonical* form helps validation: a reader that sees a torn state can re-derive what the node partition should be.
- Because no non-blocking zip tree is known, any concurrency claim for szz beyond "single writer, optimistic readers" would be new work.

### Gaps
- Herlihy et al. lock-free skip lists, Spiegel & Reynolds lock-free dense skip trees, and OLC were not fetched this session.
- Timmel's thesis text was not located.

## Summary: theorem vs folklore vs new

| Property | Status |
|---|---|
| Heap order ⇒ ancestor closure of the top band | Elementary; implicit in zip tree and skip list isomorphism; szz Lemma 2 correct |
| Cold depth = bands in gap, E <= log_B \|G_x\| + O(1) under A1 | New, but straightforward; szz Thm 3 correct |
| "Cold lookup ≈ 1 I/O once C ≳ n/B" | **Not true in general**: needs the access-weighted gap distribution, and fails when hot keys cluster in key order |
| Canonical shape with hash ranks | Follows from Hartline-style canonicity; holds in (K, H, seed), **not** HI w.r.t. K when H is learned |
| SHI of zip-zip (random ranks, static r2) | Theorem ([Gila et al.](https://arxiv.org/html/2307.07660v2)) |
| Biased zip-zip depth O(log W/w), O(log log n) bits with polynomial weights | Theorem/claim (Gila et al.); reweight = delete + reinsert with no separate bound |
| Amortized O(log(m/f)) with approximate counts | Theorem (Splay-List), no decay |
| Migration-volume bound under decayed frequency; competitiveness of the decayed-LFU layout | **No known result**; new |
| Folklore B-skip list Θ(log N) w.h.p. insert I/O | Theorem (Bender et al. 2016); applies to szz |
| Geometric node sizes, size-biased mean about 2B | Elementary; szz Lemma 4 correct, but omits the max-node tail Θ(B log n) |
| Non-blocking zip trees | Open; only a lock-based prototype (Timmel) |
| szz is a "zip-zip" tree | Misnomer: no r2; it is a hash-ranked blocked zip tree / B-skip list |
