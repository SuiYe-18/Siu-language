# tests/run_syntax.ps1 —— parser/AST 一致性核对
# 正例 tests\syntax\*.siu：siu run 退出 0 且无 error / 断言失败
# 反例 tests\syntax\bad\*.siu：头部注释 EXPECT: SIU-Exxxx EXIT: NN，
#   siu check --json 必须命中该码且退出码 == NN
# 用法：
#   powershell -ExecutionPolicy Bypass -File tests\run_syntax.ps1
#   SIU_EXE=build\v_parse\siu.exe powershell -ExecutionPolicy Bypass -File tests\run_syntax.ps1
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)   # -> D:\Siu

$exe = $env:SIU_EXE
if (-not $exe) { $exe = "build\siu.exe" }
if (-not (Test-Path $exe)) { Write-Host "找不到 siu 可执行文件：$exe"; exit 1 }
Write-Host "使用解释器：$exe"

$pass = 0
$fail = 0
$failList = @()

# ---------- 正例 ----------
$posDir = "tests\syntax"
$pos = Get-ChildItem -Path $posDir -Filter "*.siu" -File | Sort-Object Name
foreach ($f in $pos) {
    & cmd /c "`"$exe`" run --no-warn `"$($f.FullName)`" > build\_syn_pos.txt 2>&1"
    $code = $LASTEXITCODE
    $ct = Get-Content build\_syn_pos.txt -Raw -Encoding UTF8
    if ($null -eq $ct) { $ct = "" }
    $bad = ($code -ne 0) -or ($ct -match "error\[SIU") -or ($ct -match "断言失败") -or ($ct -match "FAIL")
    if ($bad) {
        $fail++
        $failList += "POS $($f.Name) (exit=$code)"
        Write-Host "FAIL  POS $($f.Name) exit=$code"
    } else {
        $pass++
        Write-Host "PASS  POS $($f.Name)"
    }
}

# ---------- 反例 ----------
$badDir = "tests\syntax\bad"
$neg = Get-ChildItem -Path $badDir -Filter "*.siu" -File | Sort-Object Name
foreach ($f in $neg) {
    $head = Get-Content $f.FullName -TotalCount 3 -Encoding UTF8
    $expect = ($head -join " ")
    $codeMatch = [regex]::Match($expect, "SIU-E\d+")
    $exitMatch = [regex]::Match($expect, "EXIT:\s*(\d+)")
    if (-not $codeMatch.Success -or -not $exitMatch.Success) {
        $fail++
        $failList += "NEG $($f.Name) (头部缺 EXPECT/EXIT)"
        Write-Host "FAIL  NEG $($f.Name) 头部注释缺 EXPECT/EXIT"
        continue
    }
    $wantCode = $codeMatch.Value
    $wantExit = [int]$exitMatch.Groups[1].Value

    & cmd /c "`"$exe`" check --json `"$($f.FullName)`" > build\_syn_neg.txt 2>&1"
    $code = $LASTEXITCODE
    $ct = Get-Content build\_syn_neg.txt -Raw -Encoding UTF8
    if ($null -eq $ct) { $ct = "" }

    $codeHit = $ct -match [regex]::Escape($wantCode)
    $exitOk  = ($code -eq $wantExit)
    if ($codeHit -and $exitOk) {
        $pass++
        Write-Host "PASS  NEG $($f.Name) ($wantCode, exit=$code)"
    } else {
        $fail++
        $reason = @()
        if (-not $codeHit) { $reason += "未命中 $wantCode" }
        if (-not $exitOk)  { $reason += "exit=$code(期望$wantExit)" }
        $failList += "NEG $($f.Name) ($($reason -join ', '))"
        Write-Host "FAIL  NEG $($f.Name) ($($reason -join ', '))"
    }
}

$total = $pass + $fail
Write-Host ""
Write-Host "SYNTAX: $pass/$total PASS"
if ($fail -gt 0) {
    Write-Host ""
    Write-Host "失败用例："
    $failList | ForEach-Object { Write-Host "  - $_" }
    exit 1
}
exit 0
