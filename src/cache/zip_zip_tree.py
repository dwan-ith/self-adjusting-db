"""
Zip-Zip Tree Cache
==================
A self-adjusting cache built on the Zip-Zip Tree data structure
(Tarjan, Levy, Timmel 2021). The Zip-Zip Tree is a randomised BST that
uses geometric random ranks to maintain balance, with O(log n) expected
operations. Here we use *page_id* as the BST key so that look-ups are
O(log n), and we augment each node with an *access_count* and
*last_access_time* so that eviction can pick the least-useful page
in O(n) time (simple scan; can be made O(log n) with a secondary heap,
but simplicity is prioritised for research clarity).

Key property exploited: nodes with the same rank are "zipped" together
allowing the tree to self-adjust on every access — frequently accessed
pages naturally migrate upward, so the root region acts as an implicit
hot-page cache.

When an ML predictor is attached (via set_predictor), it overrides the
plain frequency-based eviction with a predicted-reuse-probability score.
"""

import random
import math
import time
from collections import OrderedDict
from typing import Optional, Callable, Dict, Any, List


class _Node:
    __slots__ = ("key", "value", "rank", "left", "right",
                 "access_count", "last_access", "hotness", "sort_key")

    def __init__(self, key: int, value: Any, rank: int):
        self.key = key
        self.value = value
        self.rank = rank
        self.left: Optional["_Node"] = None
        self.right: Optional["_Node"] = None
        self.access_count: int = 1
        self.last_access: float = 0.0
        self.hotness: float = 0.0           # ML-predicted reuse probability
        self.sort_key: int = key            # BST ordering key (page_id or packed utility)


def _geometric_rank() -> int:
    """Draw a geometric-distributed rank (Zip-Zip Tree requirement)."""
    r = 0
    while random.random() < 0.5:
        r += 1
    return r


