# scripts/ci-smoke.ps1 - small deterministic checks for CI.
$ErrorActionPreference = "Continue"
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root

$exe = "build\siu.exe"
if (-not (Test-Path $exe)) { throw "missing $exe" }

$script:failed = 0

function Invoke-Siu {
    param([string[]]$Arguments)
    $out = & $exe @Arguments 2>&1 | Out-String
    return @{ code = $LASTEXITCODE; out = $out }
}

function Check {
    param([string]$Name, [bool]$Ok, [string]$Detail)
    if ($Ok) {
        Write-Host "PASS  $Name"
    } else {
        Write-Host "FAIL  $Name  ($Detail)"
        $script:failed++
    }
}

$r = Invoke-Siu @("examples\fizzbuzz.siu")
Check "fizzbuzz runs" ($r.code -eq 0 -and $r.out -match "Fizz") "exit=$($r.code)"

$r = Invoke-Siu @("examples\tour.siu")
Check "tour runs" ($r.code -eq 0 -and $r.out -match "native tour") "exit=$($r.code)"

$r = Invoke-Siu @("examples\wordfreq.siu")
Check "wordfreq runs" ($r.code -eq 0 -and $r.out -match "distinct") "exit=$($r.code)"

$r = Invoke-Siu @("examples\calc.siu", "-check")
Check "type check" ($r.code -eq 0 -and $r.out -match "check passed") "exit=$($r.code)"

$r = Invoke-Siu @("-stdlib")
Check "stdlib listing" ($r.code -eq 0 -and $r.out -match "189 functions") "exit=$($r.code)"

$bad = "build\ci_bad.siu"
Set-Content -LiteralPath $bad -Value 'fn main() { let x = 1 + "a" }' -Encoding UTF8
$r = Invoke-Siu @($bad, "-check", "--json")
Check "json diagnostics" ($r.code -eq 65 -and $r.out -match '"schema_version":1' -and $r.out -match 'SIU-E0501') "exit=$($r.code)"
Remove-Item -LiteralPath $bad -Force -ErrorAction SilentlyContinue

if ($script:failed -gt 0) {
    Write-Host ""
    Write-Host "SMOKE: $($script:failed) failed"
    exit 1
}

Write-Host ""
Write-Host "SMOKE: 6/6 PASS"
exit 0
