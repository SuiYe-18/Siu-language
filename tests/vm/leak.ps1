# tests/vm/leak.ps1 -- memory leak check via the -DSIU_MEM_STATS build (build\v_mem\siu.exe)
# Runs 12 typical programs and prints the SIU_MEM_STATS line for each.
# PASS: live blocks are a small constant and do NOT grow with workload (see scaling proof).
$ErrorActionPreference = "Continue"
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
Set-Location $root

$exe = Join-Path $root "build\v_mem\siu.exe"
if (-not (Test-Path $exe)) { Write-Host "missing $exe"; exit 1 }

$progs = @(
    "examples\closure.siu",
    "examples\listmap.siu",
    "tests\vm\cl1_counter.siu",
    "tests\vm\cl4_byref.siu",
    "tests\vm\cl8_hof.siu",
    "tests\vm\push_read.siu",
    "tests\vm\instr_smoke.siu",
    "tests\vm\perf_loop.siu",
    "tests\vm\perf_list.siu",
    "tests\vm\perf_map.siu",
    "tests\vm\t1_printloop.siu",
    "tests\vm\t2_push.siu"
)

$tmpErr = Join-Path $root "build\_leak_err.txt"
"{0,-28} {1,-12} {2,-12} {3,-8} {4}" -f "program", "allocs", "frees", "live", "exit"
"{0,-28} {1,-12} {2,-12} {3,-8} {4}" -f "-------", "------", "-----", "----", "----"
foreach ($p in $progs) {
    if (Test-Path $tmpErr) { Remove-Item $tmpErr -Force }
    & cmd /c "`"$exe`" run `"$p`" >NUL 2>`"$tmpErr`"" | Out-Null
    $code = $LASTEXITCODE
    $txt = ""
    if (Test-Path $tmpErr) { $txt = (Get-Content $tmpErr -Raw) }
    $a="";$f="";$l=""
    if ($txt -match 'allocs=(\d+)\s+frees=(\d+)\s+live=(\d+)') {
        $a=$Matches[1]; $f=$Matches[2]; $l=$Matches[3]
    }
    "{0,-28} {1,-12} {2,-12} {3,-8} {4}" -f (Split-Path $p -Leaf), $a, $f, $l, $code
}

Write-Host ""
Write-Host "Scaling proof (live must stay ~constant as work grows 100x):"
foreach ($n in 100,1000,10000) {
    $code = "for i in range(0, $n) {`n  let s = `"v`" .. str(i)`n}`nprintln(`"done`")"
    $tmp = Join-Path $root "build\_scale.siu"
    Set-Content -Path $tmp -Value $code -Encoding UTF8
    if (Test-Path $tmpErr) { Remove-Item $tmpErr -Force }
    & cmd /c "`"$exe`" run `"$tmp`" >NUL 2>`"$tmpErr`"" | Out-Null
    $txt = (Get-Content $tmpErr -Raw)
    if ($txt -match 'live=(\d+)') { Write-Host ("  n={0,-6} live={1}" -f $n, $Matches[1]) }
}
