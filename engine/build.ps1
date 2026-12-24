# Build and test the C engine core on Windows (MSYS2 gcc on PATH).
# usage:  .\build.ps1            build + run tests
#         .\build.ps1 -Bench     also run the benchmarks (several minutes)
param([switch]$Bench)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force build, results | Out-Null
$cf = @('-std=c11', '-O2', '-march=native', '-Wall', '-Wextra', '-Iinclude')
$core = @('src/zipzip.c', 'src/splay.c', 'src/btree.c', 'src/bzz.c')
$disk = @('src/nstore.c', 'src/wal.c', 'src/szz.c', 'src/dbt.c')
gcc @cf @core tests/test_zipzip.c -lm -o build/test_zipzip.exe;          if ($LASTEXITCODE) { exit 1 }
gcc @cf @core bench/bench_lookup.c -lm -o build/bench_lookup.exe;        if ($LASTEXITCODE) { exit 1 }
gcc @cf -pthread @core bench/bench_concurrent.c -lm -o build/bench_concurrent.exe; if ($LASTEXITCODE) { exit 1 }
gcc @cf src/bzz.c bench/sim_tier.c -lm -o build/sim_tier.exe;            if ($LASTEXITCODE) { exit 1 }
gcc @cf src/nstore.c src/wal.c tests/test_nstore.c -o build/test_nstore.exe;  if ($LASTEXITCODE) { exit 1 }
gcc @cf src/nstore.c src/wal.c src/dbt.c tests/test_dbt.c -o build/test_dbt.exe; if ($LASTEXITCODE) { exit 1 }
gcc @cf src/nstore.c src/wal.c src/szz.c tests/test_szz.c -lm -o build/test_szz.exe; if ($LASTEXITCODE) { exit 1 }
gcc @cf @disk bench/bench_real.c -lm -o build/bench_real.exe;             if ($LASTEXITCODE) { exit 1 }
./build/test_zipzip.exe;                                                 if ($LASTEXITCODE) { exit 1 }
./build/test_nstore.exe;                                                 if ($LASTEXITCODE) { exit 1 }
./build/test_dbt.exe;                                                    if ($LASTEXITCODE) { exit 1 }
./build/test_szz.exe;                                                    if ($LASTEXITCODE) { exit 1 }
if ($Bench) {
    ./build/bench_lookup.exe 20 2000000 3 results/bench_lookup_v3.csv 1.0 5
    ./build/bench_concurrent.exe 20 8000000 8 results/bench_concurrent.csv
    ./build/sim_tier.exe 20 4000000 results/sim_tier.csv
}
