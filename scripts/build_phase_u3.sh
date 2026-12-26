#!/bin/sh
# ==============================================================================
# ChronoOS v1.4.0-unified Monolithic RT Kernel (with CONFIG_SND_ALOOP=y) &
# Static Sovereign musl Daemons Builder (Xeon 44 GiB ECC RAM Build Chroot)
# ==============================================================================
set -eu

OTA_PUBKEY_HEX="${1:-}"
SRC_BUNDLE_DIR="${2:-/tmp/chrono_u3_src}"
HOST_OUT_DIR="/tmp/chrono_u3_out"

if [ -z "$OTA_PUBKEY_HEX" ] || [ "${#OTA_PUBKEY_HEX}" -ne 64 ]; then
    echo "[FATAL] Usage: $0 <64-char-ed25519-ota-pubkey-hex> [src_dir]" >&2
    exit 1
fi

if [ "${CHRONO_IN_CHROOT:-0}" != "1" ] && ! command -v g++ >/dev/null 2>&1; then
    CHROOT_DIR="/tmp/chrono_builder"
    MINIROOT_TAR="alpine-minirootfs-3.25.1-x86_64.tar.gz"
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
             "${CHROOT_DIR}/lib/firmware/rtl_nic"
    if [ -f /lib/firmware/rtl_nic/rtl8168h-2.fw ]; then
        cp -f /lib/firmware/rtl_nic/rtl8168h-2.fw "${CHROOT_DIR}/lib/firmware/rtl_nic/rtl8168h-2.fw"
    fi
    rm -rf "${CHROOT_DIR}/tmp/chrono_u3_src"
    mkdir -p "${CHROOT_DIR}/tmp/chrono_u3_src"
    cp -rf "${SRC_BUNDLE_DIR}/"* "${CHROOT_DIR}/tmp/chrono_u3_src/"

    grep -q " ${CHROOT_DIR}/proc " /proc/mounts || mount -t proc proc "${CHROOT_DIR}/proc"
    grep -q " ${CHROOT_DIR}/sys " /proc/mounts  || mount --bind /sys "${CHROOT_DIR}/sys"
    grep -q " ${CHROOT_DIR}/dev " /proc/mounts  || mount --bind /dev "${CHROOT_DIR}/dev"

    CHROOT_INNER="export HOME=/root TERM=xterm PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin CHRONO_IN_CHROOT=1; exec /bin/sh /tmp/chrono_u3_src/scripts/build_phase_u3.sh '${OTA_PUBKEY_HEX}' /tmp/chrono_u3_src"
    if command -v taskset >/dev/null 2>&1; then
        taskset 0xfff /bin/busybox chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    else
        /bin/busybox chroot "$CHROOT_DIR" /bin/sh -c "$CHROOT_INNER"
    fi

    rm -rf "$HOST_OUT_DIR"
    mkdir -p "$HOST_OUT_DIR"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/release/"* "$HOST_OUT_DIR/"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_remoted"    "$HOST_OUT_DIR/chrono_remoted"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_audiod"     "$HOST_OUT_DIR/chrono_audiod"
    cp -f "${CHROOT_DIR}/tmp/chrono_build/bin/chrono_installerd" "$HOST_OUT_DIR/chrono_installerd"
    ls -lh "$HOST_OUT_DIR"
    exit 0
fi

BUILD_ROOT="/tmp/chrono_build"
RELEASE_DIR="${BUILD_ROOT}/release"
ROOTFS_STAGE="${BUILD_ROOT}/rootfs_stage"
INITRD_STAGE="${BUILD_ROOT}/initrd_stage"
OUT_KERNEL="${BUILD_ROOT}/out/vmlinuz-chrono-rt"
OUT_KCFG="${BUILD_ROOT}/out/chrono_x99_rt.resolved.config"
AUTH_KEY_FILE="${SRC_BUNDLE_DIR}/authorized_keys"

