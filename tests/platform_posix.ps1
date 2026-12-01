# tests/platform_posix.ps1 - POSIX platform semantic checks (run on Linux/macOS)
# Usage on Linux: pwsh -File tests/platform_posix.ps1
# Prereq: run tools/build_posix.sh first to produce build/posix/siu.
# Exit: 0 = all PASS; 1 = some FAIL; 2 = binary missing (loud error, never silent pass).

$ErrorActionPreference = "Continue"
Set-Location (Split-Path $PSScriptRoot -Parent)   # -> repo root

$exe = "build/posix/siu"
if (-not (Test-Path $exe)) {
    Write-Host "[platform_posix] FATAL: cannot find $exe"
    Write-Host "[platform_posix] On Linux run: bash tools/build_posix.sh"
    exit 2
}
if (-not $IsLinux -and -not $IsMacOS) {
    Write-Host "[platform_posix] WARN: not Linux/macOS (IsLinux=$IsLinux IsMacOS=$IsMacOS)."
    Write-Host "[platform_posix] Assertions are POSIX semantics; may false-fail on Windows."
}

$tmp = "build/posix_tmp"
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
        $script:failList += ($name + "  --  " + $detail)
        Write-Host ("FAIL  " + $name + "  --  " + $detail)
    }
}

function Invoke-Siu([string]$siuName, [string]$siuSource) {
    $p = Join-Path $tmp $siuName
    [IO.File]::WriteAllText($p, $siuSource, (New-Object Text.UTF8Encoding($false)))
    $outFile = Join-Path $tmp ("_o_" + $siuName + ".txt")
    $errFile = Join-Path $tmp ("_e_" + $siuName + ".txt")
    if (Test-Path $outFile) { Remove-Item $outFile }
    if (Test-Path $errFile) { Remove-Item $errFile }
    & $exe run --no-warn $p > $outFile 2> $errFile
    $code = $LASTEXITCODE
    $o = ""; if (Test-Path $outFile) { $o = [IO.File]::ReadAllText($outFile) }
    $e = ""; if (Test-Path $errFile) { $e = [IO.File]::ReadAllText($errFile) }
    return @{ Out = $o; Code = $code; Err = $e }
}

Write-Host "=== POSIX platform semantic checks ==="
Write-Host ("exe = " + $exe)

# ---------- path ----------
$pathSrc = @'
import path
println("sep=" .. path.sep())
println("n1=" .. path.normalize("a//./b/../c"))
println("n2=" .. path.normalize("/a/b/../d/"))
println("bn=" .. path.basename("/a/b/c.txt"))
'@
$r = Invoke-Siu "p_path.siu" $pathSrc
Check "path separator is '/'"        ($r.Out -match "sep=/")                     ("got: " + $r.Out)
Check "path.normalize collapses"     ($r.Out -match "n1=a/c")                   ("got: " + $r.Out)
Check "path.normalize abs root"      ($r.Out -match "n2=/a/d")                  ("got: " + $r.Out)
Check "path.basename posix"          ($r.Out -match "bn=c\.txt")                ("got: " + $r.Out)

# ---------- fs binary: CRLF + NUL preserved ----------
[IO.File]::WriteAllBytes((Join-Path $tmp "disk_crlf.bin"), [byte[]](0x58,0x0D,0x0A,0x59,0x00,0x5A))
$fsSrc = @'
import fs
import hash
let b = "build/posix_tmp"
fs.write_text(b .. "/empty.txt", "")
println("empty=[" .. fs.read_text(b .. "/empty.txt") .. "]")
println("crlf_hex=" .. hash.hex(fs.read_text(b .. "/disk_crlf.bin")))
fs.write_text(b .. "/w_lf.txt", "a\nb")
println("wlf_hex=" .. hash.hex(fs.read_text(b .. "/w_lf.txt")))
println("miss=" .. str(fs.exists(b .. "/no_such_zzz.txt")))
'@
$r = Invoke-Siu "p_fs.siu" $fsSrc
Check "fs empty read"                 ($r.Out -match "empty=\[\]")               ("got: " + $r.Out)
Check "fs CRLF+NUL preserved"         ($r.Out -match "crlf_hex=580d0a59005a")   ("got: " + $r.Out)
Check "fs write stays LF"             ($r.Out -match "wlf_hex=610a62")          ("got: " + $r.Out)
Check "fs missing exists=false"       ($r.Out -match "miss=false")              ("got: " + $r.Out)

