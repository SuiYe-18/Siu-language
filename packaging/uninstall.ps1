# Removes Siu's user PATH entry and, optionally, the install folder.
#
#   powershell -ExecutionPolicy Bypass -File .\uninstall.ps1
#   powershell -ExecutionPolicy Bypass -File .\uninstall.ps1 -InstallDir D:\Tools\Siu -Force

[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA 'Siu'),
    [switch]$KeepFiles,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'

$userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
if ($null -ne $userPath -and $userPath -ne '') {
    $parts = @($userPath -split ';' | Where-Object { $_ -ne '' })
    $keep = @($parts | Where-Object { $_.TrimEnd('\') -ine $InstallDir.TrimEnd('\') })
    if ($keep.Count -ne $parts.Count) {
        $joined = $keep -join ';'
        [Environment]::SetEnvironmentVariable('Path', $joined, 'User')
        Write-Host "Removed $InstallDir from the user PATH."
        Write-Host 'Open a new terminal for PATH to take effect.'
    } else {
        Write-Host "PATH does not contain $InstallDir; left unchanged."
    }
}

if ($KeepFiles) {
    Write-Host "Files kept in $InstallDir"
    exit 0
}
if (-not (Test-Path -LiteralPath $InstallDir)) {
    Write-Host "Nothing to delete: $InstallDir does not exist."
    exit 0
}
if (-not $Force) {
    $answer = Read-Host "Delete $InstallDir and everything in it? [y/N]"
    if ($answer -ne 'y' -and $answer -ne 'Y') {
        Write-Host "Files kept in $InstallDir"
        exit 1
    }
}
Remove-Item -LiteralPath $InstallDir -Recurse -Force
Write-Host "Deleted $InstallDir"
