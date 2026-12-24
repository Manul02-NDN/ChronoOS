#!/bin/sh
# ==============================================================================
# ChronoOS Phase-1 Core Appliance Builder (ChronoOS Core v0.1.0)
# Runs natively inside Xeon 64 GB ECC RAM (/tmp/chrono_build) after build_kernel_rt.sh.
#
# Produces in /tmp/chrono_build/release/:
#   1. vmlinuz-chrono-rt    (Monolithic Linux 6.12.y LTS PREEMPT_RT kernel)
#   2. initramfs-chrono.img (Early intel-ucode + SHA-256 verified SquashFS toram loader)
#   3. rootfs.squashfs      (Zstd-compressed ChronoOS Core userspace + static chrono_initd)
#   4. BOOTX64.EFI          (Standalone UEFI GRUB2 x86_64 bootloader with A/B env modules)
#   5. ipxe.efi             (Safe local UEFI iPXE bootloader bypassing X99-QD4 BIOS PXE bug)
#   6. manifest.sha256      (Cryptographic SHA-256 manifest verified at every boot)
# ==============================================================================
set -eu

BUILD_ROOT="/tmp/chrono_build"
OUT_KERNEL="${BUILD_ROOT}/out/vmlinuz-chrono-rt"
RELEASE_DIR="${BUILD_ROOT}/release"
ROOTFS_STAGE="${BUILD_ROOT}/rootfs_stage"
INITRD_STAGE="${BUILD_ROOT}/initrd_stage"

SRC_DIR="${1:-/tmp/chrono_phase1_src}"
AUTH_KEY_FILE="${SRC_DIR}/authorized_keys"

if [ ! -f "$OUT_KERNEL" ]; then
    echo "[FATAL] Missing compiled kernel at ${OUT_KERNEL}! Run build_kernel_rt.sh first." >&2
    exit 1
fi
if [ ! -f "$AUTH_KEY_FILE" ]; then
    echo "[FATAL] Missing authorized_keys at ${AUTH_KEY_FILE}!" >&2
    exit 1
fi

rm -rf "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE"
mkdir -p "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE"

echo "=== [1/6] Compiling Static Sovereign C99 Daemons (0 GPL/LGPL Dependencies) ==="
mkdir -p "${BUILD_ROOT}/bin"
gcc -O2 -Wall -Wextra -static "${SRC_DIR}/chrono_initd.c" -o "${BUILD_ROOT}/bin/chrono_initd"
gcc -O2 -Wall -Wextra -static "${SRC_DIR}/chrono_beacon.c" -o "${BUILD_ROOT}/bin/chrono_beacon"
gcc -O2 -Wall -Wextra -static -pthread "${SRC_DIR}/chrono_cyclictest.c" -o "${BUILD_ROOT}/bin/chrono_cyclictest"
strip "${BUILD_ROOT}/bin/chrono_initd" "${BUILD_ROOT}/bin/chrono_beacon" "${BUILD_ROOT}/bin/chrono_cyclictest"
ls -lh "${BUILD_ROOT}/bin/"*

echo "=== [2/6] Staging ChronoOS Core v0.1.0 Root Filesystem ==="
for d in \
    bin sbin usr/bin usr/sbin usr/local/bin usr/lib usr/lib/ssh usr/share/udhcpc \
    lib lib64 etc/ssh etc/chrono var/log var/empty var/rec run tmp proc sys dev root/.ssh \
    lib/firmware/rtl_nic
do
    mkdir -p "${ROOTFS_STAGE}/${d}"
done
chmod 0700 "${ROOTFS_STAGE}/root" "${ROOTFS_STAGE}/root/.ssh"
chmod 1777 "${ROOTFS_STAGE}/tmp"
chmod 0755 "${ROOTFS_STAGE}/var/empty"

# Install static busybox base applets first (before overlaying full admin binaries & sovereign PID 1)
BB_STATIC="/bin/busybox.static"
[ -x "$BB_STATIC" ] || BB_STATIC="/bin/busybox"
cp -f "$BB_STATIC" "${ROOTFS_STAGE}/bin/busybox"
chmod 0755 "${ROOTFS_STAGE}/bin/busybox"