# UTF-8 path (Chinese built by codepoints to avoid PS 5.1 no-BOM GBK misread)
$zhDir = -join ([char]0x4E2D,[char]0x6587) + "dir"
$nh = -join ([char]0x4F60,[char]0x597D)
$utf8Src = "import fs`nfs.mkdir(`"build/posix_tmp/$zhDir`")`nfs.write_text(`"build/posix_tmp/$zhDir/z.txt`", `"$nh`")`nprintln(`"zh=`" .. fs.read_text(`"build/posix_tmp/$zhDir/z.txt`"))`n"
$r = Invoke-Siu "p_utf8.siu" $utf8Src
Check "fs UTF-8 path roundtrip"       ($r.Out -match ("zh=" + $nh))              ("got: " + $r.Out)

# ---------- os.run / exit code / pipe ----------
$osSrc = @'
import os
import str as S
println("platform=" .. os.platform())
println("pid=" .. str(os.pid()))
let a = os.run("echo hello-posix")
println("a_code=" .. str(a.code) .. " a_has=" .. str(S.contains(a.stdout, "hello-posix")))
let b = os.run("sh -c 'echo out1 >&1; echo err1 >&2; exit 3'")
println("b_code=" .. str(b.code) .. " b_err=" .. S.trim(b.stderr))
'@
$r = Invoke-Siu "p_os.siu" $osSrc
Check "os.platform linux"             ($r.Out -match "platform=linux")          ("got: " + $r.Out)
Check "os.pid positive"               ($r.Out -match "pid=\d+")                 ("got: " + $r.Out)
Check "os.run echo capture"           ($r.Out -match "a_code=0" -and $r.Out -match "a_has=true") ("got: " + $r.Out)
Check "os.run exit 3 + stderr split"  ($r.Out -match "b_code=3" -and $r.Out -match "b_err=err1") ("got: " + $r.Out)

# ---------- env ----------
$env:ZHGLOBAL_POSIX = $nh
$envSrc = @'
import env
println("nope=" .. str(env.get("NO_SUCH_VAR_QZQ_POSIX")))
let v = env.get("ZHGLOBAL_POSIX")
println("have=" .. str(v != nil))
env.set("SIU_TEST_POSIX", "abc")
println("set=" .. env.get("SIU_TEST_POSIX"))
'@
$r = Invoke-Siu "p_env.siu" $envSrc
Remove-Item Env:\ZHGLOBAL_POSIX -ErrorAction SilentlyContinue
Check "env missing -> nil"            ($r.Out -match "nope=nil")                ("got: " + $r.Out)
Check "env get set roundtrip"         ($r.Out -match "have=true" -and $r.Out -match "set=abc") ("got: " + $r.Out)

# ---------- time ----------
$timeSrc = @'
import time
println("now=" .. time.iso())
let m1 = time.monotonic()
time.sleep_ms(30)
let m2 = time.monotonic()
println("mono_ok=" .. str(m2 >= m1))
'@
$r = Invoke-Siu "p_time.siu" $timeSrc
Check "time.iso UTC Z format"         ($r.Out -match "now=\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z") ("got: " + $r.Out)
Check "time.monotonic monotone"       ($r.Out -match "mono_ok=true")            ("got: " + $r.Out)

# ---------- argv ----------
$argvSrc = @'
import sys
println("argc=" .. str(sys.argc()))
'@
[IO.File]::WriteAllText((Join-Path $tmp "p_argv.siu"), $argvSrc, (New-Object Text.UTF8Encoding($false)))
& $exe run --no-warn (Join-Path $tmp "p_argv.siu") foo bar > (Join-Path $tmp "_argv.txt") 2>&1
$argvOut = [IO.File]::ReadAllText((Join-Path $tmp "_argv.txt"))
Check "sys.argv sees args"            ($argvOut -match "argc=")                  ("got: " + $argvOut)

# ---------- summary ----------
Write-Host ""
Write-Host ("PLATFORM: " + $script:pass + "/" + $script:total + " PASS")
if ($script:failList.Count -gt 0) {
    Write-Host ""
    Write-Host "Failed checks:"
    $script:failList | ForEach-Object { Write-Host ("  - " + $_) }
    exit 1
}
exit 0
