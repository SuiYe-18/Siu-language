# tests/vm/run_vm.ps1 -- VM / closure / memory / boundary acceptance suite
# Usage: powershell -ExecutionPolicy Bypass -File tests\vm\run_vm.ps1
# Writes build\vm_run.txt (commands + output); prints VM: N/N PASS at the end.
$ErrorActionPreference = "Continue"
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent   # D:\Siu
Set-Location $root

$exe = Join-Path $root "build\v_vm\siu.exe"
if (-not (Test-Path $exe)) { Write-Host "missing $exe (build_variant.bat vm first)"; exit 1 }

$log = Join-Path $root "build\vm_run.txt"
"=== Siu VM suite run @ $(Get-Date -Format o) ===" | Out-File -FilePath $log -Encoding UTF8

# Each case: file, expected exit code, comma-separated substrings that stdout MUST contain,
#             error code substring that stderr MUST contain (empty = no error expected)
$cases = @(
    @{f="examples\closure.siu";         exit=0; out="1,2,3,1";            err=""},
    @{f="examples\listmap.siu";         exit=0; out="sorted = [1, 1, 2, 3]"; err=""},
    @{f="tests\vm\cl1_counter.siu";     exit=0; out="1,2,1,3,2,1";        err=""},
    @{f="tests\vm\cl2_loopcap.siu";     exit=0; out="0,1,2";              err=""},
    @{f="tests\vm\cl3_nested.siu";      exit=0; out="3";                  err=""},
    @{f="tests\vm\cl4_byref.siu";       exit=0; out="20";                 err=""},
    @{f="tests\vm\cl5_escape.siu";      exit=0; out="outer-escaped";      err=""},
    @{f="tests\vm\cl6_recur.siu";       exit=0; out="55";                 err=""},
    @{f="tests\vm\cl7_reassign.siu";    exit=0; out="1,99";               err=""},
    @{f="tests\vm\cl8_hof.siu";         exit=0; out="42,22";              err=""},
    @{f="tests\vm\push_read.siu";       exit=0; out="v0,v4,5";            err=""},
    @{f="tests\vm\instr_smoke.siu";     exit=0; out="big,14,n=10";        err=""},
    @{f="tests\vm\depth_ok.siu";        exit=0; out="ok";                 err=""},
    @{f="tests\vm\perf_fib.siu";        exit=0; out="832040";             err=""},
    @{f="tests\vm\perf_loop.siu";       exit=0; out="4999950000";         err=""},
    @{f="tests\vm\perf_list.siu";       exit=0; out="100000,4999950000";  err=""},
    @{f="tests\vm\perf_map.siu";        exit=0; out="100000,4999950000";  err=""},
    @{f="tests\vm\load_200k.siu";       exit=0; out="200000,19999900000"; err=""},
    @{f="tests\vm\depth_err.siu";       exit=70; out=""; err="E0516"},
    @{f="tests\vm\err_bool.siu";        exit=70; out=""; err="E0510"},
    @{f="tests\vm\err_callnonfn.siu";   exit=70; out=""; err="E0505"},
    @{f="tests\vm\err_arity.siu";       exit=70; out=""; err="E0506"},
    @{f="tests\vm\err_divzero.siu";     exit=70; out=""; err="E0502"},
    @{f="tests\vm\err_overflow.siu";    exit=70; out=""; err="E0511"},
    @{f="tests\vm\err_index.siu";       exit=70; out=""; err="E0503"},
    @{f="tests\vm\err_mapkey.siu";      exit=70; out=""; err="E0504"},
    @{f="tests\vm\err_nilfield.siu";    exit=70; out=""; err="E0514"},
    @{f="tests\vm\err_strindexset.siu"; exit=70; out=""; err="E0512"},
    @{f="tests\vm\err_iter.siu";        exit=70; out=""; err="E0513"}
)

$pass = 0; $fail = 0; $failList = @()
$tmpOut = Join-Path $root "build\_vm_out.txt"; $tmpErr = Join-Path $root "build\_vm_err.txt"

foreach ($c in $cases) {
    $f = $c.f
    & $exe run $f 1>$tmpOut 2>$tmpErr
    $code = $LASTEXITCODE
    $out = (Get-Content $tmpOut -Raw -Encoding UTF8)
    $err = (Get-Content $tmpErr -Raw -Encoding UTF8)
    if ($null -eq $out) { $out = "" }
    if ($null -eq $err) { $err = "" }

    $ok = ($code -eq $c.exit)
    $reason = @()
    if (-not $ok) { $reason += "exit=$code want=$($c.exit)" }
    if ($ok -and $c.out -ne "") {
        foreach ($need in $c.out.Split(",")) {
            if (-not $out.Contains($need)) { $ok = $false; $reason += "stdout missing '$need'" }
        }
    }
    if ($ok -and $c.err -ne "") {
        if (-not $err.Contains($c.err)) { $ok = $false; $reason += "stderr missing '$($c.err)'" }
    }

    "=== $f exit=$code ===" | Out-File -FilePath $log -Encoding UTF8 -Append
    $out.Trim() | Out-File -FilePath $log -Encoding UTF8 -Append
    if ($err.Trim()) { $err.Trim() | Out-File -FilePath $log -Encoding UTF8 -Append }
    "" | Out-File -FilePath $log -Encoding UTF8 -Append

    if ($ok) { $pass++; Write-Host "PASS  $f" }
    else { $fail++; $failList += "$f ($($reason -join '; '))"; Write-Host "FAIL  $f ($($reason -join '; '))" }
}

# err_maxsteps needs --max-steps=100
& $exe run --max-steps=100 tests\vm\err_maxsteps.siu 1>$tmpOut 2>$tmpErr
$code = $LASTEXITCODE
$err = (Get-Content $tmpErr -Raw -Encoding UTF8)
"=== tests\vm\err_maxsteps.siu --max-steps=100 exit=$code ===" | Out-File -FilePath $log -Encoding UTF8 -Append
$err.Trim() | Out-File -FilePath $log -Encoding UTF8 -Append
if ($code -eq 70 -and $err.Contains("E0519")) { $pass++; Write-Host "PASS  err_maxsteps (E0519)" }
else { $fail++; $failList += "err_maxsteps"; Write-Host "FAIL  err_maxsteps exit=$code" }

$total = $pass + $fail
Write-Host ""
Write-Host "VM: $pass/$total PASS"
"VM: $pass/$total PASS" | Out-File -FilePath $log -Encoding UTF8 -Append
if ($failList.Count -gt 0) { "" | Out-File -FilePath $log -Encoding UTF8 -Append; $failList | ForEach-Object { "FAIL $_" | Out-File -FilePath $log -Encoding UTF8 -Append } }
if ($fail -gt 0) { exit 1 }
exit 0
