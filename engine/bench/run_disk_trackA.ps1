$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force -Path engine/build/disk_scratch | Out-Null
New-Item -ItemType Directory -Force -Path engine/results | Out-Null

$env:SZX_KAPPA = "8"
$bin = ".\engine\build\bench_real_trackA.exe"
$csv = "engine/results/trackA_disk.csv"
if (Test-Path $csv) { Remove-Item $csv -Force }

$lg = 20
$vs = 100
$btBase = "engine/build/disk_scratch/L20_btree"
$szxBase = "engine/build/disk_scratch/L20_szx5"

if (-not (Test-Path "$btBase.db")) {
    Write-Host "Loading L20 btree (1M keys, 100B values)..."
    & $bin load btree $lg $vs $btBase
}
if (-not (Test-Path "$szxBase.db")) {
    Write-Host "Loading L20 szx5 (1M keys, 100B values)..."
    & $bin load szx $lg $vs $szxBase
}

$warm = 30000
$ops = 80000
$budgets = @(2, 5, 20)
$workloads = @("ycsb-a", "ycsb-b", "hotspot", "uniform")

foreach ($pct in $budgets) {
    foreach ($wl in $workloads) {
        Write-Host "`n=== Budget $pct% | Workload $wl ==="
        & $bin run btreep  $lg $vs $btBase  $pct $wl $warm $ops $csv 0.75 0.1 64 250000
        & $bin run twotree $lg $vs $btBase  $pct $wl $warm $ops $csv 0.75 0.1 64 250000
        & $bin run szxp    $lg $vs $szxBase $pct $wl $warm $ops $csv 0.75 0.1 64 250000
        & $bin run zzt     $lg $vs $btBase  $pct $wl $warm $ops $csv 0.75 0.1 64 250000
    }
}

# Clean up scratch _run files
Remove-Item -Force -ErrorAction SilentlyContinue engine/build/disk_scratch/*_run.*
Write-Host "`nDisk benchmark complete! Saved to $csv"
