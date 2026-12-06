"""
Full-Information Ghost-Regret Reinforcement Learning Agent
===========================================================
An online, non-stationary Reinforcement Learning agent for adaptive cache
eviction combining:
  1. Full-Information Hedge (Multiplicative Weights) over eviction experts:
     Unlike bandit-only LeCaR (which suffers from self-balancing bias when
     one expert is chosen more often), this agent evaluates BOTH experts on
     every eviction disagreement:
       - The chosen expert's actually-evicted page goes into its real ghost
         list (penalized on subsequent cache MISSES).
       - The non-chosen expert's would-be victim stays in cache and goes into
         its counterfactual watch list (penalized on subsequent cache HITS,
         since that expert would have caused a miss).
     Because both experts receive unbiased feedback on every step, the agent
     can exploit greedily (argmax) without wasting evictions on random
     exploration, while still snapping back in tens of requests on phase shifts.
  2. Lightweight Count-Min Sketch with periodic halving:
     Tracks approximate historical frequencies of non-resident pages to power
     an RL-gated admission filter (rejecting cold one-hit wonders and scan
     pollution when the RL agent is in frequency-dominated mode, and
     automatically opening the gate when recency dominates during phase shifts).
  3. Scan detector:
     Detects sustained sequential / one-hit-wonder runs so the admission gate
     preserves a working set during full-table scans.
"""

import math
from collections import OrderedDict
from typing import Dict, List, Optional, Tuple


class _FastFrequencySketch:
    """Compact 4-row Count-Min Sketch with periodic halving (TinyLFU-style)."""

    __slots__ = ("_width", "_mask", "_depth", "_tables", "_count", "_reset_at")

    def __init__(self, capacity: int):
        # Power-of-two width >= 8 * capacity for fast bitmask indexing
        w = 1
        target = max(64, capacity * 8)
        while w < target:
            w <<= 1
        self._width = w
        self._mask = w - 1
        self._depth = 4
        self._tables = [[0] * w for _ in range(4)]
        self._count = 0
        # Halve every 10 * capacity accesses so stale phase counts decay
        self._reset_at = max(256, capacity * 10)

    def add(self, page_id: int) -> int:
        """Increment frequency estimate and return the updated estimate."""
        mask = self._mask
        tables = self._tables
        # Four fast multiplicative integer hashes (no hashlib overhead)
        h0 = (page_id * 0x9E3779B1) & mask
        h1 = ((page_id * 0x85EBCA77) ^ (page_id >> 13)) & mask
        h2 = ((page_id * 0xC2B2AE3D) ^ (page_id >> 16)) & mask
        h3 = ((page_id * 0x27D4EB2F) ^ (page_id >> 11)) & mask

        t0 = tables[0]; v0 = t0[h0] + 1; t0[h0] = v0
        t1 = tables[1]; v1 = t1[h1] + 1; t1[h1] = v1
        t2 = tables[2]; v2 = t2[h2] + 1; t2[h2] = v2
        t3 = tables[3]; v3 = t3[h3] + 1; t3[h3] = v3

        self._count += 1
        if self._count >= self._reset_at:
            self._halve()

        # min(v0, v1, v2, v3)
        m = v0 if v0 < v1 else v1
        if v2 < m:
            m = v2
        if v3 < m:
            m = v3
        return m

    def estimate(self, page_id: int) -> int:
        mask = self._mask
        tables = self._tables
        v0 = tables[0][(page_id * 0x9E3779B1) & mask]
        v1 = tables[1][((page_id * 0x85EBCA77) ^ (page_id >> 13)) & mask]
        v2 = tables[2][((page_id * 0xC2B2AE3D) ^ (page_id >> 16)) & mask]
        v3 = tables[3][((page_id * 0x27D4EB2F) ^ (page_id >> 11)) & mask]
        m = v0 if v0 < v1 else v1
        if v2 < m:
            m = v2
        if v3 < m:
            m = v3
        return m

    def _halve(self) -> None:
        for row in self._tables:
            for i in range(self._width):
                row[i] >>= 1
        self._count = 0


