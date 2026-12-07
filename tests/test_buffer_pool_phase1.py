"""
Phase 1 Engine Tests: Eviction Reporting, Frame Table Parity,
Dirty Write-Back, Event-Log Integrity, and build_pool() Factory.
"""
import sys
import os
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import pytest
from src.cache import build_pool, PageIO
from src.workload.generator import WorkloadGenerator


ALL_POLICIES = [
    "zip_zip_tree",
    "zip_zip_tree_ml",
    "zip_zip_tree_rl",
    "lru_k",
    "arc",
    "wtinylfu",
]


class _InMemoryDisk(PageIO):
    def __init__(self):
        self.store = {}
        self.reads = 0
        self.writes = 0

    def read_page(self, page_id: int):
        self.reads += 1
        return self.store.get(page_id, f"page-{page_id}")

    def write_page(self, page_id: int, data):
        self.writes += 1
        self.store[page_id] = data


@pytest.mark.parametrize("policy", ALL_POLICIES)
def test_frame_table_parity_and_event_integrity(policy):
    """
    For every policy:
      1. BufferPoolManager frame residency must strictly match cache.contains().
      2. Replaying emitted events from an empty pool must reconstruct the exact
         final frame snapshot (formal proof of honest visualizer state).
    """
    capacity = 8
    disk = _InMemoryDisk()
    pool = build_pool(policy, capacity=capacity, page_io=disk, enable_events=True)
    trace = WorkloadGenerator(n_pages=40, n_requests=250, seed=42).get_trace("zipfian")

    for i, (pid, tbl, atype) in enumerate(trace):
        frame = pool.fetch_page(pid, table_name=tbl)
        if atype == "write":
            pool.mark_dirty(pid, data=f"updated-{pid}-{i}", frame=frame)

    # 1. Verify frame residency matches cache policy
    snapshot = pool.get_frame_snapshot()
    assert len(snapshot) == capacity
    occupied_pids = {s["page_id"] for s in snapshot if s["occupied"]}
    assert len(occupied_pids) <= capacity
    for pid in occupied_pids:
        assert pool.cache.contains(pid), f"{policy}: frame holds evicted page {pid}"

    # 2. Replay event log from an empty frame array and compare to final snapshot
    events = pool.get_events()
    assert len(events) > 0
    replayed = [
        {"occupied": False, "page_id": None, "is_dirty": False}
        for _ in range(capacity)
    ]
    for ev in events:
        fid = ev["frame_id"]
        etype = ev["type"]
        if etype == "EVICT" and 0 <= fid < capacity:
            replayed[fid] = {"occupied": False, "page_id": None, "is_dirty": False}
        elif etype == "LOAD" and 0 <= fid < capacity:
            replayed[fid] = {"occupied": True, "page_id": ev["page_id"], "is_dirty": False}
        elif etype == "DIRTY" and 0 <= fid < capacity:
            replayed[fid]["is_dirty"] = True
        elif etype == "WRITEBACK" and 0 <= fid < capacity:
            replayed[fid]["is_dirty"] = False

    for fid in range(capacity):
        assert replayed[fid]["occupied"] == snapshot[fid]["occupied"], f"{policy} slot {fid} occupied mismatch"
        assert replayed[fid]["page_id"] == snapshot[fid]["page_id"], f"{policy} slot {fid} page_id mismatch"
        assert replayed[fid]["is_dirty"] == snapshot[fid]["is_dirty"], f"{policy} slot {fid} dirty mismatch"


def test_dirty_writeback_on_eviction_and_flush_all():
    disk = _InMemoryDisk()
    pool = build_pool("lru_k", capacity=3, page_io=disk, enable_events=True)

    for pid in [1, 2, 3]:
        f = pool.fetch_page(pid, table_name="students")
        pool.mark_dirty(pid, data=f"dirty-{pid}", frame=f)

    # Accessing page 4 evicts one dirty page -> must trigger write-back to disk
    pool.fetch_page(4, table_name="students")
    assert disk.writes == 1
    ev_types = [e["type"] for e in pool.get_events()]
    assert "WRITEBACK" in ev_types
    assert "EVICT" in ev_types

    # Flush remaining 2 dirty pages
    flushed = pool.flush_all()
    assert flushed == 2
    assert disk.writes == 3
    for slot in pool.get_frame_snapshot():
        assert slot["is_dirty"] is False
