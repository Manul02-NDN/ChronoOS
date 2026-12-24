#!/bin/sh
# ==============================================================================
# ChronoOS Phase-2 Remote-Plane Builder (ChronoOS v0.2.0-remote-plane)
# Runs natively inside Xeon 64 GB ECC RAM:
#   - Automatically bootstraps an isolated Alpine v3.25 x86_64 RAM build chroot
#     (/tmp/chrono_builder, 44G tmpfs) if invoked from minimal runtime ChronoOS!
#   - Rebuilds Linux 6.12.123-chrono-rt (adding USB iPhone/Android tethering & veth)
#   - Compiles sovereign static C99/C++20 daemons (-Werror -static, 0 GPL/LGPL):
#       * chrono_initd      (PID 1 + iTCO_wdt + chrono_remoted health gate)
#       * chrono_remoted    (60 FPS SeqLock/WS, RBAC, ON AIR 423, WG WAN, Ed25519 OTA)
#       * chrono_beacon     (L2/L3 UDP :50305 discovery beacon)
#       * chrono_cyclictest (Hard-RT jitter profiler + wait-free SHM publisher)
#   - Produces v0.2.0 release artifacts in /tmp/chrono_phase2_out/
# ==============================================================================
set -eu

OTA_PUBKEY_HEX="${1:-}"
SRC_BUNDLE_DIR="${2:-/tmp/chrono_phase2_src}"
HOST_OUT_DIR="/tmp/chrono_phase2_out"

if [ -z "$OTA_PUBKEY_HEX" ] || [ "${#OTA_PUBKEY_HEX}" -ne 64 ]; then
    echo "[FATAL] Usage: $0 <64-char-ed25519-ota-pubkey-hex> [src_dir]" >&2
    exit 1
fi

# ------------------------------------------------------------------------------
# Stage A: Bootstrap isolated 44 GiB RAM Alpine Build Chroot when running inside
#          minimal diskless ChronoOS runtime (where g++/gcc are not installed)
# ------------------------------------------------------------------------------
if [ "${CHRONO_IN_CHROOT:-0}" != "1" ] && ! command -v g++ >/dev/null 2>&1; then
    CHROOT_DIR="/tmp/chrono_builder"
    MINIROOT_VER="3.25.1"
    MINIROOT_TAR="alpine-minirootfs-${MINIROOT_VER}-x86_64.tar.gz"
    MINIROOT_URL="https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/${MINIROOT_TAR}"

    echo "=== [Host ChronoOS] Bootstrapping 44 GiB ECC RAM Build Chroot at ${CHROOT_DIR} ==="
    mkdir -p "$CHROOT_DIR"
    if ! grep -q " ${CHROOT_DIR} " /proc/mounts; then
        mount -t tmpfs -o size=44G,mode=0755 chrono_builder "$CHROOT_DIR"
    fi

    if [ ! -x "${CHROOT_DIR}/bin/busybox" ]; then
        if [ ! -f "/tmp/${MINIROOT_TAR}" ]; then
            echo "=== Fetching Alpine ${MINIROOT_VER} minirootfs (~3.4 MiB) into RAM ==="
            if command -v curl >/dev/null 2>&1; then
                curl -fL --retry 3 -o "/tmp/${MINIROOT_TAR}" "$MINIROOT_URL"
            else
                wget -O "/tmp/${MINIROOT_TAR}" "http://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/${MINIROOT_TAR}"
            fi
        fi
        tar -xzf "/tmp/${MINIROOT_TAR}" -C "$CHROOT_DIR"
        rm -f "/tmp/${MINIROOT_TAR}"
    fi

    cp -f /etc/resolv.conf "${CHROOT_DIR}/etc/resolv.conf"
    mkdir -p "${CHROOT_DIR}/proc" "${CHROOT_DIR}/sys" "${CHROOT_DIR}/dev" \
             "${CHROOT_DIR}/tmp/chrono_phase2_src" "${CHROOT_DIR}/tmp/chrono_build/firmware/rtl_nic"

    # Carry onboard Realtek RTL8111H firmware from live /lib/firmware into chroot build tree
    if [ -f /lib/firmware/rtl_nic/rtl8168h-2.fw ]; then
        mkdir -p "${CHROOT_DIR}/lib/firmware/rtl_nic"
        cp -f /lib/firmware/rtl_nic/rtl8168h-2.fw "${CHROOT_DIR}/lib/firmware/rtl_nic/rtl8168h-2.fw"
        cp -f /lib/firmware/rtl_nic/rtl8168h-2.fw "${CHROOT_DIR}/tmp/chrono_build/firmware/rtl_nic/rtl8168h-2.fw"
    fi

    cp -rf "${SRC_BUNDLE_DIR}/"* "${CHROOT_DIR}/tmp/chrono_phase2_src/"
    if [ -d "${SRC_BUNDLE_DIR}/prebuilt_kernel" ]; then
        mkdir -p "${CHROOT_DIR}/tmp/chrono_build/out"
        cp -f "${SRC_BUNDLE_DIR}/prebuilt_kernel/"* "${CHROOT_DIR}/tmp/chrono_build/out/"
    fi

    grep -q " ${CHROOT_DIR}/proc " /proc/mounts || mount -t proc proc "${CHROOT_DIR}/proc"
    grep -q " ${CHROOT_DIR}/sys " /proc/mounts  || mount --bind /sys "${CHROOT_DIR}/sys"
    grep -q " ${CHROOT_DIR}/dev " /proc/mounts  || mount --bind /dev "${CHROOT_DIR}/dev"

    # Temporarily allow compiler jobs inside chroot to use all 12 Xeon cores for fast build
    CHROOT_INNER="export HOME=/root TERM=xterm PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin CHRONO_IN_CHROOT=1; exec /bin/sh /tmp/chrono_phase2_src/scripts/build_phase2_core.sh '${OTA_PUBKEY_HEX}' /tmp/chrono_phase2_src"
    if command -v taskset >/dev/null 2>&1; then
        taskset 0xfff chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    else
        chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    fi

    rm -rf "$HOST_OUT_DIR"
    mkdir -p "$HOST_OUT_DIR"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/release/"* "$HOST_OUT_DIR/"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_remoted" "$HOST_OUT_DIR/chrono_remoted"
    ls -lh "$HOST_OUT_DIR"
    exit 0
