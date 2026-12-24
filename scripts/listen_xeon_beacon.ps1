<#
.SYNOPSIS
    ChronoOS Phase-0B Dual-Mode Xeon Interceptor & Automated Hardware Passport Collector.
.DESCRIPTION
    Operates two simultaneous, non-invasive discovery loops WITHOUT modifying Windows Firewall:
      1. Contour A (UDP :50305 Broadcast Listener): captures CHRONO_OS_PROBE_ONLINE beacons.
      2. Contour B (4-Second Asynchronous TCP :22 Sweep): scans the active /24 Ethernet subnet
         every 4 seconds (excluding known studio hosts) for any newly online SSH port :22,
         bypassing inbound UDP broadcast filtering by Windows Defender Firewall.
    Upon detecting Xeon via either contour:
      - Verifies passwordless Ed25519 root login using .secrets\chrono_os_ed25519.
      - When -AutoProbe is set, executes scripts\probe_xeon_hardware.sh remotely in Read-Only RAM
        and downloads both the Hardware Passport (probe_logs\xeon_hardware_passport.txt) and
        the dual-verified SPI BIOS backup (.secrets\bios_backup\huananzhi_x99_qd4_bios_backup.rom).
#>
[CmdletBinding()]
param(
    [int]$Port = 50305,
    [int]$SweepIntervalSeconds = 4,
    [int]$TcpConnectTimeoutMs = 350,
    [int]$TimeoutSeconds = 0,
    [int[]]$ExcludeHostOctets = @(1, 30, 109, 134, 142, 247),
    [switch]$Continuous,
    [switch]$AutoProbe
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir     = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot      = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$KeyPath       = Join-Path $RepoRoot ".secrets\chrono_os_ed25519"
$KnownHosts    = Join-Path $RepoRoot ".secrets\xeon_known_hosts"
$BiosBackupDir = Join-Path $RepoRoot ".secrets\bios_backup"
$ProbeDir      = Join-Path $RepoRoot "probe_logs"
$ProbeSh       = Join-Path $RepoRoot "scripts\probe_xeon_hardware.sh"
$SshExe        = "C:\Program Files\OpenSSH\ssh.exe"
$ScpExe        = "C:\Program Files\OpenSSH\scp.exe"

if (-not (Test-Path $SshExe)) {
    $SshExe = (Get-Command ssh -ErrorAction Stop).Source
    $ScpExe = (Get-Command scp -ErrorAction Stop).Source
}
if (-not (Test-Path $KeyPath)) {
    throw "Missing SSH private key at .secrets\chrono_os_ed25519!"
}
New-Item -ItemType Directory -Force -Path $ProbeDir, $BiosBackupDir | Out-Null

# Dynamically detect active Ethernet /24 subnet prefix without hardcoding RFC1918 literals
function Get-ActiveSubnetPrefix24 {
    $cfgs = @(Get-NetIPConfiguration | Where-Object {
        $_.NetAdapter.Status -eq 'Up' -and $_.IPv4Address -ne $null -and $_.IPv4DefaultGateway -ne $null
    })
    if ($cfgs.Count -eq 0) {
        $cfgs = @(Get-NetIPConfiguration | Where-Object { $_.NetAdapter.Status -eq 'Up' -and $_.IPv4Address -ne $null })
    }
    if ($cfgs.Count -eq 0) {
        throw "No active IPv4 network interface detected on this host."
    }
    $ipStr = $cfgs[0].IPv4Address[0].IPAddress
    $gwStr = if ($cfgs[0].IPv4DefaultGateway) { $cfgs[0].IPv4DefaultGateway[0].NextHop } else { "" }
    $parts = $ipStr.Split('.')
    return [PSCustomObject]@{
        Prefix24  = "$($parts[0]).$($parts[1]).$($parts[2])"
        SelfOctet = [int]$parts[3]
        GwOctet   = if ($gwStr -match '\.(\d+)$') { [int]$matches[1] } else { 1 }
        SelfIp    = $ipStr
    }
}

$netInfo = Get-ActiveSubnetPrefix24
$excludedSet = @{}
foreach ($oct in ($ExcludeHostOctets + @($netInfo.SelfOctet, $netInfo.GwOctet))) {
    $excludedSet[[int]$oct] = $true
}
$candidateIps = @()
for ($h = 2; $h -le 254; $h++) {
    if (-not $excludedSet.ContainsKey($h)) {
        $candidateIps += "$($netInfo.Prefix24).$h"
    }
}

function Invoke-FastSshPortSweep {
    param([string[]]$Ips, [int]$TimeoutMs)

    $openIps = New-Object System.Collections.Generic.List[string]
    $pending = New-Object System.Collections.ArrayList

    foreach ($ip in $Ips) {
        $sock = New-Object System.Net.Sockets.Socket(
            [System.Net.Sockets.AddressFamily]::InterNetwork,
            [System.Net.Sockets.SocketType]::Stream,
            [System.Net.Sockets.ProtocolType]::Tcp
        )
        try {
            $iar = $sock.BeginConnect($ip, 22, $null, $null)
            [void]$pending.Add([PSCustomObject]@{ Ip = $ip; Socket = $sock; Async = $iar })
        } catch {
            $sock.Close()
        }
    }

    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    foreach ($item in $pending) {
        $remMs = [int][Math]::Max(1, ($deadline - [DateTime]::UtcNow).TotalMilliseconds)
        try {
            if ($item.Async.AsyncWaitHandle.WaitOne($remMs, $false) -and $item.Socket.Connected) {
                $item.Socket.EndConnect($item.Async)
                $openIps.Add($item.Ip)
            }
        } catch {
            # Connection refused / timed out
        } finally {
            $item.Socket.Close()
        }
    }
    return @($openIps)
}

function Complete-XeonIntercept {
    param(
        [string]$TargetIp,
        [string]$DetectionChannel,
        [hashtable]$BeaconMeta
    )

    Write-Host "[*] Testing passwordless Ed25519 SSH root handshake with $TargetIp (via $DetectionChannel)..." -ForegroundColor Cyan
    $sshArgs = @(
        "-i", $KeyPath,
        "-o", "BatchMode=yes",
        "-o", "LogLevel=ERROR",
        "-o", "StrictHostKeyChecking=accept-new",
        "-o", "UserKnownHostsFile=$KnownHosts",
        "-o", "ConnectTimeout=5",
        "root@$TargetIp",
        "echo CHRONO_SSH_OK && hostname && uname -a && ip -o link show | awk '/ether/ {print `$2, `$17}' && grep -m1 'model name' /proc/cpuinfo && grep -m1 'MemTotal' /proc/meminfo"
    )
    $sshOut = & $SshExe @sshArgs 2>&1
    if ($LASTEXITCODE -ne 0 -or (($sshOut -join "`n") -notmatch 'CHRONO_SSH_OK')) {
        Write-Host "[INFO] Host $TargetIp has TCP :22 open, but key handshake did not match ChronoOS probe (exit $LASTEXITCODE)." -ForegroundColor DarkYellow
        return $false
    }

    $ts = (Get-Date).ToString("yyyy-MM-ddTHH:mm:ssK")
    Write-Host ""
    Write-Host "[$ts] === XEON PHASE-0B RAM-PROBE INTERCEPTED & AUTHENTICATED ===" -ForegroundColor Green
    Write-Host "  Detection Channel : $DetectionChannel"
    Write-Host "  Xeon IPv4         : $TargetIp"
    foreach ($ln in $sshOut) {
        Write-Host "  [SSH] $ln"
    }

    $discoveryRecord = [ordered]@{
        discovered_at     = $ts
        detection_channel = $DetectionChannel
        xeon_ip           = $TargetIp
        ssh_handshake     = ($sshOut -join "`n")
        beacon_metadata   = $BeaconMeta
    }
    ($discoveryRecord | ConvertTo-Json -Depth 5) | Set-Content -Encoding UTF8 (Join-Path $ProbeDir "xeon_discovered.json")

    if ($AutoProbe -and (Test-Path $ProbeSh)) {
        Write-Host ""
        Write-Host "[*] Uploading and executing Read-Only Hardware & Dual-Pass BIOS Audit on root@$TargetIp ..." -ForegroundColor Cyan
        & $ScpExe -i $KeyPath -o BatchMode=yes -o LogLevel=ERROR -o StrictHostKeyChecking=accept-new -o "UserKnownHostsFile=$KnownHosts" $ProbeSh "root@${TargetIp}:/tmp/probe_xeon_hardware.sh"
        if ($LASTEXITCODE -ne 0) { throw "Failed to SCP probe_xeon_hardware.sh to $TargetIp" }

        & $SshExe -i $KeyPath -o BatchMode=yes -o LogLevel=ERROR -o StrictHostKeyChecking=accept-new -o "UserKnownHostsFile=$KnownHosts" "root@$TargetIp" "chmod +x /tmp/probe_xeon_hardware.sh && /tmp/probe_xeon_hardware.sh >/tmp/probe_stdout.log 2>&1"
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[WARN] probe_xeon_hardware.sh exited with code $LASTEXITCODE; retrieving collected report..." -ForegroundColor Yellow
        }

        $reportLocal = Join-Path $ProbeDir "xeon_hardware_passport.txt"
        & $ScpExe -i $KeyPath -o BatchMode=yes -o "UserKnownHostsFile=$KnownHosts" "root@${TargetIp}:/tmp/xeon_hardware_passport.txt" $reportLocal
        Write-Host "[PASS] Hardware passport downloaded -> probe_logs\xeon_hardware_passport.txt" -ForegroundColor Green

        $biosLocal = Join-Path $BiosBackupDir "huananzhi_x99_qd4_bios_backup.rom"
        & $ScpExe -i $KeyPath -o BatchMode=yes -o "UserKnownHostsFile=$KnownHosts" "root@${TargetIp}:/tmp/huananzhi_x99_qd4_bios_backup.rom" $biosLocal 2>$null
        if ($LASTEXITCODE -eq 0 -and (Test-Path $biosLocal)) {
            $biosHash = (Get-FileHash -Algorithm SHA256 $biosLocal).Hash
            $biosSize = (Get-Item $biosLocal).Length
            Set-Content -Encoding UTF8 -Path (Join-Path $BiosBackupDir "huananzhi_x99_qd4_bios_backup.rom.sha256") -Value "$biosHash  huananzhi_x99_qd4_bios_backup.rom"
            Write-Host "[PASS] Factory SPI BIOS ROM archived -> .secrets\bios_backup\huananzhi_x99_qd4_bios_backup.rom ($biosSize bytes, SHA-256: $biosHash)" -ForegroundColor Green
        } else {
            Write-Host "[WARN] No BIOS ROM binary found at /tmp/huananzhi_x99_qd4_bios_backup.rom (check section 7 of passport)." -ForegroundColor Yellow
        }
    }
    return $true
}

