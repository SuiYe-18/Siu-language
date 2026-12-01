# run_capability.ps1 -- execute probes for each SH entry.
#  - stage1 (S1a..S1d) "已有"      : expect exit code 0
#  - stage1 (S1a..S1d) "部分"/"缺口": expect exit code != 0 (proves the gap is real)
#  - stage2 (S2) "缺口"            : 登记缺口；运行探针并预期非零，但单独计账，
#                                    不计入 stage1 成败（SH-25 之类不阻塞本轮）
# Prints a per-line PASS/FAIL and a final tally split by stage.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tests\selfhost\run_capability.ps1
$ErrorActionPreference = 'Continue'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here '..\..')).Path
$exe  = Join-Path $root 'build\siu.exe'
$map  = Get-Content -Raw -Encoding UTF8 (Join-Path $here 'capability_map.json') | ConvertFrom-Json

$s1Pass = 0; $s1Fail = 0; $s1Ok = 0; $s1Gap = 0
$s2Pass = 0; $s2Fail = 0; $s2Gap = 0

foreach ($e in $map) {
    # verify field is a shell fragment like "build\siu.exe run tests\selfhost\cases\sh01_read.siu"
    # We extract the .siu path and run it directly, so we control cwd.
    $case = $null
    if ($e.verify -match 'cases\\(sh\d+_[A-Za-z_]+\.siu)') {
        $case = $Matches[1]
    } else {
        Write-Host "?? $($e.id) cannot extract case from: $($e.verify)"
        if ($e.stage -eq 'S2') { $s2Fail++ } else { $s1Fail++ }
        continue
    }
    $siuPath = Join-Path $here "cases\$case"

    Push-Location $root
    $out = & $exe run $siuPath 2>&1 | Out-String
    $code = $LASTEXITCODE
    Pop-Location

    $isStage2 = ($e.stage -eq 'S2')

    if ($e.state -eq '已有') {
        if ($isStage2) { Write-Host "?? $($e.id) stage=S2 不应标已有"; $s2Fail++; continue }
        $s1Ok++
        if ($code -eq 0) {
            $s1Pass++
            $first = ($out -split "`n" | Where-Object { $_ -ne '' } | Select-Object -First 1)
            Write-Host ("PASS  $($e.id) [已有] exit=0  :: $first")
        } else {
            $s1Fail++
            Write-Host ("FAIL  $($e.id) [已有] expected exit=0, got $code")
            Write-Host ($out.Trim())
        }
    } else {
        # 部分 / 缺口：预期非零
        if ($isStage2) { $s2Gap++ } else { $s1Gap++ }
        if ($code -ne 0) {
            if ($isStage2) { $s2Pass++ } else { $s1Pass++ }
            $tag = if ($isStage2) { "$($e.state)/S2" } else { $e.state }
            $first = ($out -split "`n" | Where-Object { $_ -ne '' } | Select-Object -First 1)
            Write-Host ("PASS  $($e.id) [$tag] confirmed gap exit=$code :: $first")
        } else {
            if ($isStage2) { $s2Fail++ } else { $s1Fail++ }
            Write-Host ("FAIL  $($e.id) [$($e.state)] expected non-zero exit (gap), got 0 -- gap may have been filled")
        }
    }
}

Write-Host ""
Write-Host ("TOTAL stage1: {0}/{1} probes consistent (expected-ok={2}, expected-gap={3})" -f $s1Pass, ($s1Pass+$s1Fail), $s1Ok, $s1Gap)
Write-Host ("TOTAL stage2: {0}/{1} probes consistent (expected-gap={2})" -f $s2Pass, ($s2Pass+$s2Fail), $s2Gap)
Write-Host ("SELFHOST: {0}/{1} 已有 (stage1 hard gaps: {2}) / stage2 gap: {3}" -f $s1Ok, ($s1Ok+$s1Gap), $s1Gap, $s2Gap)

if (($s1Fail + $s2Fail) -eq 0) { exit 0 } else { exit 1 }
