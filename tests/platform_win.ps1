# tests/platform_win.ps1 — Windows 平台语义自动化核对
# 用法：powershell -ExecutionPolicy Bypass -File tests\platform_win.ps1
# 产物：优先 build\v_stdlib\siu.exe（stdlib owner 修复版），回退 build\siu.exe
# 退出码：全 PASS = 0；有 FAIL = 1。末尾打印 PLATFORM: N/M PASS。
#
# 注意：本脚本按 docs/04/02/07 的"期望"断言。中文一律用码点构造（PS 5.1 会把无 BOM
#       的 .ps1 按 GBK 误读），.siu 源码里的中文用 \u{XXXX} 转义，避免假 FAIL。

$ErrorActionPreference = "Continue"
Set-Location (Split-Path $PSScriptRoot -Parent)   # -> D:\Siu

$exe = "build\v_stdlib\siu.exe"
if (-not (Test-Path $exe)) { $exe = "build\v_plat\siu.exe" }
if (-not (Test-Path $exe)) { $exe = "build\siu.exe" }
if (-not (Test-Path $exe)) { Write-Host "找不到 siu.exe"; exit 1 }

$tmp = "build\plat_tmp"
New-Item -ItemType Directory -Force -Path $tmp | Out-Null

$script:pass = 0
$script:total = 0
$script:failList = @()

function Check([string]$name, [bool]$cond, [string]$detail) {
    $script:total++
    if ($cond) {
        $script:pass++
        Write-Host "PASS  $name"
    } else {
        $script:failList += ("{0}  --  {1}" -f $name, $detail)
        Write-Host "FAIL  $name  --  $detail"
    }
}

# 写一个 .siu 到 tmp 并运行；返回 @{ Out=字符串; Code=int; Err=字符串 }
function Invoke-Siu([string]$siuName, [string]$siuSource, [string]$stdinFile) {
    $p = Join-Path $tmp $siuName
    # PS5.1 utf8 带 BOM，Siu 按 docs/07 §5 跳过 BOM
    [IO.File]::WriteAllText($p, $siuSource, (New-Object Text.UTF8Encoding($false)))
    $outFile = Join-Path $tmp ("_o_" + $siuName + ".txt")
    $errFile = Join-Path $tmp ("_e_" + $siuName + ".txt")
    $redir = "`"$exe`" run --no-warn `"$p`" > `"$outFile`" 2> `"$errFile`""
    if ($stdinFile) { $redir = "`"$exe`" run --no-warn `"$p`" < `"$stdinFile`" > `"$outFile`" 2> `"$errFile`"" }
    cmd /c $redir | Out-Null
    $code = $LASTEXITCODE
    $o = ""; if (Test-Path $outFile) { $o = [IO.File]::ReadAllText($outFile) }
    $e = ""; if (Test-Path $errFile) { $e = [IO.File]::ReadAllText($errFile) }
    return @{ Out = $o; Code = $code; Err = $e }
}

function HexOf([string]$path) {
    if (-not (Test-Path $path)) { return "<missing>" }
    $b = [IO.File]::ReadAllBytes($path)
    return ($b | ForEach-Object { $_.ToString("x2") }) -join ""
}

Write-Host "=== Windows platform semantic checks ==="
Write-Host "exe = $exe"

# ---------- path ----------
$r = Invoke-Siu "c_path.siu" @'
import path
println("j=" .. path.join("a","b","c.txt"))
println("n1=" .. path.normalize("a/./b/../c"))
println("n2=" .. path.normalize("../../x"))
println("bn=" .. path.basename("a/b/c.txt"))
println("abs=" .. path.absolute("rel/x"))
'@
Check "path.join basic"         ($r.Out -match "j=a/b/c\.txt")            ("got: " + ($r.Out -replace "`r?`n","|"))
Check "path.normalize a/c"      ($r.Out -match "n1=a/c")                   ("got: " + $r.Out)
Check "path.normalize leading .." ($r.Out -match "n2=\.\./\.\./x")        ("got: " + $r.Out + "  (ISSUE-P1)")
Check "path.basename"           ($r.Out -match "bn=c\.txt")               ("got: " + $r.Out)
Check "path.absolute under cwd" ($r.Out -match "abs=[A-Za-z]:[\\/].*rel/x") ("got: " + $r.Out)

# ---------- fs fixtures ----------
[IO.File]::WriteAllBytes((Join-Path $tmp "bom.txt"),      [byte[]](0xEF,0xBB,0xBF,0x21,0x21,0x21))
[IO.File]::WriteAllBytes((Join-Path $tmp "disk_crlf.txt"),[byte[]](0x58,0x0D,0x0A,0x59,0x0D,0x0A))
$roPath = Join-Path $tmp "ro.txt"
[IO.File]::WriteAllBytes($roPath, [byte[]](0x52,0x4F))
Set-ItemProperty $roPath -Name IsReadOnly -Value $true

