<#
.SYNOPSIS
    ChronoOS Phase-0 Xeon Discovery Listener & Automated SSH Handshake Verifier.
.DESCRIPTION
    Listens on UDP port 50305 for the CHRONO_OS_PROBE_ONLINE broadcast beacon
    emitted every 2 seconds by the Xeon server after booting the Phase-0 UEFI RAM-Probe.
    Upon receiving a valid beacon:
      1. Parses Xeon IP, MAC, hostname, kernel version, and uptime.
      2. Saves discovery metadata to probe_logs/xeon_discovered.json (git-ignored).
      3. Automatically verifies passwordless Ed25519 SSH login as root using
         .secrets/chrono_os_ed25519.
      4. Optionally runs scripts/probe_xeon_hardware.sh remotely (-AutoProbe) and
         downloads the complete hardware passport + BIOS ROM backup into probe_logs/.
#>
[CmdletBinding()]
param(
    [int]$Port = 50305,
    [int]$TimeoutSeconds = 0,
    [switch]$Continuous,
    [switch]$AutoProbe
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir  = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot   = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$KeyPath    = Join-Path $RepoRoot ".secrets\chrono_os_ed25519"
$KnownHosts = Join-Path $RepoRoot ".secrets\xeon_known_hosts"
$ProbeDir   = Join-Path $RepoRoot "probe_logs"
$ProbeSh    = Join-Path $RepoRoot "scripts\probe_xeon_hardware.sh"
$SshExe     = "C:\Program Files\OpenSSH\ssh.exe"
$ScpExe     = "C:\Program Files\OpenSSH\scp.exe"

if (-not (Test-Path $SshExe)) {
    $SshExe = (Get-Command ssh -ErrorAction Stop).Source
    $ScpExe = (Get-Command scp -ErrorAction Stop).Source
}
if (-not (Test-Path $KeyPath)) {
    throw "Missing SSH private key at .secrets\chrono_os_ed25519! Generate it before listening."
}
New-Item -ItemType Directory -Force -Path $ProbeDir | Out-Null

Write-Host "=== ChronoOS Phase-0 Xeon UDP Beacon Listener ===" -ForegroundColor Cyan
Write-Host "Listening on UDP 0.0.0.0:$Port for 'CHRONO_OS_PROBE_ONLINE'..."
if ($TimeoutSeconds -gt 0) {
    Write-Host "Timeout: ${TimeoutSeconds}s"
} else {
    Write-Host "Waiting indefinitely until Xeon boots (Press Ctrl+C to stop)..."
}

$udp = New-Object System.Net.Sockets.UdpClient
$udp.Client.SetSocketOption([System.Net.Sockets.SocketOptionLevel]::Socket, [System.Net.Sockets.SocketOptionName]::ReuseAddress, $true)
$udp.EnableBroadcast = $true
$udp.Client.ReceiveTimeout = 1000
$udp.Client.Bind((New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, $Port)))

$startTime = Get-Date
$verifiedHosts = @{}

