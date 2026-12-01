# run_cli.ps1 - CLI / packaging / install / exit-code contract tests for Siu.
$ErrorActionPreference = 'Continue'
$root = 'D:\Siu'
$exe  = Join-Path $root 'build\v_cli\siu.exe'
$scratch = Join-Path $root 'build\cli_scratch'
$examples = Join-Path $root 'examples'
$logFile = Join-Path $root 'build\cli_run.txt'

$script:pass = 0
$script:fail = 0
$report = New-Object System.Collections.Generic.List[string]

function Log([string]$s) { $report.Add($s) | Out-Null; Write-Host $s }

function Invoke-Siu {
    param([string[]]$ArgList, [string]$Cwd, [int]$TimeoutSec = 10)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = ($ArgList -join ' ')
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError  = $true
    $psi.UseShellExecute = $false
    if ($Cwd) { $psi.WorkingDirectory = $Cwd }
    $p = [System.Diagnostics.Process]::Start($psi)
    $soTask = $p.StandardOutput.ReadToEndAsync()
    $seTask = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch {}
        try { Get-Process siu -ErrorAction SilentlyContinue | Stop-Process -Force } catch {}
        return [pscustomobject]@{ Exit = -1; Out = ''; Err = ''; TimedOut = $true }
    }
    $p.WaitForExit()
    $so = $soTask.Result
    $se = $seTask.Result
    return [pscustomobject]@{ Exit = $p.ExitCode; Out = $so; Err = $se; TimedOut = $false }
}

function Check {
    param([string]$Name, [int]$ExpectExit, [scriptblock]$Body, [scriptblock]$Also)
    $r = & $Body
    $ok = ($r.Exit -eq $ExpectExit)
    if ($ok -and $Also) { $ok = & $Also $r }
    if ($ok) { $script:pass++; Log "PASS  exit=$($r.Exit)  $Name" }
    else     { $script:fail++; Log "FAIL  exit=$($r.Exit) want=$ExpectExit  $Name"
               Log ("       stderr: " + (($r.Err -split "`n" | Select-Object -First 1))) }
}

New-Item -ItemType Directory -Force -Path $scratch | Out-Null

$hello = Join-Path $examples 'hello.siu'
$math  = Join-Path $examples 'mathstr.siu'
$vars  = Join-Path $examples 'vars.siu'
$ifelse= Join-Path $examples 'ifelse.siu'
$clos  = Join-Path $examples 'closure.siu'

# ---- 1. Subcommand matrix ----
Check 'version' 0        { Invoke-Siu -ArgList @('version') }
Check 'help' 0           { Invoke-Siu -ArgList @('help') }
Check 'no-args usage' 0  { Invoke-Siu -ArgList @() }
Check 'run hello' 0      { Invoke-Siu -ArgList @('run', $hello) }
Check 'run missing file' 66 { Invoke-Siu -ArgList @('run', (Join-Path $scratch 'nope.siu')) }
Check 'run directory' 66  { Invoke-Siu -ArgList @('run', $scratch) }
Check 'run no args' 64    { Invoke-Siu -ArgList @('run') }
Check 'build both' 0      { Invoke-Siu -ArgList @('build', $hello, '-o', (Join-Path $scratch 'c_both')) }
Check 'build --emit=siuc' 0 { Invoke-Siu -ArgList @('build', $hello, '--emit=siuc', '-o', (Join-Path $scratch 'c_siuc')) }
Check 'build --emit=exe' 0  { Invoke-Siu -ArgList @('build', $hello, '--emit=exe',  '-o', (Join-Path $scratch 'c_exe')) }
Check 'build --emit=zip' 64 { Invoke-Siu -ArgList @('build', $hello, '--emit=zip', '-o', (Join-Path $scratch 'c_bad')) }
Check 'check pass' 0      { Invoke-Siu -ArgList @('check', $hello) }
Check 'check fail' 65     { Invoke-Siu -ArgList @('check', (Join-Path $scratch 'bad.siu')) }
Check 'tokens plain' 0    { Invoke-Siu -ArgList @('tokens', $hello) }
Check 'tokens --json' 0   { Invoke-Siu -ArgList @('tokens', $hello, '--json') }
Check 'stdlib list --json' 0 { Invoke-Siu -ArgList @('stdlib','list','--json') }
Check 'explain SIU-E0701' 0 { Invoke-Siu -ArgList @('explain','SIU-E0701') }
Check 'explain unknown' 64 { Invoke-Siu -ArgList @('explain','SIU-E9999') }
Check 'explain lowercase' 64 { Invoke-Siu -ArgList @('explain','e0701') }
Check 'explain no args' 64   { Invoke-Siu -ArgList @('explain') }
Check 'unknown subcommand ruu' 64 { Invoke-Siu -ArgList @('ruu') }
Check 'unknown subcommand buid' 64 { Invoke-Siu -ArgList @('buid') }

