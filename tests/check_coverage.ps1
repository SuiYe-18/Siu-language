# Check: for each doc_row in manifest.json, is the function directly called in any tests/suite/*.siu?
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)

$man = Get-Content tests\manifest.json -Raw -Encoding UTF8 | ConvertFrom-Json
$reg = Get-Content build\stdlib_manifest.json -Raw -Encoding UTF8 | ConvertFrom-Json

# Read all suite files into one big blob (with filename markers)
$suiteFiles = Get-ChildItem tests\suite\*.siu
$allCode = ""
foreach ($f in $suiteFiles) {
    $allCode += "`n===FILE:$($f.Name)===`n"
    $allCode += Get-Content $f.FullName -Raw -Encoding UTF8
}

$missing = @()
foreach ($e in $man) {
    $fn = $e.name
    $mod = $e.module
    # Build a regex that matches the call. For global builtins, they're called bare: print(, println(, etc.
    # For module functions, they're called as module.name( or alias.name(
    $patterns = @()
    if ($mod -eq "global") {
        # bare call: word boundary + fn name + (
        $patterns += "(?<![A-Za-z0-9_])$([regex]::Escape($fn))\s*\("
    } else {
        # module.fn(  OR  alias.fn(  — we need to know the alias. For str it's imported as s.
        # Just match ".fn(" — that covers both math.fn and s.fn (str alias).
        $patterns += "\.$([regex]::Escape($fn))\s*\("
    }
    $found = $false
    foreach ($p in $patterns) {
        if ($allCode -match $p) { $found = $true; break }
    }
    if (-not $found) {
        $missing += $e
    }
}

Write-Host "Total: $($man.Count), missing direct call: $($missing.Count)"
$missing | Format-Table doc_row, module, name, case_file -AutoSize