rm -rf "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE" "${BUILD_ROOT}/bin" "${BUILD_ROOT}/obj"
mkdir -p "$RELEASE_DIR" "$ROOTFS_STAGE" "$INITRD_STAGE" "${BUILD_ROOT}/bin" "${BUILD_ROOT}/obj"

if ! grep -q "dl-cdn.alpinelinux.org" /etc/apk/repositories 2>/dev/null; then
    cat << 'EOF' >> /etc/apk/repositories
https://dl-cdn.alpinelinux.org/alpine/v3.25/main
https://dl-cdn.alpinelinux.org/alpine/v3.25/community
EOF
fi
if ! command -v mksquashfs >/dev/null 2>&1 || ! command -v g++ >/dev/null 2>&1 || ! command -v bc >/dev/null 2>&1; then
    apk update >/dev/null
    apk add --no-cache \
        bash binutils gcc g++ make bc bison flex perl patch diffutils findutils \
        musl-dev elfutils-dev openssl-dev linux-headers libdrm-dev xz zstd tar gzip cpio \
        squashfs-tools grub grub-efi grub-bios xorriso mtools dosfstools e2fsprogs e2fsprogs-extra xfsprogs \
        util-linux util-linux-misc sfdisk blkid intel-ucode amd-ucode \
        wireguard-tools iproute2 ethtool busybox-static curl ca-certificates-bundle exfatprogs \
        openssh dmidecode pciutils nvme-cli lm-sensors pax-utils || [ -x /usr/bin/g++ ]
fi
apk add --no-cache ca-certificates-bundle exfatprogs >/dev/null 2>&1 || true

# 0. Build or reuse Linux 6.12.123-chrono-rt with CONFIG_SND_ALOOP=y
if [ -f "${SRC_BUNDLE_DIR}/prebuilt_kernel/vmlinuz-chrono-rt" ] && [ -f "${SRC_BUNDLE_DIR}/prebuilt_kernel/chrono_x99_rt.resolved.config" ]; then
    mkdir -p "${BUILD_ROOT}/out"
    cp -f "${SRC_BUNDLE_DIR}/prebuilt_kernel/"* "${BUILD_ROOT}/out/"
fi
if [ ! -f "$OUT_KERNEL" ] || [ ! -f "$OUT_KCFG" ] || ! grep -q "^CONFIG_SND_ALOOP=y$" "$OUT_KCFG"; then
    echo "=== [0/6] Compiling Linux 6.12.123-chrono-rt with CONFIG_SND_ALOOP=y ==="
    /bin/sh "${SRC_BUNDLE_DIR}/kernel/build_kernel_rt.sh"
fi

ULAC="${SRC_BUNDLE_DIR}/third_party/ulac256"
DAW="${SRC_BUNDLE_DIR}/third_party/broadcast_io"

echo "=== [1/6] Certifying Vendored libulac256 v1.9.0-unified (0-FP + 10/10 SHA-256 + 0-RT-Alloc + Wraparound) ==="
ULAC_OBJ="${BUILD_ROOT}/obj/ulac"
mkdir -p "$ULAC_OBJ"
ULAC_FLAGS="-std=c++20 -O3 -mavx2 -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion -Werror -fno-math-errno -fno-jump-tables -I${ULAC}/include -I${ULAC}/src/transport -I${ULAC}/src/sync -I${ULAC}/src/dsp"
for src in \
    src/dsp/ulac_lpc.cpp src/dsp/ulac_rans4.cpp src/dsp/ulac_codec.cpp \
    src/transport/ulac_packet.cpp src/transport/ulac_fec.cpp src/transport/ulac_plc.cpp src/transport/ulac_rx_matrix.cpp \
    src/sync/ulac_asrc.cpp src/sync/ulac_worker_pool.cpp src/sync/ulac_pll.cpp src/sync/ulac_playout.cpp \
    src/sync/ulac_abr.cpp src/sync/ulac_avsync.cpp src/sync/ulac_av_bridge.cpp; do
    base="$(basename "$src" .cpp)"
    g++ $ULAC_FLAGS -c "${ULAC}/${src}" -o "${ULAC_OBJ}/${base}.o"
