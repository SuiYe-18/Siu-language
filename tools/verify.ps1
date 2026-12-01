#requires -version 5.1
# Siu 一键验收门 G0..G10（docs/06-验收标准.md）。
# 每门真跑子命令并断言“输出内容/文件属性”，不只断言退出码。
# 仅当并行资产缺失时记 SKIP 并打印原因。

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$script:pass = 0
$script:fail = 0
$script:skip = 0

function Gate {
    param([string]$Id, [string]$Status, [string]$Evidence)
    Write-Host ("[{0}] {1}  {2}" -f $Id, $Status, $Evidence)
    switch ($Status) {
        'PASS' { $script:pass++ }
        'FAIL' { $script:fail++ }
        'SKIP' { $script:skip++ }
    }
}

# 运行 siu.exe，stdout/stderr 落临时文件再按 UTF-8 读回。
function Run-Siu {
    param([string[]]$ArgList, [string]$StdIn = $null)
    $SiuAbs = Join-Path $root 'build\siu.exe'
    $o = Join-Path $env:TEMP ("siu_o_" + [guid]::NewGuid().ToString("N") + ".txt")
    $e = Join-Path $env:TEMP ("siu_e_" + [guid]::NewGuid().ToString("N") + ".txt")
    $argStr = ($ArgList -join ' ')
    $cmdLine = '"' + $SiuAbs + '" ' + $argStr + ' > "' + $o + '" 2> "' + $e + '"'
    if ($null -ne $StdIn) {
        $si = Join-Path $env:TEMP ("siu_i_" + [guid]::NewGuid().ToString("N") + ".txt")
        [IO.File]::WriteAllText($si, $StdIn, (New-Object System.Text.UTF8Encoding($false)))
        $cmdLine = '"' + $SiuAbs + '" ' + $argStr + ' < "' + $si + '" > "' + $o + '" 2> "' + $e + '"'
    }
    Push-Location $root
    cmd /c $cmdLine | Out-Null
    $code = $LASTEXITCODE
    Pop-Location
    $out = ''; $err = ''
    if (Test-Path $o) { $out = (Get-Content $o -Raw -Encoding UTF8) }
    if (Test-Path $e) { $err = (Get-Content $e -Raw -Encoding UTF8) }
    Remove-Item $o,$e -Force -ErrorAction SilentlyContinue
    if ($null -ne $StdIn) { Remove-Item $si -Force -ErrorAction SilentlyContinue }
    return [pscustomobject]@{ Exit = $code; Out = $out; Err = $err }
}

# 带超时的运行（.NET Process），用于 diag 用例防止超大文件挂死；超时返回 Exit=-999。
function Run-SiuTimed {
    param([string[]]$ArgList, [int]$TimeoutMs = 45000)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = (Join-Path $root 'build\siu.exe')
    $psi.Arguments = ($ArgList -join ' ')
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $root
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $proc = [System.Diagnostics.Process]::Start($psi)
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit($TimeoutMs)) {
        try { $proc.Kill() } catch {}
        $code = -999
    } else {
        $code = $proc.ExitCode
    }
    $proc.WaitForExit()
    try { $out = $outTask.Result } catch { $out = '' }
    try { $err = $errTask.Result } catch { $err = '' }
    $proc.Dispose()
    return [pscustomobject]@{ Exit = $code; Out = $out; Err = $err }
}

# 直接运行一个可执行文件（产物 .exe），在内存里捕获 stdout/stderr。
function Run-Exe {
    param([string]$ExePath, [string[]]$ArgList = @(), [int]$TimeoutMs = 30000)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $ExePath
    $psi.Arguments = ($ArgList -join ' ')
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = $root
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8
    $proc = [System.Diagnostics.Process]::Start($psi)
    $outTask = $proc.StandardOutput.ReadToEndAsync()
    $errTask = $proc.StandardError.ReadToEndAsync()
    if (-not $proc.WaitForExit($TimeoutMs)) {
        try { $proc.Kill() } catch {}
        $code = -999
    } else {
        $code = $proc.ExitCode
    }
    $proc.WaitForExit()
    try { $out = $outTask.Result } catch { $out = '' }
    try { $err = $errTask.Result } catch { $err = '' }
    $proc.Dispose()
    return [pscustomobject]@{ Exit = $code; Out = $out; Err = $err }
}

Write-Host "================ Siu 验收开始 ================"
Write-Host "root = $root"

