#!/usr/bin/env python3
"""
ChronoOS Phase-0 Zero-Touch UEFI RAM-Probe Builder.

Assembles a complete, headless, Read-Only UEFI RAM-OS probe in:
  - build/usb_root/           (ready for FAT32 USB flash drive via copy_to_usb.ps1)
  - build/chrono_phase0_probe.img (optional bootable FAT32 raw partition/disk image)

Features baked into the probe:
  1. Official Alpine Linux x86_64 LTS kernel + initramfs + modloop + UEFI GRUB2 (BOOTX64.EFI).
  2. Strict Read-Only diskless boot in 64 GB RAM (0 bytes written to internal NVMe SSD).
  3. Kernel cmdline: nomodeset modprobe.blacklist=nouveau,nvidia,nvidia_drm,nvidia_modeset console=tty0
     (forces NVIDIA RTX 3050 onto passive efifb / simpledrm with zero GPU IRQ jitter).
  4. Auto-loads Realtek RTL8111 (r8169) and Intel GbE/10GbE drivers and starts DHCP on all wired NICs.
  5. Starts OpenSSH (sshd) with pre-authorized root public key (.secrets/chrono_os_ed25519.pub).
  6. Pre-bundles offline diagnostic APKs (socat, ethtool, pciutils, dmidecode, flashrom,
     rt-tests/cyclictest, lsblk) so full hardware passport collection works even without WAN internet.
  7. Broadcasts UDP beacon CHRONO_OS_PROBE_ONLINE every 2 seconds on port 50305.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import math
import os
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import time
import urllib.request
from pathlib import Path

ALPINE_BRANCH = "v3.25"
ALPINE_VERSION = "3.25.1"
ALPINE_ARCH = "x86_64"
ALPINE_MIRROR = "https://dl-cdn.alpinelinux.org/alpine"
ALPINE_ISO_NAME = f"alpine-standard-{ALPINE_VERSION}-{ALPINE_ARCH}.iso"
ALPINE_ISO_URL = f"{ALPINE_MIRROR}/{ALPINE_BRANCH}/releases/{ALPINE_ARCH}/{ALPINE_ISO_NAME}"
ALPINE_ISO_SHA256 = "13057c3b790989a1a37a7543818545152a78d6eb7e90c8cbe7b48e98fc19fbc9"

OFFLINE_DIAG_PACKAGES = [
    "socat",
    "ethtool",
    "pciutils",
    "dmidecode",
    "flashrom",
    "lsblk",
    "lscpu",
    "nvme-cli",
    "smartmontools",
    "lm-sensors",
    "tcc",
    "musl-dev",
]


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def download_file(url: str, dest: Path, expected_sha256: str | None = None) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.exists():
        if expected_sha256 is None or sha256_file(dest).lower() == expected_sha256.lower():
            return
        dest.unlink()

    print(f"[*] Downloading {url} -> {dest.name} ...")
    curl_exe = shutil.which("curl.exe") or shutil.which("curl")
    if curl_exe:
        subprocess.run([curl_exe, "-fL", "--retry", "3", url, "-o", str(dest)], check=True)
    else:
        with urllib.request.urlopen(url, timeout=120) as resp, dest.open("wb") as out:
            shutil.copyfileobj(resp, out)

    if expected_sha256:
        actual = sha256_file(dest).lower()
        if actual != expected_sha256.lower():
            raise RuntimeError(
                f"SHA-256 verification failed for {dest.name}: expected {expected_sha256}, got {actual}"
            )


def resolve_and_fetch_extra_apks(iso_apks_dir: Path, cache_dir: Path) -> list[Path]:
    """Resolve transitive dependencies for diagnostic & UDP tools and cache missing .apk files."""
    bundled_apks = {p.name for p in iso_apks_dir.glob("*.apk")}
    pkgs: dict[str, dict[str, str]] = {}
    provides: dict[str, str] = {}

    # Seed package and virtual-provides maps from the ISO's own APKINDEX first
    # so base capabilities (e.g. /bin/sh -> busybox-binsh, musl) never collide with online variants.
    iso_idx = iso_apks_dir / "APKINDEX.tar.gz"
    if iso_idx.exists():
        with tarfile.open(iso_idx, "r:gz") as tf:
            member = tf.extractfile("APKINDEX")
            if member is not None:
                raw_iso = member.read().decode("utf-8", errors="replace")
                for block in raw_iso.strip().split("\n\n"):
                    rec_iso: dict[str, str] = {"branch": ALPINE_BRANCH, "repo": "iso"}
                    for ln in block.splitlines():
                        if len(ln) >= 2 and ln[1] == ":":
                            rec_iso[ln[0]] = ln[2:]
                    if "P" in rec_iso and "V" in rec_iso:
                        pname = rec_iso["P"]
                        pkgs[pname] = rec_iso
                        provides[pname] = pname
                        for prov in rec_iso.get("p", "").split():
                            prov_key = prov.split("=")[0].strip()
                            if prov_key:
                                provides.setdefault(prov_key, pname)

    repo_sources = [
        (ALPINE_BRANCH, "main"),
        (ALPINE_BRANCH, "community"),
    ]

    for branch, repo in repo_sources:
        idx_cache = cache_dir / f"APKINDEX-{branch}-{repo}.tar.gz"
        if not idx_cache.exists():
            alt = cache_dir / f"APKINDEX-{repo}.tar.gz"
            if branch == ALPINE_BRANCH and alt.exists():
                shutil.copy2(alt, idx_cache)
            else:
                url = f"{ALPINE_MIRROR}/{branch}/{repo}/{ALPINE_ARCH}/APKINDEX.tar.gz"
                try:
                    download_file(url, idx_cache)
                except Exception as exc:
                    print(f"[WARN] Could not fetch {branch}/{repo} APKINDEX: {exc}")
                    continue

        with tarfile.open(idx_cache, "r:gz") as tf:
            member = tf.extractfile("APKINDEX")
            if member is None:
                raise RuntimeError(f"Invalid APKINDEX archive: {idx_cache}")
            raw_text = member.read().decode("utf-8", errors="replace")

        for block in raw_text.strip().split("\n\n"):
            rec: dict[str, str] = {"branch": branch, "repo": repo}
            for ln in block.splitlines():
                if len(ln) >= 2 and ln[1] == ":":
                    rec[ln[0]] = ln[2:]
            if "P" in rec and "V" in rec:
                pname = rec["P"]
                if pname in pkgs:
                    continue
                pkgs[pname] = rec
                provides.setdefault(pname, pname)
                for prov in rec.get("p", "").split():
                    prov_key = prov.split("=")[0].strip()
                    if prov_key:
                        provides.setdefault(prov_key, pname)

    seen: set[str] = set()
    queue: list[str] = []
    for root_pkg in OFFLINE_DIAG_PACKAGES:
        target = provides.get(root_pkg, root_pkg)
        if target in pkgs:
            queue.append(target)
        else:
            print(f"[WARN] Optional package '{root_pkg}' not found in {ALPINE_BRANCH} APKINDEX.")

    while queue:
        cur = queue.pop(0)
        if cur in seen or cur not in pkgs:
            continue
        seen.add(cur)
        for dep in pkgs[cur].get("D", "").split():
            if dep.startswith("!"):
                continue
            dep_key = dep
            for sep in ("=", "<", ">", "~"):
                dep_key = dep_key.split(sep)[0]
            target = provides.get(dep_key)
            if target and target not in seen:
                queue.append(target)

    extra_dir = cache_dir / "extra_apks"
    extra_dir.mkdir(parents=True, exist_ok=True)
    downloaded_paths: list[Path] = []

    for pkg_name in sorted(seen):
        rec = pkgs[pkg_name]
        fname = f"{rec['P']}-{rec['V']}.apk"
        if fname in bundled_apks:
            continue
        dest = extra_dir / fname
        pkg_branch = rec.get("branch", ALPINE_BRANCH)
        url = f"{ALPINE_MIRROR}/{pkg_branch}/{rec['repo']}/{ALPINE_ARCH}/{fname}"
        download_file(url, dest)
        downloaded_paths.append(dest)

    return downloaded_paths


def build_headless_apkovl(
    repo_root: Path, pubkey_line: str, extra_apks: list[Path], out_path: Path
) -> None:
    """Create headless.apkovl.tar.gz in memory with exact root:root POSIX modes and symlinks."""
    now_ts = int(time.time())

    def add_dir(tf: tarfile.TarFile, rel_path: str, mode: int = 0o755) -> None:
        ti = tarfile.TarInfo(name=rel_path.strip("/"))
        ti.type = tarfile.DIRTYPE
        ti.mode = mode
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        ti.mtime = now_ts
        tf.addfile(ti)

    def add_bytes(tf: tarfile.TarFile, rel_path: str, data: bytes, mode: int = 0o644) -> None:
        ti = tarfile.TarInfo(name=rel_path.lstrip("/"))
        ti.type = tarfile.REGTYPE
        ti.size = len(data)
        ti.mode = mode
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        ti.mtime = now_ts
        tf.addfile(ti, io.BytesIO(data))

    def add_text(tf: tarfile.TarFile, rel_path: str, text: str, mode: int = 0o644) -> None:
        normalized = text.replace("\r\n", "\n")
        add_bytes(tf, rel_path, normalized.encode("utf-8"), mode=mode)

    def add_symlink(tf: tarfile.TarFile, rel_path: str, target: str) -> None:
        ti = tarfile.TarInfo(name=rel_path.lstrip("/"))
        ti.type = tarfile.SYMTYPE
        ti.linkname = target
        ti.mode = 0o777
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        ti.mtime = now_ts
        tf.addfile(ti)

    beacon_daemon_sh = """#!/bin/sh