class ZipZipTreeCache:
    """
    Self-adjusting buffer cache backed by a Zip-Zip Tree.

    Parameters
    ----------
    capacity : int
        Maximum number of pages held in memory.
    use_ml : bool
        If True, ML hotness score participates in eviction decisions.
    """

    def __init__(self, capacity: int, use_ml: bool = False):
        if capacity < 1:
            raise ValueError("capacity must be >= 1")
        self.capacity = capacity
        self.use_ml = use_ml
        self._root: Optional[_Node] = None
        self._size: int = 0
        self._node_map: Dict[int, _Node] = {}   # key → node for O(1) lookup
        self._hits = 0
        self._misses = 0
        self._logical_clock: int = 0
        self._predictor: Optional[Callable] = None   # ML predictor hook
        self._last_evicted: List[int] = []

    # ------------------------------------------------------------------
    # Public API
    # ------------------------------------------------------------------

    @property
    def last_evicted(self) -> List[int]:
        """Page IDs evicted during the most recent access() call."""
        return list(self._last_evicted)

    def set_predictor(self, predictor: Callable) -> None:
        """Attach an ML predictor callable(page_id, features) → float."""
        self._predictor = predictor

    @property
    def hits(self) -> int:
        return self._hits

    @property
    def misses(self) -> int:
        return self._misses

    @property
    def hit_rate(self) -> float:
        total = self._hits + self._misses
        return self._hits / total if total > 0 else 0.0

    def access(self, page_id: int, value: Any = None) -> bool:
        """
        Access a page. Returns True (hit) if already in cache, False (miss).
        On miss, the page is inserted; eviction is triggered if at capacity.
        """
        self._logical_clock += 1
        self._last_evicted = []
        if page_id in self._node_map:
            self._hits += 1
            node = self._node_map[page_id]
            node.access_count += 1
            node.last_access = self._logical_clock
            # Self-adjust: increase rank with geometric probability and promote upward
            if random.random() < 0.5:
                node.rank += 1
                # Detach and re-insert with updated rank to rebalance the tree
                self._root = self._delete_node(self._root, page_id)
                node.left = None
                node.right = None
                self._root = self._insert_node(self._root, node)
            return True
        else:
            self._misses += 1
            if self._size >= self.capacity:
                self._evict()
            new_node = _Node(page_id, value, _geometric_rank())
            new_node.last_access = self._logical_clock
            self._root = self._insert_node(self._root, new_node)
            self._node_map[page_id] = new_node
            self._size += 1
            return False

    def contains(self, page_id: int) -> bool:
        return page_id in self._node_map

    def evict_page(self, page_id: int) -> bool:
        """Explicitly evict a specific page."""
        if page_id not in self._node_map:
            return False
        self._root = self._delete_node(self._root, page_id)
        del self._node_map[page_id]
        self._size -= 1
        return True

    def get_stats(self) -> Dict[str, Any]:
        return {
            "policy": "zip_zip_tree" + ("_ml" if self.use_ml else ""),
            "capacity": self.capacity,
            "size": self._size,
            "hits": self._hits,
            "misses": self._misses,
            "hit_rate": self.hit_rate,
            "tree_height": self._height(self._root),
        }

    def reset_stats(self):
        self._hits = 0
        self._misses = 0

    # ------------------------------------------------------------------
    # Zip-Zip Tree core operations
    # ------------------------------------------------------------------

    def _insert_node(self, root: Optional[_Node], node: _Node) -> _Node:
        """BST insert with zip-up to restore heap-on-rank property."""
        if root is None:
            return node
        if node.key < root.key:
            root.left = self._insert_node(root.left, node)
            if root.left.rank > root.rank or (
                root.left.rank == root.rank and random.random() < 0.5
            ):
                root = self._rotate_right(root)
        else:
            root.right = self._insert_node(root.right, node)
            if root.right.rank > root.rank or (
                root.right.rank == root.rank and random.random() < 0.5
            ):
                root = self._rotate_left(root)
        return root

    def _delete_node(self, root: Optional[_Node], key: int) -> Optional[_Node]:
        """BST delete with zip-down."""
        if root is None:
            return None
        if key < root.key:
            root.left = self._delete_node(root.left, key)
        elif key > root.key:
            root.right = self._delete_node(root.right, key)
        else:
            root = self._zip_down(root)
        return root

    def _zip_down(self, node: _Node) -> Optional[_Node]:
        """Merge left and right subtrees after deleting node."""
        left = node.left
        right = node.right
        if left is None:
            return right
        if right is None:
            return left
        if left.rank >= right.rank:
            left.right = self._zip_down_merge(left.right, right)
            return left
        else:
            right.left = self._zip_down_merge(left, right.left)
            return right

    def _zip_down_merge(self, a: Optional[_Node], b: Optional[_Node]) -> Optional[_Node]:
        if a is None:
            return b
        if b is None:
            return a
        if a.rank >= b.rank:
            a.right = self._zip_down_merge(a.right, b)
            return a
        else:
            b.left = self._zip_down_merge(a, b.left)
            return b

    def _rotate_right(self, node: _Node) -> _Node:
        new_root = node.left
        node.left = new_root.right
        new_root.right = node
        return new_root

    def _rotate_left(self, node: _Node) -> _Node:
        new_root = node.right
        node.right = new_root.left
        new_root.left = node
        return new_root

    def _height(self, node: Optional[_Node]) -> int:
        if node is None:
            return 0
        return 1 + max(self._height(node.left), self._height(node.right))

    # ------------------------------------------------------------------
    # Eviction
    # ------------------------------------------------------------------

    def _evict(self) -> None:
        """
        Choose the page to evict.

        Without ML: evict the page with lowest (access_count / age_weight).
        With ML:    evict the page with lowest hotness score (predicted reuse).
        """
        if not self._node_map:
            return

        victim_key = None
        victim_score = float("inf")

        for key, node in self._node_map.items():
            if self.use_ml and self._predictor is not None:
                # Apply recency decay so stale hot pages from an earlier phase
                # do not stay pinned in cache forever after a hotspot shift.
                logical_age = max(1, self._logical_clock - int(node.last_access))
                decay = 1.0 / (1.0 + math.log1p(logical_age / max(1.0, self.capacity * 0.25)))
                score = node.hotness * decay  # lower = more evictable
            else:
                # Logical age based on simulation access clock
                logical_age = max(1, self._logical_clock - int(node.last_access))
                recency_weight = 1.0 / (1.0 + math.log1p(logical_age))
                # Tree rank gives an inherent hierarchical protection score
                rank_boost = 1.0 + (node.rank * 0.25)
                # Combined utility: higher utility should be kept
                utility = node.access_count * rank_boost * recency_weight
                score = -utility              # invert for min search

            if score < victim_score:
                victim_score = score
                victim_key = key

        if victim_key is not None:
            self._root = self._delete_node(self._root, victim_key)
            del self._node_map[victim_key]
            self._size -= 1
            self._last_evicted.append(victim_key)

    def update_hotness(self, page_id: int, hotness: float) -> None:
        """Called by ML predictor to update a node's hotness score."""
        if page_id in self._node_map:
            self._node_map[page_id].hotness = hotness

    def get_all_pages(self) -> Dict[int, Dict]:
        """Return metadata for all cached pages (for ML feature extraction)."""
        now = time.monotonic()
        result = {}
        for key, node in self._node_map.items():
            result[key] = {
                "access_count": node.access_count,
                "last_access": node.last_access,
                "age": now - node.last_access,
                "rank": node.rank,
                "hotness": node.hotness,
            }
        return result


