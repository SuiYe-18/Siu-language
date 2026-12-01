# th_smoke.ps1 — harness 包真测试运行器
#
# 流程：
#   A. tools\build_variant.bat th test-hooks  产出 build\v_th\*.o
#   B. gcc -c tests\harness_test.c           产出 build\v_th\harness_test.o
#   C. gcc 链接 build\v_th\ 下除 main.o 外的全部对象 + harness_test.o
#      → build\harness\harness_test.exe（带 -Wl,-Map 证据）
#   D. 运行 harness_test.exe，断言退出码 == 0
#   E. 落盘三种证据：nm 符号表、链接命令原文、bytecode.c 中 E0801-E0804 行号
#
# 任何一步失败：立即写日志并以非零码退出，不静默跳过。

$ErrorActionPreference = 'Stop'
$root = 'D:\Siu'
$outDir = Join-Path $root 'build\harness'
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }

$logPath = Join-Path $root 'build\th_smoke.txt'
$lines = New-Object System.Collections.Generic.List[string]
function Log($s) { $lines.Add($s); Write-Output $s }

Log ''
Log '================ harness 真测试冒烟 ================'
Log ("start=" + (Get-Date -Format 'yyyy-MM-ddTHH:mm:ss'))

Push-Location $root
try {

  # ---------- A. 构建 v_th 对象 ----------
  Log ''
  Log '--- A: tools\build_variant.bat th test-hooks ---'
  $buildLog = Join-Path $root 'build\build_th.txt'
  & cmd /c "tools\build_variant.bat th test-hooks > `"$buildLog`" 2>&1"
  $rcA = $LASTEXITCODE
  Log ("cmd: tools\build_variant.bat th test-hooks")
  Log ("exit=" + $rcA)
  if ($rcA -ne 0) {
    Log "FATAL: build_variant failed. Tail of build_th.txt:"
    if (Test-Path $buildLog) {
      Get-Content $buildLog -Tail 40 | ForEach-Object { Log ("  | " + $_) }
    }
    exit 1
  }
  $vth = Join-Path $root 'build\v_th'
  $objCount = (Get-ChildItem (Join-Path $vth '*.o')).Count
  Log ("build\v_th\*.o count=" + $objCount)

  # ---------- B. 编译 harness_test.c ----------
  Log ''
  Log '--- B: gcc -c tests\harness_test.c ---'
  # tests\harness_test.c 不在 src\ 下，#include "common.h" 不会相对 tests\ 找到；
  # 必须同时 -I src 与 -I include（include\siu\platform.h 等）。
  $compileCmd = 'gcc -std=c11 -Wall -Wextra -Werror -O2 -I include -I src -DSIU_ENABLE_TEST_HOOKS -c tests\harness_test.c -o build\v_th\harness_test.o'
  Log ("cmd: " + $compileCmd)
  $compileOut = Join-Path $outDir 'compile.txt'
  & cmd /c "$compileCmd > `"$compileOut`" 2>&1"
  $rcB = $LASTEXITCODE
  if (Test-Path $compileOut) {
    Get-Content $compileOut -Encoding UTF8 | ForEach-Object { Log ("  | " + $_) }
  }
  Log ("exit=" + $rcB)
  if ($rcB -ne 0) { Log 'FATAL: compile harness_test.c failed'; exit 1 }

  # ---------- C. 链接（排除 main.o） ----------
  Log ''
  Log '--- C: link harness_test.exe (exclude main.o) ---'
  $allObjs = Get-ChildItem (Join-Path $vth '*.o') |
             Where-Object { $_.Name -ne 'main.o' } |
             ForEach-Object { $_.FullName }
  $linkArgs = @('-static','-o','build\harness\harness_test.exe',
                '-Wl,-Map=build\harness\harness.map') + $allObjs
  $linkCmd = 'gcc ' + ($linkArgs -join ' ')
  Log ("cmd: " + $linkCmd)
  $linkCmd | Out-File -FilePath (Join-Path $outDir 'link_command.txt') -Encoding utf8
  $linkOut = Join-Path $outDir 'link.txt'
  & cmd /c "$linkCmd > `"$linkOut`" 2>&1"
  $rcC = $LASTEXITCODE
  if (Test-Path $linkOut) {
    Get-Content $linkOut -Encoding UTF8 | ForEach-Object { Log ("  | " + $_) }
  }
  Log ("exit=" + $rcC)
  if ($rcC -ne 0) { Log 'FATAL: link failed'; exit 1 }
  $exe = Join-Path $outDir 'harness_test.exe'
  Log ("exe exists=" + (Test-Path $exe) + " size=" + (Get-Item $exe).Length)

  # ---------- D. 运行 ----------
  Log ''
  Log '--- D: run harness_test.exe ---'
  $stdoutPath = Join-Path $outDir 'run_stdout.txt'
  $stderrPath = Join-Path $outDir 'run_stderr.txt'
  & cmd /c "build\harness\harness_test.exe > `"$stdoutPath`" 2>`"$stderrPath`""
  $rcD = $LASTEXITCODE
  Log ("cmd: build\harness\harness_test.exe")
  Log ("exit=" + $rcD)
  if (Test-Path $stdoutPath) {
    Log 'stdout:'
    Get-Content $stdoutPath -Encoding UTF8 | ForEach-Object { Log ("  | " + $_) }
  }
  if (Test-Path $stderrPath) {
    $se = Get-Content $stderrPath -Raw -Encoding UTF8
    if ($se -and $se.Trim().Length -gt 0) {
      Log 'stderr:'; Log ("  | " + $se.Trim())
    }
  }
  if ($rcD -ne 0) {
    Log "FATAL: harness_test.exe exit=$rcD (non-zero)"
    exit $rcD
  }

  # ---------- E1. nm 证据：harness_test.o 不再定义 siu_malloc ----------
  Log ''
  Log '--- E1: nm evidence (harness_test.o vs common.o) ---'
  $nmHarness = & nm build\v_th\harness_test.o 2>&1
  $nmCommon  = & nm build\v_th\common.o 2>&1
  $nmHarness | Out-File (Join-Path $outDir 'nm_harness_test.txt') -Encoding utf8
  $nmCommon  | Out-File (Join-Path $outDir 'nm_common.txt')    -Encoding utf8
  $syms = @('siu_malloc','siu_calloc','siu_strdup','sp_new','dl_add','v_str','program_write_siuc')
  foreach ($s in $syms) {
    $hLine = ($nmHarness | Select-String -SimpleMatch $s | Select-Object -First 1)
    $cLine = ($nmCommon  | Select-String -SimpleMatch $s | Select-Object -First 1)
    Log ("  sym " + $s)
    Log ("    harness_test.o: " + ($(if ($hLine) { $hLine.Line.Trim() } else { '(absent)' })))
    Log ("    common.o     : " + ($(if ($cLine) { $cLine.Line.Trim() } else { '(absent)' })))
  }

  # ---------- E2. Map 文件证据：真实对象入链 ----------
  Log ''
  Log '--- E2: map file references real objects ---'
  $map = Join-Path $outDir 'harness.map'
  foreach ($obj in @('common.o','bytecode.o','value.o','diag.o','strbuf.o','json_internal.o')) {
    $hit = Select-String -Path $map -SimpleMatch $obj | Select-Object -First 1
    Log ("  map contains " + $obj + " : " + [bool]$hit)
  }
  $mainHit = Select-String -Path $map -SimpleMatch 'v_th\main.o'
  if (-not $mainHit) { $mainHit = Select-String -Path $map -SimpleMatch 'v_th/main.o' }
  Log ("  map contains build\v_th\main.o (should be False) : " + [bool]$mainHit)

  # ---------- E3. bytecode.c 中 E0801-E0804 行号 ----------
  Log ''
  Log '--- E3: E0801-E0804 source locations in src\bytecode.c ---'
  foreach ($code in @('SIU_E0801','SIU_E0802','SIU_E0803','SIU_E0804')) {
    $hits = Select-String -Path (Join-Path $root 'src\bytecode.c') -SimpleMatch $code
    foreach ($h in $hits) {
      Log ("  src\bytecode.c:" + $h.LineNumber + ": " + $h.Line.Trim())
    }
  }

  Log ''
  Log ("end=" + (Get-Date -Format 'yyyy-MM-ddTHH:mm:ss'))
  Log '== SMOKE OK =='
  exit 0
}
finally {
  Pop-Location
  [IO.File]::WriteAllLines($logPath, $lines, (New-Object Text.UTF8Encoding($false)))
}
