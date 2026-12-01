# Generate tests/manifest.json from build/stdlib_manifest.json.
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)

$reg = Get-Content build\stdlib_manifest.json -Raw -Encoding UTF8 | ConvertFrom-Json

function CaseFor($row) {
    if ($row -le 12) { return "tests/suite/global.siu" }
    if ($row -le 32) { return "tests/suite/math.siu" }
    if ($row -le 50) { return "tests/suite/str.siu" }
    if ($row -le 70) { return "tests/suite/list.siu" }
    if ($row -le 80) { return "tests/suite/map.siu" }
    if ($row -le 84) { return "tests/suite/io.siu" }
    if ($row -le 94) { return "tests/suite/fs.siu" }
    if ($row -le 101) { return "tests/suite/path.siu" }
    if ($row -le 104) { return "tests/suite/json.siu" }
    if ($row -le 109) { return "tests/suite/time.siu" }
    if ($row -le 114) { return "tests/suite/rand.siu" }
    if ($row -le 118) { return "tests/suite/env.siu" }
    if ($row -le 124) { return "tests/suite/hash.siu" }
    if ($row -le 128) { return "tests/suite/re.siu" }
    if ($row -le 133) { return "tests/suite/os.siu" }
    if ($row -le 138) { return "tests/suite/fmt.siu" }
    if ($row -le 141) { return "tests/suite/test.siu" }
    if ($row -eq 142 -or $row -eq 143) { return "tests/suite/diag.siu" }
    if ($row -eq 144) { return "tests/suite/fs.siu" }
    return "tests/suite/str.siu"   # 145 str.ord / 146 str.chr
}

# Known behavior mismatches: doc_row -> status string (ASCII only).
$knownFail = @{}
$knownFail[50]  = 'FAIL: str.parse_int("-42") returns 42 (drops minus sign); docs allow sign'
$knownFail[96]  = 'FAIL: path.basename("a/b/") returns "b" not "" (trailing slash not stripped)'
$knownFail[125] = 'FAIL: re.match returns text="" start=-1 end=-1 even on successful match (only groups[] correct)'
$knownFail[126] = 'FAIL: re.find_all always returns [] even when multiple matches exist'
$knownFail[127] = 'FAIL: re.replace is a no-op (returns input unchanged; backrefs not substituted)'
$knownFail[133] = 'FAIL: os.run returns ok=true even when child exits non-zero (docs imply ok=false on failure)'

$out = @()
foreach ($fn in $reg.functions) {
    $row = $fn.doc_row
    $entry = [ordered]@{
        doc_row   = $row
        module    = $fn.module
        name      = $fn.name
        case_file = (CaseFor $row)
        asserted  = $true
    }
    if ($knownFail.ContainsKey($row)) {
        $entry['asserted'] = $false
        $entry['status']   = $knownFail[$row]
    }
    $out += [pscustomobject]$entry
}

if ($out.Count -ne 146) { Write-Host "ERROR: count=$($out.Count)"; exit 1 }
$rows = $out | ForEach-Object { $_.doc_row }
$expected = 1..146
$missing = Compare-Object $rows $expected
if ($missing) { Write-Host "ERROR: row mismatch"; $missing | Format-Table; exit 1 }

$json = $out | ConvertTo-Json -Depth 5
[IO.File]::WriteAllText("$PWD\tests\manifest.json", $json, (New-Object Text.UTF8Encoding($false)))
Write-Host "wrote tests/manifest.json with $($out.Count) entries"
$nfail = ($out | Where-Object { -not $_.asserted }).Count
Write-Host "asserted=true: $(146-$nfail), asserted=false(known FAIL): $nfail"