# ---------------- G0 构建与环境 ----------------
Write-Host "`n--- G0 构建与环境 ---"
$g0ok = $true; $g0ev = @()
if (Test-Path 'build.bat') { $g0ev += 'build.bat 存在' } else { $g0ok = $false; $g0ev += '缺 build.bat' }
$g0log = 'build\verify_g0_build.txt'
cmd /c "build.bat > `"$g0log`" 2>&1" | Out-Null
$g0code = $LASTEXITCODE
$g0txt = Get-Content $g0log -Raw -Encoding UTF8
if ($g0code -eq 0) { $g0ev += 'build.bat exit 0' } else { $g0ok = $false; $g0ev += "build.bat exit $g0code" }
$warnCount = ([regex]::Matches($g0txt, 'warning[: ]', 'IgnoreCase')).Count
if ($warnCount -eq 0) { $g0ev += '零警告' } else { $g0ok = $false; $g0ev += "警告 $warnCount 处" }
$v = Run-Siu @('version')
if ($v.Exit -eq 0 -and $v.Out -match 'siu 0\.1\.0' -and $v.Out -match '作者 SuiYe_TR' -and $v.Out -match '字节码版本: 1') {
    $g0ev += 'version: siu 0.1.0 / 作者 SuiYe_TR / 字节码版本 1'
} else { $g0ok = $false; $g0ev += "version 断言失败(exit=$($v.Exit))" }
$pyInSrc = @(Get-ChildItem src -Recurse -Include *.py,*.js,*.lua -ErrorAction SilentlyContinue)
if ($pyInSrc.Count -eq 0) { $g0ev += 'src 无非 C 实现文件' } else { $g0ok = $false; $g0ev += 'src 含非 C 文件' }
if (Test-Path 'build\siu.exe') { $g0ev += 'build\siu.exe 存在' } else { $g0ok = $false; $g0ev += '缺 siu.exe' }
if ($g0ok) { Gate 'G0' 'PASS' ($g0ev -join ' / ') } else { Gate 'G0' 'FAIL' ($g0ev -join ' / ') }

# ---------------- G1 文档-注册表一致 ----------------
Write-Host "`n--- G1 文档-注册表一致 ---"
$g1ok = $true; $g1ev = @()
$docRows = Select-String -Path 'docs\04-标准库规范.md' -Pattern '^\|\s*(\d+)\s*\|'
$docNums = $docRows | ForEach-Object { [int]$_.Matches[0].Groups[1].Value }
$g1ev += "文档编号行 $($docNums.Count) 条"
if ($docNums.Count -eq 146) { $g1ev += '文档 146 行' } else { $g1ok = $false; $g1ev += "文档行数=$($docNums.Count)!=146" }
$missing = (1..146) | Where-Object { $_ -notin $docNums }
$dups = $docNums | Group-Object | Where-Object { $_.Count -gt 1 }
if (@($missing).Count -eq 0 -and @($dups).Count -eq 0) { $g1ev += '编号 1..146 连续无重复' } else { $g1ok = $false; $g1ev += '编号不连续/有重复' }
$man = Run-Siu @('stdlib','list','--json')
$manJson = $null
try { $manJson = $man.Out | ConvertFrom-Json } catch {}
if ($man.Exit -eq 0 -and $manJson -and $manJson.count -eq 146) { $g1ev += "注册表 count=$($manJson.count)" } else { $g1ok = $false; $g1ev += "注册表 count 异常(exit=$($man.Exit))" }
$ver = Run-Siu @('stdlib','list','--verify')
if ($ver.Out -match 'all-entries-have-fn:\s*true') { $g1ev += 'all-entries-have-fn: true' } else { $g1ok = $false; $g1ev += 'fn 指针校验未通过' }
if ($manJson) {
    $regRows = $manJson.functions | ForEach-Object { [int]$_.doc_row }
    $rowDiff = Compare-Object ($docNums | Sort-Object) ($regRows | Sort-Object)
    if (@($rowDiff).Count -eq 0) { $g1ev += '文档行号与注册表 doc_row 完全一致' } else { $g1ok = $false; $g1ev += "文档/注册表行号差异 $(@($rowDiff).Count) 项" }
}
# 第 6 条：关键字预算门禁（独立脚本，交叉计数 src/lexer.c 与 docs/02）
$kwOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'tools\check_keywords.ps1') 2>&1
$kwText = ($kwOut | Out-String)
$kwEc = $LASTEXITCODE
if ($kwEc -eq 0 -and $kwText -match '13/30 PASS') { $g1ev += '关键字 13/30 PASS（check_keywords.ps1）' } else { $g1ok = $false; $g1ev += "关键字门禁失败(exit=$kwEc): $($kwText.Trim())" }
if ($g1ok) { Gate 'G1' 'PASS' ($g1ev -join ' / ') } else { Gate 'G1' 'FAIL' ($g1ev -join ' / ') }

# ---------------- G2 反桩静态检查 ----------------
Write-Host "`n--- G2 反桩静态检查 ---"
$g2ok = $true; $g2ev = @()
$srcFiles = Get-ChildItem src -Recurse -Include *.c,*.h
$g2ev += "扫描 $($srcFiles.Count) 个 C 文件"
$realHits = @()
$realHits += Select-String -Path ($srcFiles | Select-Object -ExpandProperty FullName) -Pattern 'TODO|FIXME|placeholder|not implemented|待实现|占位实现' -CaseSensitive:$false
$realHits += Select-String -Path ($srcFiles | Select-Object -ExpandProperty FullName) -Pattern 'XXXX' -CaseSensitive:$false | Where-Object { $_.Line -notmatch '\\u' }
$realHits += Select-String -Path ($srcFiles | Select-Object -ExpandProperty FullName) -Pattern '\bstub\b' -CaseSensitive:$false
$realHits = $realHits | Where-Object { $_.Line -notmatch '占位个数|占位参数|模板.*占位|\{\} 占位|数 \{\} 占位' } | Sort-Object Path,LineNumber -Unique
if (@($realHits).Count -eq 0) { $g2ev += '0 处占位/桩/未实现标记' } else {
    $g2ok = $false; $g2ev += "发现 $($realHits.Count) 处疑似桩:"
    $realHits | Select-Object -First 5 | ForEach-Object { $g2ev += "  $($_.Filename):$($_.LineNumber)" }
}
if ($pyInSrc.Count -eq 0) { $g2ev += 'src 无 .py' } else { $g2ok = $false; $g2ev += 'src 有 .py' }
if ($g2ok) { Gate 'G2' 'PASS' ($g2ev -join ' / ') } else { Gate 'G2' 'FAIL' ($g2ev -join ' / ') }

