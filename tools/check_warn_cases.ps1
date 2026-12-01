<#
.SYNOPSIS
  Regression driver for SIU-W0301 / SIU-W0302 (and W0303 control) warning cases.

.DESCRIPTION
  Runs `<Binary> check <file> --json` over every .siu in the corpus directory,
  parses the JSONL diagnostics on stderr, and compares the signature
  (exit code + sorted list of {code, severity, line, col, end_line, end_col})
  against golden.json.

  In -Collect mode it writes golden.json from a fresh stage0 run instead of
  comparing. Use that once, after changing the corpus, on the reference
  binary (stage0 D:\Siu\build\siu.exe).

.PARAMETER Binary
  Path to the siu executable under test.

.PARAMETER Tag
  Name for this evidence run. Raw stdout/stderr land in
  <BuildDir>\warncases\<Tag>\.

.PARAMETER CorpusDir
  Directory of .siu cases. Default: D:\Siu\tests\minisiu\warn.

.PARAMETER BuildDir
  Build root (where warncases\ and golden.json live). Default: D:\Siu\build.

.PARAMETER Collect
  Write golden.json from this run instead of comparing.

.PARAMETER Quiet
  Only print the summary and failing cases.

.PARAMETER TimeoutSec
  Per-case wall-clock timeout. Default 60 s.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Binary,

    [string]$Tag = "run",

    [string]$CorpusDir = "D:\Siu\tests\minisiu\warn",

    [string]$BuildDir = "D:\Siu\build",

    [switch]$Collect,

    [switch]$Quiet,

    [int]$TimeoutSec = 60
)

$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8

if (-not (Test-Path -LiteralPath $Binary)) {
    Write-Error "Binary not found: $Binary"
    exit 2
}
if (-not (Test-Path -LiteralPath $CorpusDir)) {
    Write-Error "Corpus dir not found: $CorpusDir"
    exit 2
}

