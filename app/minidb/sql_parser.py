"""
MiniDB SQL Parser
=================
Lightweight, zero-dependency tokenizer and recursive-descent SQL parser for
the MiniDB supported SQL subset:
  - CREATE TABLE t (col TYPE [PRIMARY KEY], ...)
  - DROP TABLE [IF EXISTS] t
  - INSERT INTO t [(cols)] VALUES (...), (...)
  - SELECT (* | cols | COUNT/SUM/AVG/MIN/MAX) FROM t [WHERE ...] [ORDER BY ...] [LIMIT n]
  - UPDATE t SET col = val, ... [WHERE ...]
  - DELETE FROM t [WHERE ...]
  - EXPLAIN <statement>

Unsupported SQL constructs (JOIN, GROUP BY, subqueries, ALTER TABLE, etc.)
raise UnsupportedSQLError with a clear, honest message.
"""

import re
from typing import Any, Dict, List, Optional, Tuple


class SQLSyntaxError(ValueError):
    """Raised on malformed SQL syntax."""


class UnsupportedSQLError(ValueError):
    """Raised on valid SQL constructs not implemented by MiniDB."""


_TOKEN_SPEC = [
    ("COMMENT", r"--[^\n]*"),
    ("WHITESPACE", r"\s+"),
    ("NUMBER", r"-?\d+(?:\.\d+)?"),
    ("STRING", r"'(?:''|[^'])*'"),
    ("OP", r"!=|<>|<=|>=|=|<|>|\*|,|\(|\)|;|\."),
    ("IDENT", r"[A-Za-z_][A-Za-z0-9_]*"),
]
_TOKEN_RE = re.compile("|".join(f"(?P<{n}>{p})" for n, p in _TOKEN_SPEC))

_UNSUPPORTED_KEYWORDS = {"JOIN", "UNION", "INTERSECT", "EXCEPT", "HAVING", "GROUP", "ALTER", "BEGIN", "COMMIT", "ROLLBACK"}


def tokenize(sql: str) -> List[Tuple[str, str]]:
    tokens: List[Tuple[str, str]] = []
    pos = 0
    n = len(sql)
    while pos < n:
        m = _TOKEN_RE.match(sql, pos)
        if not m:
            raise SQLSyntaxError(f"Unexpected character '{sql[pos]}' at position {pos}")
        kind = m.lastgroup
        val = m.group()
        pos = m.end()
        if kind in ("WHITESPACE", "COMMENT"):
            continue
        if kind == "STRING":
            val = val[1:-1].replace("''", "'")
        tokens.append((kind, val))
    return tokens