# Chinese built by codepoints (PS 5.1 may misread literal CJK in a no-BOM .ps1).
#   nh    = U+4F60 U+597D  (ni hao)
#   zhDir = U+4E2D U+6587 + "dir"
$nh = -join ([char]0x4F60, [char]0x597D)
$zhDir = -join ([char]0x4E2D, [char]0x6587) + "dir"
$fssrc = @"
import fs
import hash
let b = "build/plat_tmp"
fs.write_text(b .. "/empty.txt", "")
println("empty=[" .. fs.read_text(b .. "/empty.txt") .. "]")
println("crlf_hex=" .. hash.hex(fs.read_text(b .. "/disk_crlf.txt")))
fs.write_text(b .. "/w_lf.txt", "a\nb")
println("wlf_hex=" .. hash.hex(fs.read_text(b .. "/w_lf.txt")))
println("miss=" .. str(fs.exists(b .. "/no_such_zzz.txt")))
fs.mkdir(b .. "/$zhDir")
fs.write_text(b .. "/$zhDir/z.txt", "$nh")
println("zh=" .. fs.read_text(b .. "/$zhDir/z.txt"))
"@
$r = Invoke-Siu "c_fs.siu" $fssrc
Check "fs empty read"           ($r.Out -match "empty=\[\]")               ("got: " + $r.Out)
Check "fs CRLF preserved on read" ($r.Out -match "crlf_hex=580d0a590d0a") ("got: " + $r.Out)
Check "fs write stays LF"       ($r.Out -match "wlf_hex=610a62")          ("got: " + $r.Out)
Check "fs missing exists=false" ($r.Out -match "miss=false")              ("got: " + $r.Out)
Check "fs chinese path"         ($r.Out -match ("zh=" + $nh))              ("got: " + $r.Out)

# readonly write -> expect E0603
$r = Invoke-Siu "c_fsro.siu" 'import fs
fs.write_text("build/plat_tmp/ro.txt","x")'
Check "fs readonly write E0603" (($r.Err + $r.Out) -match "SIU-E0603")     ("got: " + $r.Err)

# missing read -> docs row85 承诺 E0601
$r = Invoke-Siu "c_fsmiss.siu" 'import fs
fs.read_text("build/plat_tmp/no_such_zzz.txt")'
Check "fs missing read E0601"   (($r.Err + $r.Out) -match "SIU-E0601")     ("got: " + ($r.Err + $r.Out) + "  (ISSUE-F1: 当前 E0604)")
Set-ItemProperty $roPath -Name IsReadOnly -Value $false

# ---------- io ----------
# stdout/stderr 分离 + 中文 UTF-8 字节
Invoke-Siu "c_io1.siu" @'
println("OUT-A")
eprintln("ERR-B")
'@ | Out-Null
$outBytes = HexOf (Join-Path $tmp "_o_c_io1.siu.txt")
$errBytes = HexOf (Join-Path $tmp "_e_c_io1.siu.txt")
Check "io stdout has OUT-A not ERR-B" (($outBytes -match "4f55542d41") -and ($outBytes -notmatch "4552522d42")) ("stdout hex: " + $outBytes)
Check "io stderr has ERR-B not OUT-A" (($errBytes -match "4552522d42") -and ($errBytes -notmatch "4f55542d41")) ("stderr hex: " + $errBytes)

