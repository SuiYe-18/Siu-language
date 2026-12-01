# tests/run_suite.ps1 —— 跑通 tests/suite/*.siu，汇总 PASS/FAIL
# 用法：powershell -ExecutionPolicy Bypass -File tests\run_suite.ps1
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)   # 切到 D:\Siu

$exe = "build\siu_suite.exe"
if (-not (Test-Path $exe)) { $exe = "build\siu.exe" }
if (-not (Test-Path $exe)) { Write-Host "找不到 build\siu_suite.exe 或 build\siu.exe"; exit 1 }

$suiteDir = "tests\suite"
$outFile  = "build\suite_run.txt"
$stdinFile = "build\_suite_stdin.txt"
# 准备 io.siu 的 stdin
"ABC`nDEF`n" | Out-File -FilePath $stdinFile -Encoding ASCII -NoNewline
# E1 regression: Chinese env var must come back as UTF-8 (W API + CP_UTF8)
# Build the value from code points so this .ps1 stays pure ASCII (PS5.1 no-BOM = GBK).
$env:SIU_ZH_TEST = [char]0x4F60 + [char]0x597D + [char]0x4E16 + [char]0x754C

# 套件用例把临时文件写到 build\suite_tmp\ 下，但没有任何用例负责创建这个基础目录，
# 一旦该目录被清理（例如干净重建后）就会整片报 E0603 路径不存在。
# 这里显式前置创建，使套件自给自足；这不是放宽任何断言。
New-Item -ItemType Directory -Force build\suite_tmp | Out-Null

$files = Get-ChildItem -Path $suiteDir -Filter "*.siu" | Sort-Object Name

$pass = 0
$fail = 0
$failList = @()

"=== Siu suite run @ $(Get-Date -Format o) ===" | Out-File -FilePath $outFile -Encoding UTF8

foreach ($f in $files) {
    $name = $f.Name
    $tempOut = "build\_suite_one.txt"
    if ($name -eq "io.siu") {
        # 用 cmd 的 < 重定向喂 stdin
        & cmd /c "`"$exe`" run --no-warn `"$($f.FullName)`" < `"$stdinFile`" > `"$tempOut`" 2>&1"
    } else {
        & cmd /c "`"$exe`" run --no-warn `"$($f.FullName)`" > `"$tempOut`" 2>&1"
    }
    $code = $LASTEXITCODE
    $content = Get-Content $tempOut -Raw -Encoding UTF8
    if ($null -eq $content) { $content = "" }

    "=== $name exit=$code ===" | Out-File -FilePath $outFile -Encoding UTF8
    $lines = Get-Content $tempOut -Encoding UTF8
    $lines | Select-Object -First 20 | Out-File -FilePath $outFile -Encoding UTF8
    "" | Out-File -FilePath $outFile -Encoding UTF8

    $badExit = ($code -ne 0)
    $hasFail = ($content -match "FAIL")
    $hasErr  = ($content -match "error\[SIU")
    if ($badExit -or $hasFail -or $hasErr) {
        $fail++
        $reason = @()
        if ($badExit) { $reason += "exit=$code" }
        if ($hasFail) { $reason += "output contains FAIL" }
        if ($hasErr)  { $reason += "output contains SIU error" }
        $failList += "$name ($($reason -join ', '))"
        Write-Host "FAIL  $name  ($($reason -join ', '))"
    } else {
        $pass++
        Write-Host "PASS  $name"
    }
}

# --- 外部字节比对：fs.write_bytes 写的 wb.bin 必须逐字节一致 ---
$wbPath = "build\suite_tmp\wb.bin"
$wbExpected = @(0x00, 0x48, 0x80, 0xFF, 0x0A, 0xC3)
$wbOk = $false
$wbDetail = ""
if (Test-Path $wbPath) {
    $wbActual = [IO.File]::ReadAllBytes((Resolve-Path $wbPath).Path)
    if ($wbActual.Length -eq $wbExpected.Length) {
        $mismatch = -1
        for ($i = 0; $i -lt $wbExpected.Length; $i++) {
            if ($wbActual[$i] -ne $wbExpected[$i]) { $mismatch = $i; break }
        }
        if ($mismatch -lt 0) {
            $wbOk = $true
            $wbDetail = "wb.bin bytes=[$(($wbActual | ForEach-Object { $_.ToString('X2') }) -join ' ')] match expected"
        } else {
            $wbDetail = "wb.bin mismatch at byte[$($mismatch)]: got 0x$($wbActual[$mismatch].ToString('X2')) want 0x$($wbExpected[$mismatch].ToString('X2'))"
        }
    } else {
        $wbDetail = "wb.bin length=$($wbActual.Length) want=$($wbExpected.Length)"
    }
} else {
    $wbDetail = "wb.bin missing (fs.write_bytes 未写出)"
}
Write-Host ("WRITE_BYTES: " + $(if($wbOk){'PASS'}else{'FAIL'}) + " - " + $wbDetail)
"WRITE_BYTES: $(if($wbOk){'PASS'}else{'FAIL'}) - $wbDetail" | Out-File -FilePath $outFile -Encoding UTF8
if (-not $wbOk) {
    $fail++
    $failList += "write_bytes byte-compare ($wbDetail)"
}
# 用完即删，避免污染下一次
Remove-Item $wbPath -Force -ErrorAction SilentlyContinue

# --- 套件直接调用 stdlib 函数覆盖统计（读 build/stdlib_manifest.json）---
$called = New-Object System.Collections.Generic.HashSet[string]
$regPath = "build\stdlib_manifest.json"
$totalFn = 0
if (Test-Path $regPath) {
    $reg = Get-Content $regPath -Raw -Encoding UTF8 | ConvertFrom-Json
    $totalFn = $reg.functions.Count
    $allSuite = (Get-ChildItem 'tests\suite\*.siu' | ForEach-Object { Get-Content $_.FullName -Raw -Encoding UTF8 }) -join "`n"
    foreach ($fn in $reg.functions) {
        $pat = $fn.module + '\.' + $fn.name + '\s*\('
        if ($allSuite -match $pat) { [void]$called.Add($fn.module + '.' + $fn.name) }
    }
}
$covLine = "CALLED: $($called.Count)/$totalFn stdlib functions directly invoked by suite"
Write-Host $covLine
$covLine | Out-File -FilePath $outFile -Encoding UTF8
if ($totalFn -gt 0 -and $called.Count -lt $totalFn) {
    $missing = $reg.functions | Where-Object { -not $called.Contains($_.module + '.' + $_.name) } | ForEach-Object { "$($_.module).$($_.name)" }
    Write-Host "MISSING ($($missing.Count)): $($missing -join ', ')"
    "MISSING ($($missing.Count)): $($missing -join ', ')" | Out-File -FilePath $outFile -Encoding UTF8
    $fail++
    $failList += "suite coverage $($called.Count)/$totalFn"
}

$total = $files.Count
Write-Host ""
Write-Host "SUITE: $pass/$total PASS"
"SUITE: $pass/$total PASS" | Out-File -FilePath $outFile -Encoding UTF8
if ($failList.Count -gt 0) {
    Write-Host ""
    Write-Host "Failed files:"
    $failList | ForEach-Object { Write-Host "  - $_" }
    exit 1
}
exit 0
