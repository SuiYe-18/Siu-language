# tools/build_posix.ps1 - Windows-side POSIX build preflight check (no fake run)
# Real POSIX builds must run on Linux/macOS via tools/build_posix.sh.
# This script only probes the environment and errors out clearly.
#
# Exit code: 0 = POSIX environment available (WSL distro or docker);
#            non-zero = no POSIX environment on this host.

$ErrorActionPreference = "Continue"
Set-Location (Split-Path $PSScriptRoot -Parent)   # -> repo root

Write-Host "[build_posix] This is a Windows host; the POSIX native build is NOT run here."
Write-Host "[build_posix] Local gcc:"
$cc = Get-Command gcc -ErrorAction SilentlyContinue
if ($cc) {
    Write-Host ("  " + $cc.Source)
    & gcc --version 2>&1 | Select-Object -First 1 | ForEach-Object { Write-Host ("  " + $_) }
    $triplet = & gcc -dumpmachine 2>&1
    Write-Host ("  target: " + $triplet)
} else {
    Write-Host "  (gcc not installed)"
}

Write-Host ""
Write-Host "[build_posix] Checking WSL..."
$wsl = Get-Command wsl -ErrorAction SilentlyContinue
if ($wsl) {
    $list = ""
    try { $list = (& wsl -l -v 2>&1 | Out-String) } catch { $list = "(wsl query failed: $_)" }
    if ($list -match "Ubuntu|Debian|kali|openSUSE|Fedora") {
        Write-Host "[build_posix] WSL distro detected. On Linux run:"
        Write-Host "    cd /mnt/d/Siu && bash tools/build_posix.sh"
        exit 0
    } else {
        Write-Host "[build_posix] WSL present but no usable distro."
    }
} else {
    Write-Host "[build_posix] WSL not installed."
}

Write-Host ""
Write-Host "[build_posix] Checking docker..."
$docker = Get-Command docker -ErrorAction SilentlyContinue
if ($docker) {
    Write-Host "[build_posix] docker detected. In a Linux container run:"
    Write-Host "    docker run --rm -v D:\Siu:/work -w /work gcc:latest bash tools/build_posix.sh"
    exit 0
} else {
    Write-Host "[build_posix] docker not installed."
}

Write-Host ""
Write-Host "[build_posix] ERROR: no POSIX build environment on this host (no WSL distro, no docker)."
Write-Host "[build_posix] Run tools/build_posix.sh on a Linux cloud host / WSL / Linux container."
Write-Host "[build_posix] Refusing to fake-run or fake-PASS on Windows."
exit 2
