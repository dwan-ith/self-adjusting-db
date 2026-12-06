"""
Tests for Ghost-Regret RL Agent & ZipZipTreeRLCache
"""
import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import pytest
from src.ml.rl_agent import GhostRegretRLAgent
from src.cache.zip_zip_tree import ZipZipTreeCache, ZipZipTreeRLCache
from src.workload.generator import WorkloadGenerator


class TestGhostRegretRLAgent:
    def test_initial_uniform_weights(self):
        agent = GhostRegretRLAgent(capacity=16)
        w = agent.weights
        assert set(w.keys()) == {"recency", "zip_freq"}
        assert abs(w["recency"] - 0.5) < 1e-9
        assert abs(w["zip_freq"] - 0.5) < 1e-9

    def test_ghost_hit_penalizes_blamed_expert(self):
        agent = GhostRegretRLAgent(capacity=16, learning_rate=0.5)
        agent.record_eviction(page_id=42, expert="zip_freq", clock=10)
        penalized = agent.observe_miss(page_id=42, clock=12)

        assert penalized == "zip_freq"
        assert agent.weights["zip_freq"] < 0.5
        assert agent.weights["recency"] > 0.5
        assert abs(sum(agent.weights.values()) - 1.0) < 1e-9

    def test_recency_of_regret_matters(self):
        """An eviction that causes a miss 2 steps later is penalized more than 15 steps later."""
        a1 = GhostRegretRLAgent(capacity=16, learning_rate=0.5)
        a1.record_eviction(page_id=1, expert="recency", clock=10)
        a1.observe_miss(page_id=1, clock=12)

        a2 = GhostRegretRLAgent(capacity=16, learning_rate=0.5)
        a2.record_eviction(page_id=1, expert="recency", clock=10)
        a2.observe_miss(page_id=1, clock=25)

        assert a1.weights["recency"] < a2.weights["recency"]

    def test_exploration_floor_prevents_collapse(self):
        agent = GhostRegretRLAgent(capacity=8, learning_rate=2.0, min_weight=0.05)
        for t in range(1, 50):
            agent.record_eviction(page_id=t, expert="zip_freq", clock=t * 2)
            agent.observe_miss(page_id=t, clock=t * 2 + 1)

        assert agent.weights["zip_freq"] >= 0.045
        assert abs(sum(agent.weights.values()) - 1.0) < 1e-9

    def test_ghost_capacity_bounded(self):
        agent = GhostRegretRLAgent(capacity=4, ghost_multiplier=1.0)
        for p in range(20):
            agent.record_eviction(page_id=p, expert="recency", clock=p)
        assert agent.get_stats()["ghost_sizes"]["recency"] == 4


class TestZipZipTreeRLCache:
    def test_capacity_and_eviction_tracking(self):
        cache = ZipZipTreeRLCache(capacity=4, seed=42)
        for p in range(4):
            assert cache.access(p) is False
            assert cache.last_evicted == []

        assert cache.access(100) is False
        assert cache._size == 4
        assert len(cache.last_evicted) == 1
        assert cache.contains(100)
        assert not cache.contains(cache.last_evicted[0])
        assert len(cache._recency_order) == cache._size

    def test_recency_order_sync_on_explicit_evict(self):
        cache = ZipZipTreeRLCache(capacity=4, seed=42)
        for p in range(4):
            cache.access(p)
        assert cache.evict_page(2) is True
        assert not cache.contains(2)
        assert 2 not in cache._recency_order
        assert len(cache._recency_order) == 3

    def test_adapts_on_changing_hotspot(self):
        """RL cache should significantly outperform plain Zip-Zip Tree on changing_hotspot."""
        gen = WorkloadGenerator(n_pages=500, n_requests=4000, seed=42)
        trace = gen.get_trace("changing_hotspot")

        plain = ZipZipTreeCache(capacity=64, use_ml=False)
        rl = ZipZipTreeRLCache(capacity=64, seed=42)

        for pid, _, _ in trace:
            plain.access(pid)
            rl.access(pid)

        assert rl.hit_rate > plain.hit_rate + 0.15
        assert rl.hit_rate > 0.40
        stats = rl.get_stats()
        assert stats["policy"] == "zip_zip_tree_rl"
        assert stats["rl_stats"]["n_updates"] > 0

    def test_ml_recency_decay_unfreezes_stale_pages(self):
        """Stale high-hotness pages should eventually be evicted when not accessed."""
        cache = ZipZipTreeCache(capacity=2, use_ml=True)
        cache.set_predictor(lambda pid, feat: 0.9)

        # Page 1 gets high hotness then goes cold
        cache.access(1)
        cache.update_hotness(1, 0.95)
        cache.access(2)
        cache.update_hotness(2, 0.8)

        # Repeatedly access page 2 so page 1 ages far behind
        for _ in range(500):
            cache.access(2)
            cache.update_hotness(2, 0.8)

        # Now page 3 arrives with moderate hotness — stale page 1 should be evicted
        cache.access(3)
        assert cache.contains(2)
        assert cache.contains(3)
        assert not cache.contains(1)
