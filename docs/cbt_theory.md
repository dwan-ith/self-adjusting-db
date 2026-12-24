# Canonical B-tree: what is proved, what is measured

Code: `engine/src/cbt.c`. Tests: `engine/tests/test_cbt.c`.

## 1. Starting point and what is added

Bender, Farach-Colton, Goodrich and Komlós, *History-Independent Dynamic
Partitioning* (PODS 2024), give the split rule used here: cut a run that is too
big at its minimum-hash element, never closer than a minimum distance to either
end. They treat fixed-size items, bound the expected number of changed groups
per update by O(1/B), and describe a B-tree built from such partitions. We found
no implementation of it. The rule and that bound are theirs. This work adds:

1. records of different sizes (section 2);
2. a check that decides from one page and its two boundary keys whether the page
   is right, and a proof that passing it everywhere implies the unique layout
   (section 3), which gives an update algorithm that never re-partitions the
   level (section 4);
3. a storage engine around it: log, recovery, limited memory, digests, sync.

## 2. Partition of variable-size records

A level is a sequence of items with weights 0 < w(i) <= m (bytes) and distinct
hashes h(i) (a bijective mix of key and level seed; keys are distinct). C is the
page capacity and L = floor((C - m) / 2). Write W for the weight of a run.

> **P(run)**: if W <= C the run is one page. Otherwise, among the items with at
> least L bytes of the run before them and at least L bytes from them to the end
> (the *eligible* items), take the one with the smallest hash, and apply P to
> the run before it and to the run starting at it.

**Lemma 1 (well defined, page sizes).** If W > C an eligible item exists, and
every page weighs at most C and, unless it is the whole level, at least L.
*Proof.* The first item with at least L bytes before it has fewer than L + m
before it, so more than C - L - m >= L from it to the end. A cut leaves at least
L on each side, and only runs above C are cut. ∎

P depends only on the set of records and the seed, so the layout does not depend
on the order of updates. Applying it to the lower bounds of each level's pages,
with a new seed, gives the tree.

**Lemma 2 (heap order).** A cut made inside a run has a larger hash than the
cuts that bound the run. *Proof.* An item eligible in a sub-run is eligible in
the run it came from, where the earlier cut was the minimum. ∎

## 3. The page certificate

Let a partition Q of the level have pages of weight in [L, C] (or be one page).
Give the two ends of the level hash -inf. For a page with boundary hashes hl
(its first item) and hr (the next page's first item) and a later item y in it,
let dl be the bytes from the page start to y and dr from y to the page end.

**Page condition.** For every such y:

| dl >= L | dr >= L | required |
|---|---|---|
| yes | yes | h(y) > max(hl, hr) |
| yes | no  | h(y) > hr |
| no  | yes | h(y) > hl |
| no  | no  | h(y) > min(hl, hr) |

**Boundary condition.** If a boundary's two neighbouring boundaries both have
smaller hashes, the two pages it separates weigh more than C together.

**Theorem 1.** If 3L > C (which m < C/3 - 1 ensures), Q = P(level) if and only if
every page and every boundary of Q satisfies its condition.

*Proof, only if.* Let q1, q2 bound the page. Take the row "yes, no". When q2 was
cut, the run contained y (y lies between q2 and either q1 or an earlier bound),
with at least dl >= L bytes before y, and after y at least the bytes after q2,
which are >= L. So y was eligible and lost: h(y) > hr. "No, yes" is symmetric.
In "yes, yes", consider the later of the two cuts, which by Lemma 2 has the
larger hash: the other boundary was then an end of the run or outside it, y was
eligible by the same count, so h(y) exceeds it. In "no, no", if either boundary
is an end of the level nothing is required. Otherwise consider the earlier cut,
which has the smaller hash: both cuts were eligible in that run, y lies between
them, so y was eligible and lost. For the boundary condition: if both
neighbours have smaller hashes they were cut earlier, so the boundary was cut in
exactly the run formed by its two pages, which therefore exceeded C.

*Proof, if.* We show that P makes exactly Q's cuts, by induction on runs [a, b)
bounded by boundaries of Q whose hashes are below those of all Q-boundaries
strictly inside. This holds for the whole level. If no Q-boundary is inside, the
run is one page of Q, weighs at most C, and P stops. Otherwise let q be the
inside boundary with the smallest hash. (i) *P cuts this run.* If q is the only
one, both its neighbours are a and b, with smaller hashes, so the boundary
condition gives W > C. If there are two or more, the run has at least three
pages and W >= 3L > C. (ii) *P cuts at q.* q is eligible, having a page of at
least L on each side. Let y be another eligible item. If y is a Q-boundary,
h(y) > h(q) by choice of q. If not, y lies in a page [s, e). If dl < L then
s != a, because y is eligible, so s is an inside boundary; likewise dr < L
implies e != b. In each row of the table h(y) therefore exceeds the hash of some
inside boundary: "yes, yes" exceeds both, and at least one is inside; "yes, no"
exceeds e's; "no, yes" exceeds s's; in "no, no" both are inside. So
h(y) > h(q). (iii) Both sub-runs satisfy the induction hypothesis. ∎

`test_cbt` checks Theorem 1 by exhaustion: for 20,000 random inputs of 4 to 16
items it tries every partition with legal page sizes (187,073 in all), and
exactly one passes each time: the one P returns.

**Parameters.** Leaves: C = 4070, largest value 1000 bytes, so m = 1010. For
120-byte values, L is 1970 and pages hold 16 to 31 records. The code uses hash
value 0 for -inf; at most one key per level hashes to 0.

## 4. Updates

An update replaces a run of items in one level. Start from the pages it touches.
Partition their items alone with P, then evaluate the page conditions with the
true hashes at the two ends and the boundary condition at the two ends. If an end
is at fault, add the neighbouring page on that side and repeat. All conditions
outside the window concern unchanged pages. When the loop stops, every condition
of the level holds, and Theorem 1 says that the layout is the canonical one. It
stops at the latest when the window is the whole level. If page starts changed,
the same operation is applied to the level above.

The number of pages in the window is **measured, not proved**, for
variable-size records. The fixed-size bound is the cited paper's.

## 5. Not claimed

- No bound on update cost for variable-size records (open; needed for a theory
  claim, not for the engine).
- Not history independent as a *file*: block numbers, free space and the log
  still reflect history. The logical tree and its digests do not.
- An adversary who knows the seed can choose keys that cause large windows.
