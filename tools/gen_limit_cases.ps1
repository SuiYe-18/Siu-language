#Requires -Version 5.1
# gen_limit_cases.ps1 —— 生成 E0402 / E0403 两个诊断用例的巨型源文件。
#
#   E0403.siu : 1,100,001 行（1 行 let + 110 万行 x = x + 1）。
#               常量去重后只有 1 个（整数 1），但每条语句 4 条指令，
#               指令数很快突破 SIU_MAX_CODE(1,048,575) → 触发 E0403。
#
#   E0402.siu : 单个超长 list 字面量 [1,2,3,...,1100000]，
#               去重后有 1,100,000 个不同整数常量。
#               实测顺序：每条常量都要配一条 OP_CONST 指令，
#               因此指令上限 E0403 先触发；随后常量继续累加，
#               在常量数突破 SIU_MAX_CONSTANTS(1,048,576) 时 E0402 也会出现。
#               两个码都会出现在输出里（run_diag 只 grep 期望码）。
#
# 体积（UTF-8 无 BOM）：
#   E0403.siu ≈ 13.2 MB（110 万行 × 12 字节）
#   E0402.siu ≈ 8.6 MB （110 万个整数 + 逗号）
# 都远小于 SIU_MAX_SOURCE_BYTES(64 MB)。
#
# 用法：  powershell -File tools\gen_limit_cases.ps1

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)   # D:\Siu

$utf8 = New-Object System.Text.UTF8Encoding($false)

# ---- E0403: 110 万行 x = x + 1 ----
$e0403 = 'tests\cases\diag\E0403.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($e0403, [System.IO.FileMode]::Create), $utf8)
try {
    $sw.WriteLine('let x = 0')
    for ($i = 0; $i -lt 1100000; $i++) { $sw.WriteLine('x = x + 1') }
} finally { $sw.Close() }
Write-Host ("E0403.siu written: {0:N0} bytes" -f (Get-Item $e0403).Length)

# ---- E0402: 超长 list 字面量，110 万个不同整数 ----
$e0402 = 'tests\cases\diag\E0402.siu'
$sw = New-Object System.IO.StreamWriter([System.IO.File]::Open($e0402, [System.IO.FileMode]::Create), $utf8)
try {
    $sw.Write('[')
    for ($i = 1; $i -le 1100000; $i++) {
        if ($i -gt 1) { $sw.Write(',') }
        $sw.Write($i)
    }
    $sw.WriteLine(']')
} finally { $sw.Close() }
Write-Host ("E0402.siu written: {0:N0} bytes" -f (Get-Item $e0402).Length)
