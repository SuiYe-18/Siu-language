$ErrorActionPreference = 'Continue'
$root = 'D:\Siu'
$out = Join-Path $root 'build\five_tuple.txt'
$lines = New-Object System.Collections.Generic.List[string]
function Log($s) { $lines.Add($s) }

Log ''
Log '================ .siuc 字节码端到端五连取证 ================'
Log ''

# 0) 重建 h1.siuc
Log '--- 步骤0: build examples\hello.siu -o build\h1.siuc ---'
$o = Join-Path $env:TEMP 'ft_o.txt'; $e = Join-Path $env:TEMP 'ft_e.txt'
Push-Location $root
cmd /c "build\siu.exe build examples\hello.siu -o build\h1.siuc > `"$o`" 2> `"$e`""
$c0 = $LASTEXITCODE
Pop-Location
Log ("命令: build\siu.exe build examples\hello.siu -o build\h1.siuc")
Log ("exit=$c0")
$hb = [IO.File]::ReadAllBytes((Join-Path $root 'build\h1.siuc'))
Log ("h1.siuc 字节数=" + $hb.Length + "  魔数=[" + [System.Text.Encoding]::ASCII.GetString($hb[0..3]) + "]")

# 准备 tamper 文件
$tdir = Join-Path $root 'build\tamper'
New-Item -ItemType Directory -Force $tdir | Out-Null
Copy-Item (Join-Path $root 'build\h1.siuc') (Join-Path $tdir 'ok.siuc') -Force
$b = $hb.Clone(); $b[300] = $b[300] -bxor 0xFF; [IO.File]::WriteAllBytes((Join-Path $tdir 'tamper_byte.siuc'), $b)
$b = $hb.Clone(); $b[4]=2; $b[5]=0; [IO.File]::WriteAllBytes((Join-Path $tdir 'ver.siuc'), $b)
$b = $hb.Clone(); $b[0]=[byte][char]'X'; [IO.File]::WriteAllBytes((Join-Path $tdir 'magic.siuc'), $b)
[IO.File]::WriteAllBytes((Join-Path $tdir 'trunc.siuc'), $hb[0..15])

# 隔离目录：只放 ok.siuc，无源码
$iso = Join-Path $root 'build\tamper\iso'
New-Item -ItemType Directory -Force $iso | Out-Null
Get-ChildItem $iso -File | Remove-Item -Force
Copy-Item (Join-Path $tdir 'ok.siuc') (Join-Path $iso 'ok.siuc') -Force

function RunCase($title, $cmdFmt, $file) {
    Log ''
    Log ("--- " + $title + " ---")
    Log ("命令: " + $cmdFmt)
    $oo = Join-Path $env:TEMP 'ft_o2.txt'; $ee = Join-Path $env:TEMP 'ft_e2.txt'
    Push-Location $root
    cmd /c ("build\siu.exe run --bc `"$file`" > `"$oo`" 2> `"$ee`"")
    $rc = $LASTEXITCODE
    Pop-Location
    $so = ''; $se = ''
    if (Test-Path $oo) { $so = (Get-Content $oo -Raw -Encoding UTF8) }
    if (Test-Path $ee) { $se = (Get-Content $ee -Raw -Encoding UTF8) }
    Log ("exit=" + $rc)
    Log ("stdout: [" + $so.Trim() + "]")
    Log ("stderr: [" + $se.Trim() + "]")
}

# 1) 隔离目录仅含 ok.siuc
Log ''
Log '--- 步骤1: 无源码目录自包含运行 build\tamper\iso\ok.siuc ---'
Log '目录内容:'
Get-ChildItem $iso | ForEach-Object { Log ('  ' + $_.Name + ' (' + $_.Length + ' bytes)') }
$oo = Join-Path $env:TEMP 'ft_o2.txt'; $ee = Join-Path $env:TEMP 'ft_e2.txt'
cmd /c ("`"$root\build\siu.exe`" run --bc `"$iso\ok.siuc`" > `"$oo`" 2> `"$ee`"")
$rc1 = $LASTEXITCODE
Log ("命令: siu.exe run --bc <iso>\ok.siuc   (cwd=隔离目录, 无 .siu 源码)")
Log ("exit=" + $rc1)
Log ("stdout: [" + ((Get-Content $oo -Raw -Encoding UTF8).Trim()) + "]")
Log ("stderr: [" + ((Get-Content $ee -Raw -Encoding UTF8).Trim()) + "]")

RunCase '步骤2: 篡改 payload 1 字节(offset 300) -> 期望 E0803' 'siu.exe run --bc tamper\tamper_byte.siuc' (Join-Path $tdir 'tamper_byte.siuc')
RunCase '步骤3: 截断到 16 字节 -> 期望 E0804' 'siu.exe run --bc tamper\trunc.siuc' (Join-Path $tdir 'trunc.siuc')
RunCase '步骤4: 版本号字段[4]=2 -> 期望 E0802' 'siu.exe run --bc tamper\ver.siuc' (Join-Path $tdir 'ver.siuc')
RunCase '步骤5: 魔数[0]=X -> 期望 E0801' 'siu.exe run --bc tamper\magic.siuc' (Join-Path $tdir 'magic.siuc')

[IO.File]::WriteAllLines($out, $lines, (New-Object System.Text.UTF8Encoding($false)))
Write-Output ("wrote " + $out + " lines=" + $lines.Count)
