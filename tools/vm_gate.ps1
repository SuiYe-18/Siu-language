# vm_gate.ps1 — 原生与 VM 双向校验
#
# 用 23 个验收例子，逐个现场跑 `siu run`（VM）与原生 exe，逐字节比对 stdout 与退出码。
# 目的：补上 gate.ps1 的盲区 —— 原来只比"原生 exe vs ctr/*.raw 静态快照"，VM 从不参与。
#
# 只读 examples\ 与期望退出码，不修改 gate.ps1、不修改 ctr\*.raw、不修改 examples\。
#
# 用法：
#   .\tools\vm_gate.ps1              # 现场重新构建 23 个 exe（慢一点，但保证与当前源码一致）
#   .\tools\vm_gate.ps1 -UseExisting # 复用 build\nativecore\v7\vm_gate\ 下已有 exe

param([switch]$UseExisting)

Set-Location D:\Siu
$ErrorActionPreference = 'Continue'

$siu  = 'D:\Siu\build\siu.exe'
$work = 'D:\Siu\build\nativecore\v7\vm_gate'
New-Item -ItemType Directory -Force $work | Out-Null

# 期望退出码（与 gate.ps1 的 $expect 保持一致）
$expect = [ordered]@{
  hello=0; ifelse=0; vars=0; t_add=0; t_sub=0; t_div=0; t_mod=0; t_mod2=0
  t_concat=0; t_int=0; t_flt=0; t_vars=0; whileloop=0; recursion=0
  bad_type=65; stack_error=70; forloop=0
  closure=0; listmap=0; jsonrw=0; imports=0; os_run=0; mathstr=0
}

$pass = 0; $fail = 0
$failList = @(); $stderrDiff = @()

foreach ($n in $expect.Keys) {
  $src = "examples\$n.siu"
  if (-not (Test-Path $src)) { Write-Output "SKIP  $n (no source)"; continue }

  $base = Join-Path $work "n_$n"
  $exe  = "$base.exe"

  $buildCode = 0
  if (-not $UseExisting -or -not (Test-Path $exe)) {
    if (Test-Path $exe) { Remove-Item $exe -Force }
    & $siu build $src -o $base --emit=native 2>&1 | Out-Null
    $buildCode = $LASTEXITCODE
  }

  # --- 编译期拒绝：原生侧没有 exe 时，只允许"和 VM 一样在编译期被拒" ---
  if (-not (Test-Path $exe)) {
    $vmOut0 = Join-Path $work "vm_$n.out"
    $vmErr0 = Join-Path $work "vm_$n.err"
    foreach ($f in @($vmOut0, $vmErr0)) { if (Test-Path $f) { Remove-Item $f -Force } }
    $p0 = Start-Process -FilePath $siu -ArgumentList 'run', $src `
          -RedirectStandardOutput $vmOut0 -RedirectStandardError $vmErr0 `
          -NoNewWindow -Wait -PassThru
    $vmCode0 = $p0.ExitCode
    $vmLen0  = if (Test-Path $vmOut0) { (Get-Item $vmOut0).Length } else { 0 }
    if ($buildCode -eq 65 -and $vmCode0 -eq 65 -and $vmLen0 -eq 0) {
      $pass++
      Write-Output ("PASS {0,-12} 编译期拒绝 exit=65 stdout=0B（VM 与原生一致）" -f $n)
    } else {
      $fail++; $failList += $n
      Write-Output ("FAIL {0,-12} 原生无 exe(build_exit={1})，VM exit={2} stdout={3}B" -f $n, $buildCode, $vmCode0, $vmLen0)
    }
    continue
  }

  # --- VM 侧 ---
  $vmOut = Join-Path $work "vm_$n.out"
  $vmErr = Join-Path $work "vm_$n.err"
  foreach ($f in @($vmOut, $vmErr)) { if (Test-Path $f) { Remove-Item $f -Force } }
  $p = Start-Process -FilePath $siu -ArgumentList 'run', $src `
       -RedirectStandardOutput $vmOut -RedirectStandardError $vmErr `
       -NoNewWindow -Wait -PassThru
  $vmCode = $p.ExitCode
  $vm = if (Test-Path $vmOut) { [System.IO.File]::ReadAllBytes($vmOut) } else { @() }

  # --- 原生侧 ---
  if (Test-Path $exe) {
    $natOut = Join-Path $work "nat_$n.out"
    $natErr = Join-Path $work "nat_$n.err"
    foreach ($f in @($natOut, $natErr)) { if (Test-Path $f) { Remove-Item $f -Force } }
    $p2 = Start-Process -FilePath $exe `
          -RedirectStandardOutput $natOut -RedirectStandardError $natErr `
          -NoNewWindow -Wait -PassThru
    $natCode = $p2.ExitCode
    $nat = if (Test-Path $natOut) { [System.IO.File]::ReadAllBytes($natOut) } else { @() }
  } else {
    $natCode = $null
    $nat = @()
    $natErr = $null
  }

  # --- 判定 ---
  $ok = $true; $why = ''

  if ($vmCode -ne $expect[$n]) { $ok = $false; $why += " vm_exit=$vmCode expect=$($expect[$n])" }
  if ($natCode -ne $vmCode)    { $ok = $false; $why += " exit vm=$vmCode nat=$natCode" }

  if ($vm.Length -ne $nat.Length) {
    $ok = $false
    $why += " len vm=$($vm.Length) nat=$($nat.Length)"
  } else {
    for ($i = 0; $i -lt $vm.Length; $i++) {
      if ($vm[$i] -ne $nat[$i]) {
        $ok = $false
        $why += (" byte@{0} vm=0x{1:X2} nat=0x{2:X2}" -f $i, $vm[$i], $nat[$i])
        break
      }
    }
  }

  # stderr 轴单独记录（不计入主判据）
  if ($natErr) {
    $vmErrLen  = if (Test-Path $vmErr)  { (Get-Item $vmErr).Length }  else { 0 }
    $natErrLen = if (Test-Path $natErr) { (Get-Item $natErr).Length } else { 0 }
    if ($vmErrLen -ne $natErrLen) { $stderrDiff += "$n (vm=$vmErrLen B, nat=$natErrLen B)" }
  }

  if ($ok) {
    $pass++
    Write-Output ("PASS {0,-12} exit={1} stdout={2}B" -f $n, $vmCode, $vm.Length)
  } else {
    $fail++; $failList += $n
    Write-Output ("FAIL {0,-12}{1}" -f $n, $why)
  }
}

Write-Output '-----'
Write-Output "PASS=$pass FAIL=$fail"
if ($failList.Count -gt 0) { Write-Output ('FAILED: ' + ($failList -join ', ')) }
if ($stderrDiff.Count -gt 0) {
  Write-Output ('STDERR-DIFF (不作为主判据): ' + ($stderrDiff -join '; '))
}