# ChronoOS Phase-0 L2/L3 UDP Discovery Beacon Daemon (Port 50305, Interval 2s)
set -u

PORT=50305
HOST="$(hostname 2>/dev/null || echo chrono-phase0)"
KVER="$(uname -r 2>/dev/null || echo unknown)"
ARCH="$(uname -m 2>/dev/null || echo x86_64)"

send_udp_bcast() {
    dst_ip="$1"
    payload="$2"
    if command -v socat >/dev/null 2>&1; then
        printf '%s\\n' "$payload" | socat -T 1 - "UDP4-DATAGRAM:${dst_ip}:${PORT},broadcast" >/dev/null 2>&1 || true
    elif busybox nc --help 2>&1 | grep -q -- ' -b'; then
        printf '%s\\n' "$payload" | busybox nc -u -b -w 1 "$dst_ip" "$PORT" >/dev/null 2>&1 || true
    else
        printf '%s\\n' "$payload" | busybox nc -u -w 1 "$dst_ip" "$PORT" >/dev/null 2>&1 || true
    fi
}

while true; do
    UPTIME_S="$(awk '{printf "%d", $1}' /proc/uptime 2>/dev/null || echo 0)"
    SENT=0

    for netdev in /sys/class/net/*; do
        [ -e "$netdev" ] || continue
        IFACE="$(basename "$netdev")"
        [ "$IFACE" = "lo" ] && continue

        ADDR_LINE="$(ip -4 -o addr show dev "$IFACE" 2>/dev/null | head -n 1)"
        if [ -z "$ADDR_LINE" ]; then
            continue
        fi

        IP_CIDR="$(printf '%s' "$ADDR_LINE" | awk '{for(i=1;i<=NF;i++) if($i=="inet") print $(i+1)}')"
        IP_ADDR="${IP_CIDR%%/*}"
        BRD_ADDR="$(printf '%s' "$ADDR_LINE" | awk '{for(i=1;i<=NF;i++) if($i=="brd") print $(i+1)}')"
        MAC_ADDR="$(cat "/sys/class/net/${IFACE}/address" 2>/dev/null | tr 'a-f' 'A-F')"
        [ -z "$MAC_ADDR" ] && MAC_ADDR="00:00:00:00:00:00"

        MSG="CHRONO_OS_PROBE_ONLINE|host=${HOST}|iface=${IFACE}|ip=${IP_ADDR}|mac=${MAC_ADDR}|kernel=${KVER}|uptime=${UPTIME_S}|arch=${ARCH}"

        if [ -n "$BRD_ADDR" ]; then
            send_udp_bcast "$BRD_ADDR" "$MSG"
        fi
        send_udp_bcast "255.255.255.255" "$MSG"
        SENT=1
    done

    if [ "$SENT" -eq 0 ]; then
        MSG="CHRONO_OS_PROBE_ONLINE|host=${HOST}|iface=none|ip=0.0.0.0|mac=00:00:00:00:00:00|kernel=${KVER}|uptime=${UPTIME_S}|arch=${ARCH}"
        send_udp_bcast "255.255.255.255" "$MSG"
    fi

    sleep 2
done
"""

    local_start_sh = """#!/bin/sh
# ChronoOS Phase-0 Zero-Touch Headless Bootstrapper (Runs strictly in RAM)
exec >/var/log/chrono_phase0_boot.log 2>&1
set -x

echo "[ChronoOS Phase-0] Starting Zero-Touch RAM-Probe initialization..."

# 1. Ensure Realtek RTL8111 (r8169) and Intel Ethernet drivers are loaded
for mod in af_packet r8169 e1000e igb igc ixgbe nvme; do
    modprobe "$mod" 2>/dev/null || true
done

# 2. Install pre-bundled offline diagnostic & compiler packages from RAM (/opt/chrono/pkgs)
if [ -d /opt/chrono/pkgs ] && ls /opt/chrono/pkgs/*.apk >/dev/null 2>&1; then
    REPO_ARG=""
    [ -d /media/chrono_ram/apks ] && REPO_ARG="--repository /media/chrono_ram/apks"
    apk add --force-non-repository --allow-untrusted --no-network $REPO_ARG /opt/chrono/pkgs/*.apk || \
        apk add --allow-untrusted --no-network $REPO_ARG /opt/chrono/pkgs/*.apk || true
fi

# 2b. Compile sovereign ChronoOS C99 beacon & RT jitter profiler natively in RAM
if command -v tcc >/dev/null 2>&1; then
    if [ -f /opt/chrono/src/chrono_beacon.c ]; then
        tcc -O2 /opt/chrono/src/chrono_beacon.c -o /usr/local/bin/chrono_beacon || true
    fi
    if [ -f /opt/chrono/src/chrono_cyclictest.c ]; then
        tcc -O2 -lpthread /opt/chrono/src/chrono_cyclictest.c -o /usr/local/bin/chrono_cyclictest || true
    fi
fi

# 3. Bring up all physical wired Ethernet interfaces and acquire DHCP lease
ip link set lo up 2>/dev/null || true
for netdev in /sys/class/net/*; do
    [ -e "$netdev" ] || continue
    IFACE="$(basename "$netdev")"
    case "$IFACE" in
        lo|sit*|tun*|tap*|wg*|wlan*|docker*) continue ;;
    esac
    ip link set "$IFACE" up 2>/dev/null || true
    # Run udhcpc in background (-b) so unplugged secondary ports never block boot
    udhcpc -i "$IFACE" -b -t 5 -T 2 -A 5 -x "hostname:chrono-phase0" -p "/run/udhcpc.${IFACE}.pid" >/var/log/udhcpc_${IFACE}.log 2>&1 || true
done

# 4. Guarantee OpenSSH host keys and running sshd daemon
chmod 700 /root /root/.ssh 2>/dev/null || true
chmod 600 /root/.ssh/authorized_keys 2>/dev/null || true
ssh-keygen -A 2>/dev/null || true
if ! pgrep -x sshd >/dev/null 2>&1; then
    /etc/init.d/sshd start || /usr/sbin/sshd
fi

# 5. Launch 2-second UDP broadcast beacon on port 50305 (prefer native C99 daemon, fallback to shell/socat)
if [ -x /usr/local/bin/chrono_beacon ]; then
    nohup /usr/local/bin/chrono_beacon >/var/log/chrono_beacon.log 2>&1 &
else
    nohup /usr/local/bin/chrono_beacon_daemon.sh >/var/log/chrono_beacon.log 2>&1 &
fi

echo "[ChronoOS Phase-0] Zero-Touch RAM-Probe initialization complete."
exit 0
"""

    sshd_cfg = """Port 22
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
KbdInteractiveAuthentication no
AuthorizedKeysFile .ssh/authorized_keys
StrictModes yes
UseDNS no
Subsystem sftp /usr/lib/ssh/sftp-server
"""

    out_path.parent.mkdir(parents=True, exist_ok=True)
    raw_tar = io.BytesIO()
    with tarfile.open(fileobj=raw_tar, mode="w") as tf:
        for d, mode in [
            ("etc", 0o755),
            ("etc/apk", 0o755),
            ("etc/local.d", 0o755),
            ("etc/modprobe.d", 0o755),
            ("etc/network", 0o755),
            ("etc/runlevels", 0o755),
            ("etc/runlevels/sysinit", 0o755),
            ("etc/runlevels/boot", 0o755),
            ("etc/runlevels/default", 0o755),
            ("etc/runlevels/shutdown", 0o755),
            ("etc/ssh", 0o755),
            ("etc/ssh/sshd_config.d", 0o755),
            ("opt", 0o755),
            ("opt/chrono", 0o755),
            ("opt/chrono/pkgs", 0o755),
            ("opt/chrono/src", 0o755),
            ("root", 0o700),
            ("root/.ssh", 0o700),
            ("usr", 0o755),
            ("usr/local", 0o755),
            ("usr/local/bin", 0o755),
        ]:
            add_dir(tf, d, mode)

        # Marker instructing Alpine initramfs-lts to populate default sysinit/boot/shutdown services
        add_text(tf, "etc/.default_boot_services", "", 0o644)
        add_text(tf, "etc/hostname", "chrono-phase0\n", 0o644)
        add_text(
            tf,
            "etc/hosts",
            "127.0.0.1\tlocalhost chrono-phase0\n::1\t\tlocalhost chrono-phase0\n",
            0o644,
        )
        add_text(tf, "etc/motd", "=== ChronoOS Phase-0 Zero-Touch UEFI RAM-Probe (Read-Only RAM) ===\n", 0o644)

        # Offline world packages present inside usb_root/apks/x86_64/
        add_text(tf, "etc/apk/world", "alpine-base\nopenssh\n", 0o644)

        # Kernel module autoload & NVIDIA/nouveau hard blacklist
        add_text(
            tf,
            "etc/modules",
            "af_packet\nipv6\nr8169\ne1000e\nigb\nigc\nixgbe\nnvme\n",
            0o644,
        )
        add_text(
            tf,
            "etc/modprobe.d/blacklist-chrono-gpu.conf",
            "blacklist nouveau\nblacklist nvidia\nblacklist nvidia_drm\nblacklist nvidia_modeset\n",
            0o644,
        )

        # OpenSSH configuration & passwordless Ed25519 root key
        add_text(tf, "etc/ssh/sshd_config", sshd_cfg, 0o644)
        add_text(tf, "etc/ssh/sshd_config.d/10-chrono-phase0.conf", sshd_cfg, 0o644)
        add_text(tf, "root/.ssh/authorized_keys", pubkey_line.strip() + "\n", 0o600)

        # Beacon & startup scripts
        add_text(tf, "usr/local/bin/chrono_beacon_daemon.sh", beacon_daemon_sh, 0o755)
        add_text(tf, "etc/local.d/10-chrono-probe.start", local_start_sh, 0o755)

        # OpenRC runlevel symlinks (guaranteed activation of sshd and local.d)
        for rl, svcs in [
            ("sysinit", ["devfs", "dmesg", "mdev", "hwdrivers", "modloop"]),
            ("boot", ["modules", "sysctl", "hostname", "bootmisc", "syslog"]),
            ("default", ["sshd", "local"]),
            ("shutdown", ["mount-ro", "killprocs", "savecache"]),
        ]:
            for svc in svcs:
                add_symlink(tf, f"etc/runlevels/{rl}/{svc}", f"/etc/init.d/{svc}")

        # Embed offline diagnostic .apk packages into /opt/chrono/pkgs/
        for apk_path in extra_apks:
            add_bytes(tf, f"opt/chrono/pkgs/{apk_path.name}", apk_path.read_bytes(), 0o644)

        # Embed sovereign C99 sources into /opt/chrono/src/
        for c_rel in ("src/phase0_beacon/chrono_beacon.c", "src/phase0_beacon/chrono_cyclictest.c"):
            c_file = repo_root / c_rel
            if c_file.exists():
                add_text(tf, f"opt/chrono/src/{c_file.name}", c_file.read_text(encoding="utf-8"), 0o644)

    with gzip.open(out_path, "wb", compresslevel=9) as gz:
        gz.write(raw_tar.getvalue())


# ==============================================================================
# Pure-Python SVR4 'newc' (070701) CPIO.GZ Initramfs Payload Builder
# ==============================================================================
def build_ram_payload_cpio_gz(usb_root: Path, out_cpio_gz: Path) -> None:
    """
    Pack modloop-lts, headless.apkovl.tar.gz, apks/ (.boot_repository + *.apk),
    and /init_chrono into a concatenated Linux kernel initramfs archive (newc 070701).

    When loaded by GRUB via:
      initrd /boot/initramfs-lts /boot/chrono_payload.cpio.gz
    with rdinit=/init_chrono, the entire boot media already resides in Xeon 64 GB RAM
    before ExitBootServices(), completely immune to Ventoy UEFI BlockIO disappearance.
    """
    now_ts = int(time.time())
    ino_counter = [1]

    def write_cpio_entry(out_f, name: str, mode: int, data: bytes = b"", nlink: int = 1) -> None:
        ino = 0 if name == "TRAILER!!!" else ino_counter[0]
        if name != "TRAILER!!!":
            ino_counter[0] += 1
        name_bytes = name.encode("utf-8") + b"\x00"
        hdr = (
            f"070701"
            f"{ino:08X}"
            f"{mode:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{nlink:08X}"
            f"{now_ts:08X}"
            f"{len(data):08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{0:08X}"
            f"{len(name_bytes):08X}"
            f"{0:08X}"
        ).encode("ascii")
        assert len(hdr) == 110
        out_f.write(hdr)
        out_f.write(name_bytes)
        hdr_pad = (4 - ((110 + len(name_bytes)) % 4)) % 4
        if hdr_pad:
            out_f.write(b"\x00" * hdr_pad)
        if data:
            out_f.write(data)
            data_pad = (4 - (len(data) % 4)) % 4
            if data_pad:
                out_f.write(b"\x00" * data_pad)

    init_chrono_sh = (
        "#!/bin/sh\n"
        "# ChronoOS Phase-0 RAM-Embedded Initramfs Wrapper (Ventoy & Bare-Metal Proof)\n"
        "BB=/usr/bin/busybox\n"
        "[ -x \"$BB\" ] || BB=/bin/busybox\n\n"
        "\"$BB\" mkdir -p /media/chrono_ram\n"
        "\"$BB\" mount -t tmpfs -o mode=0755,size=640M chrono_ram /media/chrono_ram\n\n"
        "if [ -d /chrono_ram_media ]; then\n"
        "    for item in /chrono_ram_media/* /chrono_ram_media/.[!.]*; do\n"
        "        [ -e \"$item\" ] || continue\n"
        "        \"$BB\" mv \"$item\" /media/chrono_ram/\n"
        "    done\n"
        "    \"$BB\" rmdir /chrono_ram_media 2>/dev/null || true\n"
        "fi\n\n"
        "# Wrap nlplug-findfs so mdev coldplug still runs while registering our RAM boot repo & apkovl\n"
        "NLPLUG=/usr/sbin/nlplug-findfs\n"
        "[ -x \"$NLPLUG\" ] || NLPLUG=/sbin/nlplug-findfs\n"
        "if [ -x \"$NLPLUG\" ] && [ ! -e \"${NLPLUG}.real\" ]; then\n"
        "    \"$BB\" mv \"$NLPLUG\" \"${NLPLUG}.real\"\n"
        "    \"$BB\" cat << 'EOF' > \"$NLPLUG\"\n"
        "#!/bin/sh\n"
        "REAL_BIN=\"$0.real\"\n"
        "[ -x \"$REAL_BIN\" ] && \"$REAL_BIN\" \"$@\"\n"
        "rc=$?\n"
        "if [ -f /media/chrono_ram/apks/.boot_repository ]; then\n"
        "    /bin/busybox mkdir -p /tmp\n"
        "    printf '/media/chrono_ram/apks\\n' > /tmp/repositories\n"
        "    if [ -f /media/chrono_ram/headless.apkovl.tar.gz ]; then\n"
        "        printf '/media/chrono_ram/headless.apkovl.tar.gz\\n' > /tmp/apkovls\n"
        "    fi\n"
        "    exit 0\n"
        "fi\n"
        "exit $rc\n"
        "EOF\n"
        "    \"$BB\" chmod 0755 \"$NLPLUG\"\n"
        "fi\n\n"
        "exec /init \"$@\"\n"
    ).encode("utf-8")

    out_cpio_gz.parent.mkdir(parents=True, exist_ok=True)
    # compresslevel=1 because modloop-lts (SquashFS) and *.apk / *.tar.gz are already compressed
    with gzip.open(out_cpio_gz, "wb", compresslevel=1) as gz:
        # 1. /init_chrono executable wrapper
        write_cpio_entry(gz, "init_chrono", 0o100755, init_chrono_sh, nlink=1)

        # 2. /chrono_ram_media directory tree
        for d in [
            "chrono_ram_media",
            "chrono_ram_media/boot",
            "chrono_ram_media/apks",
            f"chrono_ram_media/apks/{ALPINE_ARCH}",
        ]:
            write_cpio_entry(gz, d, 0o040755, b"", nlink=2)

        # 3. Essential boot media files embedded directly in RAM
        file_mappings: list[tuple[Path, str]] = [
            (usb_root / ".alpine-release", "chrono_ram_media/.alpine-release"),
            (usb_root / "headless.apkovl.tar.gz", "chrono_ram_media/headless.apkovl.tar.gz"),
            (usb_root / "boot" / "modloop-lts", "chrono_ram_media/boot/modloop-lts"),
            (usb_root / "apks" / ".boot_repository", "chrono_ram_media/apks/.boot_repository"),
        ]
        for apk_file in sorted((usb_root / "apks" / ALPINE_ARCH).iterdir()):
            if apk_file.is_file():
                file_mappings.append(
                    (apk_file, f"chrono_ram_media/apks/{ALPINE_ARCH}/{apk_file.name}")
                )

        for src_path, cpio_rel in file_mappings:
            write_cpio_entry(gz, cpio_rel, 0o100644, src_path.read_bytes(), nlink=1)

        # 4. Standard CPIO trailer
        write_cpio_entry(gz, "TRAILER!!!", 0, b"", nlink=1)


def patch_grub_efi_search_target(efi_binary_path: Path) -> None:
    """
    Alpine's stock BOOTX64.EFI embeds:
      search --no-floppy --set=root --label "alpine-std 3.25.1 x86_64"
    which is a 24-char ISO9660 volume ID (impossible on 11-char FAT32 labels!).
    Patch the exact 65-byte plain-ASCII command in the unsigned PE32+ GRUB config
    module to locate our unique /boot/chrono_phase0.tag file deterministically.
    """
    raw = efi_binary_path.read_bytes()
    needle = b'search --no-floppy --set=root --label "alpine-std '
    pos = raw.find(needle)
    if pos == -1:
        raise RuntimeError("Could not find expected GRUB search command in BOOTX64.EFI")
    nl_pos = raw.find(b"\n", pos)
    if nl_pos == -1:
        raise RuntimeError("Malformed embedded GRUB config in BOOTX64.EFI")

    orig_line = raw[pos : nl_pos + 1]
    replacement_cmd = b"search --no-floppy --set=root --file /boot/chrono_phase0.tag"
    if len(replacement_cmd) + 1 > len(orig_line):
        raise RuntimeError("Replacement GRUB search command exceeds embedded slot length")

    pad_spaces = len(orig_line) - len(replacement_cmd) - 1
    new_line = replacement_cmd + (b" " * pad_spaces) + b"\n"
    assert len(new_line) == len(orig_line)

    patched = raw[:pos] + new_line + raw[nl_pos + 1 :]
    efi_binary_path.write_bytes(patched)


# ==============================================================================
# Pure-Python VFAT + FAT32 Bootable Disk Image Builder (MBR + FAT32 ESP)
# ==============================================================================
def _vfat_lfn_checksum(short11: bytes) -> int:
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def _make_short_name(name: str, used: set[bytes]) -> tuple[bytes, bool]:
    """Generate a unique 11-byte 8.3 uppercase ASCII short name and return (short11, needs_lfn)."""
    allowed = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")
    if name in (".", ".."):
        return name.ljust(11, " ").encode("ascii"), False

    upper = name.upper()
    needs_lfn = (name != upper) or name.startswith(".")
    if "." in upper and not upper.startswith("."):
        stem, ext = upper.rsplit(".", 1)
        if "." in stem:
            needs_lfn = True
            stem = stem.replace(".", "")
    else:
        stem = upper.lstrip(".")
        ext = ""
        if "." in stem:
            needs_lfn = True
            stem, ext = stem.rsplit(".", 1)
            stem = stem.replace(".", "")

    clean_stem = "".join(ch if ch in allowed else "_" for ch in stem)
    clean_ext = "".join(ch if ch in allowed else "_" for ch in ext)
    if clean_stem != stem or clean_ext != ext or len(clean_stem) > 8 or len(clean_ext) > 3 or not clean_stem:
        needs_lfn = True
    if not clean_stem:
        clean_stem = "FILE"

    if not needs_lfn:
        cand = (clean_stem[:8].ljust(8, " ") + clean_ext[:3].ljust(3, " ")).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand, False
        needs_lfn = True

    ext3 = clean_ext[:3].ljust(3, " ")
    idx = 1
    while True:
        suffix = f"~{idx}"
        prefix = clean_stem[: max(1, 8 - len(suffix))]
        cand = ((prefix + suffix).ljust(8, " ") + ext3).encode("ascii")
        if cand not in used:
            used.add(cand)
            return cand, True
        idx += 1


def _encode_dir_entry_with_lfn(
    name: str, attr: int, first_cluster: int, file_size: int, used_short: set[bytes]
) -> bytes:
    short11, needs_lfn = _make_short_name(name, used_short)
    entries = bytearray()

    if needs_lfn:
        chk = _vfat_lfn_checksum(short11)
        utf16 = name.encode("utf-16le") + b"\x00\x00"
        # Pad remaining slots with 0xFFFF per Microsoft VFAT specification
        rem = len(utf16) % 26
        if rem != 0:
            utf16 += b"\xff\xff" * ((26 - rem) // 2)
        num_chunks = len(utf16) // 26
        for seq in range(num_chunks, 0, -1):
            chunk = utf16[(seq - 1) * 26 : seq * 26]
            ord_byte = seq | (0x40 if seq == num_chunks else 0x00)
            lfn = bytearray(32)
            lfn[0] = ord_byte
            lfn[1:11] = chunk[0:10]
            lfn[11] = 0x0F  # ATTR_LONG_NAME
            lfn[12] = 0x00
            lfn[13] = chk
            lfn[14:26] = chunk[10:22]
            lfn[26:28] = b"\x00\x00"
            lfn[28:32] = chunk[22:26]
            entries.extend(lfn)

    # DOS date/time: 2026-12-23 12:00:00
    dos_time = (12 << 11) | (0 << 5) | 0
    dos_date = ((2026 - 1980) << 9) | (12 << 5) | 23
    hi_clus = (first_cluster >> 16) & 0xFFFF
    lo_clus = first_cluster & 0xFFFF
    sfn = struct.pack(
        "<11sBBBHHHHHHHL",
        short11,
        attr,
        0,
        0,
        dos_time,
        dos_date,
        dos_date,
        hi_clus,
        dos_time,
        dos_date,
        lo_clus,
        file_size,
    )
    entries.extend(sfn)
    return bytes(entries)


def build_fat32_disk_image(usb_root: Path, img_path: Path) -> None:
    """Build a bootable MBR + FAT32 disk image containing the entire usb_root tree."""
    sector_size = 512
    spc = 8  # 4096-byte clusters
    cluster_size = sector_size * spc

    # Compute required payload size + generous headroom (minimum ~68K clusters for legal FAT32 >= 65525 clusters!)
    total_payload = 0
    all_files: list[Path] = []
    for root, dirs, files in os.walk(usb_root):
        total_payload += cluster_size * 2
        for fn in files:
            fp = Path(root) / fn
            all_files.append(fp)
            sz = fp.stat().st_size
            total_payload += ((sz + cluster_size - 1) // cluster_size) * cluster_size

    min_fat32_bytes = 66000 * cluster_size  # ~270 MB minimum for strict FAT32 cluster count >= 65525
    part_bytes = max(min_fat32_bytes, total_payload + 32 * 1024 * 1024)
    # Align partition size to 1 MiB
    part_bytes = ((part_bytes + (1024 * 1024 - 1)) // (1024 * 1024)) * (1024 * 1024)

    part_offset_sectors = 2048  # 1 MiB LBA alignment
    part_sectors = part_bytes // sector_size
    total_disk_sectors = part_offset_sectors + part_sectors

    reserved_sectors = 32
    num_fats = 2
    # Estimate FAT size in sectors
    est_clusters = (part_sectors - reserved_sectors) // spc
    fat_sectors = ((est_clusters + 2) * 4 + sector_size - 1) // sector_size
    # Align data region nicely to 8 sectors
    while ((reserved_sectors + num_fats * fat_sectors) % spc) != 0:
        fat_sectors += 1

    data_start_sector = reserved_sectors + num_fats * fat_sectors
    total_clusters = (part_sectors - data_start_sector) // spc
    if total_clusters < 65525:
        raise RuntimeError(f"FAT32 cluster count too small ({total_clusters} < 65525)")

    print(
        f"[*] Creating FAT32 UEFI image {img_path.name} "
        f"({total_disk_sectors * sector_size / (1024 * 1024):.1f} MiB, {total_clusters} clusters)..."
    )

    fat = [0] * (total_clusters + 2)
    fat[0] = 0x0FFFFFF8
    fat[1] = 0x0FFFFFFF
    EOC = 0x0FFFFFFF
    next_free_cluster = [2]  # cluster 2 = root directory

    def alloc_clusters(n: int) -> list[int]:
        if n <= 0:
            return []
        start = next_free_cluster[0]
        if start + n > total_clusters + 2:
            raise RuntimeError("FAT32 image out of clusters")
        chain = list(range(start, start + n))
        for i in range(n - 1):
            fat[chain[i]] = chain[i + 1]
        fat[chain[-1]] = EOC
        next_free_cluster[0] = start + n
        return chain

    img_path.parent.mkdir(parents=True, exist_ok=True)
    with img_path.open("w+b") as img:
        img.truncate(total_disk_sectors * sector_size)

        def write_cluster_chain(chain: list[int], data: bytes) -> None:
            for idx, clus in enumerate(chain):
                chunk = data[idx * cluster_size : (idx + 1) * cluster_size]
                if len(chunk) < cluster_size:
                    chunk = chunk + b"\x00" * (cluster_size - len(chunk))
                lba = part_offset_sectors + data_start_sector + (clus - 2) * spc
                img.seek(lba * sector_size)
                img.write(chunk)

        def write_file_stream(fp: Path) -> tuple[int, int]:
            sz = fp.stat().st_size
            if sz == 0:
                return 0, 0
            n_clus = (sz + cluster_size - 1) // cluster_size
            chain = alloc_clusters(n_clus)
            with fp.open("rb") as src:
                for clus in chain:
                    chunk = src.read(cluster_size)
                    if len(chunk) < cluster_size:
                        chunk = chunk + b"\x00" * (cluster_size - len(chunk))
                    lba = part_offset_sectors + data_start_sector + (clus - 2) * spc
                    img.seek(lba * sector_size)
                    img.write(chunk)
            return chain[0], sz

        def populate_dir(dir_path: Path, self_chain: list[int], parent_clus: int, is_root: bool) -> None:
            used_short: set[bytes] = set()
            buf = bytearray()

            if is_root:
                # Volume label entry
                lbl = b"CHRONO_PH0 "
                buf.extend(
                    struct.pack("<11sBBBHHHHHHHL", lbl, 0x08, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
                )
            else:
                buf.extend(_encode_dir_entry_with_lfn(".", 0x10, self_chain[0], 0, used_short))
                parent_field = 0 if parent_clus == 2 else parent_clus
                buf.extend(_encode_dir_entry_with_lfn("..", 0x10, parent_field, 0, used_short))

            children = sorted(dir_path.iterdir(), key=lambda p: (not p.is_dir(), p.name.lower()))
            subdirs_to_visit: list[tuple[Path, list[int]]] = []

            for child in children:
                if child.is_dir():
                    sub_chain = alloc_clusters(1)
                    buf.extend(_encode_dir_entry_with_lfn(child.name, 0x10, sub_chain[0], 0, used_short))
                    subdirs_to_visit.append((child, sub_chain))
                elif child.is_file():
                    first_c, fsize = write_file_stream(child)
                    buf.extend(_encode_dir_entry_with_lfn(child.name, 0x20, first_c, fsize, used_short))

            req_clusters = max(1, (len(buf) + cluster_size - 1) // cluster_size)
            while len(self_chain) < req_clusters:
                extra = alloc_clusters(1)[0]
                fat[self_chain[-1]] = extra
                self_chain.append(extra)

            write_cluster_chain(self_chain, bytes(buf))

            for sub_p, sub_c in subdirs_to_visit:
                populate_dir(sub_p, sub_c, self_chain[0], is_root=False)

        root_chain = alloc_clusters(1)  # Guaranteed cluster 2
        assert root_chain[0] == 2
        populate_dir(usb_root, root_chain, 2, is_root=True)

        # Write MBR with active FAT32 LBA / UEFI partition
        mbr = bytearray(512)
        mbr[440:444] = struct.pack("<I", 0x43485230)  # Disk signature 'CHR0'
        # Partition Entry 1: bootable 0x80, type 0x0C (FAT32 LBA, universally booted by AMI Aptio V UEFI)
        part_entry = struct.pack(
            "<BBBBBBBBII",
            0x80,
            0xFE,
            0xFF,
            0xFF,
            0x0C,
            0xFE,
            0xFF,
            0xFF,
            part_offset_sectors,
            part_sectors,
        )
        mbr[446 : 446 + 16] = part_entry
        mbr[510:512] = b"\x55\xAA"
        img.seek(0)
        img.write(mbr)

        # Write FAT32 VBR / BPB at part_offset_sectors
        bpb = bytearray(512)
        bpb[0:3] = b"\xEB\x58\x90"
        bpb[3:11] = b"MSWIN4.1"
        struct.pack_into("<HBHBHHBHHHIII", bpb, 11,
            sector_size,       # BytsPerSec
            spc,               # SecPerClus
            reserved_sectors,  # RsvdSecCnt
            num_fats,          # NumFATs
            0,                 # RootEntCnt (0 for FAT32)
            0,                 # TotSec16
            0xF8,              # Media
            0,                 # FATSz16
            63,                # SecPerTrk
            255,               # NumHeads
            part_offset_sectors,  # HiddSec
            part_sectors,      # TotSec32
            fat_sectors,       # FATSz32
        )
        struct.pack_into("<HHIHH", bpb, 40,
            0,                 # ExtFlags
            0,                 # FSVer
            2,                 # RootClus = 2
            1,                 # FSInfo = 1
            6,                 # BkBootSec = 6
        )
        bpb[64] = 0x80
        bpb[66] = 0x29
        struct.pack_into("<I", bpb, 67, 0x20261223)
        bpb[71:82] = b"CHRONO_PH0 "
        bpb[82:90] = b"FAT32   "
        bpb[510:512] = b"\x55\xAA"

        # FSInfo sector
        fsinfo = bytearray(512)
        struct.pack_into("<I", fsinfo, 0, 0x41615252)
        struct.pack_into("<I", fsinfo, 484, 0x61417272)
        free_clusters = (total_clusters + 2) - next_free_cluster[0]
        struct.pack_into("<II", fsinfo, 488, free_clusters, next_free_cluster[0])
        fsinfo[510:512] = b"\x55\xAA"

        for boot_base in (part_offset_sectors, part_offset_sectors + 6):
            img.seek(boot_base * sector_size)
            img.write(bpb)
            img.seek((boot_base + 1) * sector_size)
            img.write(fsinfo)

        # Serialize both FAT copies
        fat_bytes = bytearray(fat_sectors * sector_size)
        for idx, val in enumerate(fat):
            struct.pack_into("<I", fat_bytes, idx * 4, val & 0x0FFFFFFF)

        for fat_idx in range(num_fats):
            fat_lba = part_offset_sectors + reserved_sectors + fat_idx * fat_sectors
            img.seek(fat_lba * sector_size)
            img.write(fat_bytes)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build ChronoOS Phase-0 Zero-Touch UEFI RAM-Probe")
    parser.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--skip-image", action="store_true", help="Skip building FAT32 .img disk file")
    args = parser.parse_args()

    repo_root: Path = args.repo_root.resolve()
    pubkey_path = repo_root / ".secrets" / "chrono_os_ed25519.pub"
    if not pubkey_path.exists():
        raise FileNotFoundError(
            "Missing SSH public key at .secrets/chrono_os_ed25519.pub. Generate it with ssh-keygen first!"
        )
    pubkey_line = pubkey_path.read_text(encoding="utf-8").strip()
    if not pubkey_line.startswith("ssh-ed25519 "):
        raise ValueError("Invalid Ed25519 public key format in .secrets/chrono_os_ed25519.pub")

    build_dir = repo_root / "build"
    cache_dir = build_dir / "cache"
    usb_root = build_dir / "usb_root"
    img_path = build_dir / "chrono_phase0_probe.img"

    # 1. Ensure verified Alpine Standard x86_64 ISO is cached
    iso_path = cache_dir / ALPINE_ISO_NAME
    download_file(ALPINE_ISO_URL, iso_path, expected_sha256=ALPINE_ISO_SHA256)
    print(f"[OK] Verified Alpine ISO: {iso_path.name} (SHA-256: {ALPINE_ISO_SHA256[:16]}...)")

    # 2. Extract clean usb_root from verified ISO using Windows/system bsdtar
    def _clear_readonly(func, path, _exc):
        os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
        func(path)

    def _make_writable_recursive(root_dir: Path) -> None:
        if not root_dir.exists():
            return
        os.chmod(root_dir, stat.S_IWRITE | stat.S_IREAD | stat.S_IEXEC)
        for dirpath, dirnames, filenames in os.walk(root_dir):
            for dn in dirnames:
                os.chmod(Path(dirpath) / dn, stat.S_IWRITE | stat.S_IREAD | stat.S_IEXEC)
            for fn in filenames:
                os.chmod(Path(dirpath) / fn, stat.S_IWRITE | stat.S_IREAD)

    if usb_root.exists():
        _make_writable_recursive(usb_root)
        shutil.rmtree(usb_root, onexc=_clear_readonly)
    usb_root.mkdir(parents=True, exist_ok=True)

    print("[*] Extracting Alpine x86_64 kernel, initramfs, modloop, UEFI bootloader, and base APKs...")
    tar_exe = shutil.which("tar.exe") or shutil.which("tar")
    if not tar_exe:
        raise RuntimeError("System tar executable not found")
    subprocess.run(
        [
            tar_exe,
            "-xf",
            str(iso_path),
            "--exclude=boot/syslinux*",
            "--exclude=boot/grub/efi.img",
            "-C",
            str(usb_root),
        ],
        check=True,
    )
    _make_writable_recursive(usb_root)

    # Remove any residual legacy BIOS syslinux directory if created
    for obsolete in [usb_root / "boot" / "syslinux", usb_root / "boot" / "grub" / "efi.img"]:
        if obsolete.is_dir():
            shutil.rmtree(obsolete, onexc=_clear_readonly)
        elif obsolete.is_file():
            os.chmod(obsolete, stat.S_IWRITE)
            obsolete.unlink()

    # Ensure standard uppercase EFI/BOOT/BOOTX64.EFI exists cleanly and patch ISO9660 label search
    efi_src = usb_root / "efi" / "boot" / "bootx64.efi"
    if not efi_src.exists():
        raise RuntimeError("BOOTX64.EFI not found after ISO extraction")
    efi_tmp = usb_root / "_EFI_TMP"
    shutil.move(str(usb_root / "efi"), str(efi_tmp))
    target_efi_dir = usb_root / "EFI" / "BOOT"
    target_efi_dir.mkdir(parents=True, exist_ok=True)
    bootx64_dest = target_efi_dir / "BOOTX64.EFI"
    shutil.move(str(efi_tmp / "boot" / "bootx64.efi"), str(bootx64_dest))
    shutil.rmtree(efi_tmp)
    patch_grub_efi_search_target(bootx64_dest)

    # Unique tag file located by patched BOOTX64.EFI across Ventoy virtual disks & bare-metal USB
    marker_tag = usb_root / "boot" / "chrono_phase0.tag"
    marker_tag.write_bytes(b"CHRONO_OS_PHASE0_RAM_PROBE\n")

    # 3. Write ChronoOS Phase-0 UEFI GRUB config (100% RAM-Embedded Initrd + RTX 3050 passive efifb/simpledrm)
    grub_cfg = (
        "set timeout=1\n"
        "set default=0\n\n"
        "menuentry \"ChronoOS Phase-0 Zero-Touch RAM-Embedded UEFI Probe (64GB RAM)\" {\n"
        "    linux /boot/vmlinuz-lts rdinit=/init_chrono modloop=boot/modloop-lts "
        "modules=loop,squashfs,sd-mod,usb-storage "
        "nomodeset modprobe.blacklist=nouveau,nvidia,nvidia_drm,nvidia_modeset console=tty0\n"
        "    initrd /boot/initramfs-lts /boot/chrono_payload.cpio.gz\n"
        "}\n"
    )
    grub_cfg_path = usb_root / "boot" / "grub" / "grub.cfg"
    grub_cfg_path.parent.mkdir(parents=True, exist_ok=True)
    grub_cfg_path.write_bytes(grub_cfg.encode("utf-8"))

    # 4. Resolve and cache offline diagnostic & UDP packages
    iso_apks_dir = usb_root / "apks" / ALPINE_ARCH
    extra_apks = resolve_and_fetch_extra_apks(iso_apks_dir, cache_dir)
    print(f"[OK] Bundling {len(extra_apks)} additional offline diagnostic APK packages into RAM overlay.")

    # 5. Generate headless.apkovl.tar.gz at USB root
    apkovl_path = usb_root / "headless.apkovl.tar.gz"
    build_headless_apkovl(repo_root, pubkey_line, extra_apks, apkovl_path)
    print(f"[OK] Generated {apkovl_path.name} ({apkovl_path.stat().st_size / 1024:.1f} KiB)")

    # 6. Build concatenated RAM payload archive /boot/chrono_payload.cpio.gz
    payload_cpio_path = usb_root / "boot" / "chrono_payload.cpio.gz"
    print("[*] Building 100% RAM-embedded payload archive boot/chrono_payload.cpio.gz ...")
    build_ram_payload_cpio_gz(usb_root, payload_cpio_path)
    # Validate CPIO archive structure using system bsdtar/libarchive
    cpio_list = subprocess.check_output([tar_exe, "-tf", str(payload_cpio_path)], text=True).splitlines()
    if "init_chrono" not in cpio_list or "chrono_ram_media/headless.apkovl.tar.gz" not in cpio_list:
        raise RuntimeError("CPIO validation failed: missing init_chrono or headless.apkovl.tar.gz")
    print(
        f"[OK] Verified boot/chrono_payload.cpio.gz "
        f"({payload_cpio_path.stat().st_size / (1024 * 1024):.1f} MiB, {len(cpio_list)} entries)"
    )

    # 7. Build compact bootable FAT32 disk image build/chrono_phase0_probe.img (Ventoy & raw-USB ready)
    if not args.skip_image:
        img_stage = build_dir / "img_root_stage"
        if img_stage.exists():
            shutil.rmtree(img_stage, onexc=_clear_readonly)
        (img_stage / "EFI" / "BOOT").mkdir(parents=True, exist_ok=True)
        (img_stage / "boot" / "grub").mkdir(parents=True, exist_ok=True)
        for rel_copy in [
            ".alpine-release",
            "EFI/BOOT/BOOTX64.EFI",
            "boot/chrono_phase0.tag",
            "boot/grub/grub.cfg",
            "boot/vmlinuz-lts",
            "boot/initramfs-lts",
            "boot/chrono_payload.cpio.gz",
        ]:
            shutil.copy2(usb_root / rel_copy, img_stage / rel_copy)

        build_fat32_disk_image(img_stage, img_path)
        shutil.rmtree(img_stage, onexc=_clear_readonly)
        print(
            f"[OK] Generated bootable Ventoy/UEFI FAT32 image: build/{img_path.name} "
            f"({img_path.stat().st_size / (1024 * 1024):.1f} MiB)"
        )

    # 8. Final verification summary
    print("\n=== ChronoOS Phase-0 Staged Artifacts Verification ===")
    for rel in [
        "EFI/BOOT/BOOTX64.EFI",
        "boot/chrono_phase0.tag",
        "boot/grub/grub.cfg",
        "boot/vmlinuz-lts",
        "boot/initramfs-lts",
        "boot/chrono_payload.cpio.gz",
        "boot/modloop-lts",
        "apks/.boot_repository",
        "headless.apkovl.tar.gz",
    ]:
        p = usb_root / rel
        if not p.exists():
            raise RuntimeError(f"Verification failed — missing required file: {rel}")
        print(f"  [VERIFIED] {rel:<28} {p.stat().st_size:>11,} bytes  sha256:{sha256_file(p)[:16]}...")

    return 0


if __name__ == "__main__":
    sys.exit(main())
