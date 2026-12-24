# ADSE Artifact Evaluation & Reproducibility Guide

This artifact reproduces all theoretical validations, correctness suites, microbenchmarks, multi-core concurrency experiments, predictive phase diagrams, and paper figures for:

> **Adaptive Multi-Granularity Storage Organization and Cost Modeling (ADSE)**

---

## 1. Repository Layout

| Path | Role |
|---|---|
| `engine/include/`, `engine/src/` | Core C11 ADSE storage engine (`nstore`, `wal`, `disk_tree`, 7 `HotIndex` backends, `freq_est`, `cost_ctrl`, `adse`, `adse_mt`, `dbt`, `cbt`, `szx`, `zzt`, `zz_fast`) |
| `engine/tests/` | Differential, crash-recovery, canonicality, 7-way `HotIndex`, and multi-threaded correctness tests (`test_adse`, `test_hotindex`, `test_adse_mt`, `test_zzt`, `test_canonical`, `test_cbt`, `test_cdb`, `test_zz_fast_art`, `test_zipzip`) |
| `engine/bench/bench_adse.c` | Unified benchmark driver (12 engines, YCSB A–F, hotspot, uniform, 6-phase `multiphase`, `phase:<zipf>:<sigma>:<scan>:<wr>`, native & scrambled real traces, and binary `.wlb` workload dumper) |
| `engine/bench/bench_hotindex.c` | Controlled 7-way `HotIndex` benchmark (`hash`, `perleaf`, `btree`, `treap`, `zz_static`, `zz_adaptive`, `zz_aug`) |
| `engine/bench/bench_adse_mt.c` | Multi-core sharded ADSE scaling benchmark (1–12 threads) |
| `engine/bench/bftree_harness/` | External Rust baseline harness for Microsoft `bf-tree` replaying identical `.wlb` workload binaries |
| `engine/bench/frozen_config.json` | Frozen calibration/held-out split and hyperparameter specification |
| `engine/tools/oracle_solver.c` | Exact $O(N \log N)$ MCKP Lagrangian LP solver with exact DP self-test |
| `engine/tools/trace_conv.c` | Real-trace converter supporting both locality-preserving v2 (`twitter-v2`, `meta-v2`) and legacy scrambled v1 formats |
| `docs/adse_theory.md` | Formal proofs (Theorems 1–4: Quarter-Doubling Morris unbiasedness, $O(1)$ exact $\Delta_P(t)$ optimality, MCKP Lagrangian $\le 1$-page integrality gap, and oblivious geometric sampling anti-aliasing) |
| `scripts/eval/` | Automated artifact auditor (`audit_csvs.py`), statistical summary with 95% CIs (`stats_summary.py`), and publication figure generator (`plot_figures.py`) |

---

## 2. Quick-Start Reproduction

### Option A: Docker (Recommended, Linux / WSL2)
```bash
docker build -f artifact/Dockerfile -t adse-artifact .
docker run --rm -v "$(pwd)/engine/results:/workspace/engine/results" adse-artifact
```
This builds all binaries, runs the full C11 verification suite, executes the fast evaluation matrix (`run_paper_suite.sh fast`), audits all CSVs for strict DRAM compliance, computes 95% CIs, and renders figures into `engine/results/figures/`.

### Option B: Native Linux / NVMe (Camera-Ready Scale)
```bash
cd engine
chmod +x build_linux.sh bench/run_paper_suite.sh

# 1. Verify unit, differential, crash-recovery, canonicality, ASan/UBSan & TSan tests
./build_linux.sh

# 2. Verify exact MCKP oracle vs dynamic programming (0.0000% gap)
./build/oracle_solver --self-test

# 3. Run fast artifact evaluation (~10 min) or full NVMe matrix (10-50 GB, 5 seeds)
./bench/run_paper_suite.sh fast
# ./bench/run_paper_suite.sh full
```

### Option C: Windows 11 (MSYS2 UCRT64 GCC)
```powershell
cd engine
$env:Path = "C:\msys64\ucrt64\bin;" + $env:Path
.\build.ps1
```

---

## 3. Sanitizer Verification (ASan + UBSan + TSan)

On Linux (or WSL2 Ubuntu):
```bash
cd engine
ADSE="src/nstore.c src/wal.c src/dbt.c src/sha256.c src/cbt.c src/szx.c src/zz_fast.c \
      src/disk_tree.c src/hot_hash.c src/hot_perleaf.c src/hot_btree.c src/hot_treap.c \
      src/hot_zz.c src/hot_zz_aug.c src/hot_index.c src/freq_est.c src/cost_ctrl.c src/adse.c"

# AddressSanitizer + UndefinedBehaviorSanitizer
gcc -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude $ADSE tests/test_adse.c -lm -o build/test_adse_asan
./build/test_adse_asan

gcc -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude $ADSE tests/test_hotindex.c -lm -o build/test_hotindex_asan
./build/test_hotindex_asan

# ThreadSanitizer (use setarch x86_64 -R on Linux 6.x kernels)
gcc -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=thread -pthread -Iinclude $ADSE src/adse_mt.c tests/test_adse_mt.c -lm -o build/test_adse_mt_tsan
setarch x86_64 -R ./build/test_adse_mt_tsan
```

---

## 4. Real-World Traces (Native Locality-Preserving vs. Scrambled)

Convert Twitter Cache or Meta CacheLib CSV traces while preserving native lexical key locality (v2 format):
```bash
./build/trace_conv twitter-v2 /path/to/cluster052.csv data/twitter052.v2 10000000
./build/bench_adse run adse_cost 20 120 data/paper/base_btree 5 trace-native:data/twitter052.v2 200000 500000 1 results/real_traces_v2.csv
./build/bench_adse run adse_cost 20 120 data/paper/base_btree 5 trace-scrambled:data/twitter052.v2 200000 500000 1 results/real_traces_v2.csv
```

---

## 5. External Baselines (Microsoft Bf-Tree & RocksDB)

1. Export an exact workload trace binary (`.wlb`):
   ```bash
   ./build/bench_adse dump 20 ycsb-c 200000 400000 1 data/paper/ycsb_c_s1.wlb
   ```
2. Replay identically against Microsoft Bf-Tree (Rust):
   ```bash
   cd engine/bench/bftree_harness
   cargo run --release -- ../../data/paper/ycsb_c_s1.wlb 120 5 ycsb-c 1 ../../results/paper_rq6_bftree.csv
   ```

---

## 6. Automated Audit & Figure Generation

```bash
python3 scripts/eval/audit_csvs.py engine/results/
python3 scripts/eval/stats_summary.py engine/results/
python3 scripts/eval/plot_figures.py engine/results/ engine/results/figures/
```

All hyperparameters are frozen in `engine/bench/frozen_config.json` and must not be tuned on held-out workloads.