fi

# ------------------------------------------------------------------------------
# Stage B: Inside Alpine Build Environment (44 GiB ECC RAM)
# ------------------------------------------------------------------------------
BUILD_ROOT="/tmp/chrono_build"
RELEASE_DIR="${BUILD_ROOT}/release"
ROOTFS_STAGE="${BUILD_ROOT}/rootfs_stage"
INITRD_STAGE="${BUILD_ROOT}/initrd_stage"

OUT_KERNEL="${BUILD_ROOT}/out/vmlinuz-chrono-rt"
if [ -f "$OUT_KERNEL" ] && [ -f "${BUILD_ROOT}/out/chrono_x99_rt.resolved.config" ] && \
   grep -q "^CONFIG_USB_IPHETH=y$" "${BUILD_ROOT}/out/chrono_x99_rt.resolved.config"; then
    echo "=== [Phase 2 Builder] Reusing verified v0.2.0 Monolithic PREEMPT_RT Kernel ==="
    ls -lh "$OUT_KERNEL"
else
    echo "=== [Phase 2 Builder] Building Monolithic Linux 6.12.123-chrono-rt Kernel ==="
    sh "${SRC_BUNDLE_DIR}/kernel/build_kernel_rt.sh"
fi

AUTH_KEY_FILE="${SRC_BUNDLE_DIR}/authorized_keys"

rm -rf "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE"
mkdir -p "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE" "${BUILD_ROOT}/bin"

if ! grep -q "dl-cdn.alpinelinux.org" /etc/apk/repositories 2>/dev/null; then
    cat << 'EOF' >> /etc/apk/repositories