$goldenPath = Join-Path $CorpusDir 'golden.json'
$evidenceDir = Join-Path $BuildDir ("warncases\" + $Tag)
New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null

# ---------------------------------------------------------------------------
# Run one case, return a signature object.
# ---------------------------------------------------------------------------
function Invoke-Case {
    param([string]$SiFile)

    $base = [IO.Path]::GetFileNameWithoutExtension($SiFile)
    $outFile = Join-Path $evidenceDir ($base + '.stdout.txt')
    $errFile = Join-Path $evidenceDir ($base + '.stderr.txt')
    Remove-Item -LiteralPath $outFile, $errFile -ErrorAction SilentlyContinue

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = (Resolve-Path -LiteralPath $Binary).Path
    $psi.Arguments = 'check "' + $SiFile + '" --json'
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.StandardErrorEncoding = [System.Text.Encoding]::UTF8

    $proc = New-Object System.Diagnostics.Process
    $proc.StartInfo = $psi
    $sbOut = New-Object System.Text.StringBuilder
    $sbErr = New-Object System.Text.StringBuilder
    $evtOut = Register-ObjectEvent -InputObject $proc -EventName 'OutputDataReceived' -Action {
        if ($null -ne $EventArgs.Data) { [void]$Event.MessageData.AppendLine($EventArgs.Data) }
    } -MessageData $sbOut
    $evtErr = Register-ObjectEvent -InputObject $proc -EventName 'ErrorDataReceived' -Action {
        if ($null -ne $EventArgs.Data) { [void]$Event.MessageData.AppendLine($EventArgs.Data) }
    } -MessageData $sbErr

    [void]$proc.Start()
    $proc.BeginOutputReadLine()
    $proc.BeginErrorReadLine()

    if (-not $proc.WaitForExit($TimeoutSec * 1000)) {
        try { $proc.Kill() } catch {}
        Unregister-Event -SourceIdentifier $evtOut.Name
        Unregister-Event -SourceIdentifier $evtErr.Name
        return [pscustomobject]@{
            exit_code = -1
            timed_out = $true
            diags     = @()
            stdout    = ''
            stderr    = 'TIMEOUT'
        }
    }
    $proc.WaitForExit() | Out-Null
    Start-Sleep -Milliseconds 50
    Unregister-Event -SourceIdentifier $evtOut.Name
    Unregister-Event -SourceIdentifier $evtErr.Name

    $stdoutText = $sbOut.ToString()
    $stderrText = $sbErr.ToString()
    [IO.File]::WriteAllText($outFile, $stdoutText, (New-Object System.Text.UTF8Encoding $false))
    [IO.File]::WriteAllText($errFile, $stderrText, (New-Object System.Text.UTF8Encoding $false))

    $diags = New-Object System.Collections.Generic.List[object]
    foreach ($rawLine in ($stderrText -split "`r?`n")) {
        $line = $rawLine.Trim()
        if (-not $line) { continue }
        try {
            $o = $line | ConvertFrom-Json
        } catch {
            # Non-JSON line in stderr; record as a pseudo-diag so it is visible.
            $diags.Add([pscustomobject]@{
                code       = 'NON-JSON-STDERR'
                severity   = 'stderr'
                line       = 0
                col        = 0
                end_line   = 0
                end_col    = 0
                message    = $line
            })
            continue
        }
        $p = $o.primary
        $diags.Add([pscustomobject]@{
            code     = [string]$o.code
            severity = [string]$o.severity
            line     = [int]$p.line
            col      = [int]$p.column
            end_line = [int]$p.end_line
            end_col  = [int]$p.end_column
            message  = [string]$o.message
        })
    }

    # Canonical signature: sort by code, line, col.
    $sorted = $diags | Sort-Object code, line, col, end_line, end_col
    return [pscustomobject]@{
        exit_code = [int]$proc.ExitCode
        timed_out = $false
        diags     = @($sorted)
    }
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
$files = Get-ChildItem -LiteralPath $CorpusDir -Filter '*.siu' | Sort-Object Name
if ($files.Count -eq 0) {
    Write-Error "No .siu cases in $CorpusDir"
    exit 2
}

$results = @{}
foreach ($f in $files) {
    $sig = Invoke-Case -SiFile $f.FullName
    $results[$f.Name] = $sig
}

if ($Collect) {
    $golden = [ordered]@{}
    foreach ($name in ($results.Keys | Sort-Object)) {
        $r = $results[$name]
        $golden[$name] = [ordered]@{
            exit_code = $r.exit_code
            diag_count = $r.diags.Count
            warnings  = @($r.diags | Where-Object { $_.severity -eq 'warning' }).Count
            errors    = @($r.diags | Where-Object { $_.severity -eq 'error' }).Count
            diags     = @($r.diags | ForEach-Object {
                [ordered]@{
                    code     = $_.code
                    severity = $_.severity
                    line     = $_.line
                    col      = $_.col
                    end_line = $_.end_line
                    end_col  = $_.end_col
                    message  = $_.message
                }
            })
        }
    }
    $json = $golden | ConvertTo-Json -Depth 8
    [IO.File]::WriteAllText($goldenPath, $json, (New-Object System.Text.UTF8Encoding $false))
    if (-not $Quiet) {
        Write-Host "Wrote golden.json for $($files.Count) cases -> $goldenPath"
    }
    exit 0
}

# Comparison mode.
if (-not (Test-Path -LiteralPath $goldenPath)) {
    Write-Error "golden.json not found at $goldenPath. Run with -Collect first."
    exit 2
}
$goldenRaw = Get-Content -LiteralPath $goldenPath -Raw -Encoding UTF8 | ConvertFrom-Json

$pass = 0
$fail = 0
$rows = @()

foreach ($name in ($results.Keys | Sort-Object)) {
    $actual = $results[$name]
    $expected = $goldenRaw.$name

    if ($null -eq $expected) {
        $rows += [pscustomobject]@{ Case = $name; Result = 'FAIL'; Note = 'missing in golden.json' }
        $fail++
        continue
    }

    $problems = New-Object System.Collections.Generic.List[string]

    if ($actual.exit_code -ne [int]$expected.exit_code) {
        $problems.Add("exit_code: expected=$($expected.exit_code) actual=$($actual.exit_code)")
    }

    $expDiags = @($expected.diags | ForEach-Object {
        [pscustomobject]@{ code=$_.code; severity=$_.severity; line=[int]$_.line; col=[int]$_.col; end_line=[int]$_.end_line; end_col=[int]$_.end_col }
    } | Sort-Object code, line, col, end_line, end_col)
    $actDiags = @($actual.diags | ForEach-Object {
        [pscustomobject]@{ code=$_.code; severity=$_.severity; line=[int]$_.line; col=[int]$_.col; end_line=[int]$_.end_line; end_col=[int]$_.end_col }
    } | Sort-Object code, line, col, end_line, end_col)

    if ($expDiags.Count -ne $actDiags.Count) {
        $problems.Add("diag_count: expected=$($expDiags.Count) actual=$($actDiags.Count)")
    }

    $max = [Math]::Max($expDiags.Count, $actDiags.Count)
    for ($i = 0; $i -lt $max; $i++) {
        $e = if ($i -lt $expDiags.Count) { $expDiags[$i] } else { $null }
        $a = if ($i -lt $actDiags.Count) { $actDiags[$i] } else { $null }
        if ($null -eq $e) {
            $problems.Add("  + extra diag: $($a.code) @$($a.line):$($a.col)-$($a.end_line):$($a.end_col) [$($a.severity)]")
            continue
        }
        if ($null -eq $a) {
            $problems.Add("  - missing diag: $($e.code) @$($e.line):$($e.col)-$($e.end_line):$($e.end_col) [$($e.severity)]")
            continue
        }
        if ($e.code -ne $a.code -or $e.severity -ne $a.severity -or
            $e.line -ne $a.line -or $e.col -ne $a.col -or
            $e.end_line -ne $a.end_line -or $e.end_col -ne $a.end_col) {
            $problems.Add("  ~ diag[$i]: expected=$($e.code)[$($e.severity)]@$($e.line):$($e.col)-$($e.end_line):$($e.end_col)")
            $problems.Add("            actual=  $($a.code)[$($a.severity)]@$($a.line):$($a.col)-$($a.end_line):$($a.end_col)")
        }
    }

    if ($problems.Count -eq 0) {
        $rows += [pscustomobject]@{ Case = $name; Result = 'PASS'; Note = "exit=$($actual.exit_code), $($actual.diags.Count) diag(s)" }
        $pass++
    } else {
        $rows += [pscustomobject]@{ Case = $name; Result = 'FAIL'; Note = ($problems -join ' | ') }
        $fail++
    }
}

# Print table.
if (-not $Quiet) {
    Write-Host ""
    Write-Host ("{0,-40} {1,-6} {2}" -f 'CASE', 'RESULT', 'NOTE')
    Write-Host ("-" * 100)
    foreach ($r in $rows) {
        $color = if ($r.Result -eq 'PASS') { 'Green' } else { 'Red' }
        Write-Host ("{0,-40} {1,-6} {2}" -f $r.Case, $r.Result, $r.Note) -ForegroundColor $color
    }
    Write-Host ("-" * 100)
}

# Always print failing-case expected-vs-actual diff in detail.
foreach ($r in $rows) {
    if ($r.Result -ne 'FAIL') { continue }
    Write-Host ""
    Write-Host "FAIL: $($r.Case)" -ForegroundColor Red
    Write-Host "  $($r.Note)"
}

$total = $rows.Count
Write-Host ""
Write-Host ("WARN: {0}/{1} PASS, {2} FAIL  (tag={3}, binary={4})" -f $pass, $total, $fail, $Tag, $Binary)

if ($fail -gt 0) { exit 1 } else { exit 0 }
