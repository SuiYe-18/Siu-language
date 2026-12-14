# Siu installer. Copies siu.exe and the runtime image, then adds the folder to
# the user PATH. No admin rights, no registry writes outside HKCU Environment.
#
#   powershell -ExecutionPolicy Bypass -File .\install.ps1
#   powershell -ExecutionPolicy Bypass -File .\install.ps1 -InstallDir D:\Tools\Siu -NoPath

[CmdletBinding()]
param(
    [string]$InstallDir = (Join-Path $env:LOCALAPPDATA 'Siu'),
    [switch]$NoPath,
    [switch]$Force
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcExe = Join-Path $here 'siu.exe'
$srcImg = Join-Path $here 'run-time\exepc_runtime.bin'

if (-not (Test-Path -LiteralPath $srcExe)) {
    throw "siu.exe is missing next to this script: $srcExe"
}
if (-not (Test-Path -LiteralPath $srcImg)) {
    throw "run-time\exepc_runtime.bin is missing next to this script: $srcImg"
}

if ((Test-Path -LiteralPath $InstallDir) -and -not $Force) {
    $existing = Join-Path $InstallDir 'siu.exe'
    if (Test-Path -LiteralPath $existing) {
        $answer = Read-Host "$InstallDir already has siu.exe. Overwrite? [y/N]"
        if ($answer -ne 'y' -and $answer -ne 'Y') {
            Write-Host 'Nothing changed.'
            exit 1
        }
    }
}

New-Item -ItemType Directory -Path $InstallDir -Force | Out-Null
$rt = Join-Path $InstallDir 'run-time'
New-Item -ItemType Directory -Path $rt -Force | Out-Null

Copy-Item -LiteralPath $srcExe -Destination (Join-Path $InstallDir 'siu.exe') -Force
Copy-Item -LiteralPath $srcImg -Destination (Join-Path $rt 'exepc_runtime.bin') -Force

$exe = Join-Path $InstallDir 'siu.exe'
Write-Host ''
Write-Host "Installed to $InstallDir"
& $exe --version
if ($LASTEXITCODE -ne 0) {
    throw "the installed siu.exe did not run (exit $LASTEXITCODE)"
}

if (-not $NoPath) {
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    if ($null -eq $userPath) { $userPath = '' }
    $parts = @($userPath -split ';' | Where-Object { $_ -ne '' })
    $already = $false
    foreach ($p in $parts) {
        if ($p.TrimEnd('\') -ieq $InstallDir.TrimEnd('\')) { $already = $true }
    }
    if ($already) {
        Write-Host "PATH already contains $InstallDir"
    } else {
        $newPath = if ($userPath -eq '') { $InstallDir } else { $userPath.TrimEnd(';') + ';' + $InstallDir }
        [Environment]::SetEnvironmentVariable('Path', $newPath, 'User')
        Write-Host "Added to the user PATH: $InstallDir"
        Write-Host 'Open a new terminal for PATH to take effect.'
    }
}

Write-Host ''
Write-Host 'Try:'
Write-Host '  siu -repl'
Write-Host '  siu examples\hello.siu'
Write-Host 'Uninstall with uninstall.ps1 (it also removes the PATH entry).'
