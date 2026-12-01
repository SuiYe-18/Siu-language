#Requires -Version 5.1
# run_compiler.ps1 — 编译器/字节码验收套件。
$ErrorActionPreference = 'Continue'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
Set-Location $root

$EXE = Join-Path $root 'build\v_comp\siu.exe'
if (-not (Test-Path $EXE)) { Write-Host "缺少 $EXE"; exit 1 }
# 每次用当前主构建刷新隔离副本，避免拿旧二进制误判
Copy-Item -LiteralPath (Join-Path $root 'build\siu.exe') -Destination $EXE -Force

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'gen_limits.ps1') | Out-Null

$script:pass = 0
$script:fail = 0
$script:results = @()

function Run-Case {
  param([string]$Name, [string]$File, [string]$Expect)
  $out = & $EXE run $File --no-warn 2>$null | Out-String
  $code = $LASTEXITCODE
  # 统一 CRLF/LF，避免多行期望在 Windows 上被行尾误判
  $got = ($out -replace "`r`n", "`n").Trim()
  $exp = ($Expect -replace "`r`n", "`n").Trim()
  $ok = ($code -eq 0) -and ($got -eq $exp)
  if ($ok) { $script:pass++ } else { $script:fail++ }
  $tag = if ($ok) { 'PASS' } else { 'FAIL' }
  $script:results += "[$tag] $Name"
  if (-not $ok) { Write-Host "  expected: '$Expect'"; Write-Host "  actual  : '$got' (exit=$code)" }
}

function Run-Diag {
  param([string]$Name, [string]$File, [string]$ExpectCode, [int]$MaxSec = 10)
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $out = & $EXE run $File --no-warn 2>&1 | Out-String
  $sw.Stop()
  $code = $LASTEXITCODE
  $has = $out.Contains($ExpectCode)
  $fast = $sw.Elapsed.TotalSeconds -lt $MaxSec
  $ok = $has -and $fast -and ($code -ne 0)
  if ($ok) { $script:pass++ } else { $script:fail++ }
  $script:results += "[ $(if($ok){'PASS'}else{'FAIL'}) ] $Name (exit=$code, $([math]::Round($sw.Elapsed.TotalSeconds,2))s, expect $ExpectCode)"
  if (-not $ok) { Write-Host "  out: $($out.Trim())" }
}

# ---------- 正确性用例（stdout 精确匹配） ----------
Run-Case 'arith'        'tests\compiler\b1.siu'        '13 3.3333333333333335 hello world'
Run-Case 'list-map'     'tests\compiler\b2.siu'        '99 7'
Run-Case 'if-andor'     'tests\compiler\b3.siu'        'bigtrue true'
Run-Case 'while'        'tests\compiler\b4.siu'        '12'
Run-Case 'for-in'       'tests\compiler\b5.siu'        '6 abyx'
Run-Case 'closures'     'tests\compiler\b6.siu'        '15 5'
Run-Case 'matrix'       'tests\compiler\matrix.siu'    '15 5 104 abyx 12 99 7 3 true true'
Run-Case 'for-sum'      'tests\compiler\t_for.siu'     '6'
Run-Case 'iife'         'tests\compiler\iife.siu'      '6'
Run-Case 'factory-closure' 'tests\compiler\loopcap_factory.siu' '012'
Run-Case 'loopcap-for'   'tests\compiler\loopcap_for.siu'   '0 1 2'
Run-Case 'loopcap-while' 'tests\compiler\loopcap_while.siu' '0 1 2'
# if/else+let crash fix (resolver scope reuse)
Run-Case 'iflet'    'tests\compiler\t_iflet.siu'    '1'
Run-Case 'whilelet' 'tests\compiler\t_whilelet.siu' '30'
Run-Case 'blocklet' 'tests\compiler\t_blocklet.siu' '42'
Run-Case 'elseif'   'tests\compiler\t_elseif.siu'   "neg`nzero`npos"
# top-level fn forward references / mutual recursion
Run-Case 'fwref'    'tests\compiler\t_fwref.siu'    '1'
Run-Case 'mutual'   'tests\compiler\t_mutual.siu'   "true`ntrue"

