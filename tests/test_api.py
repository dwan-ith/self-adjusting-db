"""
Phase 3 Tests: FastAPI REST & WebSocket Integration Tests
"""
import os
import sys
sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

import pytest
from fastapi.testclient import TestClient

from app.backend.main import app, session


client = TestClient(app)


def test_health_and_policies():
    r = client.get("/api/health")
    assert r.status_code == 200
    assert r.json()["status"] == "ok"

    rp = client.get("/api/policies")
    assert rp.status_code == 200
    names = [p["name"] for p in rp.json()["policies"]]
    assert "zip_zip_tree_rl" in names
    assert "arc" in names
    assert "lru_k" in names
    assert "wtinylfu" in names


def test_schema_and_query_hits_buffer_pool():
    # Reset to clean cold pool
    res_reset = client.post("/api/session/reset", json={"policy": "zip_zip_tree_rl", "n_frames": 16})
    assert res_reset.status_code == 200
    assert res_reset.json()["stats"]["occupied_frames"] == 0

    rs = client.get("/api/schema")
    assert rs.status_code == 200
    tables = [t["name"] for t in rs.json()["tables"]]
    assert "students" in tables

    # First point query -> MISS + LOAD
    q1 = client.post("/api/query", json={"sql": "SELECT id, name FROM students WHERE id = 10;"})
    assert q1.status_code == 200
    d1 = q1.json()
    assert d1["row_count"] == 1
    assert d1["page_stats"]["misses"] == 1
    assert d1["page_stats"]["hits"] == 0
    assert d1["pool"]["stats"]["occupied_frames"] == 1

    # Second identical query -> HIT
    q2 = client.post("/api/query", json={"sql": "SELECT id, name FROM students WHERE id = 10;"})
    assert q2.status_code == 200
    d2 = q2.json()
    assert d2["page_stats"]["hits"] == 1
    assert d2["page_stats"]["misses"] == 0


def test_invalid_and_unsupported_sql_errors():
    r1 = client.post("/api/query", json={"sql": "SELECT * FROM students JOIN courses ON students.id = courses.id;"})
    assert r1.status_code == 400
    assert r1.json()["detail"]["error_type"] == "unsupported_sql"

    r2 = client.post("/api/query", json={"sql": "BOGUS SQL;"})
    assert r2.status_code == 400
    assert r2.json()["detail"]["error_type"] == "syntax_error"


def test_compare_and_results_endpoints():
    rc = client.post("/api/compare", json={
        "mode": "synthetic",
        "workload": "changing_hotspot",
        "policies": ["zip_zip_tree_rl", "arc", "lru_k"],
        "cache_size": 32,
        "n_pages": 400,
        "n_requests": 1000,
        "seed": 42,
    })
    assert rc.status_code == 200
    body = rc.json()
    assert len(body["results"]) == 3
    assert body["rl_weight_history"] is not None

    # Historical results from 3NF SQLite V_RUN_SUMMARY
    rh = client.get("/api/results")
    assert rh.status_code == 200
    assert isinstance(rh.json()["results"], list)


def test_websocket_initial_snapshot():
    with client.websocket_connect("/ws/events") as ws:
        msg = ws.receive_json()
        assert msg["kind"] == "snapshot"
        assert "frames" in msg["pool"]
        assert "stats" in msg["pool"]
