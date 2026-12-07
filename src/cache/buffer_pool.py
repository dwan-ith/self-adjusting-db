"""
Buffer Pool Manager
===================
Wraps any cache policy with a full, thread-safe buffer-pool interface:
  - Fixed N-slot frame table (frame_id 0..N-1) with free list & eviction cleanup
  - Pluggable PageIO (SimulatedDisk default for benchmarks; real FileDisk for MiniDB)
  - Dirty-page tracking with automatic write-back on eviction + flush_all()
  - Admission-bypass support (e.g. RL admission gate / TinyLFU rejection)
  - Real-time event ring buffer + subscriber bus (HIT, MISS, LOAD, EVICT,
    WRITEBACK, DIRTY, BYPASS) for the live Buffer Pool Visualizer
  - Reusable build_pool() factory (including ML hook wiring for zip_zip_tree_ml)
"""

import time
import random
import threading
from collections import deque
from typing import Any, Callable, Dict, List, Optional


# Simulated latency constants (microseconds)
MEM_LATENCY_US   = 0.1      # ~100 ns
DISK_LATENCY_US  = 500.0    # ~500 us (SSD-class)
DISK_STDDEV_US   = 50.0     # jitter


class PageIO:
    """Abstract page I/O interface for reading/writing fixed-size pages."""

    def read_page(self, page_id: int) -> Any:
        return None

    def write_page(self, page_id: int, data: Any) -> None:
        pass


class SimulatedDisk(PageIO):
    """Default no-op disk backend used by synthetic benchmarks."""

    def read_page(self, page_id: int) -> Any:
        return None

    def write_page(self, page_id: int, data: Any) -> None:
        pass


class PageFrame:
    """A single buffer pool frame holding one page."""

    __slots__ = (
        "frame_id", "page_id", "table_name", "page_type", "size_bytes",
        "data", "dirty", "pin_count", "loaded_at", "last_accessed",
        "last_access_seq",
    )

    def __init__(
        self,
        page_id: int,
        table_name: str = "default",
        page_type: str = "data",
        size_bytes: int = 8192,
        frame_id: int = -1,
        data: Any = None,
    ):
        self.frame_id: int = frame_id
        self.page_id: int = page_id
        self.table_name: str = table_name
        self.page_type: str = page_type
        self.size_bytes: int = size_bytes
        self.data: Any = data
        self.dirty: bool = False
        self.pin_count: int = 0
        now = time.monotonic()
        self.loaded_at: float = now
        self.last_accessed: float = now
        self.last_access_seq: int = 0

    def to_dict(self) -> Dict[str, Any]:
        return {
            "frame_id": self.frame_id,
            "occupied": True,
            "page_id": self.page_id,
            "table_name": self.table_name,
            "page_type": self.page_type,
            "is_dirty": self.dirty,
            "pin_count": self.pin_count,
            "last_access_seq": self.last_access_seq,
        }