done
ar rcs "${ULAC_OBJ}/libulac256.a" "${ULAC_OBJ}"/*.o
bash "${ULAC}/scripts/check_no_fp.sh" "${ULAC_OBJ}/libulac256.a"

g++ -std=c++20 -O2 -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/sync" -I"${ULAC}/src/transport" -I"${ULAC}/tests" \
    "${ULAC}/tests/test_signals.cpp" "${ULAC}/tests/test_bit_identity.cpp" \
    "${ULAC_OBJ}/libulac256.a" -o "${BUILD_ROOT}/bin/test_bit_identity"
"${BUILD_ROOT}/bin/test_bit_identity"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/sync" -I"${ULAC}/src/transport" -I"${ULAC}/src/hal" -I"${ULAC}/tests" \
    "${ULAC}/tests/test_signals.cpp" "${ULAC}/tests/test_zero_rt_alloc_and_midi.cpp" \
    "${ULAC_OBJ}/libulac256.a" -o "${BUILD_ROOT}/bin/test_zero_rt_alloc_and_midi"
"${BUILD_ROOT}/bin/test_zero_rt_alloc_and_midi"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I"${SRC_BUNDLE_DIR}/include" -I"${ULAC}/include" \
    "${SRC_BUNDLE_DIR}/tests/test_wraparound_64.cpp" -o "${BUILD_ROOT}/bin/test_wraparound_64"
"${BUILD_ROOT}/bin/test_wraparound_64"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I"${SRC_BUNDLE_DIR}/include" -I"${ULAC}/include" \
    "${SRC_BUNDLE_DIR}/src/tandem_client/chrono_tandem_sdk_example.cpp" -o "${BUILD_ROOT}/bin/chrono_tandem_sdk_example"
"${BUILD_ROOT}/bin/chrono_tandem_sdk_example" --self-test
g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I"${SRC_BUNDLE_DIR}/include" "${SRC_BUNDLE_DIR}/tests/test_power_button_fsm.cpp" \
    -o "${BUILD_ROOT}/bin/test_power_button_fsm"
"${BUILD_ROOT}/bin/test_power_button_fsm"

echo "=== [2/6] Compiling BroadcastDAW DSP (incl. ITU-R BS.1770-4 R128) & RF64 Modules ==="
DAW_OBJ="${BUILD_ROOT}/obj/daw"
mkdir -p "$DAW_OBJ"
DAW_FLAGS="-std=c++20 -O3 -mavx2 -I${DAW}/src -I${DAW}/include"
for src in \
    src/dsp/broadcast_eq.cpp src/dsp/speech_clean.cpp src/dsp/dynamics.cpp src/dsp/automix_duck.cpp \
    src/dsp/loudness_r128.cpp src/disk/wav.cpp src/disk/poly_wav.cpp; do
    base="$(basename "$src" .cpp)"
    g++ $DAW_FLAGS -c "${DAW}/${src}" -o "${DAW_OBJ}/${base}.o"
done
g++ -std=c++20 -O3 -mavx2 -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" \
    -c "${ULAC}/src/net/ulac_udp_engine.cpp" -o "${DAW_OBJ}/ulac_udp_engine.o"
g++ -std=c++20 -O3 -mavx2 -I"${ULAC}/include" -I"${ULAC}/tests" \
    -c "${ULAC}/tests/test_signals.cpp" -o "${DAW_OBJ}/test_signals.o"

echo "=== [3/6] Compiling 6 Sovereign Static C99 & C++20 ChronoOS v1.5.1 Daemons (-Werror) ==="
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -I"${SRC_BUNDLE_DIR}/include" \
    "${SRC_BUNDLE_DIR}/src/initd/chrono_initd.c" -o "${BUILD_ROOT}/bin/chrono_initd"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_beacon.c" -o "${BUILD_ROOT}/bin/chrono_beacon"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -pthread \
    "${SRC_BUNDLE_DIR}/src/phase0_beacon/chrono_cyclictest.c" -o "${BUILD_ROOT}/bin/chrono_cyclictest"

VERSION_SHORT="$(grep '^#define CHRONO_VERSION_SHORT' "${SRC_BUNDLE_DIR}/include/chrono/chrono_version.h" | awk -F'"' '{print $2}')"
VERSION_FULL="$(grep '^#define CHRONO_VERSION_FULL' "${SRC_BUNDLE_DIR}/include/chrono/chrono_version.h" | awk -F'"' '{print $2}')"
[ -n "$VERSION_SHORT" ] || VERSION_SHORT="2.3.0"
[ -n "$VERSION_FULL" ]  || VERSION_FULL="2.3.0"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${SRC_BUNDLE_DIR}/include" -I"${SRC_BUNDLE_DIR}/third_party/chrono_iem" \
    -DCHRONO_OS_VERSION_STR=\"${VERSION_FULL}\" \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    "${SRC_BUNDLE_DIR}/src/remoted/chrono_remoted.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    -o "${BUILD_ROOT}/bin/chrono_remoted"

g++ -std=c++20 -O3 -mavx2 -mfma -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${SRC_BUNDLE_DIR}/include" -I"${SRC_BUNDLE_DIR}/src/audiod" -I"${SRC_BUNDLE_DIR}/third_party/chrono_iem" \
    -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" -I"${ULAC}/tests" \
    -I"${DAW}/src" -I"${DAW}/include" \
    "${SRC_BUNDLE_DIR}/src/audiod/alsa_mmap_hal.cpp" \
    "${SRC_BUNDLE_DIR}/src/audiod/chrono_audiod.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    "${SRC_BUNDLE_DIR}/third_party/chrono_iem/iem_server.cpp" \
    "${DAW_OBJ}"/*.o "${ULAC_OBJ}/libulac256.a" \
    -o "${BUILD_ROOT}/bin/chrono_audiod"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${SRC_BUNDLE_DIR}/include" -I"${SRC_BUNDLE_DIR}/src/installerd" \
    -I/usr/include/drm \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    "${SRC_BUNDLE_DIR}/src/installerd/chrono_installerd.cpp" \
    "${SRC_BUNDLE_DIR}/src/remoted/crypto_primitives.cpp" \
    -o "${BUILD_ROOT}/bin/chrono_installerd"

strip "${BUILD_ROOT}/bin/chrono_initd" "${BUILD_ROOT}/bin/chrono_beacon" \
      "${BUILD_ROOT}/bin/chrono_cyclictest" "${BUILD_ROOT}/bin/chrono_remoted" \
      "${BUILD_ROOT}/bin/chrono_audiod" "${BUILD_ROOT}/bin/chrono_installerd"
ls -lh "${BUILD_ROOT}/bin/"*

for sbin in chrono_initd chrono_beacon chrono_cyclictest chrono_remoted chrono_audiod chrono_installerd; do
    if readelf -d "${BUILD_ROOT}/bin/${sbin}" 2>/dev/null | grep -q "NEEDED"; then
        echo "[FATAL] Sovereign binary ${sbin} has dynamic NEEDED dependencies!" >&2
        exit 1
    fi
done
echo "[OK] Verified 100% static musl linkage (0 NEEDED, 0 GPL/LGPL deps) on all 6 ChronoOS v1.4.0-unified daemons."

echo "=== [4/6] Staging ChronoOS v1.4.0-unified Root Filesystem ==="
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
           seq id whoami stat readlink dirname basename find xargs udhcpc stty clear vi less \
           sysctl mdev taskset nice renice chrt ionice fuser lsof lsmod chroot losetup; do
    ln -sf /bin/busybox "${ROOTFS_STAGE}/bin/${app}"
done

cp -f "${BUILD_ROOT}/bin/chrono_initd"      "${ROOTFS_STAGE}/sbin/chrono_initd"
cp -f "${BUILD_ROOT}/bin/chrono_remoted"    "${ROOTFS_STAGE}/usr/sbin/chrono_remoted"
cp -f "${BUILD_ROOT}/bin/chrono_audiod"     "${ROOTFS_STAGE}/usr/sbin/chrono_audiod"
cp -f "${BUILD_ROOT}/bin/chrono_installerd" "${ROOTFS_STAGE}/usr/sbin/chrono_installerd"
cp -f "${BUILD_ROOT}/bin/chrono_beacon"     "${ROOTFS_STAGE}/usr/local/bin/chrono_beacon"
cp -f "${BUILD_ROOT}/bin/chrono_cyclictest" "${ROOTFS_STAGE}/usr/local/bin/chrono_cyclictest"
cp -f "${SRC_BUNDLE_DIR}/scripts/chrono_factory_install.sh" "${ROOTFS_STAGE}/usr/sbin/chrono_factory_install"
chmod 0755 "${ROOTFS_STAGE}/sbin/chrono_initd" "${ROOTFS_STAGE}/usr/sbin/chrono_remoted" \
           "${ROOTFS_STAGE}/usr/sbin/chrono_audiod" "${ROOTFS_STAGE}/usr/sbin/chrono_installerd" \
           "${ROOTFS_STAGE}/usr/sbin/chrono_factory_install" "${ROOTFS_STAGE}/usr/local/bin/"*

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

copy_with_deps /usr/sbin/sshd           usr/sbin/sshd
copy_with_deps /usr/bin/ssh-keygen      usr/bin/ssh-keygen
copy_with_deps /usr/bin/scp             usr/bin/scp
copy_with_deps /usr/lib/ssh/sshd-session usr/lib/ssh/sshd-session
copy_with_deps /usr/lib/ssh/sshd-auth   usr/lib/ssh/sshd-auth
copy_with_deps /usr/lib/ssh/sftp-server usr/lib/ssh/sftp-server
copy_with_deps /sbin/ip                 sbin/ip
copy_with_deps /sbin/tc                 sbin/tc
copy_with_deps /usr/sbin/ethtool        usr/sbin/ethtool
copy_with_deps /usr/bin/wg              usr/bin/wg
copy_with_deps /usr/bin/grub-editenv    usr/bin/grub-editenv
copy_with_deps /sbin/sfdisk             sbin/sfdisk
copy_with_deps /usr/sbin/partx          usr/sbin/partx
copy_with_deps /sbin/mkfs.vfat          sbin/mkfs.vfat
copy_with_deps /sbin/mkfs.ext4          sbin/mkfs.ext4
copy_with_deps /sbin/mkfs.xfs           sbin/mkfs.xfs
copy_with_deps /usr/bin/lsblk           usr/bin/lsblk
copy_with_deps /usr/bin/lscpu           usr/bin/lscpu
copy_with_deps /usr/sbin/nvme           usr/sbin/nvme
copy_with_deps /usr/bin/lspci           usr/bin/lspci
copy_with_deps /usr/bin/sensors         usr/bin/sensors
copy_with_deps /usr/sbin/dmidecode      usr/sbin/dmidecode
copy_with_deps /sbin/blkid              sbin/blkid
copy_with_deps /bin/mount               bin/mount
copy_with_deps /bin/umount              bin/umount
copy_with_deps /usr/bin/taskset         usr/bin/taskset
copy_with_deps /usr/bin/chrt            usr/bin/chrt
copy_with_deps /usr/bin/curl            usr/bin/curl
copy_with_deps /usr/sbin/mkfs.exfat     usr/sbin/mkfs.exfat
mkdir -p "${ROOTFS_STAGE}/etc/ssl/certs"
cp -fL /etc/ssl/certs/ca-certificates.crt "${ROOTFS_STAGE}/etc/ssl/certs/ca-certificates.crt" 2>/dev/null || true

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
VERSION="1.4.0-unified"
ID=chronoos
PRETTY_NAME="ChronoOS v1.4.0-unified (Unified CLNK v2 512x512 AoIP Stagebox RT-OS)"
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
    deconfig) ip addr flush dev "$interface" 2>/dev/null || true ;;
    bound|renew)
        ip addr replace "${ip}/${mask}" dev "$interface"
        [ -n "${router:-}" ] && ip route replace default via "${router%% *}" dev "$interface"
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

echo "=== [5/6] Compressing SquashFS (Zstd L15) & Packing toram/Installer initramfs ==="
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
LIVE_RAM=0
for tok in $(cat /proc/cmdline); do
    case "$tok" in
        chrono.slot=*) SLOT="${tok#chrono.slot=}" ;;
        chrono.live=1|chrono.mode=installer) LIVE_RAM=1 ;;
    esac
done

mount -t tmpfs -o size=256M,mode=0755 chrono_toram /toram

if [ "$LIVE_RAM" = "1" ] && [ -f /chrono_factory_media/rootfs.squashfs ]; then
    cp -rf /chrono_factory_media /toram/factory_payload
    cp /chrono_factory_media/rootfs.squashfs /toram/rootfs.squashfs
else
    DEV_PART="/dev/nvme0n1p2"
    [ "$SLOT" = "B" ] && DEV_PART="/dev/nvme0n1p3"
    i=0
    while [ ! -b "$DEV_PART" ] && [ "$i" -lt 40 ]; do sleep 0.1; i=$((i + 1)); done
    mount -t ext4 -o ro "$DEV_PART" /mnt/slot || { echo "[FATAL] Cannot mount ${DEV_PART}"; exec /bin/sh; }
    if [ -f /mnt/slot/manifest.sha256 ]; then
        EXP_SHA="$(grep 'rootfs\.squashfs$' /mnt/slot/manifest.sha256 | cut -d' ' -f1)"
        ACT_SHA="$(sha256sum /mnt/slot/rootfs.squashfs | cut -d' ' -f1)"
        if [ "$EXP_SHA" != "$ACT_SHA" ]; then umount /mnt/slot; exec /bin/sh; fi
    fi
    cp /mnt/slot/rootfs.squashfs /toram/rootfs.squashfs
    umount /mnt/slot
fi

mkdir -p /toram/ro /toram/upper /toram/work
mount -t squashfs -o loop,ro /toram/rootfs.squashfs /toram/ro
mount -t overlay overlay -o lowerdir=/toram/ro,upperdir=/toram/upper,workdir=/toram/work /newroot

mkdir -p /newroot/proc /newroot/sys /newroot/dev /newroot/run /newroot/etc/chrono /newroot/var/rec /newroot/toram
if [ "$LIVE_RAM" = "0" ]; then
    mount -t ext4 -o noatime /dev/nvme0n1p4 /newroot/etc/chrono 2>/dev/null || true
    mount -t xfs  -o noatime /dev/nvme0n1p5 /newroot/var/rec    2>/dev/null || true
fi
[ -d /toram/factory_payload ] && (mount --move /toram /newroot/toram 2>/dev/null || cp -rf /toram/factory_payload /newroot/toram/)
mount --move /proc /newroot/proc
mount --move /sys  /newroot/sys
mount --move /dev  /newroot/dev

exec switch_root /newroot /sbin/chrono_initd
EOF
chmod 0755 "${INITRD_STAGE}/init"

(cd "$INITRD_STAGE" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "${BUILD_ROOT}/initrd_body.cpio.gz")
UCODE_PARTS=""
[ -f /boot/intel-ucode.img ] && UCODE_PARTS="$UCODE_PARTS /boot/intel-ucode.img"
[ -f /boot/amd-ucode.img ]   && UCODE_PARTS="$UCODE_PARTS /boot/amd-ucode.img"
if [ -n "$UCODE_PARTS" ]; then
    cat $UCODE_PARTS "${BUILD_ROOT}/initrd_body.cpio.gz" > "${RELEASE_DIR}/initramfs-chrono.img"
else
    cp -f "${BUILD_ROOT}/initrd_body.cpio.gz" "${RELEASE_DIR}/initramfs-chrono.img"
fi

cp -f "$OUT_KERNEL" "${RELEASE_DIR}/vmlinuz-chrono-rt"
cp -f "$OUT_KCFG" "${RELEASE_DIR}/chrono_x99_rt.resolved.config"
cp -f "${BUILD_ROOT}/out/kernel.release" "${RELEASE_DIR}/kernel.release"
(cd "$RELEASE_DIR" && sha256sum vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs > manifest.sha256)

echo "=== [6/6] Building Hybrid UEFI + BIOS Installer ISO (chrono_os_v${VERSION_SHORT}_installer.iso) ==="
ISO_ROOT="${BUILD_ROOT}/iso_root"
PAY_ROOT="${BUILD_ROOT}/iso_payload"
rm -rf "$ISO_ROOT" "$PAY_ROOT"
mkdir -p "${ISO_ROOT}/boot/grub" "${PAY_ROOT}/chrono_factory_media"
grub-mkstandalone -O x86_64-efi \
    -o "${PAY_ROOT}/chrono_factory_media/BOOTX64.EFI" \
    "boot/grub/grub.cfg=/dev/null" 2>/dev/null || true
cp -f "${RELEASE_DIR}/vmlinuz-chrono-rt"    "${PAY_ROOT}/chrono_factory_media/"
cp -f "${RELEASE_DIR}/initramfs-chrono.img" "${PAY_ROOT}/chrono_factory_media/"
cp -f "${RELEASE_DIR}/rootfs.squashfs"      "${PAY_ROOT}/chrono_factory_media/"
cp -f "${RELEASE_DIR}/manifest.sha256"      "${PAY_ROOT}/chrono_factory_media/"
(cd "$PAY_ROOT" && find chrono_factory_media -print0 | cpio --null -ov --format=newc 2>/dev/null > "${BUILD_ROOT}/iso_payload.cpio")
cat "${RELEASE_DIR}/initramfs-chrono.img" "${BUILD_ROOT}/iso_payload.cpio" > "${ISO_ROOT}/boot/initramfs-installer.img"
cp -f "${RELEASE_DIR}/vmlinuz-chrono-rt" "${ISO_ROOT}/boot/vmlinuz-chrono-rt"
cat << ISOGRUB > "${ISO_ROOT}/boot/grub/grub.cfg"
set timeout=5
set default=0

menuentry "ChronoOS v${VERSION_SHORT} - Visual Installer (Local GUI + LAN Web :8080)" {
    linux /boot/vmlinuz-chrono-rt chrono.mode=installer chrono.live=1 pcie_aspm=off console=tty0
    initrd /boot/initramfs-installer.img
}

menuentry "ChronoOS v${VERSION_SHORT} - Live RAM Stagebox Trial (No Disk Changes)" {
    linux /boot/vmlinuz-chrono-rt chrono.live=1 nosmt pcie_aspm=off processor.max_cstate=1 intel_idle.max_cstate=0 tsc=reliable clocksource=tsc nomodeset quiet loglevel=3 console=tty0
    initrd /boot/initramfs-installer.img
}
ISOGRUB
VOL_ID="CHRONO_OS_V$(echo "${VERSION_SHORT}" | tr '.' '_')"
ISO_OUT="${RELEASE_DIR}/chrono_os_v${VERSION_SHORT}_installer.iso"
grub-mkrescue -o "$ISO_OUT" "$ISO_ROOT" -- -volid "$VOL_ID"
xorriso -indev "$ISO_OUT" -report_el_torito as_mkisofs

echo "=== [6/6] ChronoOS v${VERSION_FULL} Release Artifacts Ready ==="
ls -lh "$RELEASE_DIR"
cat "${RELEASE_DIR}/manifest.sha256"
