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
                 "access_count", "last_access", "hotness")

    def __init__(self, key: int, value: Any, rank: int):
        self.key = key
        self.value = value
        self.rank = rank
        self.left: Optional["_Node"] = None
        self.right: Optional["_Node"] = None
        self.access_count: int = 1
        self.last_access: float = time.monotonic()
        self.hotness: float = 0.0           # ML-predicted reuse probability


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
    Self-adjusting Zip-Zip Tree buffer cache with online Ghost-Regret
    Reinforcement Learning (LeCaR-style) eviction policy selection.

    Maintains the Zip-Zip Tree as the primary self-adjusting index structure
    while an online RL agent dynamically balances eviction experts:
      - 'recency'  : O(1) LRU eviction (rapidly flushes stale pages on shift)
      - 'zip_freq' : Frequency + Zip-Zip geometric rank utility (wins on skew)
      - 'ml_reuse' : (optional 3rd arm when use_ml=True) Decayed ML hotness

    Per-expert ghost histories provide delayed regret feedback whenever a
    recently evicted page is requested again, shifting weights via
    Multiplicative Weights within tens of requests.
    """

    def __init__(
        self,
        capacity: int,
        use_ml: bool = False,
        learning_rate: float = 0.45,
        discount_base: float = 0.005,
        min_weight: float = 0.05,
        ghost_multiplier: float = 1.0,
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

    def access(self, page_id: int, value: Any = None) -> bool:
        """
        Access a page in the RL-assisted Zip-Zip Tree cache.
        Returns True on hit, False on miss.
        """
        self._logical_clock += 1
        self._last_evicted = []

        if page_id in self._node_map:
            self._hits += 1
            node = self._node_map[page_id]
            node.access_count += 1
            node.last_access = self._logical_clock
            self._recency_order.move_to_end(page_id)

            # Zip-Zip Tree self-adjustment on hit
            if random.random() < 0.5:
                node.rank += 1
                self._root = self._delete_node(self._root, page_id)
                node.left = None
                node.right = None
                self._root = self._insert_node(self._root, node)

            self.rl_agent.observe_hit(page_id, self._logical_clock)
            return True

        # Cache miss: check ghost histories for eviction regret & update RL weights
        self._misses += 1
        penalized_expert = self.rl_agent.observe_miss(page_id, self._logical_clock)

        if self._size >= self.capacity:
            self._evict_rl()

        new_node = _Node(page_id, value, _geometric_rank())
        new_node.last_access = self._logical_clock
        if penalized_expert is not None:
            # Ghost-hit promotion: page was recently evicted and requested again,
            # so admit it as warm (access_count=2) and bump its Zip-Zip rank.
            new_node.access_count = 2
            new_node.rank += 1
        self._root = self._insert_node(self._root, new_node)
        self._node_map[page_id] = new_node
        self._recency_order[page_id] = None
        self._size += 1
        return False

    def evict_page(self, page_id: int) -> bool:
        """Explicitly evict a specific page."""
        removed = super().evict_page(page_id)
        if removed:
            self._recency_order.pop(page_id, None)
        return removed

    def _evict_rl(self) -> None:
        """Select an eviction expert via the RL agent and evict its victim."""
        if not self._node_map:
            return

        expert = self.rl_agent.select_expert()
        victim_key = self._choose_victim(expert)

        if victim_key is not None:
            self._root = self._delete_node(self._root, victim_key)
            del self._node_map[victim_key]
            self._recency_order.pop(victim_key, None)
            self._size -= 1
            self._last_evicted.append(victim_key)
            self.rl_agent.record_eviction(victim_key, expert, self._logical_clock)

    def _choose_victim(self, expert: str) -> Optional[int]:
        if expert == "recency":
            # O(1) least-recently-used page
            return next(iter(self._recency_order))

        if expert == "ml_reuse" and self.use_ml and self._predictor is not None:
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

        # Default expert: 'zip_freq' — lowest access frequency,
        # tie-broken by oldest last_access so cold ties flush cleanly
        # without random initial tree ranks protecting one-hit wonders.
        victim_key = None
        victim_tuple = (float("inf"), float("inf"))
        for key, node in self._node_map.items():
            cand = (node.access_count, node.last_access)
            if cand < victim_tuple:
                victim_tuple = cand
                victim_key = key
        return victim_key

    def get_stats(self) -> Dict[str, Any]:
        stats = super().get_stats()
        stats["policy"] = "zip_zip_tree_rl"
        stats["rl_stats"] = self.rl_agent.get_stats()
        return stats
