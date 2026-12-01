# 运行 tests/errors/*.siu，捕获每个反例的退出码与 SIU-E 错误码。
# 用法: powershell -ExecutionPolicy Bypass -File tests\run_errors.ps1
$ErrorActionPreference = 'Continue'
Set-Location (Split-Path $PSScriptRoot -Parent)
$bin = 'build\v_stdlib\siu.exe'
$files = Get-ChildItem 'tests\errors\*.siu' | Sort-Object Name
$log = 'build\errors_log.txt'
"=== Stdlib error-path cases ===" | Out-File $log -Encoding UTF8
"binary: $bin" | Out-File $log -Append -Encoding UTF8
"cases : $($files.Count)" | Out-File $log -Append -Encoding UTF8
"" | Out-File $log -Append -Encoding UTF8
$pass = 0; $fail = 0
foreach ($f in $files) {
    $out = & $bin run --no-warn $f.FullName 2>&1 | Out-String
    $code = $LASTEXITCODE
    $m = [regex]::Match($out, 'SIU-E\d{4}')
    $ec = if ($m.Success) { $m.Value } else { '(none)' }
    $expected = $f.BaseName -replace '^e(\d+)_.*$', 'SIU-E$1'
    # normalize: e0502_divzero -> SIU-E0502
    $ok = ($ec -eq $expected)
    if ($ok) { $pass++ } else { $fail++ }
    $line = "{0,-32} exit={1,-3} got={2,-12} want={3,-12} {4}" -f $f.Name, $code, $ec, $expected, $(if($ok){'OK'}else{'MISMATCH'})
    $line | Out-File $log -Append -Encoding UTF8
    Write-Host $line
}
"" | Out-File $log -Append -Encoding UTF8
"=== SUMMARY: $pass passed, $fail mismatched ===" | Out-File $log -Append -Encoding UTF8
Write-Host "SUMMARY: $pass passed, $fail mismatched"
