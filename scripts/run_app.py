#!/usr/bin/env python3
"""
One-Command Launcher for the Self-Adjusting Buffer Cache Web Studio
===================================================================
Starts the FastAPI backend (and serves the built React frontend on the
same port: http://127.0.0.1:8000).

Usage:
  python scripts/run_app.py
  python scripts/run_app.py --port 8000 --host 127.0.0.1
"""

import argparse
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)


def main():
    p = argparse.ArgumentParser(description="Launch Self-Adjusting Buffer Cache Studio")
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8000)
    p.add_argument("--reload", action="store_true")
    args = p.parse_args()

    dist_dir = os.path.join(ROOT, "app", "frontend", "dist")
    if not os.path.isdir(dist_dir):
        print("[Notice] Built frontend not found at app/frontend/dist.")
        print("         Run: cd app/frontend && npm install && npm run build")
        print("         Or start Vite dev server separately: cd app/frontend && npm run dev\n")

    print(f"Starting Self-Adjusting Buffer Cache Studio at http://{args.host}:{args.port}")
    import uvicorn
    uvicorn.run("app.backend.main:app", host=args.host, port=args.port, reload=args.reload)


if __name__ == "__main__":
    main()