https://dl-cdn.alpinelinux.org/alpine/v3.25/main
https://dl-cdn.alpinelinux.org/alpine/v3.25/community
EOF
fi
if ! command -v g++ >/dev/null 2>&1; then
    apk update
    apk add --no-cache \
        gcc g++ musl-dev linux-headers squashfs-tools zstd tar gzip cpio \
        grub grub-efi dosfstools e2fsprogs e2fsprogs-extra xfsprogs \
        util-linux util-linux-misc sfdisk blkid intel-ucode \
        wireguard-tools iproute2 ethtool busybox-static || [ -x /usr/bin/g++ ]
fi

echo "=== [Phase 2 Builder] Compiling Static Sovereign C99 & C++20 Daemons (-Werror) ==="
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static \
    "${SRC_BUNDLE_DIR}/src/initd/chrono_initd.c" \
    -o "${BUILD_ROOT}/bin/chrono_initd"

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_beacon.c" \
    -o "${BUILD_ROOT}/bin/chrono_beacon"

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -pthread \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_cyclictest.c" \
    -o "${BUILD_ROOT}/bin/chrono_cyclictest"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -DCHRONO_OS_VERSION_STR=\"0.2.0-remote-plane\" \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    "${SRC_BUNDLE_DIR}/src/remoted/chrono_remoted.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    -o "${BUILD_ROOT}/bin/chrono_remoted"

strip "${BUILD_ROOT}/bin/chrono_initd" \
      "${BUILD_ROOT}/bin/chrono_beacon" \
      "${BUILD_ROOT}/bin/chrono_cyclictest" \
      "${BUILD_ROOT}/bin/chrono_remoted"
ls -lh "${BUILD_ROOT}/bin/"*

# Verify 0 dynamic/GPL shared libraries linked into our sovereign binaries!
for sbin in chrono_initd chrono_beacon chrono_cyclictest chrono_remoted; do
    if readelf -d "${BUILD_ROOT}/bin/${sbin}" 2>/dev/null | grep -q "NEEDED"; then
        echo "[FATAL] Sovereign binary ${sbin} has dynamic NEEDED dependencies!" >&2
        exit 1
    fi
done
echo "[OK] Verified 100% static musl linkage (0 dynamic/GPL dependencies) on all 4 ChronoOS daemons."

echo "=== [Phase 2 Builder] Staging ChronoOS v0.2.0-remote-plane Root Filesystem ==="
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
ln -sfn /run "${ROOTFS_STAGE}/var/run"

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

# Install sovereign PID 1 supervisor & power hooks
cp -f "${BUILD_ROOT}/bin/chrono_initd" "${ROOTFS_STAGE}/sbin/chrono_initd"
chmod 0755 "${ROOTFS_STAGE}/sbin/chrono_initd"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/init"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/reboot"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/poweroff"
ln -sf /sbin/chrono_initd "${ROOTFS_STAGE}/sbin/halt"

# Install sovereign remote control plane daemon, beacon & RT jitter profiler
cp -f "${BUILD_ROOT}/bin/chrono_remoted" "${ROOTFS_STAGE}/usr/sbin/chrono_remoted"
cp -f "${BUILD_ROOT}/bin/chrono_beacon" "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon"
cp -f "${BUILD_ROOT}/bin/chrono_cyclictest" "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"
chmod 0755 "${ROOTFS_STAGE}/usr/sbin/chrono_remoted" \
           "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon" \
           "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"

apk add --no-cache openssh openssh-server pax-utils pciutils hwdata lm-sensors nvme-cli dmidecode || [ -x /usr/sbin/sshd ]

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

