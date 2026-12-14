# Remove the per-user Siu install created by install.ps1.
#
#   .\uninstall.ps1                 remove %LOCALAPPDATA%\Siu and its PATH entry
#   .\uninstall.ps1 -Prefix D:\Siu  remove a copy installed elsewhere
#   .\uninstall.ps1 -KeepPath       delete the files but leave PATH untouched

[CmdletBinding()]
param(
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'Siu'),
    [switch]$KeepPath
)

$ErrorActionPreference = 'Stop'
$prefixFull = [System.IO.Path]::GetFullPath($Prefix).TrimEnd('\')

if (-not $KeepPath) {
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    if ($userPath) {
        $parts = $userPath.Split(';') | Where-Object { $_ -ne '' }
        $kept = @()
        $removed = $false
        foreach ($p in $parts) {
            if ($p.TrimEnd('\') -ieq $prefixFull) { $removed = $true; continue }
            $kept += $p
        }
        if ($removed) {
            [Environment]::SetEnvironmentVariable('Path', ($kept -join ';'), 'User')
            Write-Host "uninstall: removed $prefixFull from the user PATH"
        }
    }
}

if (Test-Path -LiteralPath $prefixFull) {
    Remove-Item -LiteralPath $prefixFull -Recurse -Force
    Write-Host "uninstall: deleted $prefixFull"
} else {
    Write-Host "uninstall: $prefixFull does not exist, nothing to delete"
}

Write-Host "uninstall: done (open a new terminal for PATH changes to apply)"