for applet in $("$BB_STATIC" --list); do
    case "$applet" in
        init|linuxrc|reboot|poweroff|halt) continue ;;
    esac
    ln -sf /bin/busybox "${ROOTFS_STAGE}/bin/${applet}"
done

# Install sovereign PID 1 supervisor (chrono_initd) and multi-call power hooks
cp -f "${BUILD_ROOT}/bin/chrono_initd" "${ROOTFS_STAGE}/sbin/chrono_initd"
chmod 0755 "${ROOTFS_STAGE}/sbin/chrono_initd"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/init"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/reboot"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/poweroff"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/halt"

# Install sovereign beacon & RT jitter profiler
cp -f "${BUILD_ROOT}/bin/chrono_beacon" "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon"
cp -f "${BUILD_ROOT}/bin/chrono_cyclictest" "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"
chmod 0755 "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon" "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"

# Copy essential administration, networking, WireGuard, storage & OpenSSH binaries + musl shared libs
copy_bin_with_libs() {
    src_bin="$1"
    dst_rel="$2"
    [ -e "$src_bin" ] || return 0
    mkdir -p "$(dirname "${ROOTFS_STAGE}/${dst_rel}")"
    cp -fL "$src_bin" "${ROOTFS_STAGE}/${dst_rel}"
    chmod 0755 "${ROOTFS_STAGE}/${dst_rel}"
    if command -v lddtree >/dev/null 2>&1; then
        for libp in $(lddtree -l "$src_bin" 2>/dev/null); do
            [ "$libp" = "$src_bin" ] && continue
            [ -f "$libp" ] || continue
            mkdir -p "${ROOTFS_STAGE}$(dirname "$libp")"
            cp -fL "$libp" "${ROOTFS_STAGE}${libp}"
        done
    fi
}

for pair in \
    "/usr/sbin/sshd:usr/sbin/sshd" \
    "/usr/bin/ssh:usr/bin/ssh" \
    "/usr/bin/scp:usr/bin/scp" \
    "/usr/bin/ssh-keygen:usr/bin/ssh-keygen" \
    "/usr/sbin/ethtool:usr/sbin/ethtool" \
    "/sbin/ip:sbin/ip" \
    "/sbin/tc:sbin/tc" \
    "/usr/bin/wg:usr/bin/wg" \
    "/usr/bin/grub-editenv:usr/bin/grub-editenv" \
    "/bin/lsblk:bin/lsblk" \
    "/usr/bin/lscpu:usr/bin/lscpu" \
    "/sbin/blkid:sbin/blkid" \
    "/bin/mount:bin/mount" \
    "/bin/umount:bin/umount" \
    "/usr/bin/taskset:usr/bin/taskset" \
    "/usr/bin/sensors:usr/bin/sensors" \
    "/usr/sbin/nvme:usr/sbin/nvme" \
    "/usr/sbin/dmidecode:usr/sbin/dmidecode" \
    "/usr/sbin/lspci:usr/sbin/lspci" \
    "/sbin/sfdisk:sbin/sfdisk" \
    "/sbin/mkfs.vfat:sbin/mkfs.vfat" \
    "/sbin/mkfs.ext4:sbin/mkfs.ext4" \
    "/sbin/mkfs.xfs:sbin/mkfs.xfs"
do
    b_src="${pair%%:*}"
    b_dst="${pair#*:}"
    if [ ! -e "$b_src" ]; then
        alt="$(command -v "$(basename "$b_src")" 2>/dev/null || true)"
        [ -n "$alt" ] && b_src="$alt"
    fi
    copy_bin_with_libs "$b_src" "$b_dst"
done