class BufferPoolManager:
    """
    Thread-safe buffer pool manager sitting above any cache replacement policy.

    Parameters
    ----------
    cache : cache policy instance
        Any of ZipZipTreeCache, ZipZipTreeRLCache, LRUKCache, ARCCache, WTinyLFUCache.
    simulate_io : bool
        If True, accumulate simulated disk latency on cache misses.
    page_io : PageIO, optional
        Pluggable storage backend for real page bytes (defaults to SimulatedDisk).
    enable_events : bool
        If True, record structured buffer events (HIT/MISS/LOAD/EVICT/WRITEBACK/
        DIRTY/BYPASS) in a bounded ring buffer and notify subscribers.
        Default False so synthetic benchmarks have zero event-logging overhead.
    max_events : int
        Ring buffer capacity when enable_events=True.
    sleep_on_miss_ms : float
        Optional real sleep per miss (ms) to make disk latency observable.
    ml_hook : callable, optional
        Optional hook(page_id, after_fetch: bool) for ML feature extraction &
        hotness updates during live SQL execution.
    """

    def __init__(
        self,
        cache,
        simulate_io: bool = True,
        page_io: Optional[PageIO] = None,
        enable_events: bool = False,
        max_events: int = 5000,
        sleep_on_miss_ms: float = 0.0,
        ml_hook: Optional[Callable] = None,
    ):
        self.cache = cache
        self.simulate_io = simulate_io
        self.page_io: PageIO = page_io or SimulatedDisk()
        self.enable_events = enable_events
        self.sleep_on_miss_ms = float(sleep_on_miss_ms)
        self._ml_hook = ml_hook

        self._capacity: int = int(getattr(cache, "capacity", 128))
        self._slots: List[Optional[PageFrame]] = [None] * self._capacity
        self._free_slots: deque = deque(range(self._capacity))
        self._page_table: Dict[int, int] = {}      # page_id -> frame_id
        self._frames: Dict[int, PageFrame] = {}    # page_id -> PageFrame (compat)

        self._lock = threading.RLock()
        self._total_io_time_us: float = 0.0
        self._total_mem_time_us: float = 0.0
        self._disk_reads: int = 0
        self._disk_writes: int = 0
        self._evictions: int = 0
        self._bypasses: int = 0

        self._event_seq: int = 0
        self._events: deque = deque(maxlen=max_events)
        self._subscribers: List[Callable[[Dict[str, Any]], None]] = []
        self._current_query_id: Optional[str] = None
        self._access_seq: int = 0

    # ------------------------------------------------------------------
    # Event Subscription & Context
    # ------------------------------------------------------------------

    def subscribe(self, callback: Callable[[Dict[str, Any]], None]) -> None:
        with self._lock:
            if callback not in self._subscribers:
                self._subscribers.append(callback)

    def unsubscribe(self, callback: Callable[[Dict[str, Any]], None]) -> None:
        with self._lock:
            if callback in self._subscribers:
                self._subscribers.remove(callback)

    def set_query_context(self, query_id: Optional[str]) -> None:
        with self._lock:
            self._current_query_id = query_id

    def _emit(
        self,
        event_type: str,
        page_id: int,
        frame_id: int = -1,
        table_name: str = "default",
        victim_page_id: Optional[int] = None,
        is_dirty: bool = False,
    ) -> None:
        if not self.enable_events:
            return
        self._event_seq += 1
        ev = {
            "seq": self._event_seq,
            "query_id": self._current_query_id,
            "type": event_type,
            "page_id": page_id,
            "frame_id": frame_id,
            "table_name": table_name,
            "victim_page_id": victim_page_id,
            "is_dirty": is_dirty,
            "ts": time.time(),
        }
        self._events.append(ev)
        for sub in list(self._subscribers):
            try:
                sub(ev)
            except Exception:
                pass

    # ------------------------------------------------------------------
    # Core Buffer Pool Operations
    # ------------------------------------------------------------------

    def fetch_page(
        self,
        page_id: int,
        table_name: str = "default",
        page_type: str = "data",
    ) -> PageFrame:
        """
        Fetch a page into the buffer pool (or return existing frame).
        Evicted pages are removed from the frame table (flushing dirty pages
        first) so frame residency stays strictly synchronized with the policy.
        """
        with self._lock:
            t0 = time.monotonic()
            self._access_seq += 1
            seq = self._access_seq

            if self._ml_hook is not None:
                self._ml_hook(page_id, False)

            hit = self.cache.access(page_id)

            if self._ml_hook is not None:
                self._ml_hook(page_id, True)

            if hit:
                frame = self._frames.get(page_id)
                if frame is None:
                    # Defensive recovery if policy was pre-populated externally
                    fid = self._allocate_slot()
                    data = self.page_io.read_page(page_id)
                    frame = PageFrame(page_id, table_name, page_type, frame_id=fid, data=data)
                    if fid >= 0:
                        self._slots[fid] = frame
                        self._page_table[page_id] = fid
                    self._frames[page_id] = frame
                frame.last_accessed = time.monotonic()
                frame.last_access_seq = seq
                elapsed_us = (time.monotonic() - t0) * 1e6 + MEM_LATENCY_US
                self._total_mem_time_us += elapsed_us
                self._emit("HIT", page_id, frame.frame_id, frame.table_name, is_dirty=frame.dirty)
                return frame

            # Cache miss: read from storage backend
            if self.simulate_io:
                latency = max(0.0, random.gauss(DISK_LATENCY_US, DISK_STDDEV_US))
                self._total_io_time_us += latency
            if self.sleep_on_miss_ms > 0.0:
                time.sleep(self.sleep_on_miss_ms / 1000.0)
            self._disk_reads += 1

            data = self.page_io.read_page(page_id)
            self._emit("MISS", page_id, -1, table_name)

            # Process any evictions reported by the cache policy
            evicted_ids = getattr(self.cache, "last_evicted", [])
            reclaimed_fid: Optional[int] = None
            last_victim: Optional[int] = None

            for victim_id in evicted_ids:
                if victim_id == page_id:
                    # Policy rejected the newly arriving page itself (e.g. W-TinyLFU)
                    self._bypasses += 1
                    self._emit("BYPASS", page_id, -1, table_name)
                    continue
                vf = self._frames.pop(victim_id, None)
                vfid = self._page_table.pop(victim_id, None)
                if vf is not None:
                    self._evictions += 1
                    last_victim = victim_id
                    if vf.dirty:
                        self._write_back_frame(vf)
                    if vfid is not None and 0 <= vfid < self._capacity:
                        self._slots[vfid] = None
                        if reclaimed_fid is None:
                            reclaimed_fid = vfid
                        else:
                            self._free_slots.append(vfid)
                    self._emit(
                        "EVICT",
                        victim_id,
                        vfid if vfid is not None else -1,
                        vf.table_name,
                        victim_page_id=victim_id,
                        is_dirty=False,
                    )

            # Check if the policy actually admitted page_id (RL admission gate may bypass)
            if not self.cache.contains(page_id):
                if reclaimed_fid is not None:
                    self._free_slots.append(reclaimed_fid)
                if page_id not in evicted_ids:
                    self._bypasses += 1
                    self._emit("BYPASS", page_id, -1, table_name)
                elapsed_us = (time.monotonic() - t0) * 1e6 + DISK_LATENCY_US
                self._total_io_time_us += elapsed_us
                frame = PageFrame(page_id, table_name, page_type, frame_id=-1, data=data)
                frame.last_access_seq = seq
                return frame

            # Place admitted page into reclaimed slot or a free slot
            fid = reclaimed_fid if reclaimed_fid is not None else self._allocate_slot()
            frame = PageFrame(page_id, table_name, page_type, frame_id=fid, data=data)
            frame.last_access_seq = seq
            if fid >= 0:
                self._slots[fid] = frame
                self._page_table[page_id] = fid
            self._frames[page_id] = frame

            elapsed_us = (time.monotonic() - t0) * 1e6 + DISK_LATENCY_US
            self._total_io_time_us += elapsed_us
            self._emit(
                "LOAD",
                page_id,
                fid,
                table_name,
                victim_page_id=last_victim,
                is_dirty=False,
            )
            return frame

    def _allocate_slot(self) -> int:
        if self._free_slots:
            return self._free_slots.popleft()
        # Defensive fallback: scan for any unmapped slot or stale resident
        for i, slot in enumerate(self._slots):
            if slot is None:
                return i
        for pid in list(self._frames.keys()):
            if not self.cache.contains(pid):
                vf = self._frames.pop(pid)
                fid = self._page_table.pop(pid, -1)
                if vf.dirty:
                    self._write_back_frame(vf)
                if 0 <= fid < self._capacity:
                    self._slots[fid] = None
                    return fid
        return -1

    def _write_back_frame(self, frame: PageFrame) -> None:
        self.page_io.write_page(frame.page_id, frame.data)
        self._disk_writes += 1
        frame.dirty = False
        self._emit("WRITEBACK", frame.page_id, frame.frame_id, frame.table_name, is_dirty=False)

    def pin_page(self, page_id: int) -> None:
        with self._lock:
            frame = self._frames.get(page_id)
            if frame is not None:
                frame.pin_count += 1

    def unpin_page(self, page_id: int, is_dirty: bool = False) -> None:
        with self._lock:
            frame = self._frames.get(page_id)
            if frame is not None:
                frame.pin_count = max(0, frame.pin_count - 1)
                if is_dirty and not frame.dirty:
                    frame.dirty = True
                    self._emit("DIRTY", page_id, frame.frame_id, frame.table_name, is_dirty=True)
                elif is_dirty:
                    frame.dirty = True

    def mark_dirty(self, page_id: int, data: Any = None, frame: Optional[PageFrame] = None) -> None:
        """
        Mark a page dirty (or write through immediately if the page was bypassed
        and is not resident in the buffer pool).
        """
        with self._lock:
            resident = self._frames.get(page_id)
            if resident is not None:
                if data is not None:
                    resident.data = data
                resident.dirty = True
                self._emit("DIRTY", page_id, resident.frame_id, resident.table_name, is_dirty=True)
            else:
                # Non-resident (bypassed) page: write directly through to disk
                payload = data if data is not None else (frame.data if frame is not None else None)
                self.page_io.write_page(page_id, payload)
                self._disk_writes += 1
                tname = frame.table_name if frame is not None else "default"
                self._emit("WRITEBACK", page_id, -1, tname, is_dirty=False)

    def flush_page(self, page_id: int) -> None:
        """Flush a single dirty page to disk."""
        with self._lock:
            frame = self._frames.get(page_id)
            if frame is not None and frame.dirty:
                self._write_back_frame(frame)

    def flush_all(self) -> int:
        """Flush all dirty frames to disk. Returns count of flushed pages."""
        with self._lock:
            flushed = 0
            for frame in list(self._frames.values()):
                if frame.dirty:
                    self._write_back_frame(frame)
                    flushed += 1
            return flushed

    # ------------------------------------------------------------------
    # Inspection APIs (for Visualizer & REST Endpoints)
    # ------------------------------------------------------------------

    def get_frame_snapshot(self) -> List[Dict[str, Any]]:
        """Return ordered list of all N buffer pool frame slots (0..N-1)."""
        with self._lock:
            out = []
            for fid, frame in enumerate(self._slots):
                if frame is None:
                    out.append({
                        "frame_id": fid,
                        "occupied": False,
                        "page_id": None,
                        "table_name": None,
                        "page_type": None,
                        "is_dirty": False,
                        "pin_count": 0,
                        "last_access_seq": 0,
                    })
                else:
                    out.append(frame.to_dict())
            return out

    def get_events(self, after_seq: int = 0) -> List[Dict[str, Any]]:
        with self._lock:
            if after_seq <= 0:
                return list(self._events)
            return [e for e in self._events if e["seq"] > after_seq]

    def get_pool_stats(self) -> Dict[str, Any]:
        with self._lock:
            cstats = self.cache.get_stats()
            total = max(1, self.cache.hits + self.cache.misses)
            return {
                **cstats,
                "total_frames": self._capacity,
                "occupied_frames": len(self._page_table),
                "evictions": self._evictions,
                "bypasses": self._bypasses,
                "disk_reads": self._disk_reads,
                "disk_writes": self._disk_writes,
                "total_io_us": self._total_io_time_us,
                "total_mem_us": self._total_mem_time_us,
                "avg_access_latency_us": (
                    (self._total_io_time_us + self._total_mem_time_us) / total
                ),
                "miss_rate": 1.0 - cstats.get("hit_rate", 0.0),
                "event_seq": self._event_seq,
            }


