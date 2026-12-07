"""
Phase 2 Tests: MiniDB Page Storage, SQL Parser, SQLite Oracle Parity,
and Genuine BufferPoolManager Integration.
"""
import os
import sys
import sqlite3
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import pytest
from src.cache import build_pool
from app.minidb import MiniDB, seed_demo_database
from app.minidb.sql_parser import SQLSyntaxError, UnsupportedSQLError


@pytest.fixture
def demo_db(tmp_path):
    data_dir = str(tmp_path / "minidb")
    seed_demo_database(data_dir, n_students=150, n_courses=20, n_enrollments=200, page_size=1024, seed=42)
    pool = build_pool("zip_zip_tree_rl", capacity=8, enable_events=True)
    db = MiniDB(data_dir, pool, page_size=1024)
    return db, data_dir


def test_point_lookup_miss_then_hit(demo_db):
    db, _ = demo_db
    r1 = db.execute("SELECT id, name, branch FROM students WHERE id = 42;")
    assert r1["row_count"] == 1
    assert r1["rows"][0][0] == 42
    assert r1["page_stats"]["pages_touched"] == 1
    assert r1["page_stats"]["misses"] == 1
    assert r1["page_stats"]["hits"] == 0

    # Second execution of the same point query must be a buffer pool HIT
    r2 = db.execute("SELECT id, name, branch FROM students WHERE id = 42;")
    assert r2["rows"] == r1["rows"]
    assert r2["page_stats"]["pages_touched"] == 1
    assert r2["page_stats"]["hits"] == 1
    assert r2["page_stats"]["misses"] == 0


def test_full_scan_triggers_real_evictions(demo_db):
    db, _ = demo_db
    meta = db.catalog.get_table("students")
    assert meta["num_pages"] > 8  # exceeds 8-frame buffer pool

    r = db.execute("SELECT COUNT(*), AVG(cgpa), MIN(cgpa), MAX(cgpa) FROM students;")
    assert r["rows"][0][0] == 150
    assert r["page_stats"]["pages_touched"] == meta["num_pages"]
    assert r["page_stats"]["misses"] == meta["num_pages"]
    # Pool capacity is 8 -> evictions or bypasses must occur
    assert (r["page_stats"]["evictions"] + r["page_stats"]["bypasses"]) > 0


def test_ddl_dml_and_dirty_persistence(tmp_path):
    data_dir = str(tmp_path / "custom")
    pool = build_pool("lru_k", capacity=4, enable_events=True)
    db = MiniDB(data_dir, pool, page_size=1024)

    db.execute("CREATE TABLE items (id INT PRIMARY KEY, label TEXT, price REAL);")
    db.execute("INSERT INTO items VALUES (1, 'Book', 12.5), (2, 'Pen', 2.0), (3, 'Bag', 45.0);")

    # UPDATE marks frame dirty
    r_upd = db.execute("UPDATE items SET price = 15.0 WHERE id = 1;")
    assert r_upd["row_count"] == 1
    assert any(e["type"] == "DIRTY" for e in r_upd["events"])

    # Flush writes back to disk
    flushed = db.pool.flush_all()
    assert flushed >= 1

    # Re-open from disk with a brand-new cold pool -> updated price persists!
    pool2 = build_pool("arc", capacity=4, enable_events=True)
    db2 = MiniDB(data_dir, pool2, page_size=1024)
    r_sel = db2.execute("SELECT id, label, price FROM items WHERE price >= 10.0 ORDER BY price DESC;")
    assert r_sel["rows"] == [[3, "Bag", 45.0], [1, "Book", 15.0]]

    # DELETE removes row
    r_del = db2.execute("DELETE FROM items WHERE id = 2;")
    assert r_del["row_count"] == 1
    assert db2.execute("SELECT COUNT(*) FROM items;")["rows"] == [[2]]

    # DROP TABLE
    db2.execute("DROP TABLE items;")
    assert db2.catalog.get_table("items") is None


def test_sqlite_oracle_parity(demo_db):
    """Compare MiniDB query outputs against an in-memory SQLite oracle."""
    db, _ = demo_db
    # Load all students from MiniDB into SQLite
    all_rows = db.execute("SELECT id, name, branch, year, cgpa FROM students;")["rows"]
    conn = sqlite3.connect(":memory:")
    conn.execute("CREATE TABLE students (id INT PRIMARY KEY, name TEXT, branch TEXT, year INT, cgpa REAL)")
    conn.executemany("INSERT INTO students VALUES (?,?,?,?,?)", all_rows)

    queries = [
        "SELECT id, name FROM students WHERE branch = 'CSE' AND cgpa >= 8.5 ORDER BY cgpa DESC, id ASC LIMIT 10;",
        "SELECT id, branch FROM students WHERE year BETWEEN 2 AND 3 AND NOT branch = 'ME' ORDER BY id ASC LIMIT 15;",
        "SELECT id, name FROM students WHERE name LIKE 'A%' ORDER BY id ASC LIMIT 10;",
        "SELECT COUNT(*), MIN(year), MAX(year) FROM students WHERE branch = 'ISE' OR branch = 'ECE';",
    ]
    for q in queries:
        mini_rows = db.execute(q)["rows"]
        sq_rows = [list(r) for r in conn.execute(q).fetchall()]
        assert mini_rows == sq_rows, f"Mismatch on query: {q}"


def test_explain_and_error_handling(demo_db):
    db, _ = demo_db
    exp = db.execute("EXPLAIN SELECT * FROM students WHERE id = 10;")
    assert "IndexLookup" in exp["plan"]
    assert exp["page_stats"]["pages_touched"] == 0

    with pytest.raises(UnsupportedSQLError):
        db.execute("SELECT * FROM students JOIN courses ON students.id = courses.id;")

    with pytest.raises(UnsupportedSQLError):
        db.execute("SELECT branch, COUNT(*) FROM students GROUP BY branch;")

    with pytest.raises(SQLSyntaxError):
        db.execute("SELECTT * FROM students;")
