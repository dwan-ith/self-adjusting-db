# How DB venues treat "design-principle / integration" novelty, and how successful papers frame it

Method note: "Verified" means I read the paper or document text myself (PDF text extracted with pdftotext, or the official page fetched). "Recall/unverified" means it comes from general knowledge and was NOT checked against the text in this session. Quotes are kept under 15 words.

## (a) Accepted papers whose contribution is one principle that forces several known techniques into a single design

### Takeaway
Successful papers in this genre do three things. They name a single root cause or goal, usually in one sentence ("the key insight of this paper is...", "X is organized around Y", "indexes are models"). They present each known component as something that goal makes necessary, citing its origin openly. And they back this with a factor analysis that turns components on one at a time, or an ablation. None of the verified papers hides that its components already existed. They credit them, and present the integration (or the shift in viewpoint) as the contribution.

### Cited Findings

**LeanStore (Leis, Haubenschild, Kemper, Neumann; ICDE 2018). Verified from text.**
- Thesis framed as a question answered "yes": "Is it possible to design an efficient buffer manager for modern hardware?" The abstract says they "revisit this fundamental dichotomy" between disk-based buffer managers and in-memory systems. — [LeanStore PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- The goal is stated as an overhead invariant, and the components follow from it: accessing a resident page "merely involves a simple, well-predicted if statement" instead of a hash lookup (which motivates pointer swizzling). Scalability comes from avoiding fine-grained latching (which motivates optimistic latches). — [LeanStore PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- Prior art for each component is engaged directly: anti-caching and Siberia are criticized for not keeping one replacement strategy over both relational and index data. — [LeanStore PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)
- Necessity evidence: a step-by-step factor analysis (Fig. 7). The authors replace swizzling with hash lookups, LRU with their eviction, and optimistic latches with traditional latches, then turn the features back on one at a time from a "baseline" that resembles a traditional buffer manager. Single-threaded, swizzling plus "lean evict" give about 2x. The paper's own framing is "To better understand which of LeanStore's design decisions are most important". — [LeanStore PDF](https://db.in.tum.de/~leis/papers/leanstore.pdf)

**Umbra (Neumann & Freitag; CIDR 2020). Verified from text.**
- Thesis sentence in the abstract: a "novel low-overhead buffer manager with variable-size pages" achieves performance comparable to an in-memory system. — [Umbra PDF](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)
- The contribution list is short and centred on that principle. First, the variable-size-page buffer manager (Sec. 2). Second, "further key adjustments that are necessary" to become disk-based (strings, statistics, execution model). The word "necessary" frames these as consequences of the goal, not independent features. — [Umbra PDF](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)
- Prior art for components is credited openly: pointer swizzling and versioned/optimistic latches are presented as "optimizations found in LeanStore that we adapt for variable-size pages". The novelty claimed is the adaptation forced by the new principle. — [Umbra PDF](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)
- Necessity evidence: the authors modify the storage layer (disable eviction; an alternative storage layer) to isolate the buffer manager's overhead. This is a limited ablation, not a per-component factor analysis. — [Umbra PDF](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)
- Venue note: this is CIDR, which favours vision and system-insight papers. The abstract explicitly offers "insights into the design of a memory optimized disk-based system". — [Umbra PDF](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)

**Bw-tree (Levandoski, Lomet, Sengupta; ICDE 2013). Verified from text.**
- Contribution 1 is a principle, not a component: the Bw-tree "is organized around a mapping table that virtualizes both the location and the size of pages," and this virtualization "is essential for" both the latch-free design and log-structured storage. — [Bw-tree PDF](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/08-oltpindexes1/bwtree-icde2013.pdf)
- An explicit derivation chain: the mapping table "severs the connection between physical location and inter-node links". The resulting relocation tolerance "directly enables both delta updating... and log structuring". The table is called "the key enabler of these features". This is the clearest example of the "components follow from one principle" rhetoric. — [Bw-tree PDF](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/08-oltpindexes1/bwtree-icde2013.pdf)
- Framing toward prior art: the abstract says they reuse the "common architectural layering of prior systems" but make "radically new design decisions about each layer". — [Bw-tree PDF](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/08-oltpindexes1/bwtree-icde2013.pdf)

**FASTER (Chandramouli et al.; SIGMOD 2018). Verified from text (abstract and contribution intro).**
- The abstract openly uses the word "combines": "Faster combines a highly cache-optimized concurrent hash index with a hybrid log". So an accepted SIGMOD paper can describe itself as a combination without being penalized, provided each part has new mechanics (HybridLog, its fuzzy region, an epoch framework with trigger actions) and the results are dramatic (up to 160M ops/s). — [FASTER PDF](https://www.microsoft.com/en-us/research/uploads/prod/2018/03/faster-sigmod18.pdf)
- The contributions are listed per component, each tied to a section. For example, "(Sec. 2) Towards a scalable threading model, we augment standard epoch-based synchronization" with a generic framework. The pattern is to credit the known base ("standard epoch-based") and claim the extension. — [FASTER PDF](https://www.microsoft.com/en-us/research/uploads/prod/2018/03/faster-sigmod18.pdf)

**vmcache (Leis, Alhomssi, Ziegler, Loeck, Dietrich; SIGMOD 2023). Verified from text.**
- The thesis is set up as escaping a dilemma. Hash-table translation and pointer swizzling "present an unsatisfactory and seemingly inescapable tradeoff". The paper proposes "hardware-supported virtual memory as a fundamental building block of buffer management". — [vmcache preprint](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)
- Contributions are explicitly numbered ("Contribution 1: vmcache", "Contribution 2: exmap"), and Contribution 2 is presented as forced by a downside of Contribution 1 (OS page-table manipulation becomes the bottleneck). — [vmcache preprint](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)
- Prior art is handled through a design-space table (Table 1: mmap, hash table, swizzling, vmcache against properties). — [vmcache preprint](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)
- Necessity evidence: there are dedicated "vmcache Ablation Study" (Sec. 5.4) and "exmap Ablation Study" (Sec. 5.7) sections showing "how the individual techniques contribute". — [vmcache preprint](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)
- Caveat: I verified this paper from a locally cached text extraction of the preprint, and the URL is the authors' usual hosting location. Confirm the URL before citing.

**Bf-Tree (Hao & Chandramouli; PVLDB 17(11), 2024). Verified from text.**
- One-sentence thesis: "The key insight of this paper is to separate cache pages from disk pages". — [Bf-Tree, PVLDB](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Root-cause framing: "the root cause of both problems comes from the core B-Tree design principle" of page-based organization. Many functions then follow from one abstraction, the mini-page: record-level caching, buffering updates, caching range gaps, and mirroring disk pages. — [Bf-Tree, PVLDB](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Prior art for each partial fix is grouped and critiqued as piecemeal: delta records (Bw-tree), separate record caches (Two-Tree, Anti-Caching, Siberia), and LSM-trees. The paper argues that "modern B-Trees require a holistic re-design". This shows the "existing fixes are point solutions, we fix the root cause" move. — [Bf-Tree, PVLDB](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- Phrase pattern: "We crystallize this insight into a new data structure". — [Bf-Tree, PVLDB](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)
- In my search of the text I found no section explicitly titled "ablation". There is a sensitivity experiment on promotion rate (Fig. 15). — [Bf-Tree, PVLDB](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)

**The Case for Learned Index Structures (Kraska et al.; SIGMOD 2018). Verified (abstract only).**
- The thesis is an identity: "indexes are models". The paper argues that existing index structures "can be replaced with other types of models". The contribution is a change of viewpoint, from which B-trees, hash maps and Bloom filters are re-derived as model instances. — [arXiv 1712.01208](https://arxiv.org/abs/1712.01208)

**Design Continuums (Idreos et al.; CIDR 2019). Partly verified (abstract via search snippets and the listing).**
- The contribution is unification: a design continuum that unifies major designs (B+ tree, Bε-tree, LSM-tree and LSH-table, per the extended arXiv version) under one model, with fast performance inference. This is the purest "design-space paper" form, where the novelty is the space and its parameters, not any one point in it. — [CIDR listing](https://vldb.org/cidrdb/2019/design-continuums-and-the-path-toward-self-designing-key-value-stores-that-know-and-learn.html); [arXiv 1907.05443](https://arxiv.org/abs/1907.05443); [Morning Paper summary](https://blog.acolyer.org/2019/01/21/design-continuums-and-the-path-toward-self-designing-key-value-stores-that-know-and-learn/)

### Inferences
- There is a recurring rhetorical template, seen across LeanStore, Umbra, Bw-tree, vmcache and Bf-Tree:
  1. State a dichotomy or tradeoff that the field treats as unavoidable ("fundamental dichotomy", "seemingly inescapable tradeoff").
  2. Name one principle or invariant that dissolves it (a resident-page access costs one if-check; a mapping table virtualizes location and size; cache pages are not disk pages; virtual memory is the translation layer).
  3. Present the known components as "necessary", "enabled by" or "adapted for" that principle, crediting their origin.
  4. Show necessity with a step-by-step factor analysis or ablation.
- The Bw-tree's "X is the key enabler of Y and Z" and Umbra's "adjustments that are necessary" are the strongest verified examples of components being framed as consequences.
- FASTER shows that the plain word "combines" is not fatal when each part carries non-trivial new mechanics and the headline numbers are large. The principle framing still helps, but it is not strictly required.
- The cumulative TUM lineage (LeanStore → Umbra → vmcache) shows that reusing your own (or others') components is accepted when the new paper's principle forces a real change to them. Umbra's "adapt for variable-size pages" is an example.

### Gaps
- Hekaton (SIGMOD 2013), Silo (SOSP 2013; note: a systems venue, not a DB venue), the LSM-tree paper (Acta Informatica 1996; note: not a DB venue), and PolyJuice (OSDI 2021; also a systems venue) were not verified against their text in this session. From recall (unverified): Hekaton frames itself around lock/latch-free, compiled, memory-optimized design as one goal, and Silo around avoiding centralized contention points. Do not quote these without checking.
- The FASTER evaluation was not checked for a per-component ablation.
- I found no published reviewer critique (reviews are not public) calling any of these papers "just a combination". Community critique of learned indexes exists (e.g., the B-tree baseline debates), but it was not retrieved here.

## (b) What reviewer guidelines and published reviewing advice say about combination novelty and "incremental" work

### Takeaway
I found no official DB-venue guideline that defines "combination of known techniques" as a novelty defect. Published SIGMOD-lineage reviewing guidance explicitly widens novelty to include new problems, implementations and evaluations. Senior-researcher commentary (Naughton's ICDE 2010 keynote, a UW community document) criticizes checklist-style rejection and novelty-as-criterion. PVLDB's written policy mentions "novel/incremental" only in the context of related concurrent submissions.

### Cited Findings
- The ACM JDS review instructions, which credit SIGMOD, say novelty covers not only radically new solutions but also "new problems, implementations, & evaluations". They also tell reviewers to avoid invoking a "quality bar". — [JDS review instructions](https://mail.jds.hosting.acm.org/old/jds-website/instructions-summary.html) (via search snippet; full page not fetched)
- A University of Washington community document (2018) suggests removing novelty as a reviewing criterion in favour of "contribution" and "potential impact". — [UW EducationAndPublications PDF](https://db.cs.washington.edu/events/other/2018/EducationAndPublications.pdf) (via search snippet)
- PVLDB Vol. 19 submission page: the only "incremental" language concerns self-declaration of related concurrent work, where the Review Board assesses "how novel/incremental" a submission is relative to it. The page lists no general novelty or significance criteria. — [PVLDB Vol. 19 submission](https://www.vldb.org/pvldb/volumes/19/submission)
- SIGMOD 2025 CFP: revisions will not be requested to fix a "lack of technical depth or novelty". Novelty is therefore a first-round reject criterion, not something a revision can repair. — [SIGMOD 2025 CFP](https://sigmodconf.hosting.acm.org/2025/calls_papers_sigmod_research.shtml) (via search snippet)
- SIGMOD 2018 PC chair report (Phil Bernstein): reviewers "showed a strong bias to reject borderline papers". Good reviews are "always insightful". Proposed author feedback should judge whether a review weighed the paper's "novelty, importance, and correctness". — [SIGMOD 2018 PC chair report](https://www.microsoft.com/en-us/research/uploads/prod/2019/04/SIGMOD2018-PCchairReport-final.pdf)
- Naughton, ICDE 2010 keynote: criticizes "Rejection Checklist Reviewing" (is it difficult, complete, any flaw?). Says good reviewing "acknowledges that the question can be the major contribution", and that "a novel approach can be more important" than the existence of the solution. Imagines systems-paper reviews like "Reject. No new algorithms!" — [Naughton slides](https://www.cs.utexas.edu/users/dsb/Inspiration/naughtonicde.pdf)
- The 1998 Asilomar report criticized "delta-X" research (incremental improvement on a well-understood idea X). — [Asilomar Report](https://dsf.berkeley.edu/papers/Asilomar_Final.htm) (via search snippet)
- Widom's "Tips for Writing Technical Papers": a "clear new important technical contribution" must be articulated "by the time the reader finishes page 3". The introduction should answer "Why is it hard?" and "Why hasn't it been solved before?", including how previous solutions are flawed and how the new work differs. It should end with bulleted contributions and section pointers. — [Widom tips](https://cs.stanford.edu/people/widom/paper-writing.html)

### Inferences
- Because guidelines do not codify "combination = incremental", the risk is set by individual reviewers. The defence is rhetorical and evidential: answer Widom's "why hasn't it been solved before" by showing that the components were never jointly forced by a single principle, and that partial combinations fail. Bf-Tree's critique of delta records and record caches is a model.
- SIGMOD's no-revision-for-novelty rule means the principle and its necessity argument must be clear in the first submission, by page 3.

### Gaps
- I could not retrieve current official SIGMOD or VLDB reviewer form wording (e.g., the exact fields "novelty", "significance", "technical depth"). The Buffalo ODIn review-writing wiki was blocked by an anti-bot page.
- I found no blog posts by Pavlo, Abadi or Hellerstein specifically on combination novelty (not searched in depth). Levin & Redell's SOSP guidance was not fetched.

## (c) Rhetorical and structural patterns that distinguish a principled-design paper from an engineering combination

### Takeaway
The verified papers show five recurring devices:
1. A one-sentence "key insight" or identity.
2. An explicit tradeoff or dichotomy that the insight dissolves.
3. Derivation language that links each component to the principle ("essential for", "key enabler", "necessary", "adapted for").
4. A design-space table comparing prior approaches on the properties the principle guarantees.
5. A factor analysis or ablation that adds or removes components one at a time from a conventional baseline.

### Cited Findings
- One-sentence thesis or identity: "indexes are models" ([Kraska et al.](https://arxiv.org/abs/1712.01208)); "separate cache pages from disk pages" ([Bf-Tree](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)); "organized around a mapping table" ([Bw-tree](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/08-oltpindexes1/bwtree-icde2013.pdf)).
- Dissolving a dichotomy: "revisit this fundamental dichotomy" ([LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)); "seemingly inescapable tradeoff" ([vmcache](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)).
- Derivation language: "directly enables both delta updating... and log structuring" ([Bw-tree](https://faculty.cc.gatech.edu/~jarulraj/courses/4420-s19/papers/08-oltpindexes1/bwtree-icde2013.pdf)); "key adjustments that are necessary" ([Umbra](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)).
- Root cause versus symptom fixes: "the root cause of both problems" plus a critique that earlier enhancements are complex point fixes ([Bf-Tree](https://www.vldb.org/pvldb/vol17/p3442-hao.pdf)).
- Design-space table: vmcache's Table 1 comparing mmap, hash-table and swizzling buffer managers ([vmcache](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)). Design-continuum papers make the space itself the contribution ([Design Continuums](https://vldb.org/cidrdb/2019/design-continuums-and-the-path-toward-self-designing-key-value-stores-that-know-and-learn.html)).
- Necessity evidence (factor analysis): LeanStore Fig. 7 enables swizzling, lean eviction and optimistic latches step by step from a traditional baseline ([LeanStore](https://db.in.tum.de/~leis/papers/leanstore.pdf)). vmcache has dedicated ablation sections, 5.4 and 5.7 ([vmcache](https://www.cs.cit.tum.de/fileadmin/w00cfj/dis/_my_direct_uploads/vmcache.pdf)).
- Honest crediting: Umbra presents swizzling and versioned latches as LeanStore techniques adapted to variable-size pages ([Umbra](https://www.cidrdb.org/cidr2020/papers/p29-neumann-cidr20.pdf)). FASTER says it "augment[s] standard epoch-based synchronization" ([FASTER](https://www.microsoft.com/en-us/research/uploads/prod/2018/03/faster-sigmod18.pdf)).

### Inferences
- The "engineering combination" smell comes from components that are listed in parallel without a derivation chain, and an evaluation that reports only end-to-end numbers. The principled-design signal is: each component answers "what breaks without it" (the factor-analysis baseline), and the principle predicts which components are needed.
- A recommended structure for a principle-driven paper, synthesized from the patterns above:
  1. The thesis in one sentence on page 1.
  2. A tradeoff figure or table of prior designs.
  3. A "principle → consequences" section where each component is introduced as forced, citing its origin.
  4. A cumulative factor-analysis figure starting from a conventional baseline.
  5. A leave-one-out ablation showing degradation.
  6. A related-work section organized by component, saying for each "known, here forced/adapted because...".
- "Design-space" or "continuum" framing (Idreos et al.) is the alternative when the contribution is the unifying model, not a single system. It fits venues like CIDR well.

### Gaps
- No direct evidence (public reviews, OpenReview-style records) of how reviewers actually scored these papers. Statements about reviewer reception are inferred from acceptance and venue only.
- I did not verify whether Kraska et al. or Bf-Tree contain leave-one-out ablations.
