# Stratified zip-zip store (szz): structure, bounds and selector guarantees

This note gives the formal side of the disk engine in `engine/src/szz.c`. It covers the canonical shape, why hot nodes are ancestor-closed, search depth and node size, migration cost, and what the online half-life selector can and cannot promise. The implementation checks every structural claim here (`szz_validate`), and §6 lists the measurements each claim predicts.

## 1. Model

- Keys `K`, `|K| = n`. A seeded hash gives each key a **geometric rank** `g(x)` with `P[g(x) ≥ k] = 2^-k`, independent across keys. It is a function of the key alone, so it is never stored in the log.
- A **hot set** `H ⊆ K`, `|H| ≤ C`, chosen online from access counts. Assumption A1 (oblivious selection): the choice of `H` does not depend on the hash. That holds in the engine, since admission reads only counters.
- **Level** of a key: `λ(x) = Λ·[x ∈ H] + ⌊g(x)/b⌋`, where `b` is the band width, `B := 2^b`, and `Λ` (`HOT_BASE`) exceeds every cold level.
- **Tree** `T(S)` for a key set `S`: let `ℓ` be the largest level in `S`. The root node holds, in key order, *all* keys of `S` at level `ℓ`. The gaps between consecutive root keys (and the two outer gaps) hold the rest of `S`, and each gap's tree `T(gap)` becomes a child. An empty set gives the null tree.

This is the blocked form of a zip-zip tree. Equal-level ties inside a node are array order, so no secondary rank is needed. `insert_meta` and `erase_meta` maintain exactly this definition: unzip (`split`) on insert, zip (`merge`) on delete.

## 2. Canonical shape and what it buys

**Lemma 1 (canonical form).** For a fixed hash, `T(K)` is a function of the pair `(K, H)` alone. It does not depend on the order of operations.

*Proof.* The definition is a recursion on the set. ∎

**Consequences.**

1. **Logical-only redo.** The log records `put(k, v)` and `delete(k)` only. Splits, merges, migrations and node allocation are never logged. Replaying the log after the last checkpoint rebuilds a tree that is again canonical for the recovered `(K, H')`.
2. **The hot set is a hint, not state.** `H'` is the checkpointed hot set restricted to surviving keys. Migrations after the checkpoint are lost on a crash, which costs performance and never correctness. `test_szz` crashes the engine twice, once with checkpoint plus log and once with log only, and checks every key.
3. **Strong history independence (with respect to the layout of keys into nodes).** Two databases with the same contents and hot set have the same node partition. Node *ids* and disk addresses still depend on history.

**Lemma 2 (ancestor closure).** Levels strictly decrease along every root-to-leaf path. Hence the nodes with level `≥ Λ` form a connected top subtree. These nodes contain exactly the hot records and no cold record.

*Proof.* A child covers a gap of its parent's key set. All keys at the parent's level went into the parent, so every key in the gap has a lower level. A node with level `≥ Λ` therefore has only ancestors with level `> Λ`. Its keys are hot, because cold levels are `< Λ`, and every hot key's level is `≥ Λ`. ∎

**Why this matters (the "rank = tier" payoff).** Pinning the nodes of level `≥ Λ` puts **every hot record, and only hot records,** in DRAM. A page cache cannot do this, because a hot record drags its whole 4 KB page in with it. 2-Tree gets record-granular residency too, but it needs a second structure plus a migration protocol between them. In szz the residency boundary is a level in one ordered tree.

## 3. Search cost

**Theorem 3 (depth).** Fix a key `x`. Let `G_x` be the set of cold keys strictly between `x`'s hot predecessor and hot successor, which is the *gap* containing `x`. The search path for `x` visits at most

- `1 + ⌊max_{y∈H} g(y) / b⌋` hot nodes, whose expectation is `≤ log_B C + O(1)`, and these nodes are all in DRAM;
- `1 + ⌊max_{y∈G_x} g(y) / b⌋` cold nodes, whose expectation is `≤ log_B |G_x| + O(1) ≤ log_B n + O(1)`.

Each bound also holds with high probability: `P[max of m ranks ≥ log₂ m + t] ≤ 2^-t`.

*Proof.* By Lemma 2 the path visits at most one node per level. Below the hot top it enters `T(G_x)`: the hot keys above it fix the interval `G_x`, and by the definition of `T` the subtree for that interval is built from the keys of `G_x` alone. The number of levels present in a set of `m` keys is at most `1 + ⌊max g / b⌋`, and `E[max of m Geom(1/2)] ≤ log₂ m + 2`. Under A1 the hot set is independent of the ranks, which justifies applying this to `H` and to `G_x` separately. ∎

**Corollary (the hot tier is also the cold index).** The cold search depth depends on the gap `G_x`, not on `n`. Once `C ≳ n/B`, a typical gap holds fewer than `B` keys and fits in about one node. A cold lookup then costs about **one I/O**, and the DRAM that achieves this is the hot records themselves. A B+-tree or a 2-Tree needs separate inner-node pages in DRAM to get the same depth. Measured at 2^18 keys with a 5% budget, szz's cold tree averaged 21 keys per node with `B = 128`. That density only arises because about 5000 hot keys cut it into gaps.

