"""
FastAPI Backend for Self-Adjusting Database Buffer Cache
========================================================
Exposes REST + WebSocket APIs connecting the React SQL Workspace and
Buffer Pool Visualizer directly to MiniDB and our BufferPoolManager.
"""

import asyncio
import os
import sys
from typing import List, Optional

from fastapi import FastAPI, HTTPException, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from app.backend.session import AppSession
from app.minidb.sql_parser import SQLSyntaxError, UnsupportedSQLError


app = FastAPI(
    title="Self-Adjusting Database Buffer Cache API",
    version="1.0.0",
    description="Live SQL execution and buffer pool visualization over Zip-Zip Tree, RL, ML, LRU-K, ARC, and W-TinyLFU.",
)

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

session = AppSession(
    minidb_dir=os.path.join(ROOT, "data", "minidb"),
    results_db_path=os.path.join(ROOT, "data", "results", "benchmark.db"),
)


# ------------------------------------------------------------------
# Request Models
# ------------------------------------------------------------------

class ResetRequest(BaseModel):
    policy: Optional[str] = None
    n_frames: Optional[int] = Field(default=None, ge=4, le=256)


class QueryRequest(BaseModel):
    sql: str = Field(..., min_length=1)


class WorkloadRunRequest(BaseModel):
    mode: str = Field(default="sql", pattern="^(sql|synthetic)$")
    workload: str
    policy: Optional[str] = None
    cache_size: int = Field(default=128, ge=4, le=1024)
    n_pages: int = Field(default=2000, ge=10, le=50000)
    n_requests: int = Field(default=5000, ge=100, le=100000)
    seed: int = 42


class CompareRequest(BaseModel):
    mode: str = Field(default="synthetic", pattern="^(sql|synthetic)$")
    workload: str
    policies: List[str]
    cache_size: int = Field(default=128, ge=4, le=1024)
    n_pages: int = Field(default=2000, ge=10, le=50000)
    n_requests: int = Field(default=5000, ge=100, le=100000)
    seed: int = 42


# ------------------------------------------------------------------
# REST Endpoints
# ------------------------------------------------------------------

@app.get("/api/health")
def health():
    return {
        "status": "ok",
        "policy": session.policy_name,
        "n_frames": session.n_frames,
    }


@app.get("/api/policies")
def get_policies():
    return {"policies": session.list_policies()}


@app.get("/api/session")
def get_session():
    return session.get_session_info()


@app.post("/api/session/reset")
def reset_session(req: ResetRequest):
    try:
        return session.reset_session(policy=req.policy, n_frames=req.n_frames)
    except ValueError as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.get("/api/schema")
def get_schema():
    return {
        "page_size_bytes": session.db.catalog.page_size,
        "tables": session.db.catalog.list_tables(),
    }


@app.post("/api/query")
def run_query(req: QueryRequest):
    try:
        return session.execute_sql(req.sql)
    except UnsupportedSQLError as e:
        raise HTTPException(status_code=400, detail={"error_type": "unsupported_sql", "message": str(e)})
    except SQLSyntaxError as e:
        raise HTTPException(status_code=400, detail={"error_type": "syntax_error", "message": str(e)})
    except ValueError as e:
        raise HTTPException(status_code=400, detail={"error_type": "execution_error", "message": str(e)})
    except Exception as e:
        raise HTTPException(status_code=500, detail={"error_type": "internal_error", "message": str(e)})


@app.get("/api/pool")
def get_pool():
    return session.get_pool_state()


@app.get("/api/pool/events")
def get_pool_events(after: int = 0):
    return {"events": session.get_events(after_seq=after)}


@app.post("/api/pool/flush")
def flush_pool():
    return session.flush_pool()


@app.get("/api/workloads")
def list_workloads():
    return session.list_workloads()


@app.post("/api/workloads/run")
def run_workload(req: WorkloadRunRequest):
    try:
        if req.mode == "sql":
            return session.run_sql_workload(req.workload, seed=req.seed)
        return session.run_synthetic_workload(
            workload=req.workload,
            policy=req.policy,
            cache_size=req.cache_size,
            n_pages=req.n_pages,
            n_requests=req.n_requests,
            seed=req.seed,
        )
    except ValueError as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.post("/api/compare")
def compare(req: CompareRequest):
    try:
        return session.compare_policies(
            workload=req.workload,
            policies=req.policies,
            cache_size=req.cache_size,
            n_pages=req.n_pages,
            n_requests=req.n_requests,
            seed=req.seed,
            mode=req.mode,
        )
    except ValueError as e:
        raise HTTPException(status_code=400, detail=str(e))


@app.get("/api/results")
def get_results(workload: Optional[str] = None, policy: Optional[str] = None):
    return {"results": session.get_benchmark_history(workload=workload, policy=policy)}


@app.post("/api/demo/seed")
def seed_demo():
    return session.reseed_demo()


# ------------------------------------------------------------------
# WebSocket Live Buffer Pool Event Stream
# ------------------------------------------------------------------

@app.websocket("/ws/events")
async def ws_events(websocket: WebSocket):
    await websocket.accept()
    loop = asyncio.get_running_loop()
    queue: asyncio.Queue = asyncio.Queue(maxsize=2000)

    def _on_event(ev):
        try:
            loop.call_soon_threadsafe(queue.put_nowait, ev)
        except Exception:
            pass

    session.add_ws_listener(_on_event)
    try:
        # Send initial snapshot immediately upon connect
        await websocket.send_json({"kind": "snapshot", "pool": session.get_pool_state()})

        while True:
            try:
                first = await asyncio.wait_for(queue.get(), timeout=15.0)
                batch = [first]
                # Drain any queued burst up to 100 events
                while len(batch) < 100 and not queue.empty():
                    batch.append(queue.get_nowait())
                await websocket.send_json({
                    "kind": "events",
                    "events": batch,
                    "stats": session.pool.get_pool_stats(),
                })
            except asyncio.TimeoutError:
                await websocket.send_json({"kind": "ping"})
    except WebSocketDisconnect:
        pass
    finally:
        session.remove_ws_listener(_on_event)


# Serve built React frontend in production/demo mode (single-port deployment)
_DIST_DIR = os.path.join(ROOT, "app", "frontend", "dist")
if os.path.isdir(_DIST_DIR):
    app.mount("/", StaticFiles(directory=_DIST_DIR, html=True), name="frontend")
