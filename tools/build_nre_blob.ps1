# build_nre_blob.ps1 - compile runtime\nre\nre.c into a relocatable code block and generate src\nre_blob.h
#
# Pipeline: gcc -c (freestanding, no libc) -> ld merges all input sections into the
# single output section .nre using nre.ld
# -> objcopy -j .nre extracts the raw bytes -> nm reads each entry's offset within the
# block -> write the C header.
# The block contains no absolute addresses (all RIP-relative), so it can be copied
# as-is to any location in the target EXE.
# Re-run only when nre.c changes; the artifact src\nre_blob.h is checked into the repository.
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)

$src = 'runtime\nre\nre.c'
$lds = 'runtime\nre\nre.ld'
$tmp = 'build\nre_blob'
$out = 'src\nre_blob.h'

New-Item -ItemType Directory -Force -Path $tmp | Out-Null

$flags = @(
  '-std=c11', '-O2',
  '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
  '-fno-asynchronous-unwind-tables', '-fno-unwind-tables',
  '-fno-zero-initialized-in-bss', '-fno-tree-loop-distribute-patterns',
  '-fno-jump-tables', '-mno-stack-arg-probe', '-mno-red-zone',
  '-fcall-used-rdi', '-fcall-used-rsi', '-fcall-used-rbx',
  '-fcall-used-r12', '-fcall-used-r13', '-fcall-used-r14', '-fcall-used-r15',
  '-Wall', '-Wextra'
)

& gcc @flags -c $src -o "$tmp\nre.o"
if ($LASTEXITCODE -ne 0) { throw "gcc -c failed" }

# Must have zero external symbols: any libc dependency would make the embedded block crash in the target EXE
$undef = @(& nm -u "$tmp\nre.o" | Where-Object { $_ -match '\S' })
if ($undef.Count -gt 0) {
  Write-Host "Undefined symbols:" -ForegroundColor Red
  $undef | ForEach-Object { Write-Host "  $_" }
  throw "nre.o contains undefined symbols and cannot be embedded"
}

& ld -T $lds -e nre_test -o "$tmp\nre.exe" "$tmp\nre.o"
if ($LASTEXITCODE -ne 0) { throw "ld failed" }

# VMA of the single output section .nre (defined as 0x1000 in nre.ld, plus PE ImageBase)
$hdr = & objdump -h "$tmp\nre.exe" | Where-Object { $_ -match '^\s+\d+\s+\.nre\s' }
if (-not $hdr) { throw ".nre section not found" }
$secVma = [Convert]::ToInt64((($hdr -split '\s+') | Where-Object { $_ -match '^[0-9a-fA-F]{8,16}$' })[1], 16)

& objcopy -O binary -j .nre "$tmp\nre.exe" "$tmp\nre.bin"
if ($LASTEXITCODE -ne 0) { throw "objcopy failed" }

$bytes = [IO.File]::ReadAllBytes((Resolve-Path "$tmp\nre.bin"))
$size = $bytes.Length

$symOff = @{}
& nm -n "$tmp\nre.exe" | ForEach-Object {
  if ($_ -match '^([0-9a-fA-F]{8,16})\s+\S\s+(\S+)$') {
    $symOff[$Matches[2]] = [Convert]::ToInt64($Matches[1], 16) - $secVma
  }
}
foreach ($need in @('nre_match', 'nre_find_all', 'nre_replace', 'nre_test')) {
  if (-not $symOff.ContainsKey($need)) { throw "missing symbol $need" }
  if ($symOff[$need] -lt 0 -or $symOff[$need] -ge $size) { throw "symbol $need offset out of range" }
}

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('/* Auto-generated, do not edit by hand: tools\build_nre_blob.ps1 generated this from runtime\nre\nre.c */')
[void]$sb.AppendLine('#ifndef SIU_NRE_BLOB_H')
[void]$sb.AppendLine('#define SIU_NRE_BLOB_H')
[void]$sb.AppendLine('')
[void]$sb.AppendLine("#define NRE_BLOB_LEN $size")
[void]$sb.AppendLine("#define NRE_OFF_MATCH   $($symOff['nre_match'])")
[void]$sb.AppendLine("#define NRE_OFF_FINDALL $($symOff['nre_find_all'])")
[void]$sb.AppendLine("#define NRE_OFF_REPLACE $($symOff['nre_replace'])")
[void]$sb.AppendLine("#define NRE_OFF_TEST    $($symOff['nre_test'])")
[void]$sb.AppendLine('')
[void]$sb.AppendLine('static const unsigned char g_nre_blob[NRE_BLOB_LEN] = {')
$line = New-Object System.Text.StringBuilder
for ($i = 0; $i -lt $size; $i++) {
  [void]$line.Append(('0x{0:x2},' -f $bytes[$i]))
  if (($i % 24) -eq 23 -or $i -eq $size - 1) {
    [void]$sb.AppendLine('    ' + $line.ToString())
    $line.Clear() | Out-Null
  }
}
[void]$sb.AppendLine('};')
[void]$sb.AppendLine('')
[void]$sb.AppendLine('#endif')

[IO.File]::WriteAllText((Join-Path (Get-Location) $out), $sb.ToString(), (New-Object Text.UTF8Encoding($false)))
Write-Host ("[nre] blob {0} bytes -> {1}" -f $size, $out)
Write-Host ("      match=0x{0:x} find_all=0x{1:x} replace=0x{2:x} test=0x{3:x}" -f `
  $symOff['nre_match'], $symOff['nre_find_all'], $symOff['nre_replace'], $symOff['nre_test'])