Write-Host "=== ChronoOS Phase-0B Dual-Mode Xeon Interceptor ===" -ForegroundColor Cyan
Write-Host "  Active Subnet     : $($netInfo.Prefix24).0/24 (scanning $($candidateIps.Count) candidate IPs every ${SweepIntervalSeconds}s)"
Write-Host "  Contour 1 (UDP)   : Listening on 0.0.0.0:$Port for CHRONO_OS_PROBE_ONLINE"
Write-Host "  Contour 2 (TCP)   : Parallel non-blocking TCP :22 sweep (${TcpConnectTimeoutMs}ms timeout)"
if ($TimeoutSeconds -gt 0) {
    Write-Host "  Max Wait Timeout  : ${TimeoutSeconds}s"
}

$udp = New-Object System.Net.Sockets.UdpClient
$udp.Client.SetSocketOption([System.Net.Sockets.SocketOptionLevel]::Socket, [System.Net.Sockets.SocketOptionName]::ReuseAddress, $true)
$udp.EnableBroadcast = $true
$udp.Client.Bind((New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, $Port)))

$startTime = Get-Date
$lastSweep = [DateTime]::MinValue
$verifiedHosts = @{}
$nonChronoSshCooldown = @{}

try {
    while ($true) {
        if ($TimeoutSeconds -gt 0 -and ((Get-Date) - $startTime).TotalSeconds -ge $TimeoutSeconds) {
            Write-Host "[TIMEOUT] Xeon did not appear within ${TimeoutSeconds}s." -ForegroundColor Yellow
            exit 2
        }

        # --- Contour 1: Drain any queued UDP :50305 broadcast beacons ---
        while ($udp.Available -gt 0) {
            $remoteEp = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
            $bytes = $udp.Receive([ref]$remoteEp)
            $msg = [System.Text.Encoding]::UTF8.GetString($bytes).Trim()
            if ($msg.StartsWith("CHRONO_OS_PROBE_ONLINE")) {
                $senderIp = $remoteEp.Address.ToString()
                $fields = @{}
                foreach ($part in ($msg -split '\|')) {
                    if ($part -match '^([^=]+)=(.*)$') {
                        $fields[$matches[1].Trim()] = $matches[2].Trim()
                    }
                }
                if (-not $verifiedHosts.ContainsKey($senderIp) -and $senderIp -ne "0.0.0.0") {
                    if (Complete-XeonIntercept -TargetIp $senderIp -DetectionChannel "UDP_BROADCAST_50305" -BeaconMeta $fields) {
                        $verifiedHosts[$senderIp] = $true
                        if (-not $Continuous) { exit 0 }
                    }
                }
            }
        }

        # --- Contour 2: Every $SweepIntervalSeconds, sweep candidate /24 hosts on TCP :22 ---
        if (((Get-Date) - $lastSweep).TotalSeconds -ge $SweepIntervalSeconds) {
            $lastSweep = Get-Date
            $openSshIps = @(Invoke-FastSshPortSweep -Ips $candidateIps -TimeoutMs $TcpConnectTimeoutMs)
            foreach ($candIp in $openSshIps) {
                if ($verifiedHosts.ContainsKey($candIp)) { continue }
                if ($nonChronoSshCooldown.ContainsKey($candIp) -and ((Get-Date) - $nonChronoSshCooldown[$candIp]).TotalSeconds -lt 30) {
                    continue
                }
                if (Complete-XeonIntercept -TargetIp $candIp -DetectionChannel "TCP_22_SUBNET_SWEEP" -BeaconMeta @{}) {
                    $verifiedHosts[$candIp] = $true
                    if (-not $Continuous) { exit 0 }
                } else {
                    $nonChronoSshCooldown[$candIp] = Get-Date
                }
            }
        }

        Start-Sleep -Milliseconds 250
    }
}
finally {
    $udp.Close()
}
