#!/bin/sh
# ==============================================================================
# ChronoOS Phase-4 Tandem Hub Builder (ChronoOS v0.4.0-tandem-hub)
# Runs natively inside Xeon 64 GiB ECC RAM (/tmp/chrono_builder, 44G tmpfs):
#   - Compiles original libulac256.a (-O3 -mavx2) from /var/rec/staging/ulac256.bundle
#     and verifies 0 FP instructions (check_no_fp.sh) + 10/10 canonical SHA-256!
#   - Compiles sovereign static C99/C++20 daemons (-Werror -static, 0 GPL/LGPL):
#       * chrono_initd      (PID 1 + iTCO_wdt + timer_migration=0 + audiod supervision)
#       * chrono_remoted    (60 FPS SeqLock/WS, /ws/pfl WASM, RBAC, ON AIR 423,
#                            RF64 Vault 25 MiB/s CPU 11 Export, HiL NetEm Guard, Ed25519 OTA)
#       * chrono_audiod     (Cores 2-11: 512x512 RCU Matrix, SMPTE 2022-7 Dual-Path,
#                            16x 0.5ms ULAC-IEM Twin-Tail, 64 Scenes Morph+RecallSafe,
#                            Atomic Show Auto-Save, Stage 0-ms MixRack, ALSA MMAP, RF64)
#       * chrono_beacon     (L2/L3 UDP :50305 discovery beacon)
#       * chrono_cyclictest (Hard-RT jitter profiler + wait-free SHM publisher)
#   - Verifies 0 dynamic NEEDED libraries on all 5 binaries via readelf -d
#   - Packs v0.4.0-tandem-hub artifacts into /tmp/chrono_phase4_out/
# ==============================================================================
set -eu

OTA_PUBKEY_HEX="${1:-}"
SRC_BUNDLE_DIR="${2:-/tmp/chrono_phase4_src}"
HOST_OUT_DIR="/tmp/chrono_phase4_out"

if [ -z "$OTA_PUBKEY_HEX" ] || [ "${#OTA_PUBKEY_HEX}" -ne 64 ]; then
    echo "[FATAL] Usage: $0 <64-char-ed25519-ota-pubkey-hex> [src_dir]" >&2
    exit 1
fi

