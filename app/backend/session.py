"""
Backend Session & Workload Orchestrator
=======================================
Holds the live MiniDB + BufferPoolManager instance, enriches buffer pool
events with decoded (table_name, page_no), executes SQL & synthetic workloads,
and runs side-by-side policy comparisons.
"""

import os
import random
import threading
import time
from typing import Any, Callable, Dict, List, Optional

from src.cache import build_pool
from src.benchmark.runner import POLICIES, WORKLOADS, BenchmarkRunner
from src.db.rdbms import RDBMSManager
from src.workload.generator import WorkloadGenerator
from app.minidb import MiniDB, seed_demo_database, decode_page_id


POLICY_META = {
    "zip_zip_tree": {
        "label": "Zip-Zip Tree",
        "description": "Self-adjusting randomized BST buffer cache with geometric ranks.",
        "supports_ml": False,
        "supports_rl": False,
    },
    "zip_zip_tree_ml": {
        "label": "Zip-Zip Tree + ML",
        "description": "Zip-Zip Tree with Online Passive-Aggressive reuse predictor and recency decay.",
        "supports_ml": True,
        "supports_rl": False,
    },
    "zip_zip_tree_rl": {
        "label": "Zip-Zip Tree + RL (Ours)",
        "description": "Utility-keyed O(log n) Zip-Zip Tree with Full-Information Ghost-Regret Hedge RL and frequency-sketch admission.",
        "supports_ml": False,
        "supports_rl": True,
    },
    "lru_k": {
        "label": "LRU-K (k=2)",
        "description": "Backward K-distance eviction policy (O'Neil et al. 1993).",
        "supports_ml": False,
        "supports_rl": False,
    },
    "arc": {
        "label": "ARC",
        "description": "Adaptive Replacement Cache dynamically balancing recency (T1) and frequency (T2).",
        "supports_ml": False,
        "supports_rl": False,
    },
    "wtinylfu": {
        "label": "W-TinyLFU",
        "description": "Window cache + Count-Min Sketch frequency admission filter + Segmented LRU.",
        "supports_ml": False,
        "supports_rl": False,
    },
}

SQL_WORKLOADS = [
    {
        "id": "hot_students",
        "name": "Hot Students (Zipfian SQL)",
        "mode": "sql",
        "description": "120 point SELECT queries on students with Zipfian skew (popular student IDs queried repeatedly).",
    },
    {
        "id": "shifting_hotspot_sql",
        "name": "Shifting Hotspot (SQL)",
        "mode": "sql",
        "description": "160 point SELECT queries where the hot student ID range shifts across 4 phases.",
    },
    {
        "id": "scan_pollution_sql",
        "name": "Hot Queries + Report Scan (SQL)",
        "mode": "sql",
        "description": "Hot student lookups interleaved with full-table COUNT(*) scans to test scan resistance.",
    },
]


