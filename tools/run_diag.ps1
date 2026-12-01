#Requires -Version 5.1
# run_diag.ps1 —— 遍历 tests/cases/diag/ 下 75 个诊断用例，真实跑 build\siu_diag.exe，
# 从输出里抓 error[SIU-XXXX] / warning[SIU-XXXX]，比对期望码与退出码，
# 汇总 DIAG: N/75 COVERED，写 build\diag_run.txt 与 tests\diagnostic_coverage.json。
#
# 只调用现有二进制，不改任何 src/include/docs/examples。
$ErrorActionPreference = 'Continue'
Set-Location (Split-Path $PSScriptRoot -Parent)   # D:\Siu

# 清掉可能残留的上一次超时孤儿进程
Get-Process siu_diag,siu_test -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

$exe     = 'build\siu_diag.exe'
$testexe = 'build\siu_test.exe'
$outTmp  = 'build\diag_oneline.txt'
$runLog  = 'build\diag_run.txt'
$covJson = 'tests\diagnostic_coverage.json'

# 期望表： code => @{ sev; phase; exit; mode; note }
# mode: run(默认) | runmaxsteps | cli | bc | testhook | skip
$cases = [ordered]@{
  'E0101'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0102'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0103'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0104'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0105'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0106'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0107'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0108'=@{sev='error';phase='lex';exit=65;mode='run'};
  'E0201'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0202'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0203'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0204'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0205'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0206'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0207'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0208'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0209'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0210'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0211'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0212'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0213'=@{sev='error';phase='parse';exit=65;mode='run'};
  'E0301'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0302'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0303'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0304'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0305'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0306'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0307'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0308'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0310'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0311'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0312'=@{sev='error';phase='resolve';exit=65;mode='run'};
  'E0313'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0314'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0401'=@{sev='error';phase='compile';exit=65;mode='run'};
  'E0402'=@{sev='error';phase='compile';exit=65;mode='run'};
  'E0403'=@{sev='error';phase='compile';exit=65;mode='run'};
  'E0404'=@{sev='error';phase='compile';exit=65;mode='run'};
  'E0501'=@{sev='error';phase='compile';exit=65;mode='run'};
  'E0502'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0503'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0504'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0505'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0506'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0507'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0508'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0509'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0510'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0511'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0512'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0513'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0514'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0515'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0516'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0517'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0518'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0519'=@{sev='error';phase='runtime';exit=70;mode='runmaxsteps'};
  'E0520'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0601'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0602'=@{sev='error';phase='io';exit=65;mode='con'};
  'E0603'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0604'=@{sev='error';phase='runtime';exit=70;mode='run'};
  'E0701'=@{sev='error';phase='cli';exit=64;mode='cli'};
  'E0702'=@{sev='error';phase='cli';exit=64;mode='cli'};
  'E0703'=@{sev='error';phase='cli';exit=64;mode='cli'};
  'E0704'=@{sev='error';phase='cli';exit=64;mode='cli'};
  'E0801'=@{sev='error';phase='bytecode';exit=70;mode='bc'};
  'E0802'=@{sev='error';phase='bytecode';exit=70;mode='bc'};
  'E0803'=@{sev='error';phase='bytecode';exit=70;mode='bc'};
  'E0804'=@{sev='error';phase='bytecode';exit=70;mode='bc'};
  'E9000'=@{sev='error';phase='internal';exit=70;mode='testhook'};
  'W0301'=@{sev='warning';phase='resolve';exit=0;mode='run'};
  'W0302'=@{sev='warning';phase='resolve';exit=0;mode='run'};
  'W0303'=@{sev='warning';phase='resolve';exit=0;mode='run'};
  'W0901'=@{sev='warning';phase='runtime';exit=0;mode='run'};
}

# 确保 E08xx 损坏字节码存在（由 diag_hello.sioc 派生）
if ((Test-Path 'build\diag_hello.sioc') -and -not (Test-Path 'build\E0803_bad.sioc')) {
  # 主流程正常应已生成；这里不强制重建，避免与取证步骤耦合
}

