# build_nsl_blob.ps1 - compile runtime\nsl\nsl.c into a relocatable code block and generate src\nsl_blob.h
#
# Same pipeline as build_nre_blob.ps1: gcc -c (freestanding, no libc) -> ld merges all input
# sections into the single output section .nsl -> objcopy -j .nsl extracts the raw bytes ->
# nm reads each entry's offset within the block -> write the C header.
# The block contains no absolute addresses (all RIP-relative), so it can be copied as-is to
# any location in the target EXE.
# Re-run only when nsl.c changes; the artifact src\nsl_blob.h is checked into the repository.
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)

$src = 'runtime\nsl\nsl.c'
$lds = 'runtime\nsl\nsl.ld'
$tmp = 'build\nsl_blob'
$out = 'src\nsl_blob.h'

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

& gcc @flags -c $src -o "$tmp\nsl.o"
if ($LASTEXITCODE -ne 0) { throw "gcc -c failed" }

$undef = @(& nm -u "$tmp\nsl.o" | Where-Object { $_ -match '\S' })
if ($undef.Count -gt 0) {
  Write-Host "Undefined symbols:" -ForegroundColor Red
  $undef | ForEach-Object { Write-Host "  $_" }
  throw "nsl.o contains undefined symbols and cannot be embedded"
}

& ld -T $lds -e nsl_list_pop -o "$tmp\nsl.exe" "$tmp\nsl.o"
if ($LASTEXITCODE -ne 0) { throw "ld failed" }

$hdr = & objdump -h "$tmp\nsl.exe" | Where-Object { $_ -match '^\s+\d+\s+\.nsl\s' }
if (-not $hdr) { throw ".nsl section not found" }
$secVma = [Convert]::ToInt64((($hdr -split '\s+') | Where-Object { $_ -match '^[0-9a-fA-F]{8,16}$' })[1], 16)

& objcopy -O binary -j .nsl "$tmp\nsl.exe" "$tmp\nsl.bin"
if ($LASTEXITCODE -ne 0) { throw "objcopy failed" }

$bytes = [IO.File]::ReadAllBytes((Resolve-Path "$tmp\nsl.bin"))
$size = $bytes.Length

$syms = @(
  'nsl_list_pop', 'nsl_list_insert', 'nsl_list_remove_at', 'nsl_list_clear',
  'nsl_list_index_of', 'nsl_list_contains', 'nsl_list_slice', 'nsl_list_concat',
  'nsl_list_reverse', 'nsl_list_flatten',
  'nsl_map_values', 'nsl_map_entries', 'nsl_map_remove', 'nsl_map_clear',
  'nsl_fmt_bin', 'nsl_fmt_oct', 'nsl_fmt_hex',
  'nsl_str_replace', 'nsl_str_substring', 'nsl_str_chars', 'nsl_str_chr',
  'nsl_str_ord', 'nsl_str_repeat', 'nsl_str_pad_start', 'nsl_str_pad_end',
  'nsl_str_parse_int',
  'nsl_list_all', 'nsl_list_any', 'nsl_list_each',
  'nsl_fs_exists', 'nsl_fs_is_file', 'nsl_fs_is_dir', 'nsl_fs_mkdir',
  'nsl_fs_remove', 'nsl_fs_rename', 'nsl_fs_size'
)

$symOff = @{}
& nm -n "$tmp\nsl.exe" | ForEach-Object {
  if ($_ -match '^([0-9a-fA-F]{8,16})\s+\S\s+(\S+)$') {
    $symOff[$Matches[2]] = [Convert]::ToInt64($Matches[1], 16) - $secVma
  }
}
foreach ($need in $syms) {
  if (-not $symOff.ContainsKey($need)) { throw "missing symbol $need" }
  if ($symOff[$need] -lt 0 -or $symOff[$need] -ge $size) { throw "symbol $need offset out of range" }
}

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('/* Auto-generated, do not edit by hand: tools\build_nsl_blob.ps1 generated this from runtime\nsl\nsl.c */')
[void]$sb.AppendLine('#ifndef SIU_NSL_BLOB_H')
[void]$sb.AppendLine('#define SIU_NSL_BLOB_H')
[void]$sb.AppendLine('')
[void]$sb.AppendLine("#define NSL_BLOB_LEN $size")
$upper = @{
  'nsl_list_pop' = 'POP'; 'nsl_list_insert' = 'INSERT'; 'nsl_list_remove_at' = 'REMOVEAT';
  'nsl_list_clear' = 'CLEAR'; 'nsl_list_index_of' = 'INDEXOF'; 'nsl_list_contains' = 'CONTAINS';
  'nsl_list_slice' = 'SLICE'; 'nsl_list_concat' = 'CONCAT'; 'nsl_list_reverse' = 'REVERSE';
  'nsl_list_flatten' = 'FLATTEN'; 'nsl_map_values' = 'VALUES'; 'nsl_map_entries' = 'ENTRIES';
  'nsl_map_remove' = 'REMOVE'; 'nsl_map_clear' = 'MCLEAR';
  'nsl_fmt_bin' = 'FMTBIN'; 'nsl_fmt_oct' = 'FMTOCT'; 'nsl_fmt_hex' = 'FMTHEX';
  'nsl_str_replace' = 'SREPLACE'; 'nsl_str_substring' = 'SSUBSTR';
  'nsl_str_chars' = 'SCHARS'; 'nsl_str_chr' = 'SCHR'; 'nsl_str_ord' = 'SORD';
  'nsl_str_repeat' = 'SREPEAT'; 'nsl_str_pad_start' = 'SPADSTART';
  'nsl_str_pad_end' = 'SPADEND'; 'nsl_str_parse_int' = 'SPARSEINT';
  'nsl_list_all' = 'ALL'; 'nsl_list_any' = 'ANY'; 'nsl_list_each' = 'EACH';
  'nsl_fs_exists' = 'FSEXISTS'; 'nsl_fs_is_file' = 'FSISFILE';
  'nsl_fs_is_dir' = 'FSISDIR'; 'nsl_fs_mkdir' = 'FSMKDIR';
  'nsl_fs_remove' = 'FSREMOVE'; 'nsl_fs_rename' = 'FSRENAME';
  'nsl_fs_size' = 'FSSIZE'
}
foreach ($need in $syms) {
  [void]$sb.AppendLine("#define NSL_OFF_$($upper[$need]) $($symOff[$need])")
}
[void]$sb.AppendLine('')
[void]$sb.AppendLine('static const unsigned char g_nsl_blob[NSL_BLOB_LEN] = {')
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

[IO.File]::WriteAllText($out, $sb.ToString(), (New-Object Text.UTF8Encoding($false)))
Write-Host "nsl blob: $size bytes -> $out"