def build_pool(
    policy_name: str,
    capacity: int = 16,
    page_io: Optional[PageIO] = None,
    enable_events: bool = True,
    simulate_io: bool = True,
    sleep_on_miss_ms: float = 0.0,
) -> BufferPoolManager:
    """
    Factory that constructs a BufferPoolManager for any registered policy,
    including automatic ML feature-extractor + online-predictor wiring for
    'zip_zip_tree_ml'.
    """
    from src.cache.zip_zip_tree import ZipZipTreeCache, ZipZipTreeRLCache
    from src.cache.lru_k import LRUKCache
    from src.cache.arc import ARCCache
    from src.cache.wtinylfu import WTinyLFUCache

    registry = {
        "zip_zip_tree":    (ZipZipTreeCache,   {"use_ml": False}),
        "zip_zip_tree_ml": (ZipZipTreeCache,   {"use_ml": True}),
        "zip_zip_tree_rl": (ZipZipTreeRLCache, {"learning_rate": 0.45, "discount_base": 0.005}),
        "lru_k":           (LRUKCache,         {"k": 2}),
        "arc":             (ARCCache,          {}),
        "wtinylfu":        (WTinyLFUCache,     {}),
    }
    if policy_name not in registry:
        raise ValueError(f"Unknown policy '{policy_name}'. Available: {list(registry.keys())}")

    cls, params = registry[policy_name]
    cache = cls(capacity=capacity, **params)

    ml_hook = None
    if policy_name == "zip_zip_tree_ml":
        from src.ml.feature_extractor import PageFeatureExtractor
        from src.ml.online_learner import OnlineReusePredictor

        extractor = PageFeatureExtractor(pool_size=capacity)
        predictor = OnlineReusePredictor(n_features=8, horizon=50)
        cache.set_predictor(lambda pid, feat: predictor.predict_hotness(feat))
        state = {"clock": 0, "hotness": None}

        def _hook(page_id: int, after_fetch: bool) -> None:
            if not after_fetch:
                extractor.record_access(page_id)
                feat = extractor.get_features(page_id)
                predictor.observe_access(page_id, feat, state["clock"])
                state["hotness"] = predictor.predict_hotness(feat) if feat is not None else 0.5
                state["clock"] += 1
            else:
                if state["hotness"] is not None:
                    cache.update_hotness(page_id, state["hotness"])

        ml_hook = _hook

    return BufferPoolManager(
        cache=cache,
        simulate_io=simulate_io,
        page_io=page_io,
        enable_events=enable_events,
        sleep_on_miss_ms=sleep_on_miss_ms,
        ml_hook=ml_hook,
    )
