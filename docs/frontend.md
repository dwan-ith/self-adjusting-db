# SQL Workspace & Live Buffer Pool Visualizer

## Overview

The frontend is a React + Vite + Tailwind + Recharts web studio connected directly to our Python buffer pool engine via FastAPI and WebSockets.

### How SQL Connects to Our Custom Buffer Pool
SQL queries entered in the SQL Workspace are **not** executed against SQLite:
```
SQL Query → MiniDB Parser & Planner (app/minidb/)
          → Page Fetch(table_id, page_no)
          → BufferPoolManager (src/cache/buffer_pool.py)
          → Active Cache Policy (Zip-Zip+RL / Zip-Zip+ML / Zip-Zip / LRU-K / ARC / W-TinyLFU)
          → FileDisk (1 KB binary pages in data/minidb/*.tbl)
```
SQLite (`data/results/benchmark.db`, 3NF schema with `V_RUN_SUMMARY`) is used **only** to store and query benchmark experiment history.

## Setup & Running

### 1. Build the Frontend (one-time)
```powershell
cd app\frontend
npm install
npm run build
```

### 2. Start the Full Application (Single Port)
```powershell
python scripts/run_app.py
```
Then open **http://127.0.0.1:8000** in your browser.

### Optional: Dev Mode (Hot Reload)
Terminal 1 (Backend):
```powershell
python scripts/run_app.py --reload
```
Terminal 2 (Frontend):
```powershell
cd app\frontend
npm run dev
```
Open **http://localhost:5173** (proxies `/api` and `/ws` to `:8000`).

## Supported SQL Subset
- `CREATE TABLE`, `DROP TABLE` (`INT`, `REAL`, `TEXT`, `BOOL`, `PRIMARY KEY`)
- `INSERT INTO ... VALUES (...), (...)`
- `SELECT` with `WHERE` (`=`, `!=`, `<`, `<=`, `>`, `>=`, `AND`, `OR`, `NOT`, `BETWEEN`, `LIKE`)
- `ORDER BY` (`ASC`/`DESC`), `LIMIT`
- Aggregates: `COUNT(*)`, `COUNT`, `SUM`, `AVG`, `MIN`, `MAX`
- `UPDATE`, `DELETE` (marks buffer frames `DIRTY`; **Flush Dirty** writes back to disk)
- `EXPLAIN <query>`

**Limitations:** Single-table queries only (`JOIN`, `GROUP BY`, subqueries, and transactions are rejected with a clear error message).