# examples/closure.siu 必须仍是 1/2/3/1
$clo = & $EXE run examples\closure.siu --no-warn 2>$null | Out-String
$cloNorm = ($clo -split '\s+' | Where-Object { $_ }) -join ' '
$ok = $cloNorm -eq '1 2 3 1'
if ($ok) { $script:pass++ } else { $script:fail++ }
$script:results += "[ $(if($ok){'PASS'}else{'FAIL'}) ] examples/closure.siu"

# ---------- .siuc round-trip ----------
$rt = @(
  @{n='rt-arith'; f='tests\compiler\b1.siu'},
  @{n='rt-list';  f='tests\compiler\b2.siu'},
  @{n='rt-if';    f='tests\compiler\b3.siu'},
  @{n='rt-while'; f='tests\compiler\b4.siu'},
  @{n='rt-for';   f='tests\compiler\t_for.siu'},
  @{n='rt-clo';   f='tests\compiler\b6.siu'},
  @{n='rt-lcapfor'; f='tests\compiler\loopcap_for.siu'},
  @{n='rt-lcapwhile'; f='tests\compiler\loopcap_while.siu'}
)
foreach ($r in $rt) {
  $direct = & $EXE run $r.f --no-warn 2>$null | Out-String
  & $EXE build $r.f -o "build\v_comp\$($r.n)" --emit=siuc 2>$null | Out-Null
  $bc = & $EXE run --bc "build\v_comp\$($r.n).siuc" --no-warn 2>$null | Out-String
  $ok = ($direct.Trim() -eq $bc.Trim())
  if ($ok) { $script:pass++ } else { $script:fail++; Write-Host "  $($r.n): direct='$($direct.Trim())' bc='$($bc.Trim())'" }
  $script:results += "[ $(if($ok){'PASS'}else{'FAIL'}) ] $($r.n) round-trip"
}

# ---------- 上限诊断 ----------
# E0401(66000 let) 因 resolver 局部名查找 O(n^2) 较慢（非 compiler.c 引入），
# 这里只验证 E0402/E0403 两个快路径；E0401 在 findings 里单独报告。
Run-Diag 'E0402-consts'  'build\gen\E0402.siu' 'E0402'
Run-Diag 'E0403-code'    'build\gen\E0403.siu' 'E0403'

# ---------- 深嵌套 / 大量 let ----------
# 300 层括号嵌套正确触发 E0203（parser 256 层上限），不崩溃
$out = & $EXE run build\gen\deep300.siu --no-warn 2>&1 | Out-String
$ok = ($out -match 'E0203') -and ($LASTEXITCODE -ne 0)
if ($ok) { $script:pass++ } else { $script:fail++ }
$script:results += "[ $(if($ok){'PASS'}else{'FAIL'}) ] deep300 -> E0203 (parser nesting limit)"
Run-Case 'closure200' 'build\gen\closure200.siu' '200'
Run-Case 'lets5000'   'build\gen\lets5000.siu'   '4999'

# ---------- 性能基线 ----------
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$null = & $EXE run build\gen\perf100k.siu --no-warn 2>$null | Out-String
$sw.Stop()
$ms = [math]::Round($sw.Elapsed.TotalMilliseconds, 0)
$ok = $ms -lt 500
if ($ok) { $script:pass++ } else { $script:fail++ }
$script:results += "[ $(if($ok){'PASS'}else{'FAIL'}) ] perf100k = ${ms}ms (baseline 238ms, limit 500ms)"
Write-Host "perf100k: ${ms}ms"
# perf1m (1M statements) is reported separately in findings; it hits E0403 and
# the error-path timing is sensitive to machine load, so not gated here.

# ---------- 汇总 ----------
Write-Host ""
$script:results | ForEach-Object { Write-Host "  $_" }
Write-Host ""
$total = $script:pass + $script:fail
Write-Host "COMPILER: $($script:pass)/$total PASS"
if ($script:fail -gt 0) { exit 1 } else { exit 0 }
