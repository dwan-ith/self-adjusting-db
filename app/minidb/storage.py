"""
MiniDB Page-Based Storage Layer
===============================
Stores tables as fixed-size binary pages on disk (default 1024 bytes per page)
so every SQL read/write genuinely flows through our BufferPoolManager.

Page ID encoding:
  global_page_id = (table_id << 16) | page_no
This keeps page IDs as single integers compatible with all existing cache
policies while allowing the Buffer Pool Visualizer to decode table & page_no.
"""

import json
import os
import struct
from typing import Any, Dict, List, Optional, Tuple

from src.cache.buffer_pool import PageIO


DEFAULT_PAGE_SIZE = 1024  # 1 KB pages so ~1,000-row demo tables span ~50+ pages
HEADER_FMT = "<I"         # 4-byte unsigned int payload length
HEADER_SIZE = struct.calcsize(HEADER_FMT)


def encode_page_id(table_id: int, page_no: int) -> int:
    return (int(table_id) << 16) | (int(page_no) & 0xFFFF)


def decode_page_id(global_page_id: int) -> Tuple[int, int]:
    return (int(global_page_id) >> 16, int(global_page_id) & 0xFFFF)


class Catalog:
    """
    System catalog storing table schemas, page counts, row counts, and a
    lightweight primary-key -> page_no directory for O(1) point lookups.
    Persisted as catalog.json in the MiniDB data directory.
    """

    def __init__(self, data_dir: str, page_size: int = DEFAULT_PAGE_SIZE):
        self.data_dir = data_dir
        self.page_size = page_size
        os.makedirs(self.data_dir, exist_ok=True)
        self._path = os.path.join(self.data_dir, "catalog.json")
        self._next_table_id: int = 1
        self._tables: Dict[str, Dict[str, Any]] = {}
        self._id_to_name: Dict[int, str] = {}
        self._load()

    def _load(self) -> None:
        if not os.path.exists(self._path):
            return
        with open(self._path, "r", encoding="utf-8") as f:
            raw = json.load(f)
        self._next_table_id = raw.get("next_table_id", 1)
        self.page_size = raw.get("page_size", self.page_size)
        self._tables = raw.get("tables", {})
        self._id_to_name = {
            int(meta["table_id"]): name for name, meta in self._tables.items()
        }

    def save(self) -> None:
        payload = {
            "next_table_id": self._next_table_id,
            "page_size": self.page_size,
            "tables": self._tables,
        }
        tmp = self._path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(payload, f)
        os.replace(tmp, self._path)

    def create_table(self, name: str, columns: List[Dict[str, Any]]) -> Dict[str, Any]:
        key = name.lower()
        if key in self._tables:
            raise ValueError(f"Table '{name}' already exists")
        tid = self._next_table_id
        self._next_table_id += 1
        pk_col = next((c["name"] for c in columns if c.get("primary_key")), None)
        meta = {
            "table_id": tid,
            "name": key,
            "columns": columns,
            "primary_key": pk_col,
            "num_pages": 0,
            "row_count": 0,
            "pk_index": {},   # str(pk_val) -> page_no
        }
        self._tables[key] = meta
        self._id_to_name[tid] = key
        # Create empty heap file on disk
        open(self.table_file_path(key), "wb").close()
        self.save()
        return meta

    def drop_table(self, name: str) -> bool:
        key = name.lower()
        meta = self._tables.pop(key, None)
        if meta is None:
            return False
        self._id_to_name.pop(int(meta["table_id"]), None)
        fpath = self.table_file_path(key)
        if os.path.exists(fpath):
            os.remove(fpath)
        self.save()
        return True

    def get_table(self, name: str) -> Optional[Dict[str, Any]]:
        return self._tables.get(name.lower())

    def get_table_name_by_id(self, table_id: int) -> str:
        return self._id_to_name.get(int(table_id), f"t{table_id}")

    def list_tables(self) -> List[Dict[str, Any]]:
        out = []
        for name, meta in sorted(self._tables.items()):
            out.append({
                "table_id": meta["table_id"],
                "name": name,
                "columns": meta["columns"],
                "primary_key": meta["primary_key"],
                "num_pages": meta["num_pages"],
                "row_count": meta["row_count"],
                "page_size_bytes": self.page_size,
            })
        return out

    def table_file_path(self, name: str) -> str:
        return os.path.join(self.data_dir, f"{name.lower()}.tbl")

    def allocate_page(self, name: str) -> int:
        meta = self._tables[name.lower()]
        page_no = meta["num_pages"]
        meta["num_pages"] += 1
        return page_no


class FileDisk(PageIO):
    """
    Real fixed-size binary page storage on disk.
    Each page holds a JSON-encoded list of row dicts packed with a 4-byte
    length prefix and null-padded to `page_size` bytes on disk.
    """

    def __init__(self, catalog: Catalog):
        self.catalog = catalog

    def serialize_rows(self, rows: List[Dict[str, Any]]) -> bytes:
        raw = json.dumps(rows, separators=(",", ":")).encode("utf-8")
        if HEADER_SIZE + len(raw) > self.catalog.page_size:
            raise OverflowError("Page capacity exceeded")
        padded = struct.pack(HEADER_FMT, len(raw)) + raw
        return padded + b"\x00" * (self.catalog.page_size - len(padded))

    def deserialize_rows(self, page_bytes: bytes) -> List[Dict[str, Any]]:
        if not page_bytes or len(page_bytes) < HEADER_SIZE:
            return []
        (length,) = struct.unpack(HEADER_FMT, page_bytes[:HEADER_SIZE])
        if length == 0:
            return []
        raw = page_bytes[HEADER_SIZE : HEADER_SIZE + length]
        return json.loads(raw.decode("utf-8"))

    def can_fit(self, rows: List[Dict[str, Any]], new_row: Dict[str, Any]) -> bool:
        raw = json.dumps(rows + [new_row], separators=(",", ":")).encode("utf-8")
        return HEADER_SIZE + len(raw) <= self.catalog.page_size

    def read_page(self, page_id: int) -> List[Dict[str, Any]]:
        table_id, page_no = decode_page_id(page_id)
        tname = self.catalog.get_table_name_by_id(table_id)
        fpath = self.catalog.table_file_path(tname)
        if not os.path.exists(fpath):
            return []
        ps = self.catalog.page_size
        offset = page_no * ps
        with open(fpath, "rb") as f:
            f.seek(offset)
            chunk = f.read(ps)
        if not chunk:
            return []
        return self.deserialize_rows(chunk)

    def write_page(self, page_id: int, data: Any) -> None:
        table_id, page_no = decode_page_id(page_id)
        tname = self.catalog.get_table_name_by_id(table_id)
        fpath = self.catalog.table_file_path(tname)
        ps = self.catalog.page_size
        rows = data if isinstance(data, list) else []
        page_bytes = self.serialize_rows(rows)
        mode = "r+b" if os.path.exists(fpath) else "wb"
        with open(fpath, mode) as f:
            f.seek(page_no * ps)
            f.write(page_bytes)