# OpenSSH 9.8+/10.x split helper binaries (sshd-session, sshd-auth, sftp-server)
if [ -d /usr/lib/ssh ]; then
    for helper in /usr/lib/ssh/*; do
        [ -f "$helper" ] || continue
        copy_bin_with_libs "$helper" "usr/lib/ssh/$(basename "$helper")"
    done
fi

# Copy PCI IDs database & NIC firmware
[ -d /usr/share/hwdata ] && mkdir -p "${ROOTFS_STAGE}/usr/share" && cp -rf /usr/share/hwdata "${ROOTFS_STAGE}/usr/share/"
if [ -f "${BUILD_ROOT}/firmware/rtl_nic/rtl8168h-2.fw" ]; then
    cp -f "${BUILD_ROOT}/firmware/rtl_nic/rtl8168h-2.fw" "${ROOTFS_STAGE}/lib/firmware/rtl_nic/rtl8168h-2.fw"
fi

# Write deterministic udhcpc hook script
cat << 'EOF' > "${ROOTFS_STAGE}/usr/share/udhcpc/default.script"
#!/bin/sh
[ -z "$1" ] && exit 1
case "$1" in
    deconfig)
        /sbin/ip addr flush dev "$interface"
        /sbin/ip link set dev "$interface" up
        ;;
    renew|bound)
        /sbin/ip addr flush dev "$interface"
        /sbin/ip addr add "${ip}/${mask:-24}" ${broadcast:+broadcast "$broadcast"} dev "$interface"
        if [ -n "${router:-}" ]; then
            for r in $router; do
                /sbin/ip route replace default via "$r" dev "$interface"
                break
            done
        fi
        if [ -n "${dns:-}" ]; then
            : > /etc/resolv.conf
            for d in $dns; do
                echo "nameserver $d" >> /etc/resolv.conf
            done
        fi
        ;;
esac
exit 0
EOF
chmod 0755 "${ROOTFS_STAGE}/usr/share/udhcpc/default.script"

# System identity, accounts, and OpenSSH daemon configuration
cat << 'EOF' > "${ROOTFS_STAGE}/etc/os-release"
NAME="ChronoOS"
VERSION="0.1.0-rt (Phase 1 Core)"
ID=chrono-os
VERSION_ID=0.1.0
PRETTY_NAME="ChronoOS Core v0.1.0 (Immutable Diskless PREEMPT_RT RAM-OS)"
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/passwd"
root:x:0:0:root:/root:/bin/sh
sshd:x:22:22:sshd:/var/empty:/sbin/nologin
nobody:x:65534:65534:nobody:/var/empty:/sbin/nologin
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/group"
root:x:0:root
tty:x:5:
sshd:x:22:
nogroup:x:65534:
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/shadow"
root:*:20000:0:99999:7:::
sshd:*:20000:0:99999:7:::
nobody:*:20000:0:99999:7:::
EOF
chmod 0600 "${ROOTFS_STAGE}/etc/shadow"

cat << 'EOF' > "${ROOTFS_STAGE}/etc/shells"
/bin/sh
/bin/ash
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/nsswitch.conf"
passwd: files
group: files
shadow: files
hosts: files dns
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/hosts"
127.0.0.1	localhost chrono-os
::1		localhost chrono-os
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/profile"
export PATH="/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"
export PS1='[\u@\h \W]# '
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/ssh/sshd_config"
Port 22
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
KbdInteractiveAuthentication no
AuthorizedKeysFile .ssh/authorized_keys
StrictModes yes
UseDNS no
Subsystem sftp /usr/lib/ssh/sftp-server
EOF

cp -f "$AUTH_KEY_FILE" "${ROOTFS_STAGE}/root/.ssh/authorized_keys"
chmod 0600 "${ROOTFS_STAGE}/root/.ssh/authorized_keys"

echo "=== [3/6] Compressing ChronoOS Core SquashFS Image (Zstd Level 15) ==="
mksquashfs "$ROOTFS_STAGE" "${RELEASE_DIR}/rootfs.squashfs" \
    -comp zstd -Xcompression-level 15 -b 262144 -noappend -all-root >/dev/null
ls -lh "${RELEASE_DIR}/rootfs.squashfs"

echo "=== [4/6] Building Early-Microcode + SHA-256 Verified 'toram' initramfs-chrono.img ==="
mkdir -p "${INITRD_STAGE}/bin" "${INITRD_STAGE}/sbin" "${INITRD_STAGE}/proc" \
         "${INITRD_STAGE}/sys" "${INITRD_STAGE}/dev" "${INITRD_STAGE}/mnt" "${INITRD_STAGE}/newroot"
cp -f "$BB_STATIC" "${INITRD_STAGE}/bin/busybox"
chmod 0755 "${INITRD_STAGE}/bin/busybox"
ln -sf busybox "${INITRD_STAGE}/bin/sh"

cat << 'EOF' > "${INITRD_STAGE}/init"
#!/bin/busybox sh
/bin/busybox --install -s /bin
export PATH="/sbin:/bin"

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev

echo "<6>chrono-initramfs: Starting Immutable Diskless RAM-OS Loader (toram)..." > /dev/kmsg

SLOT="A"
for tok in $(cat /proc/cmdline); do
    case "$tok" in
        chrono.slot=*) SLOT="${tok#chrono.slot=}" ;;
    esac
done
SLOT_LABEL="CHRONO_${SLOT}"

# Wait up to 15s for NVMe partition labels to settle
SLOT_DEV=""
i=0
while [ "$i" -lt 150 ]; do
    SLOT_DEV="$(findfs "LABEL=${SLOT_LABEL}" 2>/dev/null || true)"
    [ -n "$SLOT_DEV" ] && [ -b "$SLOT_DEV" ] && break
    usleep 100000
    i=$((i + 1))
done

if [ -z "$SLOT_DEV" ]; then
    echo "<3>chrono-initramfs: [FATAL] Boot slot ${SLOT_LABEL} not found! Rebooting..." > /dev/kmsg
    sleep 3
    reboot -f
fi

mkdir -p /mnt/slot /mnt/toram /mnt/ro /mnt/rw /newroot
if ! mount -t ext4 -o ro "$SLOT_DEV" /mnt/slot; then
    echo "<3>chrono-initramfs: [FATAL] Failed to mount ${SLOT_DEV} (${SLOT_LABEL})! Rebooting..." > /dev/kmsg
    sleep 3
    reboot -f
fi

# Verify cryptographic SHA-256 of rootfs.squashfs before copying into 64 GB ECC RAM
EXPECTED_SHA="$(awk '$2 == "rootfs.squashfs" || $2 == "./rootfs.squashfs" {print $1}' /mnt/slot/manifest.sha256 2>/dev/null || true)"
ACTUAL_SHA="$(sha256sum /mnt/slot/rootfs.squashfs | awk '{print $1}')"
if [ -z "$EXPECTED_SHA" ] || [ "$EXPECTED_SHA" != "$ACTUAL_SHA" ]; then
    echo "<3>chrono-initramfs: [FATAL] SHA-256 mismatch on ${SLOT_LABEL}/rootfs.squashfs (exp=${EXPECTED_SHA}, got=${ACTUAL_SHA})!" > /dev/kmsg
    umount /mnt/slot 2>/dev/null || true
    sleep 3
    reboot -f
fi
echo "<6>chrono-initramfs: Verified ${SLOT_LABEL}/rootfs.squashfs SHA-256 (${ACTUAL_SHA}). Copying into ECC RAM..." > /dev/kmsg

mount -t tmpfs -o size=512M,mode=0755 chrono_toram /mnt/toram
cp -f /mnt/slot/rootfs.squashfs /mnt/toram/rootfs.squashfs
sync

# CRITICAL INVARIANT: Unmount NVMe boot slot completely before starting OS!
umount /mnt/slot
echo "<6>chrono-initramfs: Boot slot ${SLOT_LABEL} (${SLOT_DEV}) cleanly UNMOUNTED (100% Diskless RAM mode active)." > /dev/kmsg

mount -t squashfs -o loop,ro /mnt/toram/rootfs.squashfs /mnt/ro
mount -t tmpfs -o size=8G,mode=0755 chrono_rw /mnt/rw
mkdir -p /mnt/rw/upper /mnt/rw/work
mount -t overlay overlay -o lowerdir=/mnt/ro,upperdir=/mnt/rw/upper,workdir=/mnt/rw/work /newroot

mkdir -p /newroot/.chrono_toram /newroot/.chrono_ro /newroot/.chrono_rw /newroot/etc/chrono /newroot/var/rec
mount --move /mnt/toram /newroot/.chrono_toram
mount --move /mnt/ro /newroot/.chrono_ro
mount --move /mnt/rw /newroot/.chrono_rw

# Mount persistent config (/etc/chrono) and XFS blackbox recording volume (/var/rec)
CFG_DEV="$(findfs LABEL=CHRONO_CFG 2>/dev/null || true)"
if [ -n "$CFG_DEV" ] && [ -b "$CFG_DEV" ]; then
    mount -t ext4 -o noatime "$CFG_DEV" /newroot/etc/chrono || true
fi

REC_DEV="$(findfs LABEL=CHRONO_REC 2>/dev/null || true)"
if [ -n "$REC_DEV" ] && [ -b "$REC_DEV" ]; then
    mount -t xfs -o noatime "$REC_DEV" /newroot/var/rec || true
fi

mount --move /proc /newroot/proc
mount --move /sys /newroot/sys
mount --move /dev /newroot/dev

exec switch_root /newroot /sbin/chrono_initd
EOF
chmod 0755 "${INITRD_STAGE}/init"

MAIN_CPIO_GZ="${BUILD_ROOT}/initramfs_main.cpio.gz"
( cd "$INITRD_STAGE" && find . | LC_ALL=C sort | cpio -o -H newc --quiet | gzip -9 > "$MAIN_CPIO_GZ" )

if [ -f /boot/intel-ucode.img ]; then
    echo "[OK] Prepending official Intel Haswell-EP CPU microcode (/boot/intel-ucode.img) to initramfs-chrono.img"
    cat /boot/intel-ucode.img "$MAIN_CPIO_GZ" > "${RELEASE_DIR}/initramfs-chrono.img"
else
    cp -f "$MAIN_CPIO_GZ" "${RELEASE_DIR}/initramfs-chrono.img"
fi
ls -lh "${RELEASE_DIR}/initramfs-chrono.img"

echo "=== [5/6] Building Standalone UEFI GRUB2 (BOOTX64.EFI) & Fetching Safe iPXE (ipxe.efi) ==="
EARLY_GRUB="${BUILD_ROOT}/early_grub.cfg"
cat << 'EOF' > "$EARLY_GRUB"
search --no-floppy --set=root --label CHRONO_EFI
set prefix=($root)/boot/grub
EOF

grub-mkimage \
    -O x86_64-efi \
    -c "$EARLY_GRUB" \
    -p /boot/grub \
    -o "${RELEASE_DIR}/BOOTX64.EFI" \
    part_gpt part_msdos fat ext2 xfs normal boot linux chain configfile \
    loadenv search search_fs_file search_fs_uuid search_label \
    test echo sleep reboot halt efi_gop all_video gzio

# Fetch official x86_64 UEFI iPXE binary (ipxe.efi) to bypass Huananzhi X99-QD4 factory BIOS PXE POST freeze
curl -fL --retry 3 -o "${RELEASE_DIR}/ipxe.efi" "https://boot.ipxe.org/x86_64-efi/ipxe.efi"

# Verify valid PE32+ 'MZ' signature on both EFI binaries
for efi_bin in "${RELEASE_DIR}/BOOTX64.EFI" "${RELEASE_DIR}/ipxe.efi"; do
    MZ="$(dd if="$efi_bin" bs=2 count=1 2>/dev/null || true)"
    if [ "$MZ" != "MZ" ]; then
        echo "[FATAL] Invalid EFI PE32+ header on ${efi_bin}!" >&2
        exit 1
    fi
done

echo "=== [6/6] Finalizing ChronoOS Core v0.1.0 Release & SHA-256 Manifest ==="
cp -f "$OUT_KERNEL" "${RELEASE_DIR}/vmlinuz-chrono-rt"
cp -f "${BUILD_ROOT}/out/kernel.release" "${RELEASE_DIR}/kernel.release"
cp -f "${BUILD_ROOT}/out/chrono_x99_rt.resolved.config" "${RELEASE_DIR}/chrono_x99_rt.resolved.config"

(
    cd "$RELEASE_DIR"
    sha256sum vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs BOOTX64.EFI ipxe.efi > manifest.sha256
)

echo "=== ChronoOS Core v0.1.0 Release Artifacts Ready ==="
ls -lh "$RELEASE_DIR"
cat "${RELEASE_DIR}/manifest.sha256"