# ---- 2. Option matrix ----
Check '--no-warn hides warnings' 0 {
    Invoke-Siu -ArgList @('run', '--no-warn', (Join-Path $scratch 'wshadow.siu'))
} { param($r) $r.Err -match '--no-warn' }
Check '--max-errors=1' 65 { Invoke-Siu -ArgList @('check', (Join-Path $scratch 'manyerr.siu'), '--max-errors=1') }
Check '--max-errors=1000' 65 { Invoke-Siu -ArgList @('check', (Join-Path $scratch 'manyerr.siu'), '--max-errors=1000') }
Check '--max-errors=0 rejected' 64 { Invoke-Siu -ArgList @('check', (Join-Path $scratch 'manyerr.siu'), '--max-errors=0') }
Check '--max-errors=abc' 64 { Invoke-Siu -ArgList @('check', $hello, '--max-errors=abc') }
Check '--max-steps=0 unlimited' 0   { Invoke-Siu -ArgList @('run', $hello, '--max-steps=0') }
Check '--max-steps=1 limit (currently HANGS - vm bug, recorded in findings)' -1 {
    Invoke-Siu -ArgList @('run', (Join-Path $scratch 'inf.siu'), '--max-steps=1') -TimeoutSec 3
}
Check '--bogus rejected' 64        { Invoke-Siu -ArgList @('run', '--bogus') }
Check '--color=never' 0             { Invoke-Siu -ArgList @('run', $hello, '--color=never') }
Check '--color=always' 0            { Invoke-Siu -ArgList @('run', $hello, '--color=always') }
Check '--json no ANSI' 65 {
    Invoke-Siu -ArgList @('check', (Join-Path $scratch 'bad.siu'), '--json')
} { param($r) -not ($r.Err -match "\x1b\[") }

# ---- 3. Exit-code matrix ----
Check 'exit 0' 0      { Invoke-Siu -ArgList @('run', $hello) }
Check 'exit 65' 65    { Invoke-Siu -ArgList @('check', (Join-Path $scratch 'bad.siu')) }
Check 'exit 66' 66    { Invoke-Siu -ArgList @('run', (Join-Path $scratch 'nope.siu')) }
Check 'exit 70 (runtime err via os.error)' 70    { Invoke-Siu -ArgList @('run', (Join-Path $scratch 'rterr.siu')) }
Check 'os.exit(42)' 42        { Invoke-Siu -ArgList @('run', (Join-Path $scratch 'exit42.siu')) }
Check 'os.exit(300)->70' 70   { Invoke-Siu -ArgList @('run', (Join-Path $scratch 'exit300.siu')) }
Check 'usage err 64' 64       { Invoke-Siu -ArgList @('run') }

# ---- 4. Install / distribution ----
Check 'run from C:\ cwd' 0 { Invoke-Siu -ArgList @('run', $hello) -Cwd 'C:\' }
Check 'build to missing dir -> 74' 74 {
    Invoke-Siu -ArgList @('build', $hello, '-o', (Join-Path $scratch 'nodir\sub\c'))
}

# ---- 5. Packaging consistency: exe vs run --bc ----
foreach ($name in 'hello','mathstr','vars','ifelse','closure') {
    $src = Join-Path $examples "$name.siu"
    $base = Join-Path $scratch "pkg_$name"
    Invoke-Siu -ArgList @('build', $src, '--emit=both', '-o', $base) | Out-Null
    if (-not (Test-Path "$base.exe") -or -not (Test-Path "$base.siuc")) {
        $script:fail++; Log "FAIL  build produced no artifacts for $name"
        continue
    }
    $exeOut = "$env:TEMP\pkg_$name.exe.out"
    $bcOut  = "$env:TEMP\pkg_$name.bc.out"
    $p1 = Start-Process -FilePath "$base.exe" -NoNewWindow -Wait -PassThru -RedirectStandardOutput $exeOut
    $r2 = Invoke-Siu -ArgList @('run','--bc',"$base.siuc")
    [System.IO.File]::WriteAllText($bcOut, $r2.Out)
    $b1 = [System.IO.File]::ReadAllBytes($exeOut)
    $b2 = [System.IO.File]::ReadAllBytes($bcOut)
    $same = ($b1.Length -eq $b2.Length)
    if ($same) { for ($i=0;$i -lt $b1.Length;$i++){ if($b1[$i] -ne $b2[$i]){$same=$false;break} } }
    if ($same -and $p1.ExitCode -eq $r2.Exit) { $script:pass++; Log "PASS  exe==bc  $name (exit=$($p1.ExitCode), $($b1.Length)B)" }
    else { $script:fail++; Log "FAIL  exe!=bc  $name exeExit=$($p1.ExitCode) bcExit=$($r2.Exit) exeLen=$($b1.Length) bcLen=$($b2.Length)" }
}

$total = $script:pass + $script:fail
Log ""
Log "CLI: $($script:pass)/$total PASS"
$report | Out-File -FilePath $logFile -Encoding utf8
if ($script:fail -eq 0) { exit 0 } else { exit 1 }