class AppSession:
    """Thread-safe application session binding MiniDB, BufferPoolManager, and RDBMS."""

    def __init__(
        self,
        minidb_dir: str = "data/minidb",
        results_db_path: str = "data/results/benchmark.db",
        default_policy: str = "zip_zip_tree_rl",
        default_frames: int = 16,
    ):
        self.minidb_dir = minidb_dir
        self.results_db_path = results_db_path
        self.policy_name = default_policy if default_policy in POLICIES else list(POLICIES.keys())[0]
        self.n_frames = default_frames
        self._lock = threading.RLock()
        self._ws_listeners: List[Callable[[Dict[str, Any]], None]] = []

        # Auto-seed demo database if empty or missing
        catalog_path = os.path.join(self.minidb_dir, "catalog.json")
        if not os.path.exists(catalog_path):
            seed_demo_database(self.minidb_dir)

        self.pool = self._create_pool(self.policy_name, self.n_frames)
        self.db = MiniDB(self.minidb_dir, self.pool)
        self.rdbms = RDBMSManager(self.results_db_path)

    def _create_pool(self, policy_name: str, n_frames: int):
        pool = build_pool(
            policy_name=policy_name,
            capacity=n_frames,
            enable_events=True,
            simulate_io=True,
        )
        pool.subscribe(self._on_pool_event)
        return pool

    def _enrich_event(self, ev: Dict[str, Any]) -> Dict[str, Any]:
        out = dict(ev)
        pid = out.get("page_id")
        if isinstance(pid, int) and pid >= 0:
            tid, pno = decode_page_id(pid)
            out["table_id"] = tid
            out["page_no"] = pno
            if not out.get("table_name") or out["table_name"] == "default":
                out["table_name"] = self.db.catalog.get_table_name_by_id(tid)
        vpid = out.get("victim_page_id")
        if isinstance(vpid, int) and vpid >= 0:
            vtid, vpno = decode_page_id(vpid)
            out["victim_page_no"] = vpno
            out["victim_table_name"] = self.db.catalog.get_table_name_by_id(vtid)
        return out

    def _on_pool_event(self, ev: Dict[str, Any]) -> None:
        enriched = self._enrich_event(ev)
        for listener in list(self._ws_listeners):
            try:
                listener(enriched)
            except Exception:
                pass

    def add_ws_listener(self, fn: Callable[[Dict[str, Any]], None]) -> None:
        if fn not in self._ws_listeners:
            self._ws_listeners.append(fn)

    def remove_ws_listener(self, fn: Callable[[Dict[str, Any]], None]) -> None:
        if fn in self._ws_listeners:
            self._ws_listeners.remove(fn)

    # ------------------------------------------------------------------
    # Policies & Session Control
    # ------------------------------------------------------------------

    def list_policies(self) -> List[Dict[str, Any]]:
        """Retrieve available policies dynamically from the backend POLICIES registry."""
        out = []
        for name, (_, params) in POLICIES.items():
            meta = POLICY_META.get(name, {
                "label": name,
                "description": name,
                "supports_ml": name.endswith("_ml"),
                "supports_rl": name.endswith("_rl"),
            })
            out.append({
                "name": name,
                "label": meta["label"],
                "description": meta["description"],
                "parameters": params,
                "supports_ml": meta["supports_ml"],
                "supports_rl": meta["supports_rl"],
            })
        return out

    def get_session_info(self) -> Dict[str, Any]:
        with self._lock:
            return {
                "policy": self.policy_name,
                "n_frames": self.n_frames,
                "page_size_bytes": self.db.catalog.page_size,
                "stats": self.pool.get_pool_stats(),
            }

    def reset_session(self, policy: Optional[str] = None, n_frames: Optional[int] = None) -> Dict[str, Any]:
        with self._lock:
            new_policy = policy or self.policy_name
            if new_policy not in POLICIES:
                raise ValueError(f"Unknown policy '{new_policy}'")
            new_frames = int(n_frames) if n_frames is not None else self.n_frames
            if not (4 <= new_frames <= 256):
                raise ValueError("n_frames must be between 4 and 256")

            self.policy_name = new_policy
            self.n_frames = new_frames
            new_pool = self._create_pool(new_policy, new_frames)
            self.db.rebind_pool(new_pool, flush_old=True)
            self.pool = new_pool
            return self.get_pool_state()

    def reseed_demo(self) -> Dict[str, Any]:
        with self._lock:
            info = seed_demo_database(self.minidb_dir)
            new_pool = self._create_pool(self.policy_name, self.n_frames)
            self.db = MiniDB(self.minidb_dir, new_pool)
            self.pool = new_pool
            return {
                "seeded": True,
                "tables": info["tables"],
                "pool": self.get_pool_state(),
            }

    # ------------------------------------------------------------------
    # SQL & Pool State
    # ------------------------------------------------------------------

    def execute_sql(self, sql: str) -> Dict[str, Any]:
        with self._lock:
            res = self.db.execute(sql)
            res["events"] = [self._enrich_event(e) for e in res.get("events", [])]
            res["pool"] = self.get_pool_state()
            return res

    def get_pool_state(self) -> Dict[str, Any]:
        with self._lock:
            raw_frames = self.pool.get_frame_snapshot()
            frames = []
            for f in raw_frames:
                item = dict(f)
                if item["occupied"] and item["page_id"] is not None:
                    tid, pno = decode_page_id(item["page_id"])
                    item["table_id"] = tid
                    item["page_no"] = pno
                    if not item.get("table_name") or item["table_name"] == "default":
                        item["table_name"] = self.db.catalog.get_table_name_by_id(tid)
                else:
                    item["table_id"] = None
                    item["page_no"] = None
                frames.append(item)

            stats = self.pool.get_pool_stats()
            rl_weights = None
            rl_weight_history = None
            if hasattr(self.pool.cache, "rl_agent"):
                rl_weights = self.pool.cache.rl_agent.weights
                rl_weight_history = [
                    {"clock": c, **w}
                    for c, w in self.pool.cache.rl_agent.weight_history[-100:]
                ]

            return {
                "policy": self.policy_name,
                "n_frames": self.n_frames,
                "frames": frames,
                "stats": stats,
                "rl_weights": rl_weights,
                "rl_weight_history": rl_weight_history,
            }

    def get_events(self, after_seq: int = 0) -> List[Dict[str, Any]]:
        with self._lock:
            return [self._enrich_event(e) for e in self.pool.get_events(after_seq=after_seq)]

    def flush_pool(self) -> Dict[str, Any]:
        with self._lock:
            flushed = self.pool.flush_all()
            return {
                "flushed_pages": flushed,
                "pool": self.get_pool_state(),
            }

    # ------------------------------------------------------------------
    # Workloads & Side-by-Side Comparison
    # ------------------------------------------------------------------

    def list_workloads(self) -> Dict[str, Any]:
        synth_descs = {
            "random": "Uniform random page accesses across the universe.",
            "sequential": "Sequential full-table scan (tests scan resistance).",
            "zipfian": "Skewed Zipfian distribution (realistic OLTP hot-tail).",
            "hot_page": "Small hot set (10% of pages receive 90% of accesses).",
            "changing_hotspot": "Hot set shifts to a new region across 5 phases (tests adaptability).",
            "mixed": "Interleaved Zipfian -> Sequential -> Hot-Page -> Changing-Hotspot.",
        }
        return {
            "sql_workloads": SQL_WORKLOADS,
            "synthetic_workloads": [
                {"id": w, "name": w.replace("_", " ").title(), "mode": "synthetic", "description": synth_descs.get(w, w)}
                for w in WORKLOADS
            ],
        }

    def _generate_sql_queries(self, workload_id: str, seed: int = 42) -> List[str]:
        rng = random.Random(seed)
        meta = self.db.catalog.get_table("students")
        max_id = max(1, meta["row_count"]) if meta else 800

        if workload_id == "hot_students":
            # Zipfian-like hot set: 85% from top 150 IDs, 15% random
            hot_ids = list(range(1, min(151, max_id + 1)))
            return [
                f"SELECT id, name, cgpa FROM students WHERE id = {rng.choice(hot_ids) if rng.random() < 0.85 else rng.randint(1, max_id)};"
                for _ in range(120)
            ]

        if workload_id == "shifting_hotspot_sql":
            # 4 phases of 40 queries each, shifting hot ID window
            queries = []
            span = max(20, max_id // 5)
            for phase in range(4):
                lo = 1 + phase * span
                hi = min(max_id, lo + span - 1)
                for _ in range(40):
                    sid = rng.randint(lo, hi) if rng.random() < 0.85 else rng.randint(1, max_id)
                    queries.append(f"SELECT id, name, branch FROM students WHERE id = {sid};")
            return queries

        if workload_id == "scan_pollution_sql":
            queries = []
            hot_ids = list(range(1, min(121, max_id + 1)))
            for i in range(90):
                if i in (25, 55):
                    queries.append("SELECT COUNT(*) FROM courses;")
                else:
                    sid = rng.choice(hot_ids) if rng.random() < 0.85 else rng.randint(1, max_id)
                    queries.append(f"SELECT id, name, cgpa FROM students WHERE id = {sid};")
            return queries

        raise ValueError(f"Unknown SQL workload '{workload_id}'")

    def run_sql_workload(self, workload_id: str, seed: int = 42) -> Dict[str, Any]:
        """Run a SQL workload live against the current MiniDB + BufferPoolManager."""
        with self._lock:
            queries = self._generate_sql_queries(workload_id, seed=seed)
            before_seq = self.pool.get_pool_stats()["event_seq"]
            before = self.pool.get_pool_stats()
            t0 = time.perf_counter()

            for q in queries:
                self.db.execute(q)

            elapsed_ms = (time.perf_counter() - t0) * 1000.0
            after = self.pool.get_pool_stats()
            events = self.get_events(after_seq=before_seq)

            hits = after["hits"] - before["hits"]
            misses = after["misses"] - before["misses"]
            total = max(1, hits + misses)

            return {
                "mode": "sql",
                "workload": workload_id,
                "policy": self.policy_name,
                "n_queries": len(queries),
                "pages_touched": hits + misses,
                "hits": hits,
                "misses": misses,
                "hit_rate": hits / total,
                "evictions": after["evictions"] - before["evictions"],
                "bypasses": after["bypasses"] - before["bypasses"],
                "elapsed_ms": round(elapsed_ms, 2),
                "events": events[-300:],
                "pool": self.get_pool_state(),
            }

    def run_synthetic_workload(
        self,
        workload: str,
        policy: Optional[str] = None,
        cache_size: int = 128,
        n_pages: int = 2000,
        n_requests: int = 5000,
        seed: int = 42,
    ) -> Dict[str, Any]:
        """Run a synthetic workload through BenchmarkRunner (persists to 3NF SQLite)."""
        pol = policy or self.policy_name
        runner = BenchmarkRunner(
            db_path=self.results_db_path,
            nosql_dir="data/traces/nosql",
            simulate_io=True,
            verbose=False,
        )
        res = runner.run(
            workload=workload,
            policy=pol,
            cache_size=cache_size,
            n_pages=n_pages,
            n_requests=n_requests,
            seed=seed,
        )
        # Format weight history for JSON if present
        if "rl_weight_history" in res:
            res["rl_weight_history"] = [
                {"clock": c, **w} for c, w in res["rl_weight_history"]
            ]
        return res

    def compare_policies(
        self,
        workload: str,
        policies: List[str],
        cache_size: int = 128,
        n_pages: int = 2000,
        n_requests: int = 5000,
        seed: int = 42,
        mode: str = "synthetic",
    ) -> Dict[str, Any]:
        """Run the exact same trace/queries across multiple policies and return comparison metrics."""
        valid_pols = [p for p in policies if p in POLICIES]
        if not valid_pols:
            raise ValueError("At least one valid policy must be selected")

        rows = []
        rl_weight_history = None

        if mode == "sql":
            queries = self._generate_sql_queries(workload, seed=seed)
            for pol in valid_pols:
                tmp_pool = build_pool(pol, capacity=cache_size, enable_events=False, simulate_io=True)
                tmp_db = MiniDB(self.minidb_dir, tmp_pool)
                t0 = time.perf_counter()
                for q in queries:
                    tmp_db.execute(q)
                dt = max(1e-9, time.perf_counter() - t0)
                st = tmp_pool.get_pool_stats()
                total = max(1, st["hits"] + st["misses"])
                rows.append({
                    "policy": pol,
                    "label": POLICY_META.get(pol, {}).get("label", pol),
                    "hit_rate": st["hit_rate"],
                    "miss_rate": 1.0 - st["hit_rate"],
                    "hits": st["hits"],
                    "misses": st["misses"],
                    "evictions": st["evictions"],
                    "bypasses": st["bypasses"],
                    "avg_latency_us": (dt * 1e6) / total,
                    "throughput_rps": total / dt,
                    "effective_throughput_ssd_rps": total / (dt + st["misses"] * 100e-6),
                    "adaptability_score": st["hit_rate"],
                })
                if hasattr(tmp_pool.cache, "rl_agent"):
                    rl_weight_history = [
                        {"clock": c, **w} for c, w in tmp_pool.cache.rl_agent.weight_history
                    ]
        else:
            trace = WorkloadGenerator(n_pages=n_pages, n_requests=n_requests, seed=seed).get_trace(workload)
            for pol in valid_pols:
                tmp_pool = build_pool(pol, capacity=cache_size, enable_events=False, simulate_io=True)
                t0 = time.perf_counter()
                hit_seq = []
                prev_hits = 0
                for pid, tbl, _ in trace:
                    tmp_pool.fetch_page(pid, table_name=tbl)
                    h = tmp_pool.cache.hits
                    hit_seq.append(1 if h > prev_hits else 0)
                    prev_hits = h
                dt = max(1e-9, time.perf_counter() - t0)
                st = tmp_pool.get_pool_stats()
                total = max(1, st["hits"] + st["misses"])
                half = len(hit_seq) // 2
                adapt = sum(hit_seq[half:]) / max(1, len(hit_seq) - half)
                rows.append({
                    "policy": pol,
                    "label": POLICY_META.get(pol, {}).get("label", pol),
                    "hit_rate": st["hit_rate"],
                    "miss_rate": 1.0 - st["hit_rate"],
                    "hits": st["hits"],
                    "misses": st["misses"],
                    "evictions": st["evictions"],
                    "bypasses": st["bypasses"],
                    "avg_latency_us": (dt * 1e6) / total,
                    "throughput_rps": total / dt,
                    "effective_throughput_ssd_rps": total / (dt + st["misses"] * 100e-6),
                    "adaptability_score": adapt,
                })
                if hasattr(tmp_pool.cache, "rl_agent"):
                    rl_weight_history = [
                        {"clock": c, **w} for c, w in tmp_pool.cache.rl_agent.weight_history
                    ]

        return {
            "mode": mode,
            "workload": workload,
            "cache_size": cache_size,
            "n_pages": n_pages,
            "n_requests": n_requests,
            "seed": seed,
            "results": rows,
            "rl_weight_history": rl_weight_history,
        }

    def get_benchmark_history(
        self,
        workload: Optional[str] = None,
        policy: Optional[str] = None,
    ) -> List[Dict[str, Any]]:
        rows = self.rdbms.get_all_metrics()
        if workload:
            rows = [r for r in rows if r.get("workload") == workload]
        if policy:
            rows = [r for r in rows if r.get("policy") == policy]
        return rows