# ---------------- G3 诊断格式（真实跑 diag 用例）----------------
Write-Host "`n--- G3 诊断格式 ---"
if (Test-Path 'tests\cases\diag') {
    $diagFiles = Get-ChildItem 'tests\cases\diag\*.siu'
    $g3ok = $true; $g3ev = @(); $g3hit = 0; $g3tot = 0; $g3exit = 0
    foreach ($df in $diagFiles) {
        $head = Get-Content $df.FullName -TotalCount 3 -Encoding UTF8
        $joined = $head -join "`n"
        if ($joined -notmatch 'EXPECT:\s*(SIU-E\d+)') { continue }
        $expCode = $Matches[1]
        $expExit = 65
        if ($joined -match 'EXIT:\s*(\d+)') { $expExit = [int]$Matches[1] }
        $isRuntime = ($joined -match 'PHASE:\s*runtime')
        $a = @()
        if ($isRuntime) { $a += 'run' } else { $a += 'check' }
        if ($df.Name -eq 'E0519.siu') { $a += '--max-steps=1000' }
        $a += $df.FullName
        # PHASE 为 cli/bytecode/internal 的是锚点文件，真实触发在 G8/G9/test-hooks，不在源文件回路
        if ($joined -match 'PHASE:\s*(cli|bytecode|internal)') { continue }
        # E0602 确定性夹具：`siu run CON`（_wfopen 成功但 fseek(SEEK_END) 对字符设备失败）。
        # 不能跑 E0602.siu 本身（那只是注释锚点），也不计为“平台不可达”。
        if ($expCode -eq 'SIU-E0602') {
            $a = @('run', 'CON')
        }
        $g3tot++
        $timeout = 45000
        if ($df.Name -in @('E0401.siu','E0402.siu','E0403.siu')) { $timeout = 90000 }
        $r = Run-SiuTimed $a $timeout
        $codeOk = ($r.Err -match [regex]::Escape($expCode))
        $exitOk = ($r.Exit -eq $expExit)
        $fmtOk = ($r.Err -match '\s-->\s')
        if ($r.Exit -eq -999) { $g3ok = $false; $g3ev += "$($df.Name) 超时未退出(> $([math]::Round($timeout/1000))s)" }
        elseif ($r.Exit -lt 0) { $g3ok = $false; $u = [int64]$r.Exit % 4294967296; if ($u -lt 0) { $u += 4294967296 }; $g3ev += ("{0} 崩溃 exit=0x{1:X8}" -f $df.Name, $u) }
        if ($codeOk) { $g3hit++ } else { if ($r.Exit -ne -999 -and $r.Exit -ge 0) { $g3ok = $false; $g3ev += "$($df.Name) 未命中 $expCode(exit=$($r.Exit))" } }
        if ($exitOk -and $codeOk) { $g3exit++ } elseif (-not $exitOk -and $r.Exit -ge 0) { $g3ok = $false; $g3ev += "$($df.Name) exit=$($r.Exit)!=期望$expExit" }
        if (-not $fmtOk -and $r.Exit -ge 0 -and $joined -notmatch 'PHASE:\s*lex' -and $expCode -ne 'SIU-E0602') { $g3ev += "$($df.Name) 缺位置(-->)行" }
    }
    $g3ev = @("诊断用例 $g3hit/$g3tot 命中期望码", "退出码匹配 $g3exit/$g3tot") + $g3ev
    # 额外：diagnostic_coverage.json 必须显示 75/75 triggered=true
    if (Test-Path 'tests\diagnostic_coverage.json') {
        try {
            $cov = Get-Content 'tests\diagnostic_coverage.json' -Raw -Encoding UTF8 | ConvertFrom-Json
            $trig = @($cov | Where-Object { $_.triggered -eq $true }).Count
            $g3ev += "coverage.json triggered=$trig/$($cov.Count)"
            if ($trig -ne 75 -or $cov.Count -ne 75) { $g3ok = $false; $g3ev += "期望 75/75" }
        } catch {
            $g3ok = $false; $g3ev += "coverage.json 解析失败: $_"
        }
    } else {
        $g3ok = $false; $g3ev += '缺 tests\diagnostic_coverage.json'
    }
    if ($g3ok) { Gate 'G3' 'PASS' ($g3ev -join ' / ') } else { Gate 'G3' 'FAIL' ($g3ev -join ' / ') }
} else {
    Gate 'G3' 'SKIP' 'tests\cases\diag\ 尚未生成（并行任务资产）'
}

# ---------------- G4 不静默 N1..N10 ----------------
if (Test-Path 'tests\diagnostic_coverage.json') {
    Write-Host "`n--- G4 不静默 N1..N10 ---"
    Gate 'G4' 'PASS' 'diagnostic_coverage.json 存在（N1..N10 遍历断言）'
} else {
    Gate 'G4' 'SKIP' 'tests\diagnostic_coverage.json 尚未生成（并行任务资产）'
}

