# tests/run_resolver.ps1 — resolver / 模块图 / 作用域与闭包捕获 验收驱动
# 用法: powershell -ExecutionPolicy Bypass -File tests\run_resolver.ps1
# 产物: build\resolver_run.txt（命令 + 真实输出）
$ErrorActionPreference = 'Continue'
Set-Location (Split-Path $PSScriptRoot -Parent)   # 切到 D:\Siu

$exe = 'build\v_res\siu.exe'
if (-not (Test-Path $exe)) { $exe = 'build\siu.exe' }
if (-not (Test-Path $exe)) { Write-Host '找不到 siu.exe（先 tools\build_variant.bat res）'; exit 1 }
$exe = (Resolve-Path $exe).Path   # 绝对路径，便于切到别的 CWD 仍能调用

$log = 'build\resolver_run.txt'
"=== resolver suite @ $(Get-Date -Format o) ===" | Out-File $log -Encoding UTF8
"binary: $exe" | Out-File $log -Append -Encoding UTF8

$pass = 0
$fail = 0
$failList = @()

function Invoke-Siu {
    param([string]$Entry, [string]$Cwd, [switch]$NoWarn)
    $prev = Get-Location
    try {
        if ($Cwd) { Set-Location $Cwd }
        $argList = @('run')
        if ($NoWarn) { $argList += '--no-warn' }
        $argList += $Entry
        $out = & $script:exe @argList 2>&1 | Out-String
        $code = $LASTEXITCODE
        return [pscustomobject]@{ Out = $out; Code = $code }
    } finally {
        Set-Location $prev
    }
}

function Check {
    param([string]$Name, [bool]$Ok, [string]$Detail)
    if ($Ok) {
        $script:pass++
        Write-Host "PASS  $Name"
        "PASS  $Name  $Detail" | Out-File $script:log -Append -Encoding UTF8
    } else {
        $script:fail++
        $script:failList += "$Name ($Detail)"
        Write-Host "FAIL  $Name  $Detail"
        "FAIL  $Name  $Detail" | Out-File $script:log -Append -Encoding UTF8
    }
}

# ---------------------------------------------------------------------------
# 1) 正例：tests/resolver/*.siu（顶层，不含 bad/ mods/）
# ---------------------------------------------------------------------------
$posDir = 'tests\resolver'
$positives = Get-ChildItem $posDir -Filter '*.siu' | Sort-Object Name

foreach ($f in $positives) {
    $name = $f.Name
    # 默认 --no-warn 跑，exit 0 且无 error/FAIL
    $r = Invoke-Siu -Entry $f.FullName -NoWarn
    $detail = "exit=$($r.Code)"
    $ok = ($r.Code -eq 0) -and ($r.Out -notmatch 'error\[SIU') -and ($r.Out -notmatch 'FAIL')

    # 特殊用例：无 --no-warn 时必须出现 / 不出现 特定警告
    if ($name -eq 'scope_shadow.siu') {
        $r2 = Invoke-Siu -Entry $f.FullName
        $hasW0303 = ($r2.Out -match 'SIU-W0303')
        $detail = "exit=$($r2.Code) W0303=$( $hasW0303)"
        $ok = ($r2.Code -eq 0) -and $hasW0303 -and ($r2.Out -notmatch 'error\[SIU')
        "--- scope_shadow (no --no-warn) ---" | Out-File $log -Append -Encoding UTF8
        $r2.Out | Out-File $log -Append -Encoding UTF8
    }
    elseif ($name -eq 'scope_w0301.siu') {
        $r2 = Invoke-Siu -Entry $f.FullName
        $hasW0301 = ($r2.Out -match 'SIU-W0301')
        $detail = "exit=$($r2.Code) W0301_leak=$hasW0301"
        $ok = ($r2.Code -eq 0) -and (-not $hasW0301) -and ($r2.Out -notmatch 'error\[SIU')
        "--- scope_w0301 (no --no-warn, must NOT warn) ---" | Out-File $log -Append -Encoding UTF8
        $r2.Out | Out-File $log -Append -Encoding UTF8
    }
    elseif ($name -eq 'mod_once.siu') {
        $r2 = Invoke-Siu -Entry $f.FullName
        $cnt = ([regex]::Matches($r2.Out, 'ONCE_MOD_INIT_MARKER')).Count
        $detail = "exit=$($r2.Code) init_marker_count=$cnt"
        $ok = ($r2.Code -eq 0) -and ($cnt -eq 1) -and ($r2.Out -notmatch 'error\[SIU')
        "--- mod_once (marker count) ---" | Out-File $log -Append -Encoding UTF8
        $r2.Out | Out-File $log -Append -Encoding UTF8
    }

    Check -Name $name -Ok $ok -Detail $detail
    "--- $name (exit=$($r.Code)) ---" | Out-File $log -Append -Encoding UTF8
    ($r.Out -split "`n" | Select-Object -First 12) | Out-File $log -Append -Encoding UTF8
}

