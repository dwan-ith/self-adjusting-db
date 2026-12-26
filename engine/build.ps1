# Build and test the full C11 engine suite on Windows (MSYS2 UCRT64 gcc).
# Usage: .\build.ps1            build + run all unit/differential/crash tests
#        .\build.ps1 -Quick     skip slow process-kill crash tests
param([switch]$Quick)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$gcc = Get-Command gcc -ErrorAction SilentlyContinue
if (-not $gcc) {
    if (Test-Path 'C:\msys64\ucrt64\bin\gcc.exe') {
        $env:Path = 'C:\msys64\ucrt64\bin;' + $env:Path
    } elseif (Test-Path 'C:\msys64\mingw64\bin\gcc.exe') {
        $env:Path = 'C:\msys64\mingw64\bin;' + $env:Path
    } else {
        throw "gcc not found on PATH or in C:\msys64"
    }
}

New-Item -ItemType Directory -Force build, results | Out-Null
$cf    = @('-std=c11', '-O2', '-march=native', '-Wall', '-Wextra', '-Iinclude')
$mem   = @('src/zipzip.c', 'src/splay.c', 'src/btree.c', 'src/bzz.c', 'src/zz_fast.c', 'src/art.c')
$store = @('src/nstore.c', 'src/wal.c')
$adse  = @('src/nstore.c', 'src/wal.c', 'src/dbt.c', 'src/sha256.c', 'src/cbt.c', 'src/szx.c',
           'src/zz_fast.c', 'src/disk_tree.c', 'src/hot_hash.c', 'src/hot_perleaf.c',
           'src/hot_btree.c', 'src/hot_treap.c', 'src/hot_zz.c', 'src/hot_zz_aug.c',
           'src/hot_index.c', 'src/freq_est.c', 'src/cost_ctrl.c', 'src/minisim.c', 'src/ghost.c', 'src/adse.c')

function Compile($srcs, $out, $extra = @()) {
    & gcc @cf @extra @srcs -lm -o $out
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile $out" }
}

Compile @('src/zipzip.c','src/splay.c','src/btree.c','src/bzz.c','tests/test_zipzip.c') build/test_zipzip.exe
Compile @('src/zz_fast.c','src/art.c','tests/test_zz_fast_art.c') build/test_zz_fast_art.exe
Compile ($store + @('tests/test_nstore.c')) build/test_nstore.exe
Compile ($store + @('src/dbt.c','tests/test_dbt.c')) build/test_dbt.exe
Compile ($store + @('src/szz.c','tests/test_szz.c')) build/test_szz.exe
Compile ($store + @('src/szx.c','tests/test_szx.c')) build/test_szx.exe
Compile ($store + @('src/sha256.c','tests/test_cbt.c')) build/test_cbt.exe
Compile ($store + @('src/dbt.c','src/sha256.c','src/cbt.c','src/cdb.c','tests/test_cdb.c')) build/test_cdb.exe
Compile ($store + @('src/szx.c','tests/test_canonical.c')) build/test_canonical.exe
Compile ($store + @('src/dbt.c','src/zz_fast.c','src/zzt.c','tests/test_zzt.c')) build/test_zzt.exe
Compile ($adse + @('tests/test_adse.c')) build/test_adse.exe
Compile ($adse + @('tests/test_hotindex.c')) build/test_hotindex.exe
Compile ($adse + @('src/adse_mt.c','tests/test_adse_mt.c')) build/test_adse_mt.exe @('-pthread')
Compile ($adse + @('bench/bench_hotindex.c')) build/bench_hotindex.exe
Compile ($adse + @('src/zzt.c','bench/bench_adse.c')) build/bench_adse.exe
Compile ($adse + @('src/adse_mt.c','bench/bench_adse_mt.c')) build/bench_adse_mt.exe @('-pthread')
Compile @('tools/oracle_solver.c') build/oracle_solver.exe
Compile ($store + @('src/szz.c','src/szx.c','src/dbt.c','bench/bench_real.c')) build/bench_real.exe
Compile ($store + @('src/szz.c','src/szx.c','src/dbt.c','src/zz_fast.c','src/zzt.c','bench/bench_real_trackA.c')) build/bench_real_trackA.exe
Compile ($store + @('src/dbt.c','src/sha256.c','src/cbt.c','src/cdb.c','bench/bench_cdb.c')) build/bench_cdb.exe
Compile ($mem + @('bench/bench_trackA.c')) build/bench_trackA.exe
Compile @('src/zz_fast.c','src/art.c','src/splay.c','bench/bench_concurrent_trackA.c') build/bench_concurrent_trackA.exe @('-pthread')
Compile @('tools/trace_conv.c') build/trace_conv.exe

Write-Host "=== Running Unit & Differential Tests ==="
./build/test_zipzip.exe;          if ($LASTEXITCODE) { exit 1 }
./build/test_zz_fast_art.exe;     if ($LASTEXITCODE) { exit 1 }
./build/test_nstore.exe;          if ($LASTEXITCODE) { exit 1 }
./build/test_dbt.exe;             if ($LASTEXITCODE) { exit 1 }
./build/test_szz.exe;             if ($LASTEXITCODE) { exit 1 }
./build/test_szx.exe;             if ($LASTEXITCODE) { exit 1 }
./build/test_cbt.exe;             if ($LASTEXITCODE) { exit 1 }
./build/test_canonical.exe 10000; if ($LASTEXITCODE) { exit 1 }
./build/test_hotindex.exe;        if ($LASTEXITCODE) { exit 1 }
./build/test_adse_mt.exe;         if ($LASTEXITCODE) { exit 1 }
./build/oracle_solver.exe --self-test; if ($LASTEXITCODE) { exit 1 }
if (-not $Quick) {
    ./build/test_cdb.exe;         if ($LASTEXITCODE) { exit 1 }
    ./build/test_zzt.exe;         if ($LASTEXITCODE) { exit 1 }
    ./build/test_adse.exe;        if ($LASTEXITCODE) { exit 1 }
}
Write-Host "=== ALL BUILDS & TESTS PASSED ==="