# Chinese stdout bytes must be UTF-8. 中文 = U+4E2D U+6587.
$zh2 = -join ([char]0x4E2D, [char]0x6587)
Invoke-Siu "c_iozh.siu" ("println(`"" + $zh2 + "`")") | Out-Null
$zhBytes = HexOf (Join-Path $tmp "_o_c_iozh.siu.txt")
$expectZhHex = (([Text.Encoding]::UTF8.GetBytes($zh2)) | ForEach-Object { $_.ToString("x2") }) -join ""
Check "io chinese stdout UTF-8" ($zhBytes.StartsWith($expectZhHex))          ("stdout hex: " + $zhBytes + " expect " + $expectZhHex)

# stdin 二进制：CRLF + 0x1A 必须原样保留
[IO.File]::WriteAllBytes((Join-Path $tmp "stdin.bin"), [byte[]](0x58,0x0D,0x0A,0x59,0x1A,0x5A))
$r = Invoke-Siu "c_iostdin.siu" @'
import io
import hash
println(hash.hex(io.read_all()))
'@ (Join-Path $tmp "stdin.bin")
Check "io stdin preserves CRLF & 0x1A" ($r.Out -match "580d0a591a5a")       ("got: " + $r.Out + "  (ISSUE-I1: 文本模式翻译/截断)")

# stdout 换行必须是 LF（0a），不是 CRLF
Check "io stdout newline is LF" (-not $outBytes.EndsWith("0d0a"))           ("stdout hex: " + $outBytes + "  (ISSUE-I2: 文本模式译成 CRLF)")

# ---------- os ----------
$r = Invoke-Siu "c_os.siu" @'
import os
import str as S
println("platform=" .. os.platform())
println("arch=" .. os.arch())
println("pid=" .. str(os.pid()))
let a = os.run("cmd /c echo hello")
println("r_ok=" .. str(a.ok) .. " r_code=" .. str(a.code) .. " r_has=" .. str(S.contains(a.stdout, "hello")))
let b = os.run("cmd /c exit 3")
println("b_ok=" .. str(b.ok) .. " b_code=" .. str(b.code))
'@
Check "os.platform windows"     ($r.Out -match "platform=windows")         ("got: " + $r.Out)
Check "os.arch x86_64"          ($r.Out -match "arch=x86_64")             ("got: " + $r.Out)
Check "os.pid positive"         ($r.Out -match "pid=\d+")                 ("got: " + $r.Out)
Check "os.run echo ok"          ($r.Out -match "r_ok=true" -and $r.Out -match "r_code=0" -and $r.Out -match "r_has=true") ("got: " + $r.Out)
Check "os.run exit3 status"     ($r.Out -match "b_ok=false" -and $r.Out -match "b_code=3") ("got: " + $r.Out)

# os.exit(42) -> 进程退出码 42
[IO.File]::WriteAllText((Join-Path $tmp "c_exit42.siu"), "import os`nos.exit(42)`n", (New-Object Text.UTF8Encoding($false)))
cmd /c "`"$exe`" run --no-warn `"$tmp\c_exit42.siu`" > NUL 2>&1" | Out-Null
Check "os.exit(42) process code 42" ($LASTEXITCODE -eq 42)                 ("process exit=" + $LASTEXITCODE)

# os.exit(256) -> E0515
$r = Invoke-Siu "c_exit256.siu" "import os`nos.exit(256)"
Check "os.exit(256) E0515"      (($r.Err + $r.Out) -match "SIU-E0515")     ("got: " + $r.Err)

# ---------- time ----------
$r = Invoke-Siu "c_time.siu" @'
import time
println("iso0=" .. time.iso(0))
println("isonow=" .. time.iso())
let m1 = time.monotonic()
time.sleep_ms(30)
let m2 = time.monotonic()
println("mono_ok=" .. str(m2 >= m1))
'@
Check "time.iso(0) epoch UTC Z" ($r.Out -match "iso0=1970-01-01T00:00:00Z") ("got: " + $r.Out)
Check "time.iso now ends with Z"($r.Out -match "isonow=\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z") ("got: " + $r.Out)
Check "time.monotonic monotone" ($r.Out -match "mono_ok=true")             ("got: " + $r.Out)

# ---------- env ----------
# ZHGLOBAL = "你好" (U+4F60 U+597D); expected UTF-8 bytes computed from codepoints.
$env:ZHGLOBAL = $nh
$r = Invoke-Siu "c_env.siu" @'
import env
import fs
println("ci=" .. str(len(env.get("PATH")) == len(env.get("Path"))))
println("nope=" .. str(env.get("NO_SUCH_VAR_QZQ")))
let zh = env.get("ZHGLOBAL")
if zh != nil { fs.write_text("build/plat_tmp/env_zh.txt", zh) }
'@
Remove-Item Env:\ZHGLOBAL
Check "env case-insensitive"    ($r.Out -match "ci=true")                  ("got: " + $r.Out)
Check "env missing nil"         ($r.Out -match "nope=nil")                ("got: " + $r.Out)
$zhEnvBytes = HexOf (Join-Path $tmp "env_zh.txt")
$expectNhHex = (([Text.Encoding]::UTF8.GetBytes($nh)) | ForEach-Object { $_.ToString("x2") }) -join ""
Check "env chinese value UTF-8" ($zhEnvBytes.StartsWith($expectNhHex))      ("env bytes=" + $zhEnvBytes + " expect " + $expectNhHex)

# ---------- import 相对当前文件 ----------
New-Item -ItemType Directory -Force -Path (Join-Path $tmp "modsub") | Out-Null
$modSrc = @'
export fn hi(){ return 1 }
'@
$impSrc = @'
import "modsub/m.siu" as m
println("imp=" .. str(m.hi()))
'@
[IO.File]::WriteAllText((Join-Path $tmp "modsub\m.siu"), $modSrc, (New-Object Text.UTF8Encoding($false)))
[IO.File]::WriteAllText((Join-Path $tmp "c_imp.siu"), $impSrc, (New-Object Text.UTF8Encoding($false)))
$exeAbs = (Resolve-Path $exe).Path
Push-Location D:\
cmd /c "`"$exeAbs`" run --no-warn `"D:\Siu\build\plat_tmp\c_imp.siu`" > `"D:\Siu\build\plat_tmp\_imp.txt`" 2>&1" | Out-Null
Pop-Location
$impOut = ""; if (Test-Path "build\plat_tmp\_imp.txt") { $impOut = [IO.File]::ReadAllText("build\plat_tmp\_imp.txt") }
Check "import relative to file" ($impOut -match "imp=1")                  ("got: " + $impOut)

# ---------- 汇总 ----------
Write-Host ""
Write-Host ("PLATFORM: " + $script:pass + "/" + $script:total + " PASS")
if ($script:failList.Count -gt 0) {
    Write-Host ""
    Write-Host "Failed checks:"
    $script:failList | ForEach-Object { Write-Host ("  - " + $_) }
    exit 1
}
exit 0