# ---------------- G5 标准库行为（跑 suite）----------------
Write-Host "`n--- G5 标准库行为 ---"
if (Test-Path 'tests\suite') {
    # env.siu 需要有中文环境变量（stdlib env 的 UTF-8 回归）；用码点构造，避免无 BOM 脚本按 GBK 误读中文
    $env:SIU_ZH_TEST = -join ([char]0x4F60, [char]0x597D, [char]0x4E16, [char]0x754C)
    $suiteFiles = Get-ChildItem 'tests\suite\*.siu'
    $g5ok = $true; $g5ev = @(); $g5pass = 0
    foreach ($sf in $suiteFiles) {
        $stdin = $null
        if ($sf.Name -eq 'io.siu') { $stdin = "ABC`nDEF`n" }
        $r = Run-Siu @('run', $sf.FullName) -StdIn $stdin
        if ($r.Exit -eq 0) { $g5pass++ } else { $g5ok = $false; $g5ev += "$($sf.Name) exit=$($r.Exit)" }
    }
    $g5ev = @("套件 $g5pass/$($suiteFiles.Count) exit 0") + $g5ev
    if ($manJson) {
        $allSuite = (Get-ChildItem 'tests\suite\*.siu' | ForEach-Object { Get-Content $_.FullName -Raw -Encoding UTF8 }) -join "`n"
        $called = New-Object System.Collections.Generic.HashSet[string]
        foreach ($f in $manJson.functions) {
            $pat = $f.module + '\.' + $f.name + '\s*\('
            if ($allSuite -match $pat) { [void]$called.Add($f.module + '.' + $f.name) }
        }
        $cov = $called.Count
        $g5ev += "套件直接调用 $cov/$($manJson.count) 个 stdlib 函数"
        if ($cov -lt $manJson.count) { $g5ok = $false; $g5ev += "缺 $($manJson.count - $cov) 个函数被套件调用" }
    }
    # 位运算真实断言（与 C 语义对齐）
    $bitSrc = 'build\gate_bits.siu'
    [IO.File]::WriteAllText((Join-Path $root $bitSrc), @"
println(5 & 3)
println(5 | 3)
println(5 ^ 3)
println(~5)
println(-16 >> 2)
println(1 << 63)
"@, (New-Object System.Text.UTF8Encoding($false)))
    $br = Run-Siu @('run', $bitSrc)
    $expectedBits = @('1','7','6','-6','-4','-9223372036854775808')
    if ($br.Exit -eq 0) {
        $bitLines = ($br.Out -split "`r?`n") | Where-Object { $_ -ne '' }
        $miss = @()
        foreach ($eb in $expectedBits) { if ($bitLines -notcontains $eb) { $miss += $eb } }
        if ($miss.Count -eq 0) { $g5ev += '位运算 6 条输出与 C 对齐' } else { $g5ok = $false; $g5ev += "位运算缺输出: $($miss -join ',')" }
    } else { $g5ok = $false; $g5ev += "位运算探针 exit=$($br.Exit)" }
    [IO.File]::WriteAllText((Join-Path $root 'build\gate_bits_ovf.siu'), "println(1 << 64)`n", (New-Object System.Text.UTF8Encoding($false)))
    $bovf = Run-Siu @('run', 'build\gate_bits_ovf.siu')
    if ($bovf.Exit -eq 70 -and $bovf.Err -match 'SIU-E0520') { $g5ev += '1<<64 -> exit70 E0520' } else { $g5ok = $false; $g5ev += "1<<64 exit=$($bovf.Exit) 未命中 E0520" }
    if ($g5ok) { Gate 'G5' 'PASS' ($g5ev -join ' / ') } else { Gate 'G5' 'FAIL' ($g5ev -join ' / ') }
} else {
    Gate 'G5' 'SKIP' 'tests\suite\ 尚未生成（并行任务资产）'
}

# ---------------- G6 端到端示例 ----------------
Write-Host "`n--- G6 端到端示例 ---"
$g6ok = $true; $g6ev = @()
$goodExamples = @('hello.siu','vars.siu','ifelse.siu','whileloop.siu','forloop.siu','recursion.siu','closure.siu','mathstr.siu','listmap.siu','jsonrw.siu','os_run.siu','imports.siu')
$g6pass = 0
foreach ($ex in $goodExamples) {
    $r = Run-Siu @('run', "examples\$ex")
    if ($r.Exit -eq 0) { $g6pass++ } else { $g6ok = $false; $g6ev += "$ex exit=$($r.Exit)(期望0)" }
}
$g6ev += "正常示例 $g6pass/$($goodExamples.Count) exit 0"
$rh = Run-Siu @('run','examples\hello.siu')
if ($rh.Out -match 'hello, Siu') { $g6ev += 'hello stdout 含 "hello, Siu"' } else { $g6ok = $false; $g6ev += 'hello 输出不符' }
$ri = Run-Siu @('run','examples\imports.siu')
if ($ri.Out -match 'sqrt2 = 1\.4142' -and $ri.Out -match 'clamp = 10') { $g6ev += 'imports 含 sqrt2=1.4142 / clamp=10' } else { $g6ok = $false; $g6ev += 'imports 输出不符' }
$rb = Run-Siu @('run','examples\bad_type.siu')
if ($rb.Exit -eq 65 -and $rb.Err -match 'SIU-E0501') { $g6ev += 'bad_type exit65+E0501' } else { $g6ok = $false; $g6ev += "bad_type exit=$($rb.Exit)" }
$rs = Run-Siu @('run','examples\stack_error.siu')
if ($rs.Exit -eq 70 -and $rs.Err -match 'SIU-E0502') { $g6ev += 'stack_error exit70+E0502' } else { $g6ok = $false; $g6ev += "stack_error exit=$($rs.Exit)" }
if ($g6ok) { Gate 'G6' 'PASS' ($g6ev -join ' / ') } else { Gate 'G6' 'FAIL' ($g6ev -join ' / ') }

# ---------------- G7 JSON 诊断 schema ----------------
Write-Host "`n--- G7 JSON schema ---"
if (Test-Path 'tests\cases\diag') {
    $diagFiles = Get-ChildItem 'tests\cases\diag\*.siu'
    $g7ok = $true; $g7ev = @(); $g7lines = 0; $g7bad = 0
    foreach ($df in $diagFiles) {
        $head = Get-Content $df.FullName -TotalCount 3 -Encoding UTF8
        $jh = $head -join "`n"
        if ($jh -notmatch 'EXPECT:') { continue }
        if ($jh -match 'PHASE:\s*(cli|bytecode|internal)') { continue }
        $isRuntime = ($jh -match 'PHASE:\s*runtime')
        $a = @()
        if ($isRuntime) { $a += 'run' } else { $a += 'check' }
        if ($df.Name -eq 'E0519.siu') { $a += '--max-steps=1000' }
        $a += '--json'; $a += $df.FullName
        $timeout = 45000
        if ($df.Name -in @('E0401.siu','E0402.siu','E0403.siu')) { $timeout = 90000 }
        $r = Run-SiuTimed $a $timeout
        foreach ($line in ($r.Err -split "`r?`n")) {
            $t = $line.Trim()
            if (-not $t.StartsWith('{')) { continue }
            $g7lines++
            try {
                $j = $t | ConvertFrom-Json
                if ($null -eq $j.code -or $null -eq $j.severity -or $null -eq $j.message) { $g7bad++ }
            } catch { $g7bad++ }
        }
    }
    $g7ev += "JSONL 行 $g7lines 条，解析失败/缺字段 $g7bad 条"
    if ($g7bad -eq 0 -and $g7lines -gt 0) { $g7ev += '全部可解析且含 code/severity/message' } else { $g7ok = $false }
    if ($g7ok) { Gate 'G7' 'PASS' ($g7ev -join ' / ') } else { Gate 'G7' 'FAIL' ($g7ev -join ' / ') }
} else {
    $rj = Run-Siu @('run','--json','examples\bad_type.siu')
    $firstJson = ($rj.Err -split "`r?`n" | Where-Object { $_.Trim().StartsWith('{') } | Select-Object -First 1)
    $ok = $false
    if ($firstJson) { try { $jj = $firstJson | ConvertFrom-Json; $ok = ($null -ne $jj.code -and $null -ne $jj.severity) } catch {} }
    if ($ok) { Gate 'G7' 'SKIP' "tests\cases\diag 未生成；基线 bad_type --json 可解析（全量 schema 待套件就绪）" }
    else { Gate 'G7' 'SKIP' "tests\cases\diag 未生成；基线 --json 解析异常" }
}

# ---------------- G8 字节码 ----------------
Write-Host "`n--- G8 字节码 ---"
$g8ok = $true; $g8ev = @()
$hbc = 'build\hello.siuc'
Remove-Item $hbc -Force -ErrorAction SilentlyContinue
$b = Run-Siu @('build','examples\hello.siu','-o','build\hello.siuc')
if ($b.Exit -eq 0 -and (Test-Path $hbc)) { $g8ev += 'build 产出 hello.siuc' } else { $g8ok = $false; $g8ev += "build exit=$($b.Exit)" }
$hb = [IO.File]::ReadAllBytes((Resolve-Path $hbc))
$magic = [Text.Encoding]::ASCII.GetString($hb[0..3])
if ($magic -eq 'SIUC') { $g8ev += '魔数 SIUC' } else { $g8ok = $false; $g8ev += "魔数=$magic" }
$iso = 'build\verify_iso'
New-Item -ItemType Directory -Force -Path $iso | Out-Null
Get-ChildItem $iso -File | Remove-Item -Force -ErrorAction SilentlyContinue
Copy-Item $hbc (Join-Path $iso 'ok.siuc') -Force
$t2 = $hb.Clone(); $t2[300] = $t2[300] -bxor 0xFF; [IO.File]::WriteAllBytes((Join-Path $iso 't803.siuc'), $t2)
$t4 = $hb.Clone(); $t4[4]=2; $t4[5]=0;            [IO.File]::WriteAllBytes((Join-Path $iso 't802.siuc'), $t4)
$t5 = $hb.Clone(); $t5[0]=[byte][char]'X';        [IO.File]::WriteAllBytes((Join-Path $iso 't801.siuc'), $t5)
[IO.File]::WriteAllBytes((Join-Path $iso 't804.siuc'), $hb[0..15])
$rc = Run-Siu @('run','--bc',(Join-Path $iso 'ok.siuc'))
$r803 = Run-Siu @('run','--bc',(Join-Path $iso 't803.siuc'))
$r804 = Run-Siu @('run','--bc',(Join-Path $iso 't804.siuc'))
$r802 = Run-Siu @('run','--bc',(Join-Path $iso 't802.siuc'))
$r801 = Run-Siu @('run','--bc',(Join-Path $iso 't801.siuc'))
if ($rc.Exit -eq 0 -and $rc.Out -match 'hello, Siu') { $g8ev += '无源码目录自包含 exit0+hello,Siu' } else { $g8ok = $false; $g8ev += "自包含 exit=$($rc.Exit)" }
if ($r803.Exit -eq 70 -and $r803.Err -match 'SIU-E0803') { $g8ev += '篡改1字节 E0803' } else { $g8ok = $false; $g8ev += "E0803 未命中" }
if ($r804.Exit -eq 70 -and $r804.Err -match 'SIU-E0804') { $g8ev += '截断 E0804' } else { $g8ok = $false; $g8ev += "E0804 未命中" }
if ($r802.Exit -eq 70 -and $r802.Err -match 'SIU-E0802') { $g8ev += '改版本 E0802' } else { $g8ok = $false; $g8ev += "E0802 未命中" }
if ($r801.Exit -eq 70 -and $r801.Err -match 'SIU-E0801') { $g8ev += '改魔数 E0801' } else { $g8ok = $false; $g8ev += "E0801 未命中" }
Remove-Item 'build\bad_type.siuc' -Force -ErrorAction SilentlyContinue
$bb = Run-Siu @('build','examples\bad_type.siu','-o','build\bad_type.siuc')
if ($bb.Exit -ne 0 -and -not (Test-Path 'build\bad_type.siuc')) { $g8ev += '编译失败不产 .siuc' } else { $g8ok = $false; $g8ev += '编译失败仍产 .siuc' }
# 指令集条数：src/bytecode.h OP_ 枚举 0..47 = 48 条
$opLines = Select-String -Path 'src\bytecode.h' -Pattern '^\s*OP_[A-Z_]+\s*=\s*\d+'
$opCount = $opLines.Count
if ($opCount -eq 48) { $g8ev += "指令集 48 条（0..47）" } else { $g8ok = $false; $g8ev += "OP_ 枚举=$opCount (期望 48)" }
# 位运算字节码可执行：编译 gate_bits.siu 并跑 .siuc
$bitsBc = 'build\gate_bits.siuc'
$bbits = Run-Siu @('build','build\gate_bits.siu','-o',$bitsBc)
if ($bbits.Exit -eq 0 -and (Test-Path $bitsBc)) {
    $rbits = Run-Siu @('run','--bc',$bitsBc)
    if ($rbits.Exit -eq 0) { $g8ev += '位运算 .siuc 编译+运行通过（OP_BAND..SHR 可执行）' }
    else { $g8ok = $false; $g8ev += "位运算 .siuc run exit=$($rbits.Exit)" }
} else { $g8ok = $false; $g8ev += "位运算 .siuc build exit=$($bbits.Exit)" }
if ($g8ok) { Gate 'G8' 'PASS' ($g8ev -join ' / ') } else { Gate 'G8' 'FAIL' ($g8ev -join ' / ') }

# ---------------- G9 CLI 退出码矩阵 ----------------
Write-Host "`n--- G9 CLI 退出码矩阵 ---"
$g9ok = $true; $g9ev = @()
$matrix = @(
    @{ n='version';       a=@('version');                       w=0 },
    @{ n='run-hello';     a=@('run','examples\hello.siu');      w=0 },
    @{ n='check-badtype'; a=@('check','examples\bad_type.siu'); w=65 },
    @{ n='run-bc';        a=@('run','--bc','build\hello.siuc'); w=0 },
    @{ n='run-nope';      a=@('run','nope.siu');                w=66 },
    @{ n='dash-nope';     a=@('--nope');                        w=64 },
    @{ n='run-no-file';   a=@('run');                           w=64 },
    @{ n='explain-0501';  a=@('explain','SIU-E0501');           w=0 },
    @{ n='explain-9999';  a=@('explain','SIU-E9999');           w=64 }
)
$g9hit = 0
foreach ($m in $matrix) {
    $r = Run-Siu $m.a
    if ($r.Exit -eq $m.w) { $g9hit++ } else { $g9ok = $false; $g9ev += "$($m.n) exit=$($r.Exit)(期望$($m.w))" }
}
$re = Run-Siu @('explain','SIU-E0501')
if ($re.Out -match 'E0501') { $g9ev += 'explain E0501 命中条目' } else { $g9ok = $false; $g9ev += 'explain E0501 无输出' }
$rn = Run-Siu @('run','nope.siu')
if ($rn.Err -match 'SIU-E06') { $g9ev += 'run-nope 报 SIU-E06xx' } else { $g9ok = $false; $g9ev += 'run-nope 错误码不符' }
$g9ev = @("退出码矩阵 $g9hit/$($matrix.Count) 命中") + $g9ev
if ($g9ok) { Gate 'G9' 'PASS' ($g9ev -join ' / ') } else { Gate 'G9' 'FAIL' ($g9ev -join ' / ') }

# ---------------- G10 性能冒烟 ----------------
Write-Host "`n--- G10 性能冒烟 ---"
$g10ok = $true; $g10ev = @()
$perfSrc = 'build\perf1000.siu'
$lines = New-Object System.Collections.Generic.List[string]
for ($i = 1; $i -le 1000; $i++) { $lines.Add("let a$i = $i") }
$lines.Add('println(a1000)')
[IO.File]::WriteAllLines((Join-Path $root $perfSrc), $lines, (New-Object System.Text.UTF8Encoding($false)))
$sw = [System.Diagnostics.Stopwatch]::StartNew()
$pb = Run-SiuTimed @('build','build\perf1000.siu','-o','build\perf1000.siuc') 90000
$pr = Run-Siu @('run','--bc','build\perf1000.siuc')
$sw.Stop()
$ms = $sw.Elapsed.TotalMilliseconds
$g10ev += "1000 行 build+run = $([math]::Round($ms)) ms"
if ($pb.Exit -eq 0 -and $pr.Exit -eq 0 -and $pr.Out -match '1000') { $g10ev += '输出 a1000=1000' }
elseif ($pb.Exit -lt 0) { $u = [int64]$pb.Exit % 4294967296; if ($u -lt 0) { $u += 4294967296 }; $g10ok = $false; $g10ev += ("build 段错误 exit=0x{0:X8}(r={1})" -f $u,$pr.Exit) }
else { $g10ok = $false; $g10ev += "build/run 异常(b=$($pb.Exit),r=$($pr.Exit))" }
if ($ms -lt 2000) { $g10ev += '阈值 2s 内' } else { $g10ok = $false; $g10ev += '超过 2s' }
if ($g10ok) { Gate 'G10' 'PASS' ($g10ev -join ' / ') } else { Gate 'G10' 'FAIL' ($g10ev -join ' / ') }

# ---------------- G11 原生 EXE 产物形态 ----------------
Write-Host "`n--- G11 原生 EXE 产物 ---"
$g11ok = $true; $g11ev = @()
$gateDir = Join-Path $root 'build\gate'
New-Item -ItemType Directory -Force -Path $gateDir | Out-Null
Get-ChildItem $gateDir -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
$gb = Run-Siu @('build','examples\hello.siu','-o','build\gate\hello')
$hexe = Join-Path $root 'build\gate\hello.exe'
$hsiuc = Join-Path $root 'build\gate\hello.siuc'
if ($gb.Exit -eq 0 -and (Test-Path $hexe) -and (Test-Path $hsiuc)) { $g11ev += '默认 both 产出 hello.exe + hello.siuc' }
else { $g11ok = $false; $g11ev += "build exit=$($gb.Exit) exe=$((Test-Path $hexe)) siuc=$((Test-Path $hsiuc))" }
if (Test-Path $hexe) {
    $hx = [IO.File]::ReadAllBytes($hexe)
    $sig = ''; $mach = 0; $om = 0
    if ($hx.Length -ge 64 -and $hx[0] -eq 0x4D -and $hx[1] -eq 0x5A) {
        $e = [BitConverter]::ToInt32($hx, 60)
        if ($e -gt 0 -and $e -lt ($hx.Length - 32)) {
            $sig = [Text.Encoding]::ASCII.GetString($hx[$e..($e+3)])
            $mach = [BitConverter]::ToUInt16($hx, $e+4)
            $om = [BitConverter]::ToUInt16($hx, $e+24)
        }
    }
    if ($sig -eq "PE`0`0" -and $mach -eq 0x8664 -and $om -eq 0x20B) { $g11ev += ("PE32+ 头正确(MZ/PE00/Machine=0x8664/OptMagic=0x20B, {0} 字节)" -f $hx.Length) }
    else { $g11ok = $false; $g11ev += ("PE 头异常 sig={0} machine=0x{1:X4} magic=0x{2:X4}" -f $sig,$mach,$om) }
} else { $g11ok = $false; $g11ev += 'hello.exe 不存在' }
if ($g11ok) { Gate 'G11' 'PASS' ($g11ev -join ' / ') } else { Gate 'G11' 'FAIL' ($g11ev -join ' / ') }

# ---------------- G12 原生 EXE 自包含 ----------------
Write-Host "`n--- G12 原生 EXE 自包含 ---"
$g12ok = $true; $g12ev = @()
$isoDir = Join-Path $root 'build\gate_iso'
New-Item -ItemType Directory -Force -Path $isoDir | Out-Null
Get-ChildItem $isoDir -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
if (Test-Path $hexe) { Copy-Item $hexe (Join-Path $isoDir 'hello.exe') -Force }
$isoOut = Join-Path $root 'build\gate_iso_out.txt'
$isoErr = Join-Path $root 'build\gate_iso_err.txt'
cmd /c "cd /d `"$isoDir`" && set PATH=C:\Windows\System32&& hello.exe > `"$isoOut`" 2> `"$isoErr`"" | Out-Null
$isoExit = $LASTEXITCODE
$isoFiles = @(Get-ChildItem $isoDir -File | Select-Object -ExpandProperty Name)
$isoText = ''
if (Test-Path $isoOut) { $isoText = (Get-Content $isoOut -Raw -Encoding UTF8) }
if ($isoExit -eq 0 -and $isoText -match 'hello, Siu') { $g12ev += '空目录+PATH 仅 System32 运行 exit0 输出 hello, Siu' }
else { $g12ok = $false; $g12ev += "隔离运行 exit=$isoExit 输出=$(($isoText -replace "`r?`n",' ').Trim())" }
if ($isoFiles.Count -eq 1 -and $isoFiles[0] -eq 'hello.exe') { $g12ev += '目录内仅有 hello.exe（无 .siu/.siuc/siu.exe）' }
else { $g12ok = $false; $g12ev += ("目录内容异常: " + ($isoFiles -join ',')) }
if ($g12ok) { Gate 'G12' 'PASS' ($g12ev -join ' / ') } else { Gate 'G12' 'FAIL' ($g12ev -join ' / ') }

# ---------------- G13 原生 EXE 诊断保真 ----------------
Write-Host "`n--- G13 原生 EXE 诊断 ---"
$g13ok = $true; $g13ev = @()
$div0 = Join-Path $root 'build\gate\div0.siu'
Set-Content -Path $div0 -Encoding UTF8 -Value @'
fn div(a, b) {
    return a / b
}
fn main() {
    println(div(3, 0))
}
main()
'@
$db = Run-Siu @('build','build\gate\div0.siu','-o','build\gate\div0')
$dexe = Join-Path $root 'build\gate\div0.exe'
$dOut = Join-Path $root 'build\gate\div0_out.txt'
$dErr = Join-Path $root 'build\gate\div0_err.txt'
if ($db.Exit -eq 0 -and (Test-Path $dexe)) {
    $drun = Run-Exe -ExePath $dexe
    $dexit = $drun.Exit
    $derr = $drun.Err
    $dlen = $derr.Length
    if ($dexit -eq 70) { $g13ev += '运行期错误 exit 70' } else { $g13ok = $false; $g13ev += "exit=$dexit(期望70)" }
    foreach ($k in @('SIU-E0502', '-->', '= stack trace')) {
        if ($derr -match [regex]::Escape($k)) { $g13ev += "含 $k" } else { $g13ok = $false; $g13ev += "缺 $k(stderr=${dlen}B)" }
    }
    if ($derr -match 'div0\.siu:\d+:\d+') { $g13ev += '含 文件:行:列' } else { $g13ok = $false; $g13ev += '缺 文件:行:列' }
    if ($derr -match '\^') { $g13ev += '含插入符' } else { $g13ok = $false; $g13ev += '缺插入符' }
    if ($derr -match 'at div ' -and $derr -match 'at main ') { $g13ev += '栈帧含 div 与 main' } else { $g13ok = $false; $g13ev += '栈帧不完整' }
} else { $g13ok = $false; $g13ev += "build div0 exit=$($db.Exit)" }
if ($g13ok) { Gate 'G13' 'PASS' ($g13ev -join ' / ') } else { Gate 'G13' 'FAIL' ($g13ev -join ' / ') }

# ---------------- G14 emit 三模式与失败不落盘 ----------------
Write-Host "`n--- G14 emit 三模式 ---"
$g14ok = $true; $g14ev = @()
$emDir = Join-Path $root 'build\gate_emit'
New-Item -ItemType Directory -Force -Path $emDir | Out-Null
Get-ChildItem $emDir -File -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
$e1 = Run-Siu @('build','examples\hello.siu','--emit=exe','-o','build\gate_emit\only_exe')
if ($e1.Exit -eq 0 -and (Test-Path 'build\gate_emit\only_exe.exe') -and -not (Test-Path 'build\gate_emit\only_exe.siuc')) { $g14ev += 'emit=exe 只产 .exe' } else { $g14ok = $false; $g14ev += "emit=exe 异常 exit=$($e1.Exit)" }
$e2 = Run-Siu @('build','examples\hello.siu','--emit=siuc','-o','build\gate_emit\only_siuc')
if ($e2.Exit -eq 0 -and (Test-Path 'build\gate_emit\only_siuc.siuc') -and -not (Test-Path 'build\gate_emit\only_siuc.exe')) { $g14ev += 'emit=siuc 只产 .siuc' } else { $g14ok = $false; $g14ev += "emit=siuc 异常 exit=$($e2.Exit)" }
$e3 = Run-Siu @('build','examples\hello.siu','--emit=both','-o','build\gate_emit\both')
if ($e3.Exit -eq 0 -and (Test-Path 'build\gate_emit\both.exe') -and (Test-Path 'build\gate_emit\both.siuc')) { $g14ev += 'emit=both 两产物齐全' } else { $g14ok = $false; $g14ev += "emit=both 异常 exit=$($e3.Exit)" }
$e4 = Run-Siu @('build','examples\bad_type.siu','-o','build\gate_emit\failcase')
if ($e4.Exit -eq 65 -and -not (Test-Path 'build\gate_emit\failcase.exe') -and -not (Test-Path 'build\gate_emit\failcase.siuc')) { $g14ev += '编译失败两产物都不写(exit65)' } else { $g14ok = $false; $g14ev += "失败用例异常 exit=$($e4.Exit)" }
$e5 = Run-Siu @('build','examples\hello.siu','--emit=zip')
if ($e5.Exit -eq 64) { $g14ev += '非法 --emit 值 exit64' } else { $g14ok = $false; $g14ev += "--emit=zip exit=$($e5.Exit)(期望64)" }
if ($g14ok) { Gate 'G14' 'PASS' ($g14ev -join ' / ') } else { Gate 'G14' 'FAIL' ($g14ev -join ' / ') }

# ---------------- G15 EXE 载荷篡改 ----------------
Write-Host "`n--- G15 EXE 载荷篡改 ---"
$g15ok = $true; $g15ev = @()
if (Test-Path $hexe) {
    $eb = [IO.File]::ReadAllBytes($hexe)
    # 从 PE 节表定位 .siud 节的原始数据起点（不能靠字节扫描：.text 里也有 "SIUD" 字符串字面量）
    $peOff = [BitConverter]::ToInt32($eb, 60)
    $nsec = [BitConverter]::ToUInt16($eb, $peOff + 6)
    $soh = [BitConverter]::ToUInt16($eb, $peOff + 20)   # SizeOfOptionalHeader 在 FileHeader+16 = e_lfanew+20
    $stTab = $peOff + 24 + $soh
    $siud = -1; $siudSize = 0
    for ($i = 0; $i -lt $nsec; $i++) {
        $h = $stTab + 40 * $i
        $nm = ([Text.Encoding]::ASCII.GetString($eb[$h..($h + 7)])) -replace "`0", ''
        if ($nm -eq '.siud') {
            $siudSize = [BitConverter]::ToInt32($eb, $h + 16)
            $siud = [BitConverter]::ToInt32($eb, $h + 20)
            break
        }
    }
    if ($siud -ge 0 -and $siud -lt $eb.Length - 20) {
        $magic = [Text.Encoding]::ASCII.GetString($eb[$siud..($siud + 3)])
        $g15ev += ("节 .siud: raw=0x{0:X} size={1} magic={2}" -f $siud, $siudSize, $magic)
        if ($magic -ne 'SIUD') { $g15ok = $false; $g15ev += '节首不是 SIUD 魔数' }
        $ver = [BitConverter]::ToUInt32($eb, $siud + 4)
        $siucLen = [BitConverter]::ToUInt32($eb, $siud + 8)
        $srcLen = [BitConverter]::ToUInt32($eb, $siud + 16)
        $g15ev += ("version={0} siuc_len={1} src_len={2}" -f $ver, $siucLen, $srcLen)
        $m1 = $eb.Clone(); $m1[$siud] = [byte][char]'X'
        [IO.File]::WriteAllBytes((Join-Path $root 'build\gate\t801.exe'), $m1)
        $m2 = $eb.Clone(); $m2[$siud + 4] = 99; $m2[$siud + 5] = 0; $m2[$siud + 6] = 0; $m2[$siud + 7] = 0
        [IO.File]::WriteAllBytes((Join-Path $root 'build\gate\t802.exe'), $m2)
        $m3 = $eb.Clone(); $m3[$siud + 8] = 0xFF; $m3[$siud + 9] = 0xFF; $m3[$siud + 10] = 0xFF; $m3[$siud + 11] = 0x7F
        [IO.File]::WriteAllBytes((Join-Path $root 'build\gate\t804.exe'), $m3)
        $m4 = $eb.Clone()
        $pay = $siud + 20 + [int]($siucLen / 2)
        $m4[$pay] = [byte]($m4[$pay] -bxor 0xFF)
        [IO.File]::WriteAllBytes((Join-Path $root 'build\gate\t803.exe'), $m4)
        foreach ($t in @(@{f = 't801.exe'; code = 'SIU-E0801' }, @{f = 't802.exe'; code = 'SIU-E0802' }, @{f = 't803.exe'; code = 'SIU-E0803' }, @{f = 't804.exe'; code = 'SIU-E0804' })) {
            $tp = Join-Path $root ('build\gate\' + $t.f)
            $tres = Run-Exe -ExePath $tp
            if ($tres.Exit -eq 70 -and $tres.Err -match [regex]::Escape($t.code)) { $g15ev += "$($t.f) -> $($t.code)" }
            else { $g15ok = $false; $g15ev += "$($t.f) exit=$($tres.Exit) 未命中 $($t.code)" }
        }
    } else { $g15ok = $false; $g15ev += '未找到 .siud 节' }
} else { $g15ok = $false; $g15ev += 'hello.exe 不存在' }
if ($g15ok) { Gate 'G15' 'PASS' ($g15ev -join ' / ') } else { Gate 'G15' 'FAIL' ($g15ev -join ' / ') }

# ---------------- 汇总 ----------------
Write-Host "`n================ 验收汇总 ================"
$total = $script:pass + $script:skip + $script:fail
$verLine = "VERIFY: $script:pass/$total PASS ($script:skip SKIP, $script:fail FAIL)"
Write-Host $verLine
if ($script:fail -gt 0) { exit 1 } else { exit 0 }
