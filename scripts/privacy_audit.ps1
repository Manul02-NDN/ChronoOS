<#
.SYNOPSIS
    ChronoOS Repository Privacy & Secret Hygiene Auditor.
.DESCRIPTION
    Scans all tracked and non-ignored candidate files in the git repository
    to guarantee zero leaks of:
      - Local Windows/macOS user home paths (C:\Users\<name>, /Users/<name>, current $env:USERNAME)
      - Private RFC1918 IPv4 literals (192.168.x.x, 10.x.x.x, 172.16-31.x.x)
      - Hardware MAC addresses (excluding broadcast FF:FF:FF:FF:FF:FF and null 00:00:00:00:00:00)
      - SSH / TLS / WireGuard private keys
      - Tracking of forbidden directories (.secrets/, probe_logs/, build/)
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $ScriptDir = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
    $RepoRoot = (Resolve-Path (Join-Path $ScriptDir "..")).Path
}

Push-Location $RepoRoot
try {
    Write-Host "=== ChronoOS Privacy & Hygiene Audit ===" -ForegroundColor Cyan
    Write-Host "Repository root: [WORKSPACE_ROOT]"

    # 1. Verify .gitignore protections
    $gitignorePath = Join-Path $RepoRoot ".gitignore"
    if (-not (Test-Path $gitignorePath)) {
        Write-Error "[FAIL] Missing .gitignore at repository root!"
        exit 1
    }
    $gitignoreContent = Get-Content -Raw -Path $gitignorePath
    foreach ($reqRule in @('.secrets/', 'probe_logs/', 'build/')) {
        if ($gitignoreContent -notmatch [regex]::Escape($reqRule)) {
            Write-Host "[FAIL] .gitignore does not ignore required directory: $reqRule" -ForegroundColor Red
            exit 1
        }
    }

    # 2. Gather files to audit (tracked + untracked non-ignored)
    $filesToScan = @()
    if (Test-Path (Join-Path $RepoRoot ".git")) {
        $tracked = @(git ls-files)
        $untracked = @(git ls-files --others --exclude-standard)
        $filesToScan = @($tracked + $untracked | Where-Object { $_ -and (Test-Path $_) } | Select-Object -Unique)

        foreach ($f in $tracked) {
            if ($f -match '^(\.secrets|probe_logs|build)[/\\]') {
                Write-Host "[FAIL] Forbidden path is tracked by git: $f" -ForegroundColor Red
                exit 1
            }
        }
    } else {
        $filesToScan = @(
            Get-ChildItem -Path $RepoRoot -Recurse -File |
            Where-Object {
                $rel = $_.FullName.Substring($RepoRoot.Length).TrimStart('\', '/')
                $rel -notmatch '^(\.git|\.secrets|probe_logs|build)([/\\]|$)'
            } |
            ForEach-Object { $_.FullName.Substring($RepoRoot.Length).TrimStart('\', '/') }
        )
    }

    $currentUser = $env:USERNAME
    $escapedUser = if ($currentUser -and $currentUser.Length -ge 3) { [regex]::Escape($currentUser) } else { $null }

    # Define leak detection patterns
    $rules = @(
        @{
            Name    = "Windows_User_Path"
            Pattern = '(?i)[a-z]:\\+users\\+(?!<|\[|public\b|default\b)[a-z0-9._-]+'
        },
        @{
            Name    = "Unix_Users_Path"
            Pattern = '(?i)(?<![a-z0-9])/Users/(?!<|\[|Shared\b)[a-z0-9._-]+'
        },
        @{
            Name    = "RFC1918_192_168_IP"
            Pattern = '\b192\.168\.\d{1,3}\.\d{1,3}\b'
        },
        @{
            Name    = "RFC1918_10_IP"
            Pattern = '(?<![\d.])\b10\.\d{1,3}\.\d{1,3}\.\d{1,3}\b(?![\d.])'
        },
        @{
            Name    = "RFC1918_172_IP"
            Pattern = '\b172\.(1[6-9]|2\d|3[0-1])\.\d{1,3}\.\d{1,3}\b'
        },
        @{
            Name    = "Private_Key_Block"
            Pattern = '-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----'
        },
        @{
            Name    = "WireGuard_PrivateKey"
            Pattern = 'PrivateKey\s*=\s*[A-Za-z0-9+/]{42,44}='
        }
    )

    if ($escapedUser) {
        $rules += @{
            Name    = "Host_Account_Username"
            Pattern = "(?i)\b$escapedUser\b"
        }
    }

    $macRegex = [regex]'\b(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}\b'
    $allowedMacs = @(
        'ff:ff:ff:ff:ff:ff',
        'ff-ff-ff-ff-ff-ff',
        '00:00:00:00:00:00',
        '00-00-00-00-00-00'
    )

    $violations = New-Object System.Collections.Generic.List[string]

    foreach ($relPath in $filesToScan) {
        $fullPath = Join-Path $RepoRoot $relPath
        # Skip binary files by checking first 4KB for NUL bytes
        $bytes = [System.IO.File]::ReadAllBytes($fullPath)
        $checkLen = [Math]::Min($bytes.Length, 4096)
        $isBinary = $false
        for ($i = 0; $i -lt $checkLen; $i++) {
            if ($bytes[$i] -eq 0) { $isBinary = $true; break }
        }
        if ($isBinary) { continue }

        $lines = [System.IO.File]::ReadAllLines($fullPath)
        for ($ln = 0; $ln -lt $lines.Count; $ln++) {
            $line = $lines[$ln]
            $lineNum = $ln + 1

            foreach ($r in $rules) {
                if ($line -match $r.Pattern) {
                    $violations.Add("${relPath}:${lineNum} -> Rule [$($r.Name)] triggered")
                }
            }

            foreach ($m in $macRegex.Matches($line)) {
                $valLower = $m.Value.ToLowerInvariant()
                if ($allowedMacs -notcontains $valLower) {
                    $violations.Add("${relPath}:${lineNum} -> Rule [Hardware_MAC_Address] triggered")
                }
            }
        }
    }

    if ($violations.Count -gt 0) {
        Write-Host "[FAIL] Privacy audit detected $($violations.Count) violation(s):" -ForegroundColor Red
        foreach ($v in $violations) {
            Write-Host "  - $v" -ForegroundColor Yellow
        }
        exit 1
    }

    Write-Host "[PASS] Privacy audit clean: 0 violations across $($filesToScan.Count) candidate file(s)." -ForegroundColor Green
    exit 0
}
finally {
    Pop-Location
}
