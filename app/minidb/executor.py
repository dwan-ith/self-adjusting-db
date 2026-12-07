"""
MiniDB SQL Executor
===================
Executes parsed SQL statements strictly through BufferPoolManager so every
table page read, write, dirty mark, hit, miss, and eviction is 100% real.
"""

import fnmatch
import time
import uuid
from typing import Any, Dict, List, Optional, Tuple

from src.cache.buffer_pool import BufferPoolManager
from .storage import Catalog, FileDisk, encode_page_id
from .sql_parser import parse_sql, SQLSyntaxError, UnsupportedSQLError


MAX_RESULT_ROWS = 500


class MiniDB:
    """Page-based SQL execution engine backed by our custom BufferPoolManager."""

    def __init__(self, data_dir: str, pool: BufferPoolManager, page_size: int = 1024):
        self.catalog = Catalog(data_dir, page_size=page_size)
        self.disk = FileDisk(self.catalog)
        self.pool = pool
        self.pool.page_io = self.disk

    def rebind_pool(self, new_pool: BufferPoolManager, flush_old: bool = True) -> None:
        """Swap the buffer pool (e.g. on policy switch or reset), keeping disk data intact."""
        if flush_old and self.pool is not None:
            self.pool.flush_all()
        self.pool = new_pool
        self.pool.page_io = self.disk

    def execute(self, sql: str) -> Dict[str, Any]:
        """Parse and execute a SQL command, returning results + real buffer I/O stats."""
        stmt = parse_sql(sql)
        query_id = f"q-{uuid.uuid4().hex[:8]}"
        t0 = time.perf_counter()

        before_seq = self.pool.get_pool_stats()["event_seq"]
        before_stats = self.pool.get_pool_stats()
        self.pool.set_query_context(query_id)

        try:
            kind = stmt["type"]
            if kind == "EXPLAIN":
                res = self._exec_explain(stmt["inner"])
            elif kind == "CREATE_TABLE":
                res = self._exec_create(stmt)
            elif kind == "DROP_TABLE":
                res = self._exec_drop(stmt)
            elif kind == "INSERT":
                res = self._exec_insert(stmt)
            elif kind == "SELECT":
                res = self._exec_select(stmt)
            elif kind == "UPDATE":
                res = self._exec_update(stmt)
            elif kind == "DELETE":
                res = self._exec_delete(stmt)
            else:
                raise UnsupportedSQLError(f"Unsupported statement type: {kind}")
        finally:
            self.pool.set_query_context(None)

        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        after_stats = self.pool.get_pool_stats()
        events = self.pool.get_events(after_seq=before_seq)

        hits_delta = after_stats["hits"] - before_stats["hits"]
        misses_delta = after_stats["misses"] - before_stats["misses"]
        evicts_delta = after_stats["evictions"] - before_stats["evictions"]
        writes_delta = after_stats["disk_writes"] - before_stats["disk_writes"]
        bypass_delta = after_stats["bypasses"] - before_stats["bypasses"]

        res.update({
            "query_id": query_id,
            "elapsed_ms": round(elapsed_ms, 3),
            "page_stats": {
                "pages_touched": hits_delta + misses_delta,
                "hits": hits_delta,
                "misses": misses_delta,
                "evictions": evicts_delta,
                "writebacks": writes_delta,
                "bypasses": bypass_delta,
            },
            "events": events[:500],
            "events_truncated": len(events) > 500,
        })
        return res

    # ------------------------------------------------------------------
    # Plan & EXPLAIN
    # ------------------------------------------------------------------

    def _plan_scan(self, meta: Dict[str, Any], where: Optional[Dict[str, Any]]) -> Tuple[str, List[int]]:
        """
        Choose PK point lookup (1 page) when WHERE is `pk = const`,
        otherwise full sequential scan of all table pages.
        """
        pk = meta.get("primary_key")
        if pk and where and where.get("op") == "=" and where.get("col") == pk:
            pk_key = str(where["val"])
            page_no = meta["pk_index"].get(pk_key)
            if page_no is not None:
                return f"IndexLookup({meta['name']}.{pk} = {where['val']} -> 1 page)", [int(page_no)]
            return f"IndexLookup({meta['name']}.{pk} = {where['val']} -> 0 pages, key not found)", []
        return f"SeqScan({meta['name']} -> {meta['num_pages']} pages)", list(range(meta["num_pages"]))

    def _exec_explain(self, inner: Dict[str, Any]) -> Dict[str, Any]:
        tname = inner.get("table")
        meta = self.catalog.get_table(tname) if tname else None
        if meta is None:
            plan_str = f"{inner['type']}({tname or ''})"
            pages = 0
        else:
            plan_str, page_nos = self._plan_scan(meta, inner.get("where"))
            pages = len(page_nos)
        return {
            "columns": ["plan", "estimated_pages", "table_total_pages"],
            "rows": [[plan_str, pages, meta["num_pages"] if meta else 0]],
            "row_count": 1,
            "truncated": False,
            "plan": plan_str,
            "message": "Query plan generated (no data pages read)",
        }

    # ------------------------------------------------------------------
    # DDL
    # ------------------------------------------------------------------

    def _exec_create(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        if self.catalog.get_table(tname) is not None:
            if stmt.get("if_not_exists"):
                return {
                    "columns": ["status"],
                    "rows": [[f"Table '{tname}' already exists"]],
                    "row_count": 0,
                    "truncated": False,
                    "plan": f"CreateTable({tname})",
                    "message": f"Table '{tname}' already exists",
                }
            raise ValueError(f"Table '{tname}' already exists")
        self.catalog.create_table(tname, stmt["columns"])
        return {
            "columns": ["status"],
            "rows": [[f"Created table '{tname}'"]],
            "row_count": 0,
            "truncated": False,
            "plan": f"CreateTable({tname})",
            "message": f"Created table '{tname}'",
        }

    def _exec_drop(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        dropped = self.catalog.drop_table(tname)
        if not dropped and not stmt.get("if_exists"):
            raise ValueError(f"Table '{tname}' does not exist")
        msg = f"Dropped table '{tname}'" if dropped else f"Table '{tname}' did not exist"
        return {
            "columns": ["status"],
            "rows": [[msg]],
            "row_count": 0,
            "truncated": False,
            "plan": f"DropTable({tname})",
            "message": msg,
        }

    # ------------------------------------------------------------------
    # INSERT
    # ------------------------------------------------------------------

    def _coerce_row(self, meta: Dict[str, Any], cols: Optional[List[str]], vals: List[Any]) -> Dict[str, Any]:
        schema_cols = meta["columns"]
        if cols is None:
            if len(vals) != len(schema_cols):
                raise ValueError(f"Expected {len(schema_cols)} values, got {len(vals)}")
            col_names = [c["name"] for c in schema_cols]
        else:
            if len(vals) != len(cols):
                raise ValueError(f"Column count ({len(cols)}) does not match value count ({len(vals)})")
            col_names = cols

        type_map = {c["name"]: c["type"] for c in schema_cols}
        row: Dict[str, Any] = {c["name"]: None for c in schema_cols}
        for cname, val in zip(col_names, vals):
            if cname not in type_map:
                raise ValueError(f"Unknown column '{cname}' in table '{meta['name']}'")
            row[cname] = self._cast(val, type_map[cname])
        return row

    @staticmethod
    def _cast(val: Any, col_type: str) -> Any:
        if val is None:
            return None
        if col_type == "INT":
            return int(val)
        if col_type == "REAL":
            return float(val)
        if col_type == "TEXT":
            return str(val)
        if col_type == "BOOL":
            return bool(val)
        return val

    def _exec_insert(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        meta = self.catalog.get_table(tname)
        if meta is None:
            raise ValueError(f"Table '{tname}' does not exist")

        tid = meta["table_id"]
        pk = meta.get("primary_key")
        inserted = 0

        for vals in stmt["values"]:
            row = self._coerce_row(meta, stmt.get("columns"), vals)
            if pk is not None:
                pk_val = row.get(pk)
                if pk_val is None:
                    raise ValueError(f"Primary key '{pk}' cannot be NULL")
                if str(pk_val) in meta["pk_index"]:
                    raise ValueError(f"Duplicate primary key {pk}={pk_val}")

            # Try appending to the last page via BufferPoolManager
            if meta["num_pages"] == 0:
                page_no = self.catalog.allocate_page(tname)
                pid = encode_page_id(tid, page_no)
                frame = self.pool.fetch_page(pid, table_name=tname)
                rows = [row]
                self.pool.mark_dirty(pid, data=rows, frame=frame)
            else:
                page_no = meta["num_pages"] - 1
                pid = encode_page_id(tid, page_no)
                frame = self.pool.fetch_page(pid, table_name=tname)
                existing = list(frame.data) if isinstance(frame.data, list) else []
                if self.disk.can_fit(existing, row):
                    existing.append(row)
                    self.pool.mark_dirty(pid, data=existing, frame=frame)
                else:
                    page_no = self.catalog.allocate_page(tname)
                    pid = encode_page_id(tid, page_no)
                    frame = self.pool.fetch_page(pid, table_name=tname)
                    self.pool.mark_dirty(pid, data=[row], frame=frame)

            if pk is not None:
                meta["pk_index"][str(row[pk])] = page_no
            meta["row_count"] += 1
            inserted += 1

        self.catalog.save()
        return {
            "columns": ["rows_inserted"],
            "rows": [[inserted]],
            "row_count": inserted,
            "truncated": False,
            "plan": f"Insert({tname}, {inserted} rows)",
            "message": f"Inserted {inserted} row(s) into '{tname}'",
        }

    # ------------------------------------------------------------------
    # SELECT
    # ------------------------------------------------------------------

    def _exec_select(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        meta = self.catalog.get_table(tname)
        if meta is None:
            raise ValueError(f"Table '{tname}' does not exist")

        tid = meta["table_id"]
        valid_cols = {c["name"] for c in meta["columns"]}
        plan_str, page_nos = self._plan_scan(meta, stmt.get("where"))

        # Materialize matching rows by fetching each page through BufferPoolManager
        matched: List[Dict[str, Any]] = []
        where = stmt.get("where")
        order_by = stmt.get("order_by") or []
        limit = stmt.get("limit")
        is_agg = any(p["kind"] == "agg" for p in stmt["projections"])

        for pno in page_nos:
            pid = encode_page_id(tid, pno)
            frame = self.pool.fetch_page(pid, table_name=tname)
            self.pool.pin_page(pid)
            page_rows = list(frame.data) if isinstance(frame.data, list) else []
            self.pool.unpin_page(pid)

            for r in page_rows:
                if where is None or self._eval_where(where, r, valid_cols):
                    matched.append(r)
                    # Early stop on LIMIT when no ORDER BY and no aggregate
                    if limit is not None and not order_by and not is_agg and len(matched) >= limit:
                        break
            if limit is not None and not order_by and not is_agg and len(matched) >= limit:
                break

        if is_agg:
            col_headers = []
            agg_vals = []
            for proj in stmt["projections"]:
                if proj["kind"] != "agg":
                    raise UnsupportedSQLError("Mixing non-aggregate columns with aggregates requires GROUP BY (not supported)")
                func = proj["func"]
                col = proj["col"]
                col_headers.append(proj["alias"])
                if func == "COUNT":
                    val = len(matched) if col == "*" else sum(1 for r in matched if r.get(col) is not None)
                else:
                    if col not in valid_cols:
                        raise ValueError(f"Unknown column '{col}' in table '{tname}'")
                    nums = [r[col] for r in matched if r.get(col) is not None]
                    if not nums:
                        val = None
                    elif func == "SUM":
                        val = round(sum(nums), 4)
                    elif func == "AVG":
                        val = round(sum(nums) / len(nums), 4)
                    elif func == "MIN":
                        val = min(nums)
                    elif func == "MAX":
                        val = max(nums)
                    else:
                        val = None
                agg_vals.append(val)
            return {
                "columns": col_headers,
                "rows": [agg_vals],
                "row_count": 1,
                "truncated": False,
                "plan": plan_str,
                "message": "1 aggregate row returned",
            }

        # ORDER BY
        if order_by:
            for col, direction in reversed(order_by):
                if col not in valid_cols:
                    raise ValueError(f"Unknown column '{col}' in ORDER BY")
                matched.sort(
                    key=lambda r: (r.get(col) is None, r.get(col)),
                    reverse=(direction == "DESC"),
                )

        total_matched = len(matched)
        if limit is not None:
            matched = matched[:limit]

        truncated = len(matched) > MAX_RESULT_ROWS
        display = matched[:MAX_RESULT_ROWS]

        # Projections
        out_cols: List[str] = []
        col_keys: List[str] = []
        for proj in stmt["projections"]:
            if proj["kind"] == "star":
                for c in meta["columns"]:
                    out_cols.append(c["name"])
                    col_keys.append(c["name"])
            else:
                cname = proj["col"]
                if cname not in valid_cols:
                    raise ValueError(f"Unknown column '{cname}' in table '{tname}'")
                out_cols.append(proj["alias"])
                col_keys.append(cname)

        rows_out = [[r.get(k) for k in col_keys] for r in display]
        return {
            "columns": out_cols,
            "rows": rows_out,
            "row_count": len(rows_out),
            "total_matched": total_matched,
            "truncated": truncated,
            "plan": plan_str,
            "message": f"Returned {len(rows_out)} row(s)" + (f" (capped from {total_matched})" if truncated else ""),
        }

    # ------------------------------------------------------------------
    # UPDATE & DELETE
    # ------------------------------------------------------------------

    def _exec_update(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        meta = self.catalog.get_table(tname)
        if meta is None:
            raise ValueError(f"Table '{tname}' does not exist")

        tid = meta["table_id"]
        pk = meta.get("primary_key")
        type_map = {c["name"]: c["type"] for c in meta["columns"]}
        valid_cols = set(type_map.keys())
        for col, _ in stmt["assignments"]:
            if col not in valid_cols:
                raise ValueError(f"Unknown column '{col}' in UPDATE")
            if col == pk:
                raise UnsupportedSQLError("Updating the PRIMARY KEY column is not supported")

        plan_str, page_nos = self._plan_scan(meta, stmt.get("where"))
        where = stmt.get("where")
        updated = 0

        for pno in page_nos:
            pid = encode_page_id(tid, pno)
            frame = self.pool.fetch_page(pid, table_name=tname)
            self.pool.pin_page(pid)
            page_rows = [dict(r) for r in (frame.data if isinstance(frame.data, list) else [])]
            dirty = False
            for r in page_rows:
                if where is None or self._eval_where(where, r, valid_cols):
                    for col, val in stmt["assignments"]:
                        r[col] = self._cast(val, type_map[col])
                    updated += 1
                    dirty = True
            self.pool.unpin_page(pid, is_dirty=False)
            if dirty:
                self.pool.mark_dirty(pid, data=page_rows, frame=frame)

        return {
            "columns": ["rows_updated"],
            "rows": [[updated]],
            "row_count": updated,
            "truncated": False,
            "plan": f"Update -> {plan_str}",
            "message": f"Updated {updated} row(s) in '{tname}'",
        }

    def _exec_delete(self, stmt: Dict[str, Any]) -> Dict[str, Any]:
        tname = stmt["table"]
        meta = self.catalog.get_table(tname)
        if meta is None:
            raise ValueError(f"Table '{tname}' does not exist")

        tid = meta["table_id"]
        pk = meta.get("primary_key")
        valid_cols = {c["name"] for c in meta["columns"]}
        plan_str, page_nos = self._plan_scan(meta, stmt.get("where"))
        where = stmt.get("where")
        deleted = 0

        for pno in page_nos:
            pid = encode_page_id(tid, pno)
            frame = self.pool.fetch_page(pid, table_name=tname)
            self.pool.pin_page(pid)
            page_rows = list(frame.data) if isinstance(frame.data, list) else []
            kept = []
            dirty = False
            for r in page_rows:
                if where is None or self._eval_where(where, r, valid_cols):
                    deleted += 1
                    dirty = True
                    if pk is not None and r.get(pk) is not None:
                        meta["pk_index"].pop(str(r[pk]), None)
                else:
                    kept.append(r)
            self.pool.unpin_page(pid, is_dirty=False)
            if dirty:
                self.pool.mark_dirty(pid, data=kept, frame=frame)

        meta["row_count"] = max(0, meta["row_count"] - deleted)
        self.catalog.save()
        return {
            "columns": ["rows_deleted"],
            "rows": [[deleted]],
            "row_count": deleted,
            "truncated": False,
            "plan": f"Delete -> {plan_str}",
            "message": f"Deleted {deleted} row(s) from '{tname}'",
        }

    # ------------------------------------------------------------------
    # WHERE Evaluator
    # ------------------------------------------------------------------

    def _eval_where(self, node: Dict[str, Any], row: Dict[str, Any], valid_cols: set) -> bool:
        op = node["op"]
        if op == "AND":
            return self._eval_where(node["left"], row, valid_cols) and self._eval_where(node["right"], row, valid_cols)
        if op == "OR":
            return self._eval_where(node["left"], row, valid_cols) or self._eval_where(node["right"], row, valid_cols)
        if op == "NOT":
            return not self._eval_where(node["expr"], row, valid_cols)

        col = node["col"]
        if col not in valid_cols:
            raise ValueError(f"Unknown column '{col}' in WHERE clause")
        val = row.get(col)

        if op == "IS_NULL":
            return val is None
        if op == "IS_NOT_NULL":
            return val is not None
        if val is None:
            return False

        if op == "BETWEEN":
            return node["lo"] <= val <= node["hi"]
        if op == "LIKE":
            pattern = node["val"].replace("%", "*").replace("_", "?")
            return fnmatch.fnmatchcase(str(val).lower(), pattern.lower())

        target = node["val"]
        if op == "=":
            return val == target
        if op == "!=":
            return val != target
        if op == "<":
            return val < target
        if op == "<=":
            return val <= target
        if op == ">":
            return val > target
        if op == ">=":
            return val >= target
        return False