# ---------------------------------------------------------------------------
# 2) 反例：tests/resolver/bad/*.siu，头注释 // EXPECT: SIU-Exxxx EXIT: NN
# ---------------------------------------------------------------------------
$badFiles = Get-ChildItem 'tests\resolver\bad' -Filter '*.siu' | Sort-Object Name
foreach ($f in $badFiles) {
    $head = Get-Content $f.FullName -TotalCount 3 -Encoding UTF8
    $joined = ($head -join "`n")
    $m = [regex]::Match($joined, 'EXPECT:\s*(SIU-[EW]\d+).*?EXIT:\s*(\d+)')
    if (-not $m.Success) { continue }   # 无 EXPECT 头 = 辅助模块，跳过
    $wantCode = $m.Groups[1].Value
    $wantExit = [int]$m.Groups[2].Value
    $r = Invoke-Siu -Entry $f.FullName -NoWarn
    $hasCode = ($r.Out -match [regex]::Escape($wantCode))
    $ok = ($r.Code -eq $wantExit) -and $hasCode
    $detail = "exit=$($r.Code)/want$wantExit code=$wantCode present=$hasCode"
    Check -Name "bad/$($f.Name)" -Ok $ok -Detail $detail
    "--- bad/$($f.Name) (want $wantCode exit $wantExit, got exit=$($r.Code)) ---" | Out-File $log -Append -Encoding UTF8
    ($r.Out -split "`n" | Select-Object -First 10) | Out-File $log -Append -Encoding UTF8
}

# ---------------------------------------------------------------------------
# 3) 相对当前文件解析：从 C:\ 跑绝对路径入口（CWD 不影响）
# ---------------------------------------------------------------------------
$absEntry = (Resolve-Path 'tests\resolver\mod_relative.siu').Path
$r = Invoke-Siu -Entry $absEntry -Cwd 'C:\' -NoWarn
$ok = ($r.Code -eq 0) -and ($r.Out -match 'mod_relative: OK') -and ($r.Out -notmatch 'error\[SIU')
Check -Name 'cwd_independent (run from C:\)' -Ok $ok -Detail "exit=$($r.Code)"
"--- cwd_independent ---" | Out-File $log -Append -Encoding UTF8
$r.Out | Out-File $log -Append -Encoding UTF8

# ---------------------------------------------------------------------------
# 4) 规模夹具（生成到 build/resolver_fixtures）
# ---------------------------------------------------------------------------
$fx = 'build\resolver_fixtures'
New-Item -ItemType Directory -Force -Path $fx | Out-Null

