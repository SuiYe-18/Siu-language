# build_nre_blob.ps1 — 把 runtime\nre\nre.c 编译成一段可重定位代码块，生成 src\nre_blob.h
#
# 流程：gcc -c（freestanding，无 libc）-> ld 用 nre.ld 把所有输入段合并成唯一输出段 .nre
# -> objcopy -j .nre 取出裸字节 -> 读 nm 得到各入口在块内偏移 -> 写 C 头文件。
# 块内没有任何绝对地址（全部 RIP 相对），因此可以被原样搬到目标 EXE 的任意位置。
# 只在改 nre.c 时需要重跑；产物 src\nre_blob.h 进版本库。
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
if ($LASTEXITCODE -ne 0) { throw "gcc -c 失败" }

# 必须是零外部符号：任何 libc 依赖都会让内嵌块在目标 EXE 里崩
$undef = @(& nm -u "$tmp\nre.o" | Where-Object { $_ -match '\S' })
if ($undef.Count -gt 0) {
  Write-Host "未定义符号：" -ForegroundColor Red
  $undef | ForEach-Object { Write-Host "  $_" }
  throw "nre.o 含未定义符号，不能内嵌"
}

& ld -T $lds -e nre_test -o "$tmp\nre.exe" "$tmp\nre.o"
if ($LASTEXITCODE -ne 0) { throw "ld 失败" }

# 唯一输出段 .nre 的 VMA（nre.ld 里定在 0x1000，加上 PE ImageBase）
$hdr = & objdump -h "$tmp\nre.exe" | Where-Object { $_ -match '^\s+\d+\s+\.nre\s' }
if (-not $hdr) { throw "找不到 .nre 段" }
$secVma = [Convert]::ToInt64((($hdr -split '\s+') | Where-Object { $_ -match '^[0-9a-fA-F]{8,16}$' })[1], 16)

& objcopy -O binary -j .nre "$tmp\nre.exe" "$tmp\nre.bin"
if ($LASTEXITCODE -ne 0) { throw "objcopy 失败" }

$bytes = [IO.File]::ReadAllBytes((Resolve-Path "$tmp\nre.bin"))
$size = $bytes.Length

$symOff = @{}
& nm -n "$tmp\nre.exe" | ForEach-Object {
  if ($_ -match '^([0-9a-fA-F]{8,16})\s+\S\s+(\S+)$') {
    $symOff[$Matches[2]] = [Convert]::ToInt64($Matches[1], 16) - $secVma
  }
}
foreach ($need in @('nre_match', 'nre_find_all', 'nre_replace', 'nre_test')) {
  if (-not $symOff.ContainsKey($need)) { throw "缺少符号 $need" }
  if ($symOff[$need] -lt 0 -or $symOff[$need] -ge $size) { throw "符号 $need 偏移越界" }
}

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('/* 自动生成，勿手改：tools\build_nre_blob.ps1 由 runtime\nre\nre.c 生成 */')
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