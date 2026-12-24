<#
.SYNOPSIS
    Non-Invasive ChronoOS Phase-0B Ventoy USB Deployer (ZERO Formatting, ZERO User Data Deletion).
.DESCRIPTION
    1. Locates the user's connected Ventoy USB drive (BusType == 'USB', IsSystem == False,
       verified via volume label 'Ventoy' or sibling 'VTOYEFI' partition; supports exFAT/NTFS/FAT32).
    2. Copies build\chrono_phase0_probe.img to <Drive>:\chrono_phase0_probe.img without touching
       any existing user files and verifies SHA-256 checksum on the USB stick.
    3. Configures 3-second headless autostart in <Drive>:\ventoy\ventoy.json (UTF-8 WITHOUT BOM!),
       preserving an exact backup at <Drive>:\ventoy\ventoy.json.pre_chrono.bak if ventoy.json existed.
    4. Flushes Windows filesystem caches so the USB drive is immediately safe to eject.
#>
[CmdletBinding()]
param(
    [string]$DriveLetter = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot  = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$ImgSrc    = Join-Path $RepoRoot "build\chrono_phase0_probe.img"

if (-not (Test-Path $ImgSrc)) {
    throw "Missing build\chrono_phase0_probe.img! Run scripts\build_phase0_usb.ps1 first."
}

function Find-VentoyDataVolume {
    param([string]$RequestedLetter)

    $usbDisks = @(Get-Disk | Where-Object { $_.BusType -eq 'USB' -and (-not $_.IsSystem) -and (-not $_.IsBoot) })
    if ($usbDisks.Count -eq 0) {
        return $null
    }

    foreach ($disk in $usbDisks) {
        $parts = @(Get-Partition -DiskNumber $disk.Number -ErrorAction SilentlyContinue)
        $vols  = @()
        foreach ($p in $parts) {
            if ($p.DriveLetter) {
                $v = Get-Volume -DriveLetter $p.DriveLetter -ErrorAction SilentlyContinue
                if ($v) { $vols += $v }
            }
        }

        $hasVtoyEfi = @($vols | Where-Object { $_.FileSystemLabel -eq 'VTOYEFI' }).Count -gt 0
        foreach ($v in $vols) {
            if ($v.FileSystemLabel -eq 'VTOYEFI') { continue }
            if ($RequestedLetter -and ([string]$v.DriveLetter).ToUpperInvariant() -ne $RequestedLetter) {
                continue
            }
            $rootPath = "$($v.DriveLetter):\"
            $hasIsoOrVentoy = ($v.FileSystemLabel -match '^(?i)Ventoy$') -or $hasVtoyEfi -or
                              (Test-Path (Join-Path $rootPath "ventoy")) -or
                              (@(Get-ChildItem -Path $rootPath -Filter "*.iso" -ErrorAction SilentlyContinue).Count -gt 0)
            if ($hasIsoOrVentoy) {
                return [PSCustomObject]@{
                    DriveLetter  = ([string]$v.DriveLetter).ToUpperInvariant()
                    Label        = $v.FileSystemLabel
                    FileSystem   = $v.FileSystem
                    DriveType    = $v.DriveType
                    SizeGB       = [math]::Round($v.Size / 1GB, 2)
                    FreeBytes    = $v.SizeRemaining
                    FreeGB       = [math]::Round($v.SizeRemaining / 1GB, 2)
                    DiskNumber   = $disk.Number
                    FriendlyName = $disk.FriendlyName
                    BusType      = $disk.BusType
                    HasVtoyEfi   = $hasVtoyEfi
                }
            }
        }
    }
    return $null
}

Write-Host "=== ChronoOS Phase-0B Non-Invasive Ventoy USB Deployer ===" -ForegroundColor Cyan

$req = if ([string]::IsNullOrWhiteSpace($DriveLetter)) { "" } else { $DriveLetter.Trim().TrimEnd(':').ToUpperInvariant() }
$sysDrive = $env:SystemDrive.TrimEnd(':').ToUpperInvariant()
if ($req -eq $sysDrive) {
    throw "[SAFETY BLOCK] Refusing to touch Windows SystemDrive ($($sysDrive):)!"
}

$target = Find-VentoyDataVolume -RequestedLetter $req
if (-not $target) {
    Write-Host "[ACTION REQUIRED] No connected Ventoy USB drive detected." -ForegroundColor Yellow
    Write-Host "Please insert your Ventoy USB flash drive into this PC and re-run:"
    Write-Host "  powershell -ExecutionPolicy Bypass -File scripts\deploy_to_ventoy.ps1"
    exit 2
}

if ($target.DriveLetter -eq $sysDrive) {
    throw "[SAFETY BLOCK] Target drive resolved to SystemDrive ($($sysDrive):). Aborting!"
}

$imgBytes = (Get-Item $ImgSrc).Length
$imgMB    = [math]::Round($imgBytes / 1MB, 2)
if ($target.FreeBytes -lt ($imgBytes + 32MB)) {
    throw "Insufficient free space on Ventoy volume $($target.DriveLetter): ($($target.FreeGB) GB free, need ${imgMB} MB + 32 MB margin)."
}

Write-Host "Verified Connected Ventoy USB Volume (Read/Append-Only, NO Formatting):" -ForegroundColor Green
$target | Format-List

# 1. Copy chrono_phase0_probe.img to Ventoy data partition root
$destImg = "$($target.DriveLetter):\chrono_phase0_probe.img"
Write-Host "[*] Computing source SHA-256 for build\chrono_phase0_probe.img (${imgMB} MB)..." -ForegroundColor Cyan
$srcHash = (Get-FileHash -Algorithm SHA256 $ImgSrc).Hash

Write-Host "[*] Copying chrono_phase0_probe.img -> $destImg ..." -ForegroundColor Cyan
Copy-Item -Path $ImgSrc -Destination $destImg -Force

# Force file-level flush to physical USB storage
$fs = [System.IO.File]::Open($destImg, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::Read)
try {
    $fs.Flush($true)
} finally {
    $fs.Close()
}

Write-Host "[*] Verifying SHA-256 of $destImg on USB flash drive..." -ForegroundColor Cyan
$dstHash = (Get-FileHash -Algorithm SHA256 $destImg).Hash
if ($srcHash -ne $dstHash) {
    throw "[INTEGRITY FAIL] SHA-256 mismatch on $destImg (expected $srcHash, got $dstHash)!"
}
Write-Host "[OK] SHA-256 verified bit-exact on USB: $dstHash" -ForegroundColor Green

# 2. Configure 3-second headless autostart in <Drive>:\ventoy\ventoy.json (UTF-8 NO BOM)
$ventoyDir  = "$($target.DriveLetter):\ventoy"
$jsonPath   = Join-Path $ventoyDir "ventoy.json"
$backupPath = Join-Path $ventoyDir "ventoy.json.pre_chrono.bak"

if (-not (Test-Path $ventoyDir)) {
    New-Item -ItemType Directory -Path $ventoyDir -Force | Out-Null
}

$desiredControl = [ordered]@{
    "VTOY_DEFAULT_MENU_MODE"   = "0"
    "VTOY_MENU_TIMEOUT"        = "3"
    "VTOY_DEFAULT_IMAGE"       = "/chrono_phase0_probe.img"
    "VTOY_SECONDARY_BOOT_MENU" = "0"
    "VTOY_SECONDARY_TIMEOUT"   = "1"
}

$rootObj = [ordered]@{}
if (Test-Path $jsonPath) {
    if (-not (Test-Path $backupPath)) {
        Copy-Item -Path $jsonPath -Destination $backupPath -Force
        Write-Host "[OK] Backed up existing ventoy.json -> $backupPath" -ForegroundColor Green
    }
    $existingRaw = [System.IO.File]::ReadAllText($jsonPath, [System.Text.Encoding]::UTF8)
    # Strip BOM character if original user file had one
    $existingRaw = $existingRaw.TrimStart([char]0xFEFF)
    if (-not [string]::IsNullOrWhiteSpace($existingRaw)) {
        $parsed = $existingRaw | ConvertFrom-Json
        foreach ($prop in $parsed.PSObject.Properties) {
            if ($prop.Name -ne "control") {
                $rootObj[$prop.Name] = $prop.Value
            }
        }
        $mergedControlList = New-Object System.Collections.ArrayList
        $seenKeys = @{}
        if ($parsed.PSObject.Properties['control'] -and $parsed.control) {
            foreach ($item in $parsed.control) {
                $newItem = [ordered]@{}
                foreach ($k in $item.PSObject.Properties) {
                    if ($desiredControl.Contains($k.Name)) {
                        $newItem[$k.Name] = $desiredControl[$k.Name]
                        $seenKeys[$k.Name] = $true
                    } else {
                        $newItem[$k.Name] = $k.Value
                    }
                }
                if ($newItem.Count -gt 0) {
                    [void]$mergedControlList.Add([PSCustomObject]$newItem)
                }
            }
        }
        foreach ($dk in $desiredControl.Keys) {
            if (-not $seenKeys.ContainsKey($dk)) {
                $single = [ordered]@{ $dk = $desiredControl[$dk] }
                [void]$mergedControlList.Add([PSCustomObject]$single)
            }
        }
        $rootObj["control"] = @($mergedControlList)
    }
}

if (-not $rootObj.Contains("control")) {
    $ctrlList = @()
    foreach ($dk in $desiredControl.Keys) {
        $ctrlList += [PSCustomObject]([ordered]@{ $dk = $desiredControl[$dk] })
    }
    $rootObj["control"] = $ctrlList
}

$jsonText = ($rootObj | ConvertTo-Json -Depth 10).Replace("`r`n", "`n") + "`n"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$jsonBytes = $utf8NoBom.GetBytes($jsonText)
[System.IO.File]::WriteAllBytes($jsonPath, $jsonBytes)

# Flush ventoy.json and volume cache
$jfs = [System.IO.File]::Open($jsonPath, [System.IO.FileMode]::Open, [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::Read)
try {
    $jfs.Flush($true)
} finally {
    $jfs.Close()
}

if (Get-Command Write-VolumeCache -ErrorAction SilentlyContinue) {
    Write-VolumeCache -DriveLetter $target.DriveLetter -ErrorAction SilentlyContinue | Out-Null
}

# Verify UTF-8 WITHOUT BOM and valid JSON syntax on disk
$verifyBytes = [System.IO.File]::ReadAllBytes($jsonPath)
if ($verifyBytes.Length -ge 3 -and $verifyBytes[0] -eq 0xEF -and $verifyBytes[1] -eq 0xBB -and $verifyBytes[2] -eq 0xBF) {
    throw "[FAIL] UTF-8 BOM detected in $jsonPath!"
}
$null = ([System.Text.Encoding]::UTF8.GetString($verifyBytes) | ConvertFrom-Json)

Write-Host "[OK] Wrote headless 3s autostart config to $jsonPath (UTF-8 without BOM verified):" -ForegroundColor Green
Write-Host $jsonText
Write-Host "[SUCCESS] Ventoy USB ($($target.DriveLetter): - $($target.FriendlyName)) is ready for headless Xeon boot!" -ForegroundColor Green
