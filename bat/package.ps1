# Build the release zip: dists\Siu-0.2.1-win64.zip
#
# Inputs come from the checked-in tree, not from a fresh full build:
#   bin\siu.exe, bin\run-time\exepc_runtime.bin, installer\, LICENSE files
# Run after build.bat (or after relinking) so bin\ holds the current compiler.

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$stage = Join-Path $root 'build\package\Siu-0.2.1-win64'
$zipDir = Join-Path $root 'dists'
$zip = Join-Path $zipDir 'Siu-0.2.1-win64.zip'

foreach ($f in @('bin\siu.exe', 'bin\run-time\exepc_runtime.bin')) {
    $p = Join-Path $root $f
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        throw "missing $f; run build.bat first"
    }
}

New-Item -ItemType Directory -Force -Path $stage | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $stage 'run-time') | Out-Null
New-Item -ItemType Directory -Force -Path $zipDir | Out-Null

Copy-Item -LiteralPath (Join-Path $root 'bin\siu.exe') -Destination (Join-Path $stage 'siu.exe') -Force
Copy-Item -LiteralPath (Join-Path $root 'bin\run-time\exepc_runtime.bin') -Destination (Join-Path $stage 'run-time\exepc_runtime.bin') -Force
foreach ($f in @('install.ps1', 'install.cmd', 'uninstall.ps1', 'uninstall.cmd')) {
    Copy-Item -LiteralPath (Join-Path $root "installer\$f") -Destination (Join-Path $stage $f) -Force
}
Copy-Item -LiteralPath (Join-Path $root 'installer\README.txt') -Destination (Join-Path $stage 'README.txt') -Force
foreach ($f in @('LICENSE', 'COPYING', 'COPYING.LESSER', 'COPYING.RUNTIME')) {
    $src = Join-Path $root $f
    if (Test-Path -LiteralPath $src -PathType Leaf) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $stage $f) -Force
    }
}

if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal

$size = (Get-Item -LiteralPath $zip).Length
Write-Host ("package: {0} ({1:N0} B)" -f $zip, $size)
Get-ChildItem -LiteralPath $stage -Recurse -File | ForEach-Object {
    Write-Host ("  {0}  {1:N0} B" -f $_.FullName.Substring($stage.Length + 1), $_.Length)
}

# Inno Setup installer (GUI, per-user, optional PATH task). Skipped when ISCC is absent.
$iscc = 'D:\Inno Setup 6\ISCC.exe'
$iss = Join-Path $root 'installer\siu.iss'
if (Test-Path -LiteralPath $iscc -PathType Leaf) {
    & $iscc $iss
    $setup = Join-Path $zipDir 'Siu-0.2.1-win64-setup.exe'
    if (Test-Path -LiteralPath $setup -PathType Leaf) {
        Write-Host ("installer: {0} ({1:N0} B)" -f $setup, (Get-Item -LiteralPath $setup).Length)
    }
} else {
    Write-Host 'installer: skipped (ISCC.exe not found)'
}
