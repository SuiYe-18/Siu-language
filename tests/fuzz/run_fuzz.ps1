# run_fuzz.ps1 — 对 tests\fuzz\corpus\* 跑 run/check，判定"不崩不挂、有诊断、不静默"
# 用法: powershell -ExecutionPolicy Bypass -File tests\fuzz\run_fuzz.ps1 [-Exe path] [-TimeoutMs 10000]
param(
    [string]$Exe = 'D:\Siu\build\v_fuzz\siu.exe',
    [int]$TimeoutMs = 10000,
    [string]$Root = 'D:\Siu'
)
$ErrorActionPreference = 'Continue'
$fuzzDir = Join-Path $Root 'tests\fuzz'
$corpus  = Join-Path $fuzzDir 'corpus'
$repro   = Join-Path $fuzzDir 'repro'
$buildDir = Join-Path $Root 'build'
if (-not (Test-Path $repro)) { New-Item -ItemType Directory -Force -Path $repro | Out-Null }
if (-not (Test-Path $Exe)) { Write-Host "FATAL: exe not found: $Exe"; exit 2 }

# 清理旧 repro
Get-ChildItem $repro -File -ErrorAction SilentlyContinue | Remove-Item -Force

$allowedExit = @(0, 64, 65, 66, 70, 74)
# Windows 崩溃退出码是无符号 NTSTATUS，在 .NET 里表现为有符号 int32
$crashExit = @{
    [int32](-1073741819) = '0xC0000005 ACCESS_VIOLATION'
    [int32](-1073741811) = '0xC0000409 STACK_BUFFER_OVERRUN / FAST_FAIL'
    [int32](-1073741571) = '0xC00000FD STACK_OVERFLOW'
    [int32](-1073741510) = '0xC000013A CTRL_BREAK'
}

function Invoke-Siu {
    param([string[]]$Argv, [int]$Timeout)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    # 手动拼 Arguments，每个参数用双引号包起来（路径无空格也安全）
    $quoted = ($Argv | ForEach-Object { '"' + ($_ -replace '"','\"') + '"' })
    $psi.Arguments = $quoted -join ' '
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError  = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding  = [System.Text.Encoding]::UTF8
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    [void]$p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    $exited = $p.WaitForExit($Timeout)
    if (-not $exited) {
        try { $p.Kill() } catch {}
        Start-Sleep -Milliseconds 200
    }
    try { $p.WaitForExit() } catch {}
    $stdout = ''; $stderr = ''
    try { $stdout = $outTask.Result } catch {}
    try { $stderr = $errTask.Result } catch {}
    $code = if ($p.HasExited) { $p.ExitCode } else { -1 }
    $p.Dispose()
    return [pscustomobject]@{
        TimedOut = (-not $exited)
        ExitCode = $code
        StdOut   = $stdout
        StdErr   = $stderr
    }
}

# 决定每个文件要跑哪些命令
$cases = @()
foreach ($f in (Get-ChildItem $corpus -Recurse -File)) {
    $ext = $f.Extension.ToLower()
    $rel = $f.FullName.Substring($Root.Length + 1)
    if ($ext -eq '.siu') {
        $cases += [pscustomobject]@{ File = $f.FullName; Rel = $rel; Cmd = 'run';  Argv = @('run', $f.FullName) }
        $cases += [pscustomobject]@{ File = $f.FullName; Rel = $rel; Cmd = 'check'; Argv = @('check', $f.FullName) }
    } elseif ($ext -eq '.siuc') {
        $cases += [pscustomobject]@{ File = $f.FullName; Rel = $rel; Cmd = 'run --bc'; Argv = @('run', '--bc', $f.FullName) }
    } else {
        # raw .bin — 当作未知文件喂给 run 和 check，应当干净拒绝
        $cases += [pscustomobject]@{ File = $f.FullName; Rel = $rel; Cmd = 'run';  Argv = @('run', $f.FullName) }
        $cases += [pscustomobject]@{ File = $f.FullName; Rel = $rel; Cmd = 'check'; Argv = @('check', $f.FullName) }
    }
}