**Lemma 4 (node size).** Consider a cold node at level `ℓ`. Scanning its gap's keys of level `≥ ℓ` in key order, each one is at level `> ℓ` independently with probability `1/B`. The node is a maximal run of level-`ℓ` keys, so its key count is geometric with mean `≤ B − 1`, and `P[size ≥ k] ≤ e^{-k/B}`.

The node a search *lands on* is size-biased (the inspection paradox), with mean about `2B`. A node has a **variable byte size** with an exponential tail. This explains the measured read size: a szz miss reads about 7–9 KB of extent at `b = 7`, while a B+-tree miss reads a fixed 4 KB. §6 discusses mitigations.

## 4. Migration cost

**Theorem 5 (migration).** Promoting a cold key `x` to the hot class, or demoting a hot key, writes `O(log_B |G| + log_B C)` nodes in expectation. Here `G` is the gap that is split or rejoined. Only nodes on `x`'s search path change.

*Proof.* Promotion has two steps. First it erases `x` from its cold node: one node write, plus a zip of `x`'s two child subtrees along their facing spines, which is at most one node per level. Then it inserts `x` at a hot level, which unzips the cold gap tree along `x`'s path: each cold node on that path splits into two, again at most one per level. Demotion is the mirror image. Theorem 3 bounds the level counts. ∎

**Comparison.** A 2-Tree migration costs one leaf delete plus one leaf insert: `O(1)` leaf writes after `O(log_B n)` reads. A szz migration can write `O(log_B |G|)` nodes. When `C ≳ n/B` the gaps are small and the two costs coincide. In sparse key regions szz pays more. This is the structural price of keeping hot records in the same ordered tree, and the reason szz needs no merge step for range scans (§5).

**Fragmentation is bounded and reversible.** Each hot key adds at most one node split per cold level below it, so the cold tree has at most `C·(log_B(n/C) + O(1))` extra nodes. Demotion zips the halves back together, and by Lemma 1 the node partition returns to exactly what it would be had the key never been hot.

## 5. Range scans

A range scan is an in-order traversal of one tree. It needs no merge, no duplicate check, and no second lookup, because each record lives in exactly one place. The cost is the depth from Theorem 3 plus the nodes that overlap the range. 2-Tree must scan the cold B+-tree **and** probe or merge the hot store. Our `tt_scan` probes the hot hash table for each key in short ranges, or scans the hot store for long ranges, and then sorts the merged result.

## 6. The online half-life selector

**Setting.** The selector has `K` experts, one per half-life `h_k`. Expert `k` runs the exact capacity-`C` admission policy with half-life `h_k` on a hash-sampled subset of keys (a miniature simulation, Waldspurger et al., ATC 2017). Every block of `β` sampled accesses produces a loss vector: `ℓ_t(k)` is expert `k`'s simulated miss fraction in block `t`, a value in `[0, 1]`. Weights follow Hedge with fixed share `α` and learning rate `η`.

**Theorem 6 (tracking regret, Herbster & Warmuth 1998).** Suppose the expert used in block `t` is drawn from the weights. Then for every sequence of experts with `S` switches over `T` blocks,

`E[Σ_t ℓ_t(I_t)] − Σ_t ℓ_t(k_t) ≤ ((S+1) ln K + S ln(1/α) + (T−S−1) ln(1/(1−α))) / η + ηT/8`.

With tuned `η` and `α ≈ S/T`, the right-hand side is `O(√(T (S+1) ln(KT)))`.

**What this guarantees, and what it does not.** The engine deviates from the theorem's assumptions in three places.

1. *Deterministic leader with a margin.* The engine adopts the highest-weight expert, and switches only on a 5% weight margin. Follow-the-leader has no worst-case regret guarantee. The theorem covers the randomized variant, which is a one-line change. The margin is a heuristic against flapping.
2. *Switching cost.* The losses are the experts' **simulated** miss rates. The real tree lags after a switch while its hot set converges, which costs up to `C` migrations (Theorem 5 bounds each one). That is online learning with switching costs: algorithms with `O(√(T ln K))` expected switches and matching regret exist, for example the shrinking dartboard of Geulen, Vöcking & Winkler (COLT 2010). The engine does not implement one.
3. *Sampling error.* Miniature simulation at sampling rate `R` estimates the miss ratio with error that shrinks as `O(1/√(R·β))` per block. The bound applies to the sampled losses.

The defensible claim is therefore this: **the selector's sampled miss rate tracks the best switching sequence of half-lives up to the Herbster–Warmuth term, plus sampling error and convergence lag after each switch.** It does not promise optimality against all policies, and it does not account for migration cost.

## 7. Measurements each claim predicts

| Claim | Prediction | Where measured |
|---|---|---|
| Lemma 1 | Recovery needs only logical redo | `test_szz` (two crashes) |
| Lemma 2 | Pinned bytes per hot record ≈ record + node overhead | `BR_DEBUG` pinned/hot ≈ 162 B at 120 B values |
| Thm 3, corollary | Cold reads per lookup approach the miss ratio once `C ≳ n/B` | `reads_per_op` vs 2-Tree and B+-tree |
| Lemma 4 | Read size per miss ≈ 2B records, with a tail | `read_bytes_per_op / reads_per_op` |
| Thm 5 | szz writes per migration exceed 2-Tree's in sparse regions | `writes_per_op` on update-free workloads |
| §5 | szz wins on short scans (YCSB-E) | `results/real_matrix.csv` |