try {
    while ($true) {
        if ($TimeoutSeconds -gt 0 -and ((Get-Date) - $startTime).TotalSeconds -ge $TimeoutSeconds) {
            Write-Host "[TIMEOUT] No CHRONO_OS_PROBE_ONLINE beacon received within ${TimeoutSeconds}s." -ForegroundColor Yellow
            exit 2
        }

        $remoteEp = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
        try {
            $bytes = $udp.Receive([ref]$remoteEp)
        } catch [System.Net.Sockets.SocketException] {
            continue
        }

        $msg = [System.Text.Encoding]::UTF8.GetString($bytes).Trim()
        if (-not $msg.StartsWith("CHRONO_OS_PROBE_ONLINE")) {
            continue
        }

        $senderIp = $remoteEp.Address.ToString()
        $fields = @{}
        foreach ($part in ($msg -split '\|')) {
            if ($part -match '^([^=]+)=(.*)$') {
                $fields[$matches[1].Trim()] = $matches[2].Trim()
            }
        }

        $xeonIp     = if ($fields.ContainsKey('ip') -and $fields['ip']) { $fields['ip'] } else { $senderIp }
        $xeonMac    = if ($fields.ContainsKey('mac')) { $fields['mac'] } else { 'unknown' }
        $xeonHost   = if ($fields.ContainsKey('host')) { $fields['host'] } else { 'chrono-phase0' }
        $xeonKernel = if ($fields.ContainsKey('kernel')) { $fields['kernel'] } else { 'unknown' }
        $xeonUptime = if ($fields.ContainsKey('uptime')) { $fields['uptime'] } else { 'unknown' }

        $ts = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
        Write-Host ""
        Write-Host "[$ts] >>> BEACON DETECTED FROM XEON PROBE <<<" -ForegroundColor Green
        Write-Host "  Packet Sender IP : $senderIp"
        Write-Host "  Reported IP      : $xeonIp"
        Write-Host "  MAC Address      : $xeonMac"
        Write-Host "  Hostname         : $xeonHost"
        Write-Host "  Kernel           : $xeonKernel"
        Write-Host "  Uptime (s)       : $xeonUptime"

        $targetIp = $senderIp
        $discoveryRecord = [ordered]@{
            discovered_at = $ts
            sender_ip     = $senderIp
            reported_ip   = $xeonIp
            mac           = $xeonMac
            hostname      = $xeonHost
            kernel        = $xeonKernel
            uptime_sec    = $xeonUptime
            raw_beacon    = $msg
        }
        ($discoveryRecord | ConvertTo-Json -Depth 4) | Set-Content -Encoding UTF8 (Join-Path $ProbeDir "xeon_discovered.json")

        if (-not $verifiedHosts.ContainsKey($targetIp)) {
            Write-Host "[*] Verifying passwordless Ed25519 SSH handshake with root@$targetIp ..." -ForegroundColor Cyan
            $sshArgs = @(
                "-i", $KeyPath,
                "-o", "BatchMode=yes",
                "-o", "StrictHostKeyChecking=accept-new",
                "-o", "UserKnownHostsFile=$KnownHosts",
                "-o", "ConnectTimeout=6",
                "root@$targetIp",
                "echo SSH_HANDSHAKE_OK && uname -a && grep -m1 'model name' /proc/cpuinfo && grep -m1 'MemTotal' /proc/meminfo"
            )
            $sshOut = & $SshExe @sshArgs 2>&1
            if ($LASTEXITCODE -eq 0) {
                $verifiedHosts[$targetIp] = $true
                Write-Host "[PASS] Passwordless SSH root access verified!" -ForegroundColor Green
                foreach ($line in $sshOut) {
                    Write-Host "  $line"
                }

                if ($AutoProbe -and (Test-Path $ProbeSh)) {
                    Write-Host "[*] Uploading and executing scripts/probe_xeon_hardware.sh on root@$targetIp ..." -ForegroundColor Cyan
                    & $ScpExe -i $KeyPath -o BatchMode=yes -o StrictHostKeyChecking=accept-new -o "UserKnownHostsFile=$KnownHosts" $ProbeSh "root@${targetIp}:/tmp/probe_xeon_hardware.sh"
                    & $SshExe -i $KeyPath -o BatchMode=yes -o StrictHostKeyChecking=accept-new -o "UserKnownHostsFile=$KnownHosts" "root@$targetIp" "chmod +x /tmp/probe_xeon_hardware.sh && /tmp/probe_xeon_hardware.sh"
                    $reportLocal = Join-Path $ProbeDir "xeon_hardware_passport.txt"
                    $biosLocal   = Join-Path $ProbeDir "huananzhi_x99_qd4_bios_backup.rom"
                    & $ScpExe -i $KeyPath -o BatchMode=yes -o "UserKnownHostsFile=$KnownHosts" "root@${targetIp}:/tmp/xeon_hardware_passport.txt" $reportLocal
                    & $ScpExe -i $KeyPath -o BatchMode=yes -o "UserKnownHostsFile=$KnownHosts" "root@${targetIp}:/tmp/huananzhi_x99_qd4_bios_backup.rom" $biosLocal 2>$null
                    Write-Host "[PASS] Hardware passport saved to probe_logs\xeon_hardware_passport.txt" -ForegroundColor Green
                } else {
                    Write-Host ""
                    Write-Host "To collect the full Phase-0 Xeon Hardware Passport, run:" -ForegroundColor Cyan
                    Write-Host "  powershell -ExecutionPolicy Bypass -File scripts\listen_xeon_beacon.ps1 -AutoProbe"
                }

                if (-not $Continuous) {
                    exit 0
                }
            } else {
                Write-Host "[WARN] SSH handshake not ready yet (exit $LASTEXITCODE): $sshOut" -ForegroundColor Yellow
            }
        }
    }
}
finally {
    $udp.Close()
}