class _Parser:
    def __init__(self, tokens: List[Tuple[str, str]]):
        self.tokens = tokens
        self.pos = 0

    def peek(self, offset: int = 0) -> Optional[Tuple[str, str]]:
        idx = self.pos + offset
        return self.tokens[idx] if idx < len(self.tokens) else None

    def peek_upper(self, offset: int = 0) -> Optional[str]:
        tok = self.peek(offset)
        return tok[1].upper() if tok and tok[0] == "IDENT" else (tok[1] if tok else None)

    def consume(self, expected: Optional[str] = None) -> Tuple[str, str]:
        tok = self.peek()
        if tok is None:
            raise SQLSyntaxError(f"Unexpected end of SQL (expected {expected or 'token'})")
        if expected is not None:
            val = tok[1].upper() if tok[0] == "IDENT" else tok[1]
            if val != expected.upper():
                raise SQLSyntaxError(f"Expected '{expected}', got '{tok[1]}'")
        self.pos += 1
        return tok

    def match(self, kw: str) -> bool:
        if self.peek_upper() == kw.upper():
            self.pos += 1
            return True
        return False

    def parse(self) -> Dict[str, Any]:
        if not self.tokens:
            raise SQLSyntaxError("Empty SQL query")
        # Strip trailing semicolon
        if self.tokens and self.tokens[-1] == ("OP", ";"):
            self.tokens = self.tokens[:-1]
        if not self.tokens:
            raise SQLSyntaxError("Empty SQL query")

        explain = False
        if self.match("EXPLAIN"):
            explain = True

        first = self.peek_upper()
        if first == "SELECT":
            stmt = self._parse_select()
        elif first == "INSERT":
            stmt = self._parse_insert()
        elif first == "UPDATE":
            stmt = self._parse_update()
        elif first == "DELETE":
            stmt = self._parse_delete()
        elif first == "CREATE":
            stmt = self._parse_create()
        elif first == "DROP":
            stmt = self._parse_drop()
        elif first in _UNSUPPORTED_KEYWORDS:
            raise UnsupportedSQLError(f"'{first}' is not supported by MiniDB (see About -> SQL limitations)")
        else:
            raise SQLSyntaxError(f"Unsupported or invalid statement starting with '{first}'")

        if self.peek() is not None:
            rem = self.peek_upper()
            if rem in _UNSUPPORTED_KEYWORDS:
                raise UnsupportedSQLError(f"'{rem}' is not supported by MiniDB (see About -> SQL limitations)")
            raise SQLSyntaxError(f"Unexpected trailing token '{self.peek()[1]}'")

        if explain:
            return {"type": "EXPLAIN", "inner": stmt}
        return stmt

    # ------------------------------------------------------------------
    # DDL: CREATE TABLE / DROP TABLE
    # ------------------------------------------------------------------

    def _parse_create(self) -> Dict[str, Any]:
        self.consume("CREATE")
        self.consume("TABLE")
        if_not_exists = False
        if self.match("IF"):
            self.consume("NOT")
            self.consume("EXISTS")
            if_not_exists = True
        table = self.consume()[1].lower()
        self.consume("(")
        columns = []
        while True:
            col_name = self.consume()[1].lower()
            raw_type = self.consume()[1].upper()
            # Optional VARCHAR(50) size specifier
            if self.match("("):
                self.consume()
                self.consume(")")
            col_type = self._normalize_type(raw_type)
            is_pk = False
            while self.peek_upper() in ("PRIMARY", "NOT", "NULL", "UNIQUE"):
                kw = self.consume()[1].upper()
                if kw == "PRIMARY":
                    self.consume("KEY")
                    is_pk = True
                elif kw == "NOT":
                    self.consume("NULL")
            columns.append({"name": col_name, "type": col_type, "primary_key": is_pk})
            if not self.match(","):
                break
        self.consume(")")
        return {
            "type": "CREATE_TABLE",
            "table": table,
            "columns": columns,
            "if_not_exists": if_not_exists,
        }

    def _normalize_type(self, raw: str) -> str:
        if raw in ("INT", "INTEGER", "BIGINT", "SMALLINT"):
            return "INT"
        if raw in ("REAL", "FLOAT", "DOUBLE", "NUMERIC", "DECIMAL"):
            return "REAL"
        if raw in ("TEXT", "VARCHAR", "CHAR", "STRING"):
            return "TEXT"
        if raw in ("BOOL", "BOOLEAN"):
            return "BOOL"
        raise SQLSyntaxError(f"Unknown column type '{raw}'")

    def _parse_drop(self) -> Dict[str, Any]:
        self.consume("DROP")
        self.consume("TABLE")
        if_exists = False
        if self.match("IF"):
            self.consume("EXISTS")
            if_exists = True
        table = self.consume()[1].lower()
        return {"type": "DROP_TABLE", "table": table, "if_exists": if_exists}

    # ------------------------------------------------------------------
    # DML: INSERT / UPDATE / DELETE
    # ------------------------------------------------------------------

    def _parse_insert(self) -> Dict[str, Any]:
        self.consume("INSERT")
        self.consume("INTO")
        table = self.consume()[1].lower()
        cols = None
        if self.match("("):
            cols = []
            while True:
                cols.append(self.consume()[1].lower())
                if not self.match(","):
                    break
            self.consume(")")
        self.consume("VALUES")
        rows = []
        while True:
            self.consume("(")
            vals = []
            while True:
                vals.append(self._parse_literal())
                if not self.match(","):
                    break
            self.consume(")")
            rows.append(vals)
            if not self.match(","):
                break
        return {"type": "INSERT", "table": table, "columns": cols, "values": rows}

    def _parse_update(self) -> Dict[str, Any]:
        self.consume("UPDATE")
        table = self.consume()[1].lower()
        self.consume("SET")
        assignments: List[Tuple[str, Any]] = []
        while True:
            col = self.consume()[1].lower()
            self.consume("=")
            val = self._parse_literal()
            assignments.append((col, val))
            if not self.match(","):
                break
        where = self._parse_where() if self.match("WHERE") else None
        return {"type": "UPDATE", "table": table, "assignments": assignments, "where": where}

    def _parse_delete(self) -> Dict[str, Any]:
        self.consume("DELETE")
        self.consume("FROM")
        table = self.consume()[1].lower()
        where = self._parse_where() if self.match("WHERE") else None
        return {"type": "DELETE", "table": table, "where": where}

    # ------------------------------------------------------------------
    # DQL: SELECT
    # ------------------------------------------------------------------

    def _parse_select(self) -> Dict[str, Any]:
        self.consume("SELECT")
        projections = []
        while True:
            if self.match("*"):
                projections.append({"kind": "star"})
            else:
                ident = self.consume()[1]
                upper = ident.upper()
                if upper in ("COUNT", "SUM", "AVG", "MIN", "MAX") and self.match("("):
                    arg = "*" if self.match("*") else self.consume()[1].lower()
                    self.consume(")")
                    alias = f"{upper.lower()}({arg})"
                    if self.match("AS"):
                        alias = self.consume()[1].lower()
                    projections.append({"kind": "agg", "func": upper, "col": arg, "alias": alias})
                else:
                    alias = ident.lower()
                    if self.match("AS"):
                        alias = self.consume()[1].lower()
                    projections.append({"kind": "col", "col": ident.lower(), "alias": alias})
            if not self.match(","):
                break

        self.consume("FROM")
        table = self.consume()[1].lower()

        if self.peek_upper() in ("JOIN", "INNER", "LEFT", "RIGHT", "CROSS", "FULL"):
            raise UnsupportedSQLError("JOIN queries are not supported by MiniDB (single-table queries only)")

        where = self._parse_where() if self.match("WHERE") else None

        if self.peek_upper() == "GROUP":
            raise UnsupportedSQLError("GROUP BY is not supported by MiniDB (whole-table aggregates are supported)")

        order_by = []
        if self.match("ORDER"):
            self.consume("BY")
            while True:
                col = self.consume()[1].lower()
                direction = "ASC"
                if self.match("DESC"):
                    direction = "DESC"
                elif self.match("ASC"):
                    direction = "ASC"
                order_by.append((col, direction))
                if not self.match(","):
                    break

        limit = None
        if self.match("LIMIT"):
            tok = self.consume()
            if tok[0] != "NUMBER":
                raise SQLSyntaxError(f"LIMIT expects an integer, got '{tok[1]}'")
            limit = int(float(tok[1]))

        return {
            "type": "SELECT",
            "table": table,
            "projections": projections,
            "where": where,
            "order_by": order_by,
            "limit": limit,
        }

    # ------------------------------------------------------------------
    # WHERE expression parser: OR -> AND -> NOT -> atom
    # ------------------------------------------------------------------

    def _parse_where(self) -> Dict[str, Any]:
        return self._parse_or()

    def _parse_or(self) -> Dict[str, Any]:
        left = self._parse_and()
        while self.match("OR"):
            right = self._parse_and()
            left = {"op": "OR", "left": left, "right": right}
        return left

    def _parse_and(self) -> Dict[str, Any]:
        left = self._parse_not()
        while self.match("AND"):
            right = self._parse_not()
            left = {"op": "AND", "left": left, "right": right}
        return left

    def _parse_not(self) -> Dict[str, Any]:
        if self.match("NOT"):
            return {"op": "NOT", "expr": self._parse_not()}
        return self._parse_pred()

    def _parse_pred(self) -> Dict[str, Any]:
        if self.match("("):
            expr = self._parse_or()
            self.consume(")")
            return expr
        col = self.consume()[1].lower()
        if self.match("BETWEEN"):
            lo = self._parse_literal()
            self.consume("AND")
            hi = self._parse_literal()
            return {"op": "BETWEEN", "col": col, "lo": lo, "hi": hi}
        if self.match("LIKE"):
            pat = self._parse_literal()
            return {"op": "LIKE", "col": col, "val": str(pat)}
        if self.match("IS"):
            neg = self.match("NOT")
            self.consume("NULL")
            return {"op": "IS_NOT_NULL" if neg else "IS_NULL", "col": col}
        op_tok = self.consume()
        op = op_tok[1]
        if op not in ("=", "!=", "<>", "<", "<=", ">", ">="):
            raise SQLSyntaxError(f"Invalid comparison operator '{op}'")
        if op == "<>":
            op = "!="
        val = self._parse_literal()
        return {"op": op, "col": col, "val": val}

    def _parse_literal(self) -> Any:
        tok = self.consume()
        kind, val = tok
        if kind == "NUMBER":
            return float(val) if "." in val else int(val)
        if kind == "STRING":
            return val
        if kind == "IDENT":
            u = val.upper()
            if u == "TRUE":
                return True
            if u == "FALSE":
                return False
            if u == "NULL":
                return None
        raise SQLSyntaxError(f"Expected literal value, got '{val}'")


def parse_sql(sql: str) -> Dict[str, Any]:
    tokens = tokenize(sql)
    return _Parser(tokens).parse()
