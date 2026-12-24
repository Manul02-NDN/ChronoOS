<#
.SYNOPSIS
    ChronoOS Phase-0 Zero-Touch UEFI RAM-Probe Builder Wrapper.
.DESCRIPTION
    Assembles the complete headless UEFI RAM-Probe inside build\usb_root\
    (plus bootable FAT32 raw disk image build\chrono_phase0_probe.img)
    from official Alpine Linux x86_64 LTS artifacts and embeds the local
    .secrets\chrono_os_ed25519.pub key, NVIDIA/nouveau kernel blacklist,
    automatic RTL8111/Intel DHCP, and 2-second UDP :50305 discovery beacon.
#>
[CmdletBinding()]
param(
    [switch]$SkipImage
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot  = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$PyScript  = Join-Path $ScriptDir "build_phase0_usb.py"

# Locate Python 3 interpreter without hardcoding user-specific directories
$PythonExe = $null
foreach ($cand in @("C:\Python314\python.exe", "python", "py")) {
    $cmd = Get-Command $cand -ErrorAction SilentlyContinue
    if ($cmd) {
        $PythonExe = $cmd.Source
        break
    }
}
if (-not $PythonExe) {
    throw "Python 3 interpreter not found on PATH!"
}

$pyArgs = @($PyScript, "--repo-root", $RepoRoot)
if ($SkipImage) {
    $pyArgs += "--skip-image"
}

Write-Host "=== Building ChronoOS Phase-0 Zero-Touch UEFI RAM-Probe ===" -ForegroundColor Cyan
& $PythonExe @pyArgs
if ($LASTEXITCODE -ne 0) {
    throw "Phase-0 UEFI RAM-Probe build failed with exit code $LASTEXITCODE"
}
Write-Host "[SUCCESS] ChronoOS Phase-0 UEFI RAM-Probe is staged and verified in build\usb_root\ !" -ForegroundColor Green
