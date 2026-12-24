<#
.SYNOPSIS
    Cleanly removes ChronoOS Phase-0B probe from user's Ventoy USB and restores original ventoy.json.
.DESCRIPTION
    Deletes ONLY <Drive>:\chrono_phase0_probe.img and either restores
    <Drive>:\ventoy\ventoy.json.pre_chrono.bak -> ventoy.json (if a pre-existing config was backed up)
    or removes the ChronoOS-created ventoy.json (and \ventoy folder if empty).
    Never touches any other user files or ISOs on the Ventoy drive.
#>
[CmdletBinding()]
param(
    [string]$DriveLetter = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$req = if ([string]::IsNullOrWhiteSpace($DriveLetter)) { "" } else { $DriveLetter.Trim().TrimEnd(':').ToUpperInvariant() }
$sysDrive = $env:SystemDrive.TrimEnd(':').ToUpperInvariant()
if ($req -eq $sysDrive) {
    throw "[SAFETY BLOCK] Refusing to touch Windows SystemDrive ($($sysDrive):)!"
}

$targetLetter = $null
foreach ($disk in @(Get-Disk | Where-Object { $_.BusType -eq 'USB' -and (-not $_.IsSystem) -and (-not $_.IsBoot) })) {
    foreach ($part in @(Get-Partition -DiskNumber $disk.Number -ErrorAction SilentlyContinue)) {
        if (-not $part.DriveLetter) { continue }
        $dl = ([string]$part.DriveLetter).ToUpperInvariant()
        if ($req -and $dl -ne $req) { continue }
        if ((Test-Path "${dl}:\chrono_phase0_probe.img") -or (Test-Path "${dl}:\ventoy\ventoy.json")) {
            $targetLetter = $dl
            break
        }
    }
    if ($targetLetter) { break }
}

if (-not $targetLetter) {
    Write-Host "[INFO] No Ventoy USB drive containing ChronoOS Phase-0 artifacts found." -ForegroundColor Yellow
    exit 0
}

$imgPath    = "${targetLetter}:\chrono_phase0_probe.img"
$ventoyDir  = "${targetLetter}:\ventoy"
$jsonPath   = Join-Path $ventoyDir "ventoy.json"
$backupPath = Join-Path $ventoyDir "ventoy.json.pre_chrono.bak"

if (Test-Path $imgPath) {
    Remove-Item -Path $imgPath -Force
    Write-Host "[OK] Removed $imgPath" -ForegroundColor Green
}

if (Test-Path $backupPath) {
    Move-Item -Path $backupPath -Destination $jsonPath -Force
    Write-Host "[OK] Restored original user configuration from $backupPath -> $jsonPath" -ForegroundColor Green
} elseif (Test-Path $jsonPath) {
    $raw = Get-Content -Raw -Path $jsonPath
    if ($raw -match 'chrono_phase0_probe\.img') {
        Remove-Item -Path $jsonPath -Force
        Write-Host "[OK] Removed ChronoOS-created $jsonPath" -ForegroundColor Green
        if (@(Get-ChildItem -Path $ventoyDir -Force -ErrorAction SilentlyContinue).Count -eq 0) {
            Remove-Item -Path $ventoyDir -Force
            Write-Host "[OK] Removed empty directory $ventoyDir" -ForegroundColor Green
        }
    }
}

if (Get-Command Write-VolumeCache -ErrorAction SilentlyContinue) {
    Write-VolumeCache -DriveLetter $targetLetter -ErrorAction SilentlyContinue | Out-Null
}

Write-Host "[SUCCESS] Ventoy USB (${targetLetter}:) restored to pre-ChronoOS state." -ForegroundColor Green
