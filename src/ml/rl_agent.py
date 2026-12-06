"""
Ghost-Regret Reinforcement Learning Agent (LeCaR-style)
=======================================================
An online, non-stationary Reinforcement Learning agent for adaptive cache
eviction, inspired by LeCaR (Vietri et al., USENIX HotStorage 2018).

RL Formulation:
---------------
- Paradigm   : Online Non-Stationary Multi-Armed Bandit / Regret-Minimizing
               Policy Gradient (Multiplicative Weights Update).
- Actions    : Choose an eviction expert (e.g., 'recency' vs 'zip_freq',
               plus optional 'ml_reuse') to select the victim page.
- Feedback   : Delayed negative reward (regret) from per-expert bounded
               ghost histories. When a recently evicted page is requested
               again (a ghost hit), the expert that evicted it receives:
                   r = -discount_rate ** delta_t
               where delta_t = current_clock - evict_clock.
- Update     : Multiplicative Weights (Hedge / EXP3-style):
                   w_i <- w_i * exp(learning_rate * r)
               followed by renormalization with a minimum exploration floor
               (min_weight) so no expert dies permanently and the agent can
               rapidly snap back on sudden hotspot shifts.

This requires zero offline training, runs in O(1) per access, and adapts
within tens of requests to phase shifts (e.g. changing_hotspot, mixed).
"""

import math
import random
from collections import OrderedDict
from typing import Dict, List, Optional, Tuple


class GhostRegretRLAgent:
    """
    Online Ghost-Regret RL policy selector over cache eviction experts.

    Parameters
    ----------
    capacity : int
        Cache capacity (used to size ghost histories and discount factor).
    experts : list of str, optional
        Names of eviction experts. Default: ["recency", "zip_freq"].
    learning_rate : float
        Multiplicative weights step size (eta). Higher = faster adaptation.
    discount_base : float
        Target decay value at delta_t == capacity (d in d^(1/capacity)).
    min_weight : float
        Exploration floor per expert to prevent permanent weight collapse.
    ghost_multiplier : float
        Each expert's ghost list holds int(capacity * ghost_multiplier) entries.
    seed : int
        RNG seed for deterministic action sampling.
    log_interval : int
        Record weight trajectory every N accesses for visualization.
    """

    def __init__(
        self,
        capacity: int,
        experts: Optional[List[str]] = None,
        learning_rate: float = 0.45,
        discount_base: float = 0.005,
        min_weight: float = 0.05,
        ghost_multiplier: float = 1.0,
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
        self.log_interval = max(1, int(log_interval))
        self._rng = random.Random(seed)

        # Uniform initial policy weights
        n = len(self.experts)
        self._weights: Dict[str, float] = {e: 1.0 / n for e in self.experts}

        # Per-expert bounded FIFO ghost histories: page_id -> evict_clock
        self._ghosts: Dict[str, OrderedDict] = {
            e: OrderedDict() for e in self.experts
        }

        # Diagnostics & trajectory logging
        self._regret_counts: Dict[str, int] = {e: 0 for e in self.experts}
        self._action_counts: Dict[str, int] = {e: 0 for e in self.experts}
        self._total_regret: float = 0.0
        self._n_updates: int = 0
        self._weight_history: List[Tuple[int, Dict[str, float]]] = [
            (0, dict(self._weights))
        ]

    # ------------------------------------------------------------------
    # Properties
    # ------------------------------------------------------------------

    @property
    def weights(self) -> Dict[str, float]:
        return dict(self._weights)

    @property
    def weight_history(self) -> List[Tuple[int, Dict[str, float]]]:
        return list(self._weight_history)

    # ------------------------------------------------------------------
    # RL Core: Action Selection, Ghost Recording, Regret Update
    # ------------------------------------------------------------------

    def select_expert(self) -> str:
        """Sample an eviction expert according to the current policy weights."""
        r = self._rng.random()
        cum = 0.0
        chosen = self.experts[-1]
        for expert in self.experts:
            cum += self._weights[expert]
            if r <= cum:
                chosen = expert
                break
        self._action_counts[chosen] += 1
        return chosen

    def record_eviction(self, page_id: int, expert: str, clock: int) -> None:
        """Record an evicted page in the chosen expert's ghost history."""
        if expert not in self._ghosts:
            return
        # Ensure page_id is not duplicated in another expert's ghost list
        for other, g in self._ghosts.items():
            if other != expert and page_id in g:
                del g[page_id]

        ghost = self._ghosts[expert]
        if page_id in ghost:
            del ghost[page_id]
        ghost[page_id] = clock
        while len(ghost) > self.ghost_capacity:
            ghost.popitem(last=False)

    def observe_miss(self, page_id: int, clock: int) -> Optional[str]:
        """
        Check if a missed page was recently evicted (ghost hit = regret).
        If so, penalize the responsible expert and update policy weights.

        Returns the penalized expert name if a ghost hit occurred, else None.
        """
        penalized_expert: Optional[str] = None
        for expert, ghost in self._ghosts.items():
            if page_id in ghost:
                evict_clock = ghost.pop(page_id)
                delta_t = max(1, clock - evict_clock)
                # Time-decayed negative reward (stronger penalty for recent mistakes)
                reward = -(self.discount_rate ** delta_t)
                self._update_weights(expert, reward)
                self._regret_counts[expert] += 1
                self._total_regret += -reward
                self._n_updates += 1
                penalized_expert = expert
                break

        if clock > 0 and clock % self.log_interval == 0:
            self._weight_history.append((clock, dict(self._weights)))

        return penalized_expert

    def observe_hit(self, page_id: int, clock: int) -> None:
        """Optionally log weight trajectory on periodic hit clocks."""
        if clock > 0 and clock % self.log_interval == 0:
            self._weight_history.append((clock, dict(self._weights)))

    def _update_weights(self, blamed_expert: str, reward: float) -> None:
        """
        Multiplicative Weights update with exploration floor.
        reward is negative (regret penalty), so exp(eta * reward) < 1.
        """
        self._weights[blamed_expert] *= math.exp(self.learning_rate * reward)

        # Normalize
        total = sum(self._weights.values())
        if total <= 0.0:
            n = len(self.experts)
            self._weights = {e: 1.0 / n for e in self.experts}
            return

        for e in self.experts:
            self._weights[e] /= total

        # Enforce exploration floor so no expert ever collapses to 0
        # and the policy can snap back immediately on future phase shifts.
        floor = self.min_weight
        clamped = {e: max(floor, w) for e, w in self._weights.items()}
        clamped_total = sum(clamped.values())
        for e in self.experts:
            self._weights[e] = clamped[e] / clamped_total

    def get_stats(self) -> Dict:
        return {
            "rl_type": "ghost_regret_bandit",
            "experts": list(self.experts),
            "weights": dict(self._weights),
            "action_counts": dict(self._action_counts),
            "regret_counts": dict(self._regret_counts),
            "n_updates": self._n_updates,
            "total_regret": round(self._total_regret, 4),
            "learning_rate": self.learning_rate,
            "discount_base": self.discount_base,
            "ghost_sizes": {e: len(g) for e, g in self._ghosts.items()},
        }
