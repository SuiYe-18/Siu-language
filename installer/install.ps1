# Siu 0.2.1 installer (Windows x64)
#
# Copies siu.exe and the runtime image into a per-user folder, then puts that
# folder on the user PATH. No registry keys beyond the user PATH entry, no
# admin rights, no services.
#
#   .\install.ps1                 install to %LOCALAPPDATA%\Siu and add to PATH
#   .\install.ps1 -NoPath         install but leave PATH alone
#   .\install.ps1 -Prefix D:\Siu  install somewhere else
#   .\install.ps1 -Force          overwrite even if the target looks unrelated

[CmdletBinding()]
param(
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'Siu'),
    [switch]$NoPath,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe = Join-Path $here 'siu.exe'
$image = Join-Path $here 'run-time\exepc_runtime.bin'

function Fail([string]$msg) {
    Write-Host "install: $msg" -ForegroundColor Red
    exit 1
}

if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    Fail "siu.exe is missing next to install.ps1; unpack the whole zip first"
}
if (-not (Test-Path -LiteralPath $image -PathType Leaf)) {
    Fail "run-time\exepc_runtime.bin is missing; --pc=exe would not work without it"
}

$prefixFull = [System.IO.Path]::GetFullPath($Prefix).TrimEnd('\')
if (Test-Path -LiteralPath $prefixFull) {
    $existing = Join-Path $prefixFull 'siu.exe'
    if ((Test-Path -LiteralPath $existing) -and -not $Force) {
        Write-Host "install: upgrading the existing copy at $prefixFull"
    }
}

New-Item -ItemType Directory -Force -Path $prefixFull | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $prefixFull 'run-time') | Out-Null

Copy-Item -LiteralPath $exe -Destination (Join-Path $prefixFull 'siu.exe') -Force
Copy-Item -LiteralPath $image -Destination (Join-Path $prefixFull 'run-time\exepc_runtime.bin') -Force
foreach ($extra in @('LICENSE', 'COPYING', 'COPYING.LESSER', 'COPYING.RUNTIME')) {
    $src = Join-Path $here $extra
    if (Test-Path -LiteralPath $src -PathType Leaf) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $prefixFull $extra) -Force
    }
}

if (-not $NoPath) {
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $parts = @()
    if ($userPath) { $parts = $userPath.Split(';') | Where-Object { $_ -ne '' } }
    $already = $false
    foreach ($p in $parts) {
        if ($p.TrimEnd('\') -ieq $prefixFull) { $already = $true; break }
    }
    if (-not $already) {
        $newPath = (@($parts) + $prefixFull) -join ';'
        [Environment]::SetEnvironmentVariable('Path', $newPath, 'User')
        Write-Host "install: added $prefixFull to the user PATH (open a new terminal to pick it up)"
    } else {
        Write-Host "install: $prefixFull is already on the user PATH"
    }
}

& (Join-Path $prefixFull 'siu.exe') --version
if ($LASTEXITCODE -ne 0) { Fail "the installed siu.exe did not start" }

Write-Host ""
Write-Host "installed: $prefixFull"
Write-Host "try:       siu examples\hello.siu"
Write-Host "session:   siu -repl"
Write-Host "remove:    .\uninstall.ps1"