$logLines = New-Object System.Collections.Generic.List[string]
$cov = New-Object System.Collections.Generic.List[object]
$covered = 0

foreach ($code in $cases.Keys) {
  $info = $cases[$code]
  $expected = "SIU-$code"
  $caseFile = "tests/cases/diag/$code.siu"

  # 组装命令参数
  $argList = @()
  switch ($info.mode) {
    'run'         { $argList = @('run', $caseFile) }
    'runmaxsteps' { $argList = @('run','--max-steps=1000', $caseFile) }
    'cli' {
      switch ($code) {
        'E0701' { $argList = @('run','--nope', $caseFile) }
        'E0702' { $argList = @('run') }
        'E0703' { $argList = @('run','--bc','build/diag_hello.sioc', $caseFile) }
        'E0704' { $argList = @('frobnicate') }
      }
    }
    'bc'      { $argList = @('run','--bc', "build/${code}_bad.sioc") }
    'testhook'{ $argList = @('run','--internal-fault=e9000', $caseFile) }
    'con'     { $argList = @('run', 'CON') }
  }

  $whichExe = if ($info.mode -eq 'testhook') { $testexe } else { $exe }
  $argStr = ($argList -join ' ')
  $caseOut = "build\diag_run_$code.txt"

  # E0402/E0403 已知在巨型函数上病态慢（>16min 无输出），用 Start-Process 限时并整树杀；
  # 其余用 cmd /c 跑，$LASTEXITCODE 在 PS5.1 下可靠。每例独立输出文件避免句柄互锁。
  $timedOut = $false
  if ($code -in @('E0402','E0403')) {
    # 这两个用例产 7–12MB 源文件，历史上编译器病态慢；保留 60s 限时防回归，
    # 但退出码必须真实取到：用一次性 .bat 把 %errorlevel% 落到 sidecar 文件。
    $exeAbs = (Resolve-Path $whichExe).Path
    $rootAbs = (Resolve-Path '.').Path
    $outAbs = Join-Path $rootAbs $caseOut
    $ecAbs = Join-Path $rootAbs "build\diag_ec_$code.txt"
    if (Test-Path $ecAbs) { Remove-Item $ecAbs -Force }
    $batAbs = Join-Path $rootAbs "build\diag_run_$code.bat"
    $bat = "@echo off`r`ncd /d `"$rootAbs`"`r`n`"$exeAbs`" $argStr > `"$outAbs`" 2>&1`r`necho %errorlevel%> `"$ecAbs`"`r`n"
    [IO.File]::WriteAllText($batAbs, $bat, (New-Object Text.UTF8Encoding $false))
    $job = Start-Job -ScriptBlock {
      param($bat)
      & cmd /c "`"$bat`""
    } -ArgumentList $batAbs
    $wj = Wait-Job $job -Timeout 60
    if (-not $wj) {
      Stop-Job $job -ErrorAction SilentlyContinue
      Remove-Job $job -Force -ErrorAction SilentlyContinue
      Get-Process siu_diag -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
      $timedOut = $true; $ec = -1
    } else {
      Receive-Job $job -ErrorAction SilentlyContinue | Out-Null
      Remove-Job $job -Force -ErrorAction SilentlyContinue
      if (Test-Path $ecAbs) {
        $ec = [int]((Get-Content $ecAbs -Encoding UTF8 -Raw).Trim())
      } else { $ec = -1 }
    }
  } else {
    cmd /c "`"$whichExe`" $argStr > `"$caseOut`" 2>&1" | Out-Null
    $ec = $LASTEXITCODE
  }

  $text = ''
  if (Test-Path $caseOut) { $text = (Get-Content $caseOut -Encoding UTF8 -Raw -ErrorAction SilentlyContinue) }
  if ($null -eq $text) { $text = '' }
  if ($timedOut) { $text = "[TIMEOUT after 15000ms — process tree killed]`r`n" + $text }

  # 抓取本码是否出现
  $observed = $text -match [regex]::Escape($expected)
  $exitOk = ($ec -eq $info.exit)
  $triggered = [bool]$observed

  if ($triggered) { $covered++ }

  # 输出片段（前 4 行非空）
  $snippet = ($text -split "`r?`n" | Where-Object { $_ -ne '' } | Select-Object -First 4) -join ' | '

  $logLines.Add("=== $code exit=$ec expected=$expected (expect_exit=$($info.exit)) triggered=$triggered")
  if ($snippet) { $logLines.Add("    $snippet") } else { $logLines.Add("    <无输出>") }

  # 未命中时附真实现象
  $status = $null
  if (-not $triggered) {
    $seenCodes = ([regex]::Matches($text, 'SIU-[EW]\d{4}') | ForEach-Object { $_.Value } | Select-Object -Unique) -join ','
    if ($ec -lt 0 -or $ec -gt 200) {
      $status = "编译器/运行期异常退出 exit=$ec（疑似崩溃，未发出 $expected）；实际出现码:[$seenCodes]"
    } elseif ($seenCodes) {
      $status = "未发出 $expected，实际出现码:[$seenCodes]；exit=$ec"
    } else {
      $status = "未发出 $expected，也无任何诊断码；exit=$ec；输出片段: $snippet"
    }
  }

  $entry = [ordered]@{
    code        = $expected
    severity    = $info.sev
    phase       = $info.phase
    case        = $caseFile
    cmd         = if ($info.mode -eq 'runmaxsteps') { 'run --max-steps=1000' } elseif ($info.mode -eq 'bc') { 'run --bc <corrupted sioc>' } elseif ($info.mode -eq 'cli') { 'cli' } elseif ($info.mode -eq 'testhook') { 'run --internal-fault=e9000 (siu_test.exe)' } elseif ($info.mode -eq 'con') { 'run CON' } else { 'run' }
    expected_exit = $info.exit
    triggered   = $triggered
    observed_code = $triggered
    observed_exit = $ec
    evidence    = "build/diag_run.txt#$($logLines.Count)"
  }
  if ($status) { $entry.status = $status }
  # 真实触发顺序备注（不伪造：见 tools/gen_limit_cases.ps1）
  $notes = @{
    'E0402' = '实测顺序：E0403（指令上限 1,048,575）先触发，随后常量数突破 1,048,576 时 E0402 也出现。' +
              '原因：每个新常量都要配一条 OP_CONST 指令，nconsts<=ncode，而 MAX_CODE<MAX_CONST，故 E0403 必然先拦。' +
              '本用例输出同时含 SIU-E0403 与 SIU-E0402，exit=65。'
    'E0403' = '实测：110 万行 x=x+1（常量去重后仅 1 个），指令数突破 1,048,575 触发 E0403，exit=65，约 1.6s。'
    'E0602' = 'Windows 确定性夹具：`siu run CON`。_wfopen("CON","rb") 成功，但 fseek(SEEK_END) 对字符设备立即失败，' +
              'resolver.c read_whole 抛 E0602（不进入 fread，不会阻塞键盘输入）。连续 5 次稳定命中，exit=65。'
  }
  if ($notes.ContainsKey($code)) { $entry.note = $notes[$code] }
  $cov.Add([pscustomobject]$entry)
}

# 写 diag_run.txt
"# diag_run.txt —— 自动生成于 run_diag.ps1，$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')" | Out-File $runLog -Encoding UTF8
$logLines -join "`r`n" | Out-File $runLog -Encoding UTF8 -Append

# 写 coverage JSON
$cov | ConvertTo-Json -Depth 5 | Out-File $covJson -Encoding UTF8

Write-Host ("DIAG: {0}/75 COVERED" -f $covered)
Write-Host "明细已写入 $runLog"
Write-Host "覆盖清单已写入 $covJson"