# 4a) 200 模块链式 import
$chainDir = "$fx\chain"
New-Item -ItemType Directory -Force -Path $chainDir | Out-Null
"export fn v() { return 0 }" | Out-File -Encoding utf8 "$chainDir\m0.siu"
for ($i = 1; $i -lt 200; $i++) {
    "import `"m$($i-1).siu`" as P`nexport fn v() { return P.v() + 1 }" | Out-File -Encoding utf8 "$chainDir\m$i.siu"
}
"import `"m199.siu`" as C`nassert(C.v() == 199, 'chain200')`nprintln('chain200 OK')" | Out-File -Encoding utf8 "$chainDir\entry.siu"
$r = Invoke-Siu -Entry "$chainDir\entry.siu" -NoWarn
Check -Name 'scale_chain200' -Ok (($r.Code -eq 0) -and ($r.Out -match 'chain200 OK')) -Detail "exit=$($r.Code)"
"--- scale_chain200 ---" | Out-File $log -Append -Encoding UTF8
$r.Out | Out-File $log -Append -Encoding UTF8

# 4b) 同一模块被 20 个文件 import（只执行一次）
$shDir = "$fx\shared"
New-Item -ItemType Directory -Force -Path $shDir | Out-Null
"println('SHARED_INIT_MARKER')`nexport fn v() { return 1 }" | Out-File -Encoding utf8 "$shDir\shared.siu"
for ($i = 0; $i -lt 20; $i++) {
    "import `"shared.siu`" as S`nexport fn f$i() { return S.v() }" | Out-File -Encoding utf8 "$shDir\imp$i.siu"
}
$entryLines = @()
for ($i = 0; $i -lt 20; $i++) { $entryLines += "import `"imp$i.siu`" as I$i" }
$entryLines += "println('shared done')"
$entryLines -join "`n" | Out-File -Encoding utf8 "$shDir\entry.siu"
$r = Invoke-Siu -Entry "$shDir\entry.siu" -NoWarn
$cnt = ([regex]::Matches($r.Out, 'SHARED_INIT_MARKER')).Count
Check -Name 'scale_shared20_once' -Ok (($r.Code -eq 0) -and ($cnt -eq 1)) -Detail "exit=$($r.Code) marker=$cnt"
"--- scale_shared20 (marker=$cnt) ---" | Out-File $log -Append -Encoding UTF8
$r.Out | Out-File $log -Append -Encoding UTF8

# 4c) 深作用域嵌套 200 层
$deepLines = @()
for ($i = 0; $i -lt 200; $i++) { $deepLines += '{' }
$deepLines += 'let dv = 777'
$deepLines += 'assert(dv == 777, "deep")'
for ($i = 0; $i -lt 200; $i++) { $deepLines += '}' }
$deepLines += "println('deep200 OK')"
$deepLines -join "`n" | Out-File -Encoding utf8 "$fx\deep200.siu"
$r = Invoke-Siu -Entry "$fx\deep200.siu" -NoWarn
Check -Name 'scale_deep200' -Ok (($r.Code -eq 0) -and ($r.Out -match 'deep200 OK')) -Detail "exit=$($r.Code)"
"--- scale_deep200 ---" | Out-File $log -Append -Encoding UTF8
$r.Out | Out-File $log -Append -Encoding UTF8

# 4d) 声明 4000 个变量（低于 E0401 上限 65535，应正常）
$varLines = @()
for ($i = 0; $i -lt 4000; $i++) { $varLines += "let v$i = $i" }
$varLines += 'assert(v3999 == 3999, "vars4000")'
$varLines += "println('vars4000 OK')"
$varLines -join "`n" | Out-File -Encoding utf8 "$fx\vars4000.siu"
$r = Invoke-Siu -Entry "$fx\vars4000.siu" -NoWarn
Check -Name 'scale_vars4000' -Ok (($r.Code -eq 0) -and ($r.Out -match 'vars4000 OK')) -Detail "exit=$($r.Code)"
"--- scale_vars4000 ---" | Out-File $log -Append -Encoding UTF8
($r.Out -split "`n" | Select-Object -First 6) | Out-File $log -Append -Encoding UTF8

# 4e) E0401 边界：单函数内声明超过 65535 个局部 → E0401
#     （用一个函数体里塞 66000 个 let；模块顶层不计入函数局部上限，故包在 fn 内）
$bigLines = @('fn big() {')
for ($i = 0; $i -lt 66000; $i++) { $bigLines += "let z$i = $i" }
$bigLines += 'println(z0)'
$bigLines += '}'
$bigLines -join "`n" | Out-File -Encoding utf8 "$fx\overlocals.siu"
$r = Invoke-Siu -Entry "$fx\overlocals.siu" -NoWarn
$ok = ($r.Out -match 'SIU-E0401') -and ($r.Code -ne 0)
Check -Name 'scale_overlocals_E0401' -Ok $ok -Detail "exit=$($r.Code) hasE0401=$($r.Out -match 'SIU-E0401')"
"--- scale_overlocals (expect E0401) ---" | Out-File $log -Append -Encoding UTF8
($r.Out -split "`n" | Select-Object -First 6) | Out-File $log -Append -Encoding UTF8

# ---------------------------------------------------------------------------
# 5) --no-warn 隐藏条数
# ---------------------------------------------------------------------------
$warnSrc = "$fx\warner.siu"
"let aaa = 1`nlet bbb = 2`nlet ccc = 3`nprintln(aaa)" | Out-File -Encoding utf8 $warnSrc
$r = Invoke-Siu -Entry $warnSrc -NoWarn
$ok = ($r.Code -eq 0) -and ($r.Out -match '已按 --no-warn 隐藏') -and ($r.Out -match '2 条')
Check -Name 'nowarn_hidden_count' -Ok $ok -Detail "exit=$($r.Code)"
"--- nowarn_hidden ---" | Out-File $log -Append -Encoding UTF8
$r.Out | Out-File $log -Append -Encoding UTF8

# ---------------------------------------------------------------------------
# 汇总
# ---------------------------------------------------------------------------
$total = $pass + $fail
Write-Host ""
Write-Host "RESOLVER: $pass/$total PASS"
"RESOLVER: $pass/$total PASS" | Out-File $log -Append -Encoding UTF8
if ($failList.Count -gt 0) {
    Write-Host ""
    Write-Host "Failed:"
    $failList | ForEach-Object { Write-Host "  - $_" }
    $failList | Out-File $log -Append -Encoding UTF8
    exit 1
}
exit 0