class GhostRegretRLAgent:
    """
    Full-Information Ghost-Regret RL Agent (Hedge + Counterfactual Regret +
    RL-Gated Frequency Sketch Admission).

    Parameters
    ----------
    capacity : int
        Cache capacity in pages.
    experts : list of str, optional
        Eviction experts. Default: ["recency", "zip_freq"].
    learning_rate : float
        Multiplicative weights step size (eta).
    discount_base : float
        Decay target at delta_t == capacity (d in d^(1/capacity)).
    min_weight : float
        Exploration floor per expert so no expert permanently collapses.
    ghost_multiplier : float
        Size of each expert's ghost/counterfactual buffer relative to capacity.
    seed : int
        Kept for API compatibility (agent is deterministic under greedy Hedge).
    log_interval : int
        Record weight trajectory every N accesses for plotting.
    """

    __slots__ = (
        "capacity", "experts", "learning_rate", "discount_base",
        "discount_rate", "min_weight", "ghost_capacity", "log_interval",
        "gate_threshold",
        "_weights", "_ghosts", "_counterfactual", "_sketch",
        "_regret_counts", "_action_counts", "_total_regret", "_n_updates",
        "_bypasses", "_weight_history", "_last_log_clock",
        "_consec_misses", "_last_miss_pid", "_seq_run",
    )

    def __init__(
        self,
        capacity: int,
        experts: Optional[List[str]] = None,
        learning_rate: float = 0.45,
        discount_base: float = 0.005,
        min_weight: float = 0.05,
        ghost_multiplier: float = 2.0,
        gate_threshold: float = 0.35,
        seed: int = 42,
        log_interval: int = 100,
    ):
        if capacity < 1:
            raise ValueError("capacity must be >= 1")
        self.capacity = capacity
        self.experts: List[str] = list(experts or ["recency", "zip_freq"])
        if len(self.experts) < 2:
            raise ValueError("At least 2 experts are required for RL selection")
        if not (0.0 < min_weight < 1.0 / len(self.experts)):
            raise ValueError("min_weight must be in (0, 1 / num_experts)")

        self.learning_rate = float(learning_rate)
        self.discount_base = float(discount_base)
        self.discount_rate = float(discount_base) ** (1.0 / max(1, capacity))
        self.min_weight = float(min_weight)
        self.ghost_capacity = max(1, int(capacity * ghost_multiplier))
        self.gate_threshold = float(gate_threshold)
        self.log_interval = max(1, int(log_interval))

        n = len(self.experts)
        self._weights: Dict[str, float] = {e: 1.0 / n for e in self.experts}

        # Real ghost histories (evicted pages -> checked on cache MISS)
        self._ghosts: Dict[str, OrderedDict] = {
            e: OrderedDict() for e in self.experts
        }
        # Counterfactual watch lists (pages non-chosen expert would have evicted -> checked on cache HIT)
        self._counterfactual: Dict[str, OrderedDict] = {
            e: OrderedDict() for e in self.experts
        }

        # Frequency sketch for historical (non-resident) page frequencies
        self._sketch = _FastFrequencySketch(capacity)

        # Scan / sequential streak detector
        self._consec_misses: int = 0
        self._last_miss_pid: int = -2
        self._seq_run: int = 0

        # Diagnostics & trajectory logging
        self._regret_counts: Dict[str, int] = {e: 0 for e in self.experts}
        self._action_counts: Dict[str, int] = {e: 0 for e in self.experts}
        self._total_regret: float = 0.0
        self._n_updates: int = 0
        self._bypasses: int = 0
        self._weight_history: List[Tuple[int, Dict[str, float]]] = [
            (0, dict(self._weights))
        ]
        self._last_log_clock: int = 0

    # ------------------------------------------------------------------
    # Properties
    # ------------------------------------------------------------------

    @property
    def weights(self) -> Dict[str, float]:
        return dict(self._weights)

    @property
    def weight_history(self) -> List[Tuple[int, Dict[str, float]]]:
        return list(self._weight_history)

    @property
    def is_scan_active(self) -> bool:
        """True when a sustained sequential scan is detected."""
        return self._seq_run >= max(8, self.capacity // 4)

    # ------------------------------------------------------------------
    # Frequency Sketch Helpers
    # ------------------------------------------------------------------

    def record_frequency(self, page_id: int) -> int:
        return self._sketch.add(page_id)

    def estimate_frequency(self, page_id: int) -> int:
        return self._sketch.estimate(page_id)

    # ------------------------------------------------------------------
    # RL Core: Greedy Full-Info Selection, Ghost & Counterfactual Feedback
    # ------------------------------------------------------------------

    def select_expert(self) -> str:
        """
        Exploit the highest-weight expert (greedy argmax).
        Because counterfactual feedback evaluates non-chosen experts on every
        disagreement, no stochastic exploration evictions are wasted.
        """
        best_expert = self.experts[0]
        best_w = self._weights[best_expert]
        for e in self.experts[1:]:
            w = self._weights[e]
            if w > best_w:
                best_w = w
                best_expert = e
        self._action_counts[best_expert] += 1
        return best_expert

    def should_admit(
        self,
        new_page_id: int,
        victim_page_id: int,
        was_ghost_hit: bool,
    ) -> bool:
        """
        RL-gated admission filter:
        - Always admit ghost hits (proven recently-evicted hot pages).
        - During a detected sequential scan, bypass cold newcomers so a fixed
          subset stays resident (MRU-like scan resistance).
        - When RL is in frequency-dominated mode (w_zip_freq > w_recency),
          admit only if newcomer's sketch frequency >= victim's sketch frequency
          (TinyLFU-style cold-page rejection).
        - When RL is in recency-dominated mode (phase shift), always admit so
          new hotspot pages flood into the cache immediately.
        """
        if was_ghost_hit:
            return True

        new_freq = self._sketch.estimate(new_page_id)
        vict_freq = self._sketch.estimate(victim_page_id)

        if self.is_scan_active and new_freq <= vict_freq:
            self._bypasses += 1
            return False

        w_freq = self._weights.get("zip_freq", 0.5)
        if w_freq >= self.gate_threshold and new_freq < vict_freq:
            self._bypasses += 1
            return False

        return True

    def record_bypass(self, page_id: int, clock: int) -> None:
        """
        Record a bypassed (rejected) page in zip_freq's ghost list so that
        if a phase shift occurs and the rejected page is requested again soon,
        zip_freq immediately receives regret and the admission gate opens.
        """
        ghost = self._ghosts.get("zip_freq")
        if ghost is None:
            return
        if page_id in ghost:
            del ghost[page_id]
        ghost[page_id] = clock
        if len(ghost) > self.ghost_capacity:
            ghost.popitem(last=False)

    def record_eviction(
        self,
        page_id: int,
        expert: str,
        clock: int,
        other_candidates: Optional[Dict[str, int]] = None,
    ) -> None:
        """
        Record an evicted page in the chosen expert's real ghost list, and
        (for Full-Information Hedge) record each disagreeing non-chosen
        expert's would-be victim in its counterfactual watch list.
        """
        # If all experts agreed on the exact same victim, no relative regret info
        if other_candidates:
            all_same = all(cid == page_id for cid in other_candidates.values())
            if all_same:
                return

        if expert in self._ghosts:
            for other, g in self._ghosts.items():
                if other != expert and page_id in g:
                    del g[page_id]
            ghost = self._ghosts[expert]
            if page_id in ghost:
                del ghost[page_id]
            ghost[page_id] = clock
            if len(ghost) > self.ghost_capacity:
                ghost.popitem(last=False)

        # Counterfactual tracking for disagreeing non-chosen experts
        if other_candidates:
            for other_exp, cand_pid in other_candidates.items():
                if other_exp == expert or cand_pid == page_id:
                    continue
                cf = self._counterfactual.get(other_exp)
                if cf is not None:
                    if cand_pid in cf:
                        del cf[cand_pid]
                    cf[cand_pid] = clock
                    if len(cf) > self.ghost_capacity:
                        cf.popitem(last=False)

    def observe_miss(self, page_id: int, clock: int) -> Optional[str]:
        """
        Called on cache miss. Checks real ghost lists for eviction regret
        and updates scan detector. Returns penalized expert name or None.
        """
        self._consec_misses += 1
        if page_id == self._last_miss_pid + 1:
            self._seq_run += 1
        else:
            self._seq_run = 0
        self._last_miss_pid = page_id

        penalized_expert: Optional[str] = None
        for expert, ghost in self._ghosts.items():
            if page_id in ghost:
                evict_clock = ghost.pop(page_id)
                delta_t = max(1, clock - evict_clock)
                reward = -(self.discount_rate ** delta_t)
                self._update_weights(expert, reward)
                self._regret_counts[expert] += 1
                self._total_regret += -reward
                self._n_updates += 1
                penalized_expert = expert
                break

        if clock - self._last_log_clock >= self.log_interval:
            self._weight_history.append((clock, dict(self._weights)))
            self._last_log_clock = clock

        return penalized_expert

    def observe_hit(self, page_id: int, clock: int) -> None:
        """
        Called on cache hit. Checks counterfactual watch lists: if a non-chosen
        expert would have evicted this page, it receives counterfactual regret.
        """
        self._consec_misses = 0
        if page_id == self._last_miss_pid + 1:
            self._seq_run += 1
        else:
            self._seq_run = 0
        self._last_miss_pid = page_id

        for expert, cf in self._counterfactual.items():
            if page_id in cf:
                evict_clock = cf.pop(page_id)
                delta_t = max(1, clock - evict_clock)
                reward = -(self.discount_rate ** delta_t)
                self._update_weights(expert, reward)
                self._regret_counts[expert] += 1
                self._total_regret += -reward
                self._n_updates += 1

        if clock - self._last_log_clock >= self.log_interval:
            self._weight_history.append((clock, dict(self._weights)))
            self._last_log_clock = clock

    def _update_weights(self, blamed_expert: str, reward: float) -> None:
        """Multiplicative Weights update with exploration floor."""
        self._weights[blamed_expert] *= math.exp(self.learning_rate * reward)

        total = sum(self._weights.values())
        if total <= 0.0:
            n = len(self.experts)
            self._weights = {e: 1.0 / n for e in self.experts}
            return

        inv_total = 1.0 / total
        floor = self.min_weight
        clamped_total = 0.0
        for e in self.experts:
            w = self._weights[e] * inv_total
            if w < floor:
                w = floor
            self._weights[e] = w
            clamped_total += w

        inv_ct = 1.0 / clamped_total
        for e in self.experts:
            self._weights[e] *= inv_ct

    def get_stats(self) -> Dict:
        return {
            "rl_type": "full_info_ghost_regret_hedge",
            "experts": list(self.experts),
            "weights": dict(self._weights),
            "action_counts": dict(self._action_counts),
            "regret_counts": dict(self._regret_counts),
            "n_updates": self._n_updates,
            "bypasses": self._bypasses,
            "total_regret": round(self._total_regret, 4),
            "learning_rate": self.learning_rate,
            "discount_base": self.discount_base,
            "ghost_sizes": {e: len(g) for e, g in self._ghosts.items()},
        }