class ZipZipTreeRLCache(ZipZipTreeCache):
    """
    Self-adjusting Zip-Zip Tree buffer cache with Full-Information
    Ghost-Regret RL (Hedge + Counterfactual Regret) and RL-Gated Admission.

    Key architectural role of the Zip-Zip Tree:
      The Zip-Zip Tree is keyed by packed page utility
          sort_key = (access_count << 52) | (last_access << 24) | page_id
      making the tree itself an O(log n) self-adjusting priority eviction
      index using iterative Tarjan-Levy-Timmel unzip/zip operations:
        - Finding the lowest-utility ('zip_freq') victim is an O(log n)
          left-spine walk (replacing the O(n) scan).
        - Every cache hit re-keys and promotes the node rightward away from
          the eviction frontier in O(log n).
        - Finding the 'recency' victim is O(1) via a synchronized OrderedDict.

    Full-Information RL & Admission:
      - On every eviction disagreement, BOTH experts' candidate victims are
        tracked (real ghost list for the chosen expert, counterfactual watch
        list for the non-chosen expert), eliminating bandit oscillation.
      - A Count-Min Sketch tracks historical frequencies of non-resident
        pages and drives an RL-gated admission filter (active when frequency
        dominates or a sequential scan is detected; automatically opened
        during hotspot phase shifts when recency dominates).
    """

    def __init__(
        self,
        capacity: int,
        use_ml: bool = False,
        learning_rate: float = 0.45,
        discount_base: float = 0.005,
        min_weight: float = 0.05,
        ghost_multiplier: float = 2.0,
        seed: int = 42,
        log_interval: int = 100,
    ):
        super().__init__(capacity=capacity, use_ml=use_ml)
        from src.ml.rl_agent import GhostRegretRLAgent

        experts = ["recency", "zip_freq"]
        if use_ml:
            experts.append("ml_reuse")

        self.rl_agent = GhostRegretRLAgent(
            capacity=capacity,
            experts=experts,
            learning_rate=learning_rate,
            discount_base=discount_base,
            min_weight=min_weight,
            ghost_multiplier=ghost_multiplier,
            seed=seed,
            log_interval=log_interval,
        )
        # O(1) recency tracking synchronized with the Zip-Zip Tree
        self._recency_order: OrderedDict = OrderedDict()

    @staticmethod
    def _pack_utility(access_count: int, last_access: int, page_id: int) -> int:
        return (access_count << 52) | ((last_access & 0xFFFFFFF) << 24) | (page_id & 0xFFFFFF)

    # ------------------------------------------------------------------
    # Iterative O(log n) Zip-Zip Tree operations (keyed by node.sort_key)
    # ------------------------------------------------------------------

    def _zz_insert(self, x: _Node) -> None:
        """Iterative Tarjan-Levy-Timmel Zip-Zip Tree insert (unzip)."""
        x_key = x.sort_key
        x_rank = x.rank
        x.left = None
        x.right = None

        cur = self._root
        prev = None
        while cur is not None and (
            cur.rank > x_rank or (cur.rank == x_rank and cur.sort_key < x_key)
        ):
            prev = cur
            if x_key < cur.sort_key:
                cur = cur.left
            else:
                cur = cur.right

        if prev is None:
            self._root = x
        elif x_key < prev.sort_key:
            prev.left = x
        else:
            prev.right = x

        if cur is None:
            return

        # Iterative unzip of subtree rooted at `cur` around `x`
        p = cur
        if p.sort_key < x_key:
            x.left = p
            left_tail = p
            right_tail = None
        else:
            x.right = p
            right_tail = p
            left_tail = None

        while p is not None:
            if p.sort_key < x_key:
                while p is not None and p.sort_key < x_key:
                    left_tail = p
                    p = p.right
                left_tail.right = None
                if p is not None:
                    if right_tail is None:
                        x.right = p
                    else:
                        right_tail.left = p
            else:
                while p is not None and p.sort_key > x_key:
                    right_tail = p
                    p = p.left
                right_tail.left = None
                if p is not None:
                    if left_tail is None:
                        x.left = p
                    else:
                        left_tail.right = p

    def _zz_delete(self, target_key: int) -> None:
        """Iterative Tarjan-Levy-Timmel Zip-Zip Tree delete (zip)."""
        cur = self._root
        prev = None
        while cur is not None and cur.sort_key != target_key:
            prev = cur
            if target_key < cur.sort_key:
                cur = cur.left
            else:
                cur = cur.right

        if cur is None:
            return

        p = cur.left
        q = cur.right
        if p is None:
            replacement = q
        elif q is None:
            replacement = p
        else:
            if p.rank >= q.rank:
                replacement = p
                tail = p
                p = p.right
                side = 1
            else:
                replacement = q
                tail = q
                q = q.left
                side = 0
            while p is not None and q is not None:
                if p.rank >= q.rank:
                    if side == 0:
                        tail.left = p
                    else:
                        tail.right = p
                    tail = p
                    p = p.right
                    side = 1
                else:
                    if side == 0:
                        tail.left = q
                    else:
                        tail.right = q
                    tail = q
                    q = q.left
                    side = 0
            rem = p if p is not None else q
            if side == 0:
                tail.left = rem
            else:
                tail.right = rem

        if prev is None:
            self._root = replacement
        elif prev.left is cur:
            prev.left = replacement
        else:
            prev.right = replacement

        cur.left = None
        cur.right = None

    def _zz_min_key(self) -> Optional[int]:
        """O(log n) leftmost-node lookup = lowest-utility ('zip_freq') victim."""
        cur = self._root
        if cur is None:
            return None
        while cur.left is not None:
            cur = cur.left
        return cur.key

    # ------------------------------------------------------------------
    # Public Cache API
    # ------------------------------------------------------------------

    def access(self, page_id: int, value: Any = None) -> bool:
        """
        Access a page in the RL-assisted Zip-Zip Tree cache.
        Returns True on hit, False on miss.
        """
        clock = self._logical_clock + 1
        self._logical_clock = clock
        self._last_evicted = []
        agent = self.rl_agent
        agent.record_frequency(page_id)

        node = self._node_map.get(page_id)
        if node is not None:
            self._hits += 1
            # Re-key node in the Zip-Zip Tree (self-adjust away from eviction frontier)
            self._zz_delete(node.sort_key)
            node.access_count += 1
            node.last_access = clock
            node.sort_key = self._pack_utility(node.access_count, clock, page_id)
            self._zz_insert(node)

            self._recency_order.move_to_end(page_id)
            agent.observe_hit(page_id, clock)
            return True

        # Cache miss: check real ghosts for regret & scan detector
        self._misses += 1
        penalized_expert = agent.observe_miss(page_id, clock)
        was_ghost_hit = penalized_expert is not None

        if self._size >= self.capacity:
            # Compute both experts' candidate victims in O(1) + O(log n)
            rec_cand = next(iter(self._recency_order))
            freq_cand = self._zz_min_key()
            candidates = {"recency": rec_cand, "zip_freq": freq_cand}
            if self.use_ml and self._predictor is not None:
                candidates["ml_reuse"] = self._choose_ml_victim()

            expert = agent.select_expert()
            victim_key = candidates.get(expert, freq_cand)

            # RL-gated admission filter: bypass cold newcomers / scan pollution
            if victim_key is not None and not agent.should_admit(
                page_id, victim_key, was_ghost_hit
            ):
                agent.record_bypass(page_id, clock)
                return False

            if victim_key is not None:
                victim_node = self._node_map.pop(victim_key)
                self._zz_delete(victim_node.sort_key)
                self._recency_order.pop(victim_key, None)
                self._size -= 1
                self._last_evicted.append(victim_key)
                agent.record_eviction(victim_key, expert, clock, candidates)

        # Admit new page into the utility-keyed Zip-Zip Tree
        new_node = _Node(page_id, value, _geometric_rank())
        new_node.last_access = clock
        if was_ghost_hit:
            new_node.access_count = 2
            new_node.rank += 1
        new_node.sort_key = self._pack_utility(new_node.access_count, clock, page_id)
        self._zz_insert(new_node)
        self._node_map[page_id] = new_node
        self._recency_order[page_id] = None
        self._size += 1
        return False

    def evict_page(self, page_id: int) -> bool:
        """Explicitly evict a specific page."""
        node = self._node_map.pop(page_id, None)
        if node is None:
            return False
        self._zz_delete(node.sort_key)
        self._recency_order.pop(page_id, None)
        self._size -= 1
        return True

    def _choose_ml_victim(self) -> Optional[int]:
        victim_key = None
        victim_score = float("inf")
        for key, node in self._node_map.items():
            logical_age = max(1, self._logical_clock - int(node.last_access))
            decay = 1.0 / (1.0 + math.log1p(logical_age / max(1.0, self.capacity * 0.25)))
            score = node.hotness * decay
            if score < victim_score:
                victim_score = score
                victim_key = key
        return victim_key

    def get_stats(self) -> Dict[str, Any]:
        stats = super().get_stats()
        stats["policy"] = "zip_zip_tree_rl"
        stats["rl_stats"] = self.rl_agent.get_stats()
        return stats
