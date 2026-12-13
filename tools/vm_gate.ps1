# vm_gate.ps1 - native vs VM bidirectional validation
#
# Runs the 23 acceptance cases against `siu run` (VM) and the native exe one by one,
# comparing stdout and exit codes byte-for-byte.
# Purpose: close the gap left by gate.ps1; previously only the "native exe vs
# ctr/*.raw static snapshot" was compared, and the VM never participated.
#
# Reads only examples\ and expected exit codes; does not modify gate.ps1,
# ctr\*.raw, or examples\.
#
# Usage:
#   .\tools\vm_gate.ps1              # rebuild the 23 exes on the fly (slower, but guaranteed to match the current source)
#   .\tools\vm_gate.ps1 -UseExisting # reuse exes already in build\nativecore\v7\vm_gate\

param([switch]$UseExisting)

Set-Location D:\Siu
$ErrorActionPreference = 'Continue'

$siu  = 'D:\Siu\build\siu.exe'
$work = 'D:\Siu\build\nativecore\v7\vm_gate'
New-Item -ItemType Directory -Force $work | Out-Null

# Expected exit codes (kept in sync with $expect in gate.ps1)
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

  # --- Compile-time rejection: when the native side has no exe, the only acceptable case is "rejected at compile time just like the VM" ---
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
      Write-Output ("PASS {0,-12} compile-time rejection exit=65 stdout=0B (VM matches native)" -f $n)
    } else {
      $fail++; $failList += $n
      Write-Output ("FAIL {0,-12} native produced no exe (build_exit={1}), VM exit={2} stdout={3}B" -f $n, $buildCode, $vmCode0, $vmLen0)
    }
    continue
  }

  # --- VM side ---
  $vmOut = Join-Path $work "vm_$n.out"
  $vmErr = Join-Path $work "vm_$n.err"
  foreach ($f in @($vmOut, $vmErr)) { if (Test-Path $f) { Remove-Item $f -Force } }
  $p = Start-Process -FilePath $siu -ArgumentList 'run', $src `
       -RedirectStandardOutput $vmOut -RedirectStandardError $vmErr `
       -NoNewWindow -Wait -PassThru
  $vmCode = $p.ExitCode
  $vm = if (Test-Path $vmOut) { [System.IO.File]::ReadAllBytes($vmOut) } else { @() }

  # --- Native side ---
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

  # --- Verdict ---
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

  # stderr tracked separately (not part of the main criterion)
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
  Write-Output ('STDERR-DIFF (not part of the main criterion): ' + ($stderrDiff -join '; '))
}