$total = 0; $safe = 0; $bad = 0
$badCases = @()
$diagCodes = @{}
$sbLog = [System.Text.StringBuilder]::new()
[void]$sbLog.AppendLine("# fuzz run log")
[void]$sbLog.AppendLine("# exe: $Exe")
[void]$sbLog.AppendLine("# timeout: ${TimeoutMs}ms")
[void]$sbLog.AppendLine("# cases: $($cases.Count)")

foreach ($c in $cases) {
    $total++
    $r = Invoke-Siu -Argv $c.Argv -Timeout $TimeoutMs
    $ok = $true
    $reason = ''
    if ($r.TimedOut) {
        $ok = $false; $reason = 'TIMEOUT(hang)'
    } elseif ($crashExit.ContainsKey($r.ExitCode)) {
        $ok = $false; $reason = "CRASH $($crashExit[$r.ExitCode]) (exit=$($r.ExitCode))"
    } elseif ($allowedExit -notcontains $r.ExitCode) {
        $ok = $false; $reason = "BAD_EXIT exit=$($r.ExitCode)"
    }
    # stderr 诊断检查（非零退出必须有 error[SIU- 或 warning[SIU-）
    if ($ok -and $r.ExitCode -ne 0) {
        if ($r.StdErr -notmatch 'error\[SIU-' -and $r.StdErr -notmatch 'warning\[SIU-') {
            $ok = $false; $reason = "SILENT_NONZERO exit=$($r.ExitCode) stderr_len=$($r.StdErr.Length)"
        }
    }
    # 收集命中的诊断码
    foreach ($m in [regex]::Matches($r.StdErr, 'SIU-[EW]\d{4}')) {
        $diagCodes[$m.Value] = $true
    }
    if ($ok) {
        $safe++
        [void]$sbLog.AppendLine("OK   [$($c.Cmd)] $($c.Rel)  exit=$($r.ExitCode)")
    } else {
        $bad++
        $snippet = $r.StdErr
        if ($snippet.Length -gt 400) { $snippet = $snippet.Substring(0, 400) }
        $snippet = $snippet -replace "`r?`n", ' | '
        [void]$sbLog.AppendLine("FAIL [$($c.Cmd)] $($c.Rel)  exit=$($r.ExitCode)  $reason")
        [void]$sbLog.AppendLine("     stderr(first 400): $snippet")
        $badCases += [pscustomobject]@{ Rel=$c.Rel; Cmd=$c.Cmd; Reason=$reason; Exit=$r.ExitCode; StdErr=$r.StdErr; File=$c.File }
        # 复制到 repro（去重：同一文件只复制一次）
        $dstName = ($c.Rel -replace '[\\/:]', '_')
        $dst = Join-Path $repro $dstName
        if (-not (Test-Path $dst)) { Copy-Item $c.File $dst }
    }
}

[void]$sbLog.AppendLine("")
[void]$sbLog.AppendLine("TOTAL=$total SAFE=$safe BAD=$bad")
[void]$sbLog.AppendLine("DIAG_CODES_SEEN: " + (($diagCodes.Keys | Sort-Object) -join ', '))

# 写日志
$sbLog.ToString() | Out-File -FilePath (Join-Path $buildDir 'fuzz_run.txt') -Encoding utf8

# 写结构化结果
$result = [pscustomobject]@{
    total = $total; safe = $safe; bad = $bad
    diag_codes_seen = @($diagCodes.Keys | Sort-Object)
    failures = @($badCases | ForEach-Object { [pscustomobject]@{ file=$_.Rel; cmd=$_.Cmd; reason=$_.Reason; exit=$_.Exit } })
}
$result | ConvertTo-Json -Depth 5 | Out-File -FilePath (Join-Path $buildDir 'fuzz_results.json') -Encoding utf8

Write-Host ("FUZZ: {0}/{1} SAFE" -f $safe, $total)
if ($bad -gt 0) {
    Write-Host "FAILURES:"
    foreach ($b in $badCases) { Write-Host ("  - [{0}] {1} : {2} (exit={3})" -f $b.Cmd, $b.Rel, $b.Reason, $b.Exit) }
    exit 1
}
exit 0