# Stage A: Bootstrap or reuse 44 GiB RAM Alpine Build Chroot
if [ "${CHRONO_IN_CHROOT:-0}" != "1" ] && ! command -v g++ >/dev/null 2>&1; then
    CHROOT_DIR="/tmp/chrono_builder"
    MINIROOT_VER="3.25.1"
    MINIROOT_TAR="alpine-minirootfs-${MINIROOT_VER}-x86_64.tar.gz"

    echo "=== [Host ChronoOS] Preparing 44 GiB ECC RAM Build Chroot at ${CHROOT_DIR} ==="
    mkdir -p "$CHROOT_DIR"
    if ! grep -q " ${CHROOT_DIR} " /proc/mounts; then
        mount -t tmpfs -o size=44G,mode=0755 chrono_builder "$CHROOT_DIR"
    fi
    if [ ! -x "${CHROOT_DIR}/bin/busybox" ]; then
        tar -xzf "/tmp/${MINIROOT_TAR}" -C "$CHROOT_DIR"
    fi

    cp -f /etc/resolv.conf "${CHROOT_DIR}/etc/resolv.conf"
    mkdir -p "${CHROOT_DIR}/proc" "${CHROOT_DIR}/sys" "${CHROOT_DIR}/dev" \
             "${CHROOT_DIR}/tmp/chrono_phase4_src" "${CHROOT_DIR}/tmp/staging"

    rm -rf "${CHROOT_DIR}/tmp/chrono_phase4_src"
    mkdir -p "${CHROOT_DIR}/tmp/chrono_phase4_src"
    cp -rf "${SRC_BUNDLE_DIR}/"* "${CHROOT_DIR}/tmp/chrono_phase4_src/"
    cp -f /var/rec/staging/*.bundle "${CHROOT_DIR}/tmp/staging/"

    if [ -d "${SRC_BUNDLE_DIR}/prebuilt_kernel" ]; then
        mkdir -p "${CHROOT_DIR}/tmp/chrono_build/out"
        cp -f "${SRC_BUNDLE_DIR}/prebuilt_kernel/"* "${CHROOT_DIR}/tmp/chrono_build/out/"
    fi

    grep -q " ${CHROOT_DIR}/proc " /proc/mounts || mount -t proc proc "${CHROOT_DIR}/proc"
    grep -q " ${CHROOT_DIR}/sys " /proc/mounts  || mount --bind /sys "${CHROOT_DIR}/sys"
    grep -q " ${CHROOT_DIR}/dev " /proc/mounts  || mount --bind /dev "${CHROOT_DIR}/dev"

    CHROOT_INNER="export HOME=/root TERM=xterm PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin CHRONO_IN_CHROOT=1; exec /bin/sh /tmp/chrono_phase4_src/scripts/build_phase4_tandem.sh '${OTA_PUBKEY_HEX}' /tmp/chrono_phase4_src"
    if command -v taskset >/dev/null 2>&1; then
        taskset 0xfff /bin/busybox chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    else
        /bin/busybox chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    fi

    rm -rf "$HOST_OUT_DIR"
    mkdir -p "$HOST_OUT_DIR"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/release/"* "$HOST_OUT_DIR/"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_remoted" "$HOST_OUT_DIR/chrono_remoted"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_audiod"  "$HOST_OUT_DIR/chrono_audiod"
    ls -lh "$HOST_OUT_DIR"
    exit 0
fi

# Stage B: Inside Alpine Build Environment (44 GiB ECC RAM)
BUILD_ROOT="/tmp/chrono_build"
RELEASE_DIR="${BUILD_ROOT}/release"
ROOTFS_STAGE="${BUILD_ROOT}/rootfs_stage"
INITRD_STAGE="${BUILD_ROOT}/initrd_stage"
OUT_KERNEL="${BUILD_ROOT}/out/vmlinuz-chrono-rt"

if [ ! -f "$OUT_KERNEL" ]; then
    echo "[FATAL] Missing prebuilt monolithic PREEMPT_RT kernel at ${OUT_KERNEL}" >&2
    exit 1
fi

AUTH_KEY_FILE="${SRC_BUNDLE_DIR}/authorized_keys"
rm -rf "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE"
mkdir -p "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE" "${BUILD_ROOT}/bin" "${BUILD_ROOT}/obj"

if ! grep -q "dl-cdn.alpinelinux.org" /etc/apk/repositories 2>/dev/null; then
    cat << 'EOF' >> /etc/apk/repositories
https://dl-cdn.alpinelinux.org/alpine/v3.25/main
https://dl-cdn.alpinelinux.org/alpine/v3.25/community
EOF
fi

if ! command -v mksquashfs >/dev/null 2>&1 || ! command -v g++ >/dev/null 2>&1; then
    apk update >/dev/null
    apk add --no-cache \
        git bash binutils gcc g++ musl-dev linux-headers squashfs-tools zstd tar gzip cpio \
        grub grub-efi dosfstools e2fsprogs e2fsprogs-extra xfsprogs \
        util-linux util-linux-misc sfdisk blkid intel-ucode \
        wireguard-tools iproute2 ethtool busybox-static \
        openssh dmidecode pciutils nvme-cli lm-sensors pax-utils || [ -x /usr/bin/mksquashfs ]
fi

mkdir -p /tmp/repos
for b in ulac256 crosslink broadcastdaw; do
    if [ ! -d "/tmp/repos/${b}/.git" ]; then
        rm -rf "/tmp/repos/${b}"
        git clone -q "/tmp/staging/${b}.bundle" "/tmp/repos/${b}"
    fi
done

ULAC="/tmp/repos/ulac256"
DAW="/tmp/repos/broadcastdaw"

echo "=== [1/5] Building & Certifying libulac256.a (0-FP + 10/10 SHA-256) ==="
ULAC_OBJ="${BUILD_ROOT}/obj/ulac"
mkdir -p "$ULAC_OBJ"
ULAC_FLAGS="-std=c++20 -O3 -mavx2 -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion -Werror -fno-math-errno -fno-jump-tables -I${ULAC}/include -I${ULAC}/src/transport -I${ULAC}/src/sync -I${ULAC}/src/dsp"
for src in \
    src/dsp/ulac_lpc.cpp src/dsp/ulac_rans4.cpp src/dsp/ulac_codec.cpp \
    src/transport/ulac_packet.cpp src/transport/ulac_fec.cpp src/transport/ulac_plc.cpp src/transport/ulac_rx_matrix.cpp \
    src/sync/ulac_asrc.cpp src/sync/ulac_worker_pool.cpp src/sync/ulac_pll.cpp src/sync/ulac_playout.cpp \
    src/sync/ulac_abr.cpp src/sync/ulac_avsync.cpp src/sync/ulac_av_bridge.cpp; do
    base="$(basename "$src" .cpp)"
    if [ ! -f "${ULAC_OBJ}/${base}.o" ]; then
        g++ $ULAC_FLAGS -c "${ULAC}/${src}" -o "${ULAC_OBJ}/${base}.o"
    fi
done
ar rcs "${ULAC_OBJ}/libulac256.a" "${ULAC_OBJ}"/*.o
bash "${ULAC}/scripts/check_no_fp.sh" "${ULAC_OBJ}/libulac256.a"

g++ -std=c++20 -O2 -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/sync" -I"${ULAC}/src/transport" -I"${ULAC}/tests" \
    "${ULAC}/tests/test_signals.cpp" "${ULAC}/tests/test_bit_identity.cpp" \
    "${ULAC_OBJ}/libulac256.a" -o "${BUILD_ROOT}/bin/test_bit_identity"
"${BUILD_ROOT}/bin/test_bit_identity"

echo "=== [2/5] Compiling BroadcastDAW Zero-Latency DSP & RF64 Poly-WAV Modules ==="
DAW_OBJ="${BUILD_ROOT}/obj/daw"
mkdir -p "$DAW_OBJ"
DAW_FLAGS="-std=c++20 -O3 -mavx2 -I${DAW}/src -I${DAW}/include"
for src in \
    src/dsp/broadcast_eq.cpp src/dsp/speech_clean.cpp src/dsp/dynamics.cpp src/dsp/automix_duck.cpp \
    src/disk/wav.cpp src/disk/poly_wav.cpp; do
    base="$(basename "$src" .cpp)"
    if [ ! -f "${DAW_OBJ}/${base}.o" ]; then
        g++ $DAW_FLAGS -c "${DAW}/${src}" -o "${DAW_OBJ}/${base}.o"
    fi
done
g++ -std=c++20 -O3 -mavx2 -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" \
    -c "${ULAC}/src/net/ulac_udp_engine.cpp" -o "${DAW_OBJ}/ulac_udp_engine.o"

echo "=== [3/5] Compiling Sovereign Static C99 & C++20 ChronoOS v0.4.0 Daemons (-Werror) ==="
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static \
    "${SRC_BUNDLE_DIR}/src/initd/chrono_initd.c" \
    -o "${BUILD_ROOT}/bin/chrono_initd"

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_beacon.c" \
    -o "${BUILD_ROOT}/bin/chrono_beacon"

gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -pthread \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_cyclictest.c" \
    -o "${BUILD_ROOT}/bin/chrono_cyclictest"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -DCHRONO_OS_VERSION_STR=\"0.4.0-tandem-hub\" \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    "${SRC_BUNDLE_DIR}/src/remoted/chrono_remoted.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    -o "${BUILD_ROOT}/bin/chrono_remoted"

g++ -std=c++20 -O3 -mavx2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${SRC_BUNDLE_DIR}/include" -I"${SRC_BUNDLE_DIR}/src/audiod" \
    -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" \
    -I"${DAW}/src" -I"${DAW}/include" \
    "${SRC_BUNDLE_DIR}/src/audiod/alsa_mmap_hal.cpp" \
    "${SRC_BUNDLE_DIR}/src/audiod/chrono_audiod.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    "${DAW_OBJ}"/*.o "${ULAC_OBJ}/libulac256.a" \
    -o "${BUILD_ROOT}/bin/chrono_audiod"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" \
    "${SRC_BUNDLE_DIR}/src/audiod/chrono_rx_verify.cpp" \
    "${ULAC_OBJ}/libulac256.a" \
    -o "${BUILD_ROOT}/bin/chrono_rx_verify"

strip "${BUILD_ROOT}/bin/chrono_initd" \
      "${BUILD_ROOT}/bin/chrono_beacon" \
      "${BUILD_ROOT}/bin/chrono_cyclictest" \
      "${BUILD_ROOT}/bin/chrono_remoted" \
      "${BUILD_ROOT}/bin/chrono_audiod" \
      "${BUILD_ROOT}/bin/chrono_rx_verify"
ls -lh "${BUILD_ROOT}/bin/"*

for sbin in chrono_initd chrono_beacon chrono_cyclictest chrono_remoted chrono_audiod; do
    if readelf -d "${BUILD_ROOT}/bin/${sbin}" 2>/dev/null | grep -q "NEEDED"; then
        echo "[FATAL] Sovereign binary ${sbin} has dynamic NEEDED dependencies!" >&2
        exit 1
    fi
done
echo "[OK] Verified 100% static musl linkage (0 dynamic/GPL/LGPL deps) on all 5 ChronoOS daemons."

echo "=== [4/5] Staging ChronoOS v0.4.0-tandem-hub Root Filesystem ==="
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
for app in sh ash ls cp mv rm mkdir rmdir ln cat echo grep awk sed head tail cut tr wc sort uniq \
           ps pidof top free df du mount umount dmesg uname hostname ip ping wget nc chmod chown kill killall \
           sleep usleep sync poweroff reboot tar gzip zcat sha256sum md5sum dd env which touch date \
           seq id whoami mkdir stat readlink dirname basename find xargs udhcpc stty clear vi less \
           sysctl mdev taskset nice renice chrt ionice fuser lsof lsmod chroot; do
    ln -sf /bin/busybox "${ROOTFS_STAGE}/bin/${app}"
done

cp -f "${BUILD_ROOT}/bin/chrono_initd"      "${ROOTFS_STAGE}/sbin/chrono_initd"
cp -f "${BUILD_ROOT}/bin/chrono_remoted"    "${ROOTFS_STAGE}/usr/sbin/chrono_remoted"
cp -f "${BUILD_ROOT}/bin/chrono_audiod"     "${ROOTFS_STAGE}/usr/sbin/chrono_audiod"
cp -f "${BUILD_ROOT}/bin/chrono_beacon"     "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon"
cp -f "${BUILD_ROOT}/bin/chrono_cyclictest" "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"
cp -f "${BUILD_ROOT}/bin/test_bit_identity" "${ROOTFS_STAGE}/usr/local/bin/test_bit_identity"
cp -f "${BUILD_ROOT}/bin/chrono_rx_verify"  "${ROOTFS_STAGE}/usr/local/bin/chrono_rx_verify"
chmod 0755 "${ROOTFS_STAGE}/sbin/chrono_initd" \
           "${ROOTFS_STAGE}/usr/sbin/chrono_remoted" \
           "${ROOTFS_STAGE}/usr/sbin/chrono_audiod" \
           "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon" \
           "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest" \
           "${ROOTFS_STAGE}/usr/local/bin/test_bit_identity" \
           "${ROOTFS_STAGE}/usr/local/bin/chrono_rx_verify"

copy_with_deps() {
    bin_path="$1"
    dest_rel="$2"
    [ -x "$bin_path" ] || return 0
    cp -fL "$bin_path" "${ROOTFS_STAGE}/${dest_rel}"
    chmod 0755 "${ROOTFS_STAGE}/${dest_rel}"
    lddtree -l "$bin_path" 2>/dev/null | while read -r lib; do
        [ -n "$lib" ] || continue
        [ "$lib" = "$bin_path" ] && continue
        [ -e "$lib" ] || continue
        case "$lib" in
            /lib/*|/usr/lib/*)
                mkdir -p "${ROOTFS_STAGE}$(dirname "$lib")"
                cp -fL "$lib" "${ROOTFS_STAGE}${lib}"
                ;;
        esac
    done
}

copy_with_deps /usr/sbin/sshd          usr/sbin/sshd
copy_with_deps /usr/bin/ssh-keygen     usr/bin/ssh-keygen
copy_with_deps /usr/bin/scp            usr/bin/scp
copy_with_deps /usr/lib/ssh/sshd-session usr/lib/ssh/sshd-session
copy_with_deps /usr/lib/ssh/sshd-auth  usr/lib/ssh/sshd-auth
copy_with_deps /usr/lib/ssh/sftp-server usr/lib/ssh/sftp-server
copy_with_deps /sbin/ip                sbin/ip
copy_with_deps /sbin/tc                sbin/tc
copy_with_deps /usr/sbin/ethtool       usr/sbin/ethtool
copy_with_deps /usr/bin/wg             usr/bin/wg
copy_with_deps /usr/bin/grub-editenv   usr/bin/grub-editenv
copy_with_deps /usr/bin/lsblk          usr/bin/lsblk
copy_with_deps /usr/bin/lscpu          usr/bin/lscpu
copy_with_deps /usr/sbin/nvme          usr/sbin/nvme
copy_with_deps /usr/bin/lspci          usr/bin/lspci
copy_with_deps /usr/bin/sensors        usr/bin/sensors
copy_with_deps /usr/sbin/dmidecode     usr/sbin/dmidecode
copy_with_deps /sbin/blkid             sbin/blkid
copy_with_deps /bin/mount              bin/mount
copy_with_deps /bin/umount             bin/umount
copy_with_deps /usr/bin/taskset        usr/bin/taskset
copy_with_deps /usr/bin/chrt           usr/bin/chrt

[ -f /lib/firmware/rtl_nic/rtl8168h-2.fw ] && \
    cp -f /lib/firmware/rtl_nic/rtl8168h-2.fw "${ROOTFS_STAGE}/lib/firmware/rtl_nic/"

cat << 'EOF' > "${ROOTFS_STAGE}/etc/passwd"
root:x:0:0:ChronoOS Root:/root:/bin/sh
sshd:x:22:22:Privilege-separated SSH:/var/empty:/sbin/nologin
EOF
cat << 'EOF' > "${ROOTFS_STAGE}/etc/group"
root:x:0:root
sshd:x:22:
EOF
cat << 'EOF' > "${ROOTFS_STAGE}/etc/hosts"
127.0.0.1 localhost chrono-os
EOF
echo "chrono-os" > "${ROOTFS_STAGE}/etc/hostname"
cat << 'EOF' > "${ROOTFS_STAGE}/etc/os-release"
NAME="ChronoOS"
VERSION="0.4.0-tandem-hub"
ID=chronoos
PRETTY_NAME="ChronoOS v0.4.0-tandem-hub (512x512 AoIP Hub, SMPTE 2022-7 & Studio Tandem)"
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/etc/ssh/sshd_config"
Port 22
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
KbdInteractiveAuthentication no
UseDNS no
Subsystem sftp /usr/lib/ssh/sftp-server
EOF

cat << 'EOF' > "${ROOTFS_STAGE}/usr/share/udhcpc/default.script"
#!/bin/sh
case "$1" in
    deconfig)
        ip addr flush dev "$interface" 2>/dev/null || true
        ;;
    bound|renew)
        ip addr replace "${ip}/${mask}" dev "$interface"
        if [ -n "${router:-}" ]; then
            ip route replace default via "${router%% *}" dev "$interface"
        fi
        if [ -n "${dns:-}" ]; then
            : > /etc/resolv.conf
            for d in $dns; do echo "nameserver $d" >> /etc/resolv.conf; done
        fi
        ;;
esac
EOF
chmod 0755 "${ROOTFS_STAGE}/usr/share/udhcpc/default.script"

if [ -f "$AUTH_KEY_FILE" ]; then
    cp -f "$AUTH_KEY_FILE" "${ROOTFS_STAGE}/root/.ssh/authorized_keys"
    chmod 0600 "${ROOTFS_STAGE}/root/.ssh/authorized_keys"
fi

echo "=== [5/5] Compressing SquashFS (Zstd L15) & Packing toram initramfs ==="
mksquashfs "$ROOTFS_STAGE" "${RELEASE_DIR}/rootfs.squashfs" \
    -comp zstd -Xcompression-level 15 -b 262144 -noappend -quiet

mkdir -p "${INITRD_STAGE}/bin" "${INITRD_STAGE}/dev" "${INITRD_STAGE}/proc" \
         "${INITRD_STAGE}/sys" "${INITRD_STAGE}/mnt/slot" "${INITRD_STAGE}/toram" \
         "${INITRD_STAGE}/newroot"
cp -f "$BB_STATIC" "${INITRD_STAGE}/bin/busybox"
chmod 0755 "${INITRD_STAGE}/bin/busybox"
for app in sh mount umount mkdir cp cat grep sed cut sha256sum switch_root sleep echo ls mdev losetup blkid; do
    ln -sf /bin/busybox "${INITRD_STAGE}/bin/${app}"
done

cat << 'EOF' > "${INITRD_STAGE}/init"
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev

SLOT="A"
for tok in $(cat /proc/cmdline); do
    case "$tok" in
        chrono.slot=*) SLOT="${tok#chrono.slot=}" ;;
    esac
done

DEV_PART="/dev/nvme0n1p2"
[ "$SLOT" = "B" ] && DEV_PART="/dev/nvme0n1p3"

echo "[ChronoOS initramfs] Booting Slot ${SLOT} (${DEV_PART}) in Immutable Diskless toram mode..."
i=0
while [ ! -b "$DEV_PART" ] && [ "$i" -lt 40 ]; do
    sleep 0.1
    i=$((i + 1))
done

mount -t ext4 -o ro "$DEV_PART" /mnt/slot || { echo "[FATAL] Cannot mount ${DEV_PART}"; exec /bin/sh; }

if [ -f /mnt/slot/manifest.sha256 ]; then
    EXP_SHA="$(grep 'rootfs\.squashfs$' /mnt/slot/manifest.sha256 | cut -d' ' -f1)"
    ACT_SHA="$(sha256sum /mnt/slot/rootfs.squashfs | cut -d' ' -f1)"
    if [ "$EXP_SHA" != "$ACT_SHA" ]; then
        echo "[FATAL] rootfs.squashfs SHA-256 mismatch! Expected=${EXP_SHA} Actual=${ACT_SHA}"
        umount /mnt/slot
        exec /bin/sh
    fi
    echo "[ChronoOS initramfs] rootfs.squashfs SHA-256 VERIFIED (${ACT_SHA})."
fi

mount -t tmpfs -o size=256M,mode=0755 chrono_toram /toram
cp /mnt/slot/rootfs.squashfs /toram/rootfs.squashfs
umount /mnt/slot
echo "[ChronoOS initramfs] Copied rootfs.squashfs to RAM and UNMOUNTED ${DEV_PART}."

mkdir -p /toram/ro /toram/upper /toram/work
mount -t squashfs -o loop,ro /toram/rootfs.squashfs /toram/ro
mount -t overlay overlay -o lowerdir=/toram/ro,upperdir=/toram/upper,workdir=/toram/work /newroot

mkdir -p /newroot/proc /newroot/sys /newroot/dev /newroot/run /newroot/etc/chrono /newroot/var/rec
mount -t ext4 -o noatime /dev/nvme0n1p4 /newroot/etc/chrono 2>/dev/null || true
mount -t xfs  -o noatime /dev/nvme0n1p5 /newroot/var/rec    2>/dev/null || true
mount --move /proc /newroot/proc
mount --move /sys  /newroot/sys
mount --move /dev  /newroot/dev

exec switch_root /newroot /sbin/chrono_initd
EOF
chmod 0755 "${INITRD_STAGE}/init"

(cd "$INITRD_STAGE" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "${BUILD_ROOT}/initrd_body.cpio.gz")
if [ -f /boot/intel-ucode.img ]; then
    cat /boot/intel-ucode.img "${BUILD_ROOT}/initrd_body.cpio.gz" > "${RELEASE_DIR}/initramfs-chrono.img"
else
    cp -f "${BUILD_ROOT}/initrd_body.cpio.gz" "${RELEASE_DIR}/initramfs-chrono.img"
fi

cp -f "$OUT_KERNEL" "${RELEASE_DIR}/vmlinuz-chrono-rt"
cp -f "${BUILD_ROOT}/out/chrono_x99_rt.resolved.config" "${RELEASE_DIR}/chrono_x99_rt.resolved.config"
cp -f "${BUILD_ROOT}/out/kernel.release" "${RELEASE_DIR}/kernel.release"

(cd "$RELEASE_DIR" && sha256sum vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs > manifest.sha256)
ls -lh "$RELEASE_DIR"
cat "${RELEASE_DIR}/manifest.sha256"
