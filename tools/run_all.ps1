# Siu 第二阶段总门禁：构建 + 各主题套件 + 静态门禁，输出一张汇总表。
# 用法：powershell -ExecutionPolicy Bypass -File tools\run_all.ps1
# 结果写 build\all_gates.txt（同时打到 stdout）。

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $root
$logPath = Join-Path $root 'build\all_gates.txt'
$report = New-Object System.Collections.ArrayList
$script:failCount = 0

function Rec($name, $ok, $detail) {
    if (-not $ok) { $script:failCount++ }
    $null = $report.Add(('{0,-22} {1,-6} {2}' -f $name, ($(if ($ok) {'PASS'} else {'FAIL'})), $detail))
}

function RunPs($name, $script) {
    $t0 = Get-Date
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File $script 2>&1
    $ec = $LASTEXITCODE
    $ms = [int]((Get-Date) - $t0).TotalMilliseconds
    $line = ($out | Select-String -Pattern '^\s*[A-Z][A-Z0-9_]*:.*' | Select-Object -Last 1)
    if ($line) { $tail = $line.Line.Trim() } else { $tail = ($out | Select-Object -Last 1) }
    Rec $name ($ec -eq 0) ("exit=$ec ${ms}ms  " + $tail)
    return $out
}

Write-Host '== 1/4 全量构建（零警告，-Werror）=='
$t0 = Get-Date
& cmd /c "build.bat > build\build_final.txt 2>&1"
$bec = $LASTEXITCODE
$bms = [int]((Get-Date) - $t0).TotalMilliseconds
$bwarn = (Select-String -Path (Join-Path $root 'build\build_final.txt') -Pattern 'warning:' -ErrorAction SilentlyContinue | Measure-Object).Count
Rec 'BUILD (-Werror)' ($bec -eq 0 -and $bwarn -eq 0) ("exit=$bec ${bms}ms warnings=$bwarn")

Write-Host '== 2/4 主题套件 =='
RunPs 'SUITE 146 覆盖'      'tests\run_suite.ps1'      | Out-Null
RunPs 'ERRORS 错误反例'     'tests\run_errors.ps1'     | Out-Null
RunPs 'SYNTAX 语法/AST'     'tests\run_syntax.ps1'     | Out-Null
RunPs 'RESOLVER 模块图'     'tests\run_resolver.ps1'   | Out-Null
RunPs 'COMPILER 字节码'     'tests\compiler\run_compiler.ps1' | Out-Null
RunPs 'VM 运行时/内存'      'tests\vm\run_vm.ps1'      | Out-Null
RunPs 'CLI 退出码矩阵'      'tests\run_cli.ps1'        | Out-Null
RunPs 'PLATFORM Windows'    'tests\platform_win.ps1'   | Out-Null
RunPs 'TOKENS 词法 56'      'tests\tokens\check_kinds.ps1' | Out-Null
RunPs 'SELFHOST 自举盘点'   'tests\selfhost\check_capability.ps1' | Out-Null
RunPs 'DIAG 75 码可达'      'tools\run_diag.ps1'       | Out-Null

Write-Host '== 3/4 模糊/健壮性 =='
RunPs 'FUZZ 120 用例'       'tests\fuzz\run_fuzz.ps1'  | Out-Null

Write-Host '== 4/4 静态门禁 G0-G15 =='
$vout = RunPs 'VERIFY G0-G15' 'tools\verify.ps1' | Out-Null

$text = ($report -join "`r`n")
$hdr = "Siu 0.1.0 第二阶段总门禁 $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')`r`n" + ('-' * 78) + "`r`n"
[IO.File]::WriteAllText($logPath, $hdr + $text + "`r`n", (New-Object Text.UTF8Encoding $false))
Write-Host ("`r`n" + $text)
$fail = $script:failCount
Write-Host "`r`nALL GATES: $(($report.Count - $fail))/$($report.Count) PASS"
if ($fail -gt 0) { exit 1 } else { exit 0 }
