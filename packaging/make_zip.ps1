# Builds packaging\siu-0.2.1-win64.zip from bin\siu.exe and bin\run-time.
# Run from anywhere; paths are resolved against this script's folder.

[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = Split-Path -Parent $here
$stage = Join-Path $here 'staging'
$zip = Join-Path $here 'siu-0.2.1-win64.zip'

$exe = Join-Path $repo 'bin\siu.exe'
$img = Join-Path $repo 'bin\run-time\exepc_runtime.bin'
$license = Join-Path $repo 'LICENSE'
if (-not (Test-Path -LiteralPath $exe)) { throw "missing $exe" }
if (-not (Test-Path -LiteralPath $img)) { throw "missing $img" }
if (-not (Test-Path -LiteralPath $license)) { throw "missing $license" }

if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
New-Item -ItemType Directory -Path (Join-Path $stage 'run-time') -Force | Out-Null

Copy-Item -LiteralPath $exe -Destination (Join-Path $stage 'siu.exe') -Force
Copy-Item -LiteralPath $img -Destination (Join-Path $stage 'run-time\exepc_runtime.bin') -Force
Copy-Item -LiteralPath $license -Destination (Join-Path $stage 'LICENSE') -Force
Copy-Item -LiteralPath (Join-Path $here 'install.ps1') -Destination $stage -Force
Copy-Item -LiteralPath (Join-Path $here 'uninstall.ps1') -Destination $stage -Force
Copy-Item -LiteralPath (Join-Path $here 'README.txt') -Destination $stage -Force

if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal

Remove-Item -LiteralPath $stage -Recurse -Force
$item = Get-Item -LiteralPath $zip
Write-Host ("Built {0} ({1:N0} bytes)" -f $item.FullName, $item.Length)
