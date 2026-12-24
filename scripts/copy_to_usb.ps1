<#
.SYNOPSIS
    Safe ChronoOS Phase-0 UEFI RAM-Probe USB Flash Writer for Windows.
.DESCRIPTION
    Copies build\usb_root\* onto a user-inserted FAT32 USB drive after enforcing
    multi-layer hardware safety checks:
      1. Target drive must NOT be the Windows SystemDrive.
      2. Volume DriveType MUST equal 'Removable'.
      3. Volume FileSystem MUST equal 'FAT32'.
      4. Underlying physical disk BusType MUST equal 'USB', IsSystem == False, IsBoot == False.
      5. Verifies SHA-256 checksums of critical UEFI & kernel boot files after writing.
.PARAMETER DriveLetter
    Drive letter of the target FAT32 USB stick (e.g. 'D', 'E', or 'E:').
    If omitted, lists all eligible removable USB FAT32 drives and exits safely.
.PARAMETER Force
    Skips interactive confirmation prompt after hardware safety checks pass.
#>
[CmdletBinding()]
param(
    [string]$DriveLetter = "",
    [int]$MaxUsbSizeGB = 256,
    [switch]$Force
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot  = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$UsbRoot   = Join-Path $RepoRoot "build\usb_root"

function Get-EligibleUsbVolumes {
    $results = @()
    $vols = Get-Volume | Where-Object { $_.DriveLetter -ne $null -and $_.DriveType -eq 'Removable' }
    foreach ($v in $vols) {
        try {
            $part = Get-Partition -DriveLetter $v.DriveLetter -ErrorAction Stop
            $disk = Get-Disk -Number $part.DiskNumber -ErrorAction Stop
            if ($disk.BusType -eq 'USB' -and (-not $disk.IsSystem) -and (-not $disk.IsBoot)) {
                $results += [PSCustomObject]@{
                    DriveLetter  = $v.DriveLetter
                    Label        = $v.FileSystemLabel
                    FileSystem   = $v.FileSystem
                    DriveType    = $v.DriveType
                    BusType      = $disk.BusType
                    FriendlyName = $disk.FriendlyName
                    SizeGB       = [math]::Round($v.Size / 1GB, 2)
                    FreeGB       = [math]::Round($v.SizeRemaining / 1GB, 2)
                    DiskNumber   = $disk.Number
                }
            }
        } catch {
            continue
        }
    }
    return $results
}

Write-Host "=== ChronoOS Phase-0 Safe USB Writer ===" -ForegroundColor Cyan

# 1. Verify staged build\usb_root artifacts exist
$requiredRelPaths = @(
    ".alpine-release",
    "EFI\BOOT\BOOTX64.EFI",
    "boot\grub\grub.cfg",
    "boot\vmlinuz-lts",
    "boot\initramfs-lts",
    "boot\modloop-lts",
    "apks\.boot_repository",
    "headless.apkovl.tar.gz"
)
foreach ($rel in $requiredRelPaths) {
    $full = Join-Path $UsbRoot $rel
    if (-not (Test-Path $full)) {
        throw "Missing staged Phase-0 artifact: $rel. Run scripts/build_phase0_usb.ps1 first!"
    }
}

# 2. If no DriveLetter specified, list eligible USB drives safely and exit
if ([string]::IsNullOrWhiteSpace($DriveLetter)) {
    $eligible = @(Get-EligibleUsbVolumes)
    if ($eligible.Count -eq 0) {
        Write-Host "[INFO] No removable USB drives currently detected." -ForegroundColor Yellow
        Write-Host "Insert a FAT32-formatted USB flash drive and run:"
        Write-Host "  powershell -ExecutionPolicy Bypass -File scripts\copy_to_usb.ps1 -DriveLetter <LETTER>"
        exit 0
    }
    Write-Host "Detected eligible Removable USB volumes:" -ForegroundColor Green
    $eligible | Format-Table -AutoSize
    Write-Host "Re-run with -DriveLetter <LETTER> (and optional -Force) to write Phase-0 probe."
    exit 0
}

# 3. Normalize and strictly validate target drive letter
$letter = $DriveLetter.Trim().TrimEnd(':').ToUpperInvariant()
if ($letter.Length -ne 1 -or $letter -notmatch '^[A-Z]$') {
    throw "Invalid DriveLetter '$DriveLetter'. Expected single drive letter (e.g. 'E')."
}

$sysDrive = $env:SystemDrive.TrimEnd(':').ToUpperInvariant()
if ($letter -eq $sysDrive) {
    throw "[SAFETY BLOCK] Refusing to touch Windows SystemDrive ($($sysDrive):)!"
}

$vol = Get-Volume -DriveLetter $letter -ErrorAction Stop
if ([string]$vol.DriveType -ne 'Removable') {
    throw "[SAFETY BLOCK] Drive ${letter}: has DriveType='$($vol.DriveType)' (MUST be 'Removable'). Aborting!"
}

$part = Get-Partition -DriveLetter $letter -ErrorAction Stop
$disk = Get-Disk -Number $part.DiskNumber -ErrorAction Stop

if ([string]$disk.BusType -ne 'USB') {
    throw "[SAFETY BLOCK] Disk #$($disk.Number) (${letter}:) has BusType='$($disk.BusType)' (MUST be 'USB'). Aborting!"
}
if ($disk.IsSystem -or $disk.IsBoot) {
    throw "[SAFETY BLOCK] Disk #$($disk.Number) (${letter}:) is flagged IsSystem=$($disk.IsSystem) / IsBoot=$($disk.IsBoot). Aborting!"
}

$diskSizeGB = [math]::Round($disk.Size / 1GB, 2)
if ($diskSizeGB -gt $MaxUsbSizeGB) {
    throw "[SAFETY BLOCK] USB Disk size (${diskSizeGB} GB) exceeds safety threshold (-MaxUsbSizeGB ${MaxUsbSizeGB}). Aborting!"
}

if ([string]$vol.FileSystem -ne 'FAT32') {
    throw "[FILESYSTEM CHECK] Drive ${letter}: is formatted as '$($vol.FileSystem)'. UEFI Removable Boot requires FAT32. Format the USB stick as FAT32 first."
}

Write-Host "Verified Target Removable USB Drive:" -ForegroundColor Green
[PSCustomObject]@{
    Drive        = "${letter}:"
    Model        = $disk.FriendlyName
    BusType      = $disk.BusType
    DriveType    = $vol.DriveType
    FileSystem   = $vol.FileSystem
    VolumeLabel  = $vol.FileSystemLabel
    TotalSizeGB  = [math]::Round($vol.Size / 1GB, 2)
    FreeSpaceGB  = [math]::Round($vol.SizeRemaining / 1GB, 2)
} | Format-List

if (-not $Force) {
    $ans = Read-Host "Write ChronoOS Phase-0 UEFI RAM-Probe files to ${letter}:\ ? Type YES to proceed"
    if ($ans -ne "YES") {
        Write-Host "Cancelled by user." -ForegroundColor Yellow
        exit 0
    }
}

$destRoot = "${letter}:\"
Write-Host "[*] Copying staged UEFI RAM-Probe tree to $destRoot ..." -ForegroundColor Cyan

# Remove stale apkovl files on target USB so only headless.apkovl.tar.gz is picked up
Get-ChildItem -Path $destRoot -Filter "*.apkovl.tar.gz" -Force -ErrorAction SilentlyContinue | Remove-Item -Force

foreach ($item in (Get-ChildItem -Path $UsbRoot -Force)) {
    Copy-Item -Path $item.FullName -Destination $destRoot -Recurse -Force
}

if (Get-Command Write-VolumeCache -ErrorAction SilentlyContinue) {
    Write-VolumeCache -DriveLetter $letter -ErrorAction SilentlyContinue | Out-Null
}

Write-Host "[*] Verifying SHA-256 integrity of critical boot files on ${letter}:\ ..." -ForegroundColor Cyan
foreach ($rel in $requiredRelPaths) {
    $srcHash = (Get-FileHash -Algorithm SHA256 (Join-Path $UsbRoot $rel)).Hash
    $dstHash = (Get-FileHash -Algorithm SHA256 (Join-Path $destRoot $rel)).Hash
    if ($srcHash -ne $dstHash) {
        throw "[INTEGRITY FAIL] SHA-256 mismatch on ${letter}:\$rel !"
    }
    Write-Host "  [OK] $rel ($($dstHash.Substring(0, 16))...)" -ForegroundColor Green
}

Write-Host ""
Write-Host "[SUCCESS] ChronoOS Phase-0 UEFI RAM-Probe USB is ready on ${letter}:\ !" -ForegroundColor Green
Write-Host "Next step: Safely eject ${letter}:, insert into Xeon (Huananzhi X99-QD4), power on, and run:"
Write-Host "  powershell -ExecutionPolicy Bypass -File scripts\listen_xeon_beacon.ps1"
