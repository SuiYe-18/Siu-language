# 内部构建脚本：构建指定变体到 build\<dir>。用法：. tools\build_variant.ps1 v_vm [mem]
param(
    [Parameter(Mandatory=$true)][string]$Dir,
    [switch]$Mem
)
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)
New-Item -ItemType Directory -Force "build\$Dir" | Out-Null
$cc = 'gcc'
$extra = if ($Mem) { '-DSIU_MEM_STATS' } else { '' }
$cflags = @('-std=c11','-Wall','-Wextra','-Werror','-O2','-I','include') + ($extra -split ' ' | Where-Object { $_ })
$core = 'array ast bytecode common compiler diag errors hashmap json_internal lexer main parser resolver stdlib strbuf tokens utf8 value vm pe platform_win'
$mods = 'mod_math mod_str mod_list mod_map mod_io mod_fs mod_path mod_json mod_time mod_rand mod_env mod_hash mod_re mod_os mod_fmt mod_test mod_diag'
$objs = @()
foreach ($n in ($core.Split(' ') + $mods.Split(' '))) {
    & $cc @cflags -c "src\$n.c" -o "build\$Dir\$n.o"
    if ($LASTEXITCODE -ne 0) { Write-Output "COMPILE FAIL: $n"; exit 1 }
    $objs += "build\$Dir\$n.o"
}
& $cc -static -o "build\$Dir\siu.exe" $objs
if ($LASTEXITCODE -ne 0) { Write-Output "LINK FAIL"; exit 1 }
Write-Output "BUILD OK: build\$Dir\siu.exe"