if [ -d /usr/lib/ssh ]; then
    for helper in /usr/lib/ssh/*; do
        [ -f "$helper" ] || continue
        copy_bin_with_libs "$helper" "usr/lib/ssh/$(basename "$helper")"
    done
fi

[ -d /usr/share/hwdata ] && mkdir -p "${ROOTFS_STAGE}/usr/share" && cp -rf /usr/share/hwdata "${ROOTFS_STAGE}/usr/share/"
if [ -f "${BUILD_ROOT}/firmware/rtl_nic/rtl8168h-2.fw" ]; then
    cp -f "${BUILD_ROOT}/firmware/rtl_nic/rtl8168h-2.fw" "${ROOTFS_STAGE}/lib/firmware/rtl_nic/rtl8168h-2.fw"
fi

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

cat << 'EOF' > "${ROOTFS_STAGE}/etc/os-release"
NAME="ChronoOS"
VERSION="0.2.0-remote-plane (Phase 2 Remote & WAN Control Plane)"
ID=chrono-os
VERSION_ID=0.2.0
PRETTY_NAME="ChronoOS v0.2.0-remote-plane (Immutable Diskless PREEMPT_RT RAM-OS)"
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

echo "=== [Phase 2 Builder] Compressing SquashFS (Zstd Level 15) ==="
mksquashfs "$ROOTFS_STAGE" "${RELEASE_DIR}/rootfs.squashfs" \
    -comp zstd -Xcompression-level 15 -b 262144 -noappend -all-root >/dev/null

echo "=== [Phase 2 Builder] Packing Early-Microcode + SHA-256 Verified 'toram' initramfs ==="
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

echo "<6>chrono-initramfs: Starting ChronoOS v0.2.0 Immutable Diskless RAM-OS Loader (toram)..." > /dev/kmsg

SLOT="A"
for tok in $(cat /proc/cmdline); do
    case "$tok" in
        chrono.slot=*) SLOT="${tok#chrono.slot=}" ;;
    esac
done
SLOT_LABEL="CHRONO_${SLOT}"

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

EXPECTED_SHA="$(awk '$2 == "rootfs.squashfs" || $2 == "./rootfs.squashfs" {print $1}' /mnt/slot/manifest.sha256 2>/dev/null || true)"
ACTUAL_SHA="$(sha256sum /mnt/slot/rootfs.squashfs | awk '{print $1}')"
if [ -z "$EXPECTED_SHA" ] || [ "$EXPECTED_SHA" != "$ACTUAL_SHA" ]; then
    echo "<3>chrono-initramfs: [FATAL] SHA-256 mismatch on ${SLOT_LABEL}/rootfs.squashfs!" > /dev/kmsg
    umount /mnt/slot 2>/dev/null || true
    sleep 3
    reboot -f
fi

mount -t tmpfs -o size=512M,mode=0755 chrono_toram /mnt/toram
cp -f /mnt/slot/rootfs.squashfs /mnt/toram/rootfs.squashfs
sync
umount /mnt/slot
echo "<6>chrono-initramfs: Boot slot ${SLOT_LABEL} (${SLOT_DEV}) cleanly UNMOUNTED (100% Diskless RAM mode)." > /dev/kmsg

mount -t squashfs -o loop,ro /mnt/toram/rootfs.squashfs /mnt/ro
mount -t tmpfs -o size=8G,mode=0755 chrono_rw /mnt/rw
mkdir -p /mnt/rw/upper /mnt/rw/work
mount -t overlay overlay -o lowerdir=/mnt/ro,upperdir=/mnt/rw/upper,workdir=/mnt/rw/work /newroot

mkdir -p /newroot/.chrono_toram /newroot/.chrono_ro /newroot/.chrono_rw /newroot/etc/chrono /newroot/var/rec
mount --move /mnt/toram /newroot/.chrono_toram
mount --move /mnt/ro /newroot/.chrono_ro
mount --move /mnt/rw /newroot/.chrono_rw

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
    cat /boot/intel-ucode.img "$MAIN_CPIO_GZ" > "${RELEASE_DIR}/initramfs-chrono.img"
else
    cp -f "$MAIN_CPIO_GZ" "${RELEASE_DIR}/initramfs-chrono.img"
fi

cp -f "$OUT_KERNEL" "${RELEASE_DIR}/vmlinuz-chrono-rt"
cp -f "${BUILD_ROOT}/out/kernel.release" "${RELEASE_DIR}/kernel.release"
cp -f "${BUILD_ROOT}/out/chrono_x99_rt.resolved.config" "${RELEASE_DIR}/chrono_x99_rt.resolved.config"

(
    cd "$RELEASE_DIR"
    sha256sum vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs > manifest.sha256
)

echo "=== ChronoOS v0.2.0-remote-plane Artifacts Ready ==="
ls -lh "$RELEASE_DIR"
cat "${RELEASE_DIR}/manifest.sha256"
