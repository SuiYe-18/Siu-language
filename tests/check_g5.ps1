# Mimic verify.ps1 G5 exactly: which functions match `module.name(` in tests/suite/*.siu?
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)

$manJson = Get-Content build\stdlib_manifest.json -Raw -Encoding UTF8 | ConvertFrom-Json
$allSuite = (Get-ChildItem 'tests\suite\*.siu' | ForEach-Object { Get-Content $_.FullName -Raw -Encoding UTF8 }) -join "`n"

$called = New-Object System.Collections.Generic.HashSet[string]
$missing = @()
foreach ($f in $manJson.functions) {
    $pat = $f.module + '\.' + $f.name + '\s*\('
    if ($allSuite -match $pat) {
        [void]$called.Add($f.module + '.' + $f.name)
    } else {
        $missing += $f
    }
}
Write-Host "G5-style direct-call coverage: $($called.Count)/$($manJson.count)"
Write-Host "Missing $($missing.Count):"
$missing | Format-Table doc_row, module, name -AutoSize
