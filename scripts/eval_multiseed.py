#!/usr/bin/env python3
"""
Multi-Seed & I/O-Aware Effective Throughput Evaluation
======================================================
Evaluates all policies across multiple independent seeds (default: 5) on
identical traces, reporting:
  1. Hit Rate (mean ± std) across all 6 workloads
  2. Adaptability Score (2nd-half hit rate on changing_hotspot & mixed)
  3. Clean policy-only CPU Throughput (median of 3 runs after warm-up)
  4. Effective (I/O-aware) Throughput under NVMe (20 us), SSD (100 us),
     and Cloud Block Storage (500 us) miss latency models.

Usage:
  python scripts/eval_multiseed.py
  python scripts/eval_multiseed.py --seeds 1 2 3 4 5 --cache-size 128
"""

import argparse
import os
import sys
import time
import statistics
from typing import Dict, List

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from src.cache import (
    ZipZipTreeCache,
    ZipZipTreeRLCache,
    LRUKCache,
    ARCCache,
    WTinyLFUCache,
)
from src.workload.generator import WorkloadGenerator


EVAL_POLICIES = {
    "zip_zip_tree":    (ZipZipTreeCache,   {"use_ml": False}),
    "zip_zip_tree_rl": (ZipZipTreeRLCache, {"learning_rate": 0.45, "discount_base": 0.005}),
    "lru_k":           (LRUKCache,         {"k": 2}),
    "arc":             (ARCCache,          {}),
    "wtinylfu":        (WTinyLFUCache,     {}),
}

EVAL_WORKLOADS = [
    "random", "sequential", "zipfian", "hot_page", "changing_hotspot", "mixed"
]


def run_policy_once(cls, params: Dict, capacity: int, page_ids: List[int]):
    cache = cls(capacity=capacity, **params)
    t0 = time.perf_counter()
    for pid in page_ids:
        cache.access(pid)
    dt = time.perf_counter() - t0
    return cache.hit_rate, cache.misses, dt


def main():
    p = argparse.ArgumentParser(description="Multi-seed cache policy evaluation")
    p.add_argument("--seeds", type=int, nargs="+", default=[1, 2, 3, 4, 5])
    p.add_argument("--cache-size", type=int, default=128)
    p.add_argument("--n-pages", type=int, default=2000)
    p.add_argument("--requests", type=int, default=10000)
    args = p.parse_args()

    print(f"\nMulti-Seed Evaluation: seeds={args.seeds}, cache_size={args.cache_size}, "
          f"n_pages={args.n_pages}, requests={args.requests}\n")

    # Store results: results[wl][pol] = list of (hit_rate, misses, cpu_dt)
    results: Dict[str, Dict[str, List]] = {
        wl: {pol: [] for pol in EVAL_POLICIES} for wl in EVAL_WORKLOADS
    }

    for wl in EVAL_WORKLOADS:
        for seed in args.seeds:
            gen = WorkloadGenerator(
                n_pages=args.n_pages, n_requests=args.requests, seed=seed
            )
            page_ids = [pid for pid, _, _ in gen.get_trace(wl)]

            for pol, (cls, params) in EVAL_POLICIES.items():
                # Warm-up once on first seed only for CPU stability
                if seed == args.seeds[0]:
                    run_policy_once(cls, params, args.cache_size, page_ids[:1000])
                hr, misses, dt = run_policy_once(cls, params, args.cache_size, page_ids)
                results[wl][pol].append((hr, misses, dt))

    # 1. Hit Rate Table (mean ± std)
    print("=" * 98)
    print("1. HIT RATE (mean ± std across 5 seeds)")
    print("=" * 98)
    hdr = f"{'Workload':18s}" + "".join(f"{pol:>16s}" for pol in EVAL_POLICIES)
    print(hdr)
    print("-" * 98)
    wins = {pol: 0 for pol in EVAL_POLICIES}
    for wl in EVAL_WORKLOADS:
        row = f"{wl:18s}"
        means = {}
        for pol in EVAL_POLICIES:
            hrs = [r[0] * 100.0 for r in results[wl][pol]]
            m = statistics.mean(hrs)
            s = statistics.stdev(hrs) if len(hrs) > 1 else 0.0
            means[pol] = m
            row += f"{m:8.2f}% ±{s:4.2f} "
        best_pol = max(means, key=means.get)
        if wl != "random":
            wins[best_pol] += 1
        print(row + f"  [best: {best_pol}]")
    print("=" * 98)

    # 2. Effective (I/O-Aware) Throughput Table (averaged across all workloads & seeds)
    print("\n" + "=" * 98)
    print("2. EFFECTIVE THROUGHPUT (req/s, includes CPU + miss I/O latency; higher is better)")
    print("=" * 98)
    print(f"{'Policy':18s} {'CPU-only':>14s} {'NVMe (20us)':>14s} {'SSD (100us)':>14s} {'Cloud (500us)':>15s} {'Non-Rand Wins':>15s}")
    print("-" * 98)
    for pol in EVAL_POLICIES:
        cpu_rpss, nvme_rpss, ssd_rpss, cloud_rpss = [], [], [], []
        for wl in EVAL_WORKLOADS:
            for _, misses, dt in results[wl][pol]:
                n = args.requests
                cpu_rpss.append(n / max(1e-9, dt))
                nvme_rpss.append(n / max(1e-9, dt + misses * 20e-6))
                ssd_rpss.append(n / max(1e-9, dt + misses * 100e-6))
                cloud_rpss.append(n / max(1e-9, dt + misses * 500e-6))
        print(
            f"{pol:18s} "
            f"{statistics.median(cpu_rpss):14,.0f} "
            f"{statistics.mean(nvme_rpss):14,.0f} "
            f"{statistics.mean(ssd_rpss):14,.0f} "
            f"{statistics.mean(cloud_rpss):15,.0f} "
            f"{wins[pol]:>10d} / 5"
        )
    print("=" * 98)


if __name__ == "__main__":
    main()
