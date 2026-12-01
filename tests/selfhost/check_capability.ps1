# check_capability.ps1 -- validate tests/selfhost/capability_map.json against tests/manifest.json
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File tests\selfhost\check_capability.ps1
# Exit 0 = all consistent; non-zero = mismatch.
$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here '..\..')).Path
$mapPath = Join-Path $here 'capability_map.json'
$manPath = Join-Path $root 'tests\manifest.json'

$map = Get-Content -Raw -Encoding UTF8 $mapPath | ConvertFrom-Json
$man = Get-Content -Raw -Encoding UTF8 $manPath | ConvertFrom-Json

# Index manifest by doc_row
$byRow = @{}
foreach ($m in $man) { $byRow[[int]$m.doc_row] = $m }

$ids = @{}
$problems = 0
$n = $map.Count

# stage1 = S1a/S1b/S1c/S1d；stage2 = S2（登记缺口，不计入 stage1 硬缺口）
$stage1Done = 0
$stage1Gap  = 0
$stage2Gap  = 0

foreach ($e in $map) {
    # id unique
    if ($ids.ContainsKey($e.id)) {
        Write-Host "DUP_ID: $($e.id)"
        $problems++
    }
    $ids[$e.id] = $true

    # required fields
    foreach ($f in 'id','need','closest','state','missing','stage','verify') {
        if (-not $e.PSObject.Properties.Name.Contains($f)) {
            Write-Host "MISSING_FIELD: $($e.id) .$f"
            $problems++
        }
    }

    # state enum
    if (@('已有','部分','缺口') -notcontains $e.state) {
        Write-Host "BAD_STATE: $($e.id) = $($e.state)"
        $problems++
    }

    # stage enum: S1a..S1d 是 stage1；S2 是 stage2 登记缺口
    if (@('S1a','S1b','S1c','S1d','S2') -notcontains $e.stage) {
        Write-Host "BAD_STAGE: $($e.id) = $($e.stage)"
        $problems++
    }

    # 分阶段账目
    if ($e.stage -eq 'S2') {
        if ($e.state -ne '缺口') {
            Write-Host "S2_MUST_BE_GAP: $($e.id) stage=S2 但 state=$($e.state)"
            $problems++
        }
        $stage2Gap++
    } else {
        if ($e.state -eq '已有') { $stage1Done++ } else { $stage1Gap++ }
    }

    # closest.doc_row:
    #   - 0 + module=="lang" : 语言内建（运算符/关键字），无 manifest 行，跳过 manifest 比对
    #   - 否则必须在 1..146 且与 manifest 一致
    $row = [int]$e.closest.doc_row
    if ($row -eq 0 -and $e.closest.module -eq 'lang') {
        continue
    }
    if ($row -lt 1 -or $row -gt 146) {
        Write-Host "ROW_OUT_OF_RANGE: $($e.id) doc_row=$row"
        $problems++
        continue
    }
    if (-not $byRow.ContainsKey($row)) {
        Write-Host "ROW_NOT_IN_MANIFEST: $($e.id) doc_row=$row"
        $problems++
        continue
    }
    $m = $byRow[$row]
    if ($m.module -ne $e.closest.module -or $m.name -ne $e.closest.name) {
        Write-Host "MISMATCH: $($e.id) closest=$($e.closest.module).$($e.closest.name) but manifest[$row]=$($m.module).$($m.name)"
        $problems++
    }
}

if ($problems -eq 0) {
    Write-Host ("SELFHOST: {0}/{1} CONSISTENT" -f $n, $n)
    Write-Host ("SELFHOST: {0}/{1} 已有 (stage1 hard gaps: {2}) / stage2 gap: {3}" -f $stage1Done, ($stage1Done+$stage1Gap), $stage1Gap, $stage2Gap)
    exit 0
} else {
    Write-Host ("SELFHOST: {0}/{1} INCONSISTENT ({2} problems)" -f ($n - $problems), $n, $problems)
    exit 1
}
