#!/usr/bin/env bash
# ==============================================================================
# ChronoOS Autonomous Cloud ISO / OTA / Factory Image Builder (Ubuntu 24.04 CI)
# Clean-Room Open-Source Builder (MIT License).
#
# Builds from a clean `git clone` with ZERO local private caches:
#   1. Official Linux 6.12.123 LTS PREEMPT_RT monolithic kernel (cached via actions/cache)
#   2. Static musl C99/C++20 daemons (0 NEEDED, 0 FP in libulac256, 10/10 SHA-256, 4/4 wraparound)
#      inside an official alpine:3.21 container
#   3. Zstd L15 rootfs.squashfs + early intel-ucode/amd-ucode initramfs-chrono.img
#   4. Ed25519-signed chrono_os_v${VERSION}.ota capsule
#   5. Hybrid UEFI + Legacy BIOS Bootable ISO (chrono_os_v${VERSION}_installer.iso & chrono_os_installer.iso)
#      + chrono_os_v${VERSION}_factory.img
# ==============================================================================
set -euo pipefail

ROOT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT_DIR"

VERSION="$(grep -E '^#define CHRONO_VERSION_SHORT' include/chrono/chrono_version.h | awk -F'"' '{print $2}')"
VERSION_FULL="$(grep -E '^#define CHRONO_VERSION_FULL' include/chrono/chrono_version.h | awk -F'"' '{print $2}')"
KERNEL_VER="6.12.123"
KERNEL_TAR="linux-${KERNEL_VER}.tar.xz"
KERNEL_URL="https://cdn.kernel.org/pub/linux/kernel/v6.x/${KERNEL_TAR}"
KERNEL_SHA256="392e4f76ff9c70efabf4dc6d35ed340934b8b8c58e1c02fe8e19c53d842d37d5"

WORK_DIR="${ROOT_DIR}/build/cloud_work"
KERNEL_CACHE_DIR="${KERNEL_CACHE_DIR:-${ROOT_DIR}/build/kernel_cache}"
OUT_DIR="${ROOT_DIR}/build/release_v${VERSION}"
mkdir -p "$WORK_DIR" "$KERNEL_CACHE_DIR" "$OUT_DIR"

echo "=== [ChronoOS Cloud Builder] Version: v${VERSION} (${VERSION_FULL}) ==="

# ------------------------------------------------------------------------------
# Step 1: OTA Ed25519 Signing Key (from secret env or ephemeral dev key for forks)
# ------------------------------------------------------------------------------
KEY_DIR="${WORK_DIR}/keys"
mkdir -p "$KEY_DIR"
if [ -n "${CHRONO_OTA_SIGNING_KEY:-}" ]; then
    echo "[KEYS] Using CHRONO_OTA_SIGNING_KEY from environment secret."
    printf '%s\n' "$CHRONO_OTA_SIGNING_KEY" > "${KEY_DIR}/chrono_ota_signing.key"
    chmod 600 "${KEY_DIR}/chrono_ota_signing.key"
    python3 - << 'PYEOF' "${KEY_DIR}/chrono_ota_signing.key" "${KEY_DIR}/chrono_ota_signing.pub"
import sys
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives import serialization
raw = bytes.fromhex(open(sys.argv[1]).read().strip())
priv = Ed25519PrivateKey.from_private_bytes(raw)
pub = priv.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
open(sys.argv[2], "w").write(pub.hex() + "\n")
PYEOF
else
    echo "[KEYS] CHRONO_OTA_SIGNING_KEY not set ??? generating ephemeral dev Ed25519 keypair."
    python3 scripts/init_dev_keys.py --out-dir "$KEY_DIR"
fi
OTA_PUBKEY_HEX="$(tr -d ' \r\n' < "${KEY_DIR}/chrono_ota_signing.pub")"
echo "[KEYS] Ed25519 Public Key: ${OTA_PUBKEY_HEX}"

# ------------------------------------------------------------------------------
# Step 2: Official Linux 6.12.123 LTS PREEMPT_RT Kernel (cached if unchanged)
# ------------------------------------------------------------------------------
if [ ! -f "${KERNEL_CACHE_DIR}/vmlinuz-chrono-rt" ]; then
    echo "=== [1/5] Building Monolithic Linux ${KERNEL_VER} LTS PREEMPT_RT Kernel ==="
    KBUILD="${WORK_DIR}/kbuild"
    mkdir -p "$KBUILD/firmware/rtl_nic"
    # Stage rtl8168h-2.fw if available on runner, otherwise drop EXTRA_FIRMWARE so cloud build stays self-contained
    HAS_RTL_FW=0
    for fwc in /lib/firmware/rtl_nic/rtl8168h-2.fw /usr/lib/firmware/rtl_nic/rtl8168h-2.fw; do
        if [ -f "$fwc" ]; then
            cp -f "$fwc" "$KBUILD/firmware/rtl_nic/rtl8168h-2.fw"
            HAS_RTL_FW=1
            break
        elif [ -f "${fwc}.zst" ]; then
            zstd -d -f "${fwc}.zst" -o "$KBUILD/firmware/rtl_nic/rtl8168h-2.fw"
            HAS_RTL_FW=1
            break
        fi
    done

    cd "$KBUILD"
    if [ ! -f "$KERNEL_TAR" ]; then
        curl -fL --retry 3 -o "$KERNEL_TAR" "$KERNEL_URL"
    fi
    echo "${KERNEL_SHA256}  ${KERNEL_TAR}" | sha256sum -c -
    rm -rf "linux-${KERNEL_VER}"
    tar -xf "$KERNEL_TAR"
    cd "linux-${KERNEL_VER}"

    # Apply ChronoOS WireGuard Housekeeping Isolation patch (HK_TYPE_DOMAIN)
    awk '
    /#include <net\/ip_tunnels.h>/ {
        print;
        print "#include <linux/cpumask.h>";
        print "#include <linux/sched/isolation.h>";
        next;
    }
    /^static inline int wg_cpumask_choose_online\(/ {
        skip_fn = 1;
        print "static inline bool chrono_wg_cpu_allowed(unsigned int cpu)";
        print "{";
        print "\treturn cpu < nr_cpumask_bits && cpumask_test_cpu(cpu, cpu_online_mask) && housekeeping_test_cpu(cpu, HK_TYPE_DOMAIN);";
        print "}";
        print "static inline int wg_cpumask_choose_online(int *stored_cpu, unsigned int id)";
        print "{";
        print "\tunsigned int cpu = *stored_cpu;";
        print "\tif (unlikely(!chrono_wg_cpu_allowed(cpu))) {";
        print "\t\tunsigned int hk_cnt = 0, b;";
        print "\t\tfor_each_online_cpu(b) if (housekeeping_test_cpu(b, HK_TYPE_DOMAIN)) ++hk_cnt;";
        print "\t\tif (unlikely(hk_cnt == 0)) { cpu = cpumask_first(cpu_online_mask); }";
        print "\t\telse { unsigned int target = id % hk_cnt, seen = 0; for_each_online_cpu(b) { if (!housekeeping_test_cpu(b, HK_TYPE_DOMAIN)) continue; if (seen++ == target) { cpu = b; break; } } }";
        print "\t\t*stored_cpu = cpu;";
        print "\t}";
        print "\treturn cpu;";
        print "}";
        next;
    }
    skip_fn && /^}/ { skip_fn = 0; next; }
    !skip_fn { print; }
    ' drivers/net/wireguard/queueing.h > drivers/net/wireguard/queueing.h.new
    mv -f drivers/net/wireguard/queueing.h.new drivers/net/wireguard/queueing.h

    make x86_64_defconfig >/dev/null
    cp -f "${ROOT_DIR}/kernel/chrono_x99_rt.config" "${KBUILD}/frag.config"
    if [ "$HAS_RTL_FW" = "1" ]; then
        sed -i "s|/tmp/chrono_build/firmware|${KBUILD}/firmware|g" "${KBUILD}/frag.config"
    else
        sed -i '/CONFIG_EXTRA_FIRMWARE/d' "${KBUILD}/frag.config"
    fi
    ./scripts/kconfig/merge_config.sh -m .config "${KBUILD}/frag.config" >/dev/null
    make olddefconfig >/dev/null
    make -j"$(nproc)" bzImage
    cp -f arch/x86/boot/bzImage "${KERNEL_CACHE_DIR}/vmlinuz-chrono-rt"
    cp -f .config "${KERNEL_CACHE_DIR}/chrono_x99_rt.resolved.config"
    make -s kernelrelease > "${KERNEL_CACHE_DIR}/kernel.release"
    cd "$ROOT_DIR"
else
    echo "=== [1/5] Restored cached Linux ${KERNEL_VER} PREEMPT_RT kernel ==="
fi

cp -f "${KERNEL_CACHE_DIR}/vmlinuz-chrono-rt" "${OUT_DIR}/vmlinuz-chrono-rt"
cp -f "${KERNEL_CACHE_DIR}/chrono_x99_rt.resolved.config" "${OUT_DIR}/chrono_x99_rt.resolved.config"
cp -f "${KERNEL_CACHE_DIR}/kernel.release" "${OUT_DIR}/kernel.release"

# ------------------------------------------------------------------------------
# Step 3: Build Static musl Daemons + RootFS SquashFS + initramfs in alpine:3.21
# ------------------------------------------------------------------------------
echo "=== [2/5] Compiling Static musl Daemons, Running Self-Tests & Packing RootFS (alpine:3.21) ==="
docker run --rm \
    -v "${ROOT_DIR}:/work" \
    -e "OTA_PUBKEY_HEX=${OTA_PUBKEY_HEX}" \
    -e "VERSION=${VERSION}" \
    -e "VERSION_FULL=${VERSION_FULL}" \
    alpine:3.21 /bin/sh -euxc '
apk add --no-cache \
    bash binutils gcc g++ musl-dev linux-headers libdrm-dev squashfs-tools zstd tar gzip cpio \
    dosfstools e2fsprogs e2fsprogs-extra xfsprogs util-linux util-linux-misc sfdisk blkid \
    intel-ucode amd-ucode wireguard-tools iproute2 ethtool busybox-static \
    openssh dmidecode pciutils nvme-cli lm-sensors pax-utils grub curl ca-certificates-bundle

B="/tmp/b"
mkdir -p "$B/obj/ulac" "$B/obj/daw" "$B/bin" "$B/rootfs" "$B/initrd"
ULAC="/work/third_party/ulac256"
DAW="/work/third_party/broadcast_io"
OUT="/work/build/release_v${VERSION}"

# 1. libulac256.a (15/15 objects 0 FP + SSE4.2/SSSE3 baseline + CPUID-gated AVX2 + 10/10 SHA-256)
UFLAGS="-std=c++20 -O3 -mssse3 -DULAC_HAVE_RUNTIME_AVX2=1 -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion -Werror -fno-math-errno -fno-jump-tables -I${ULAC}/include -I${ULAC}/src/transport -I${ULAC}/src/sync -I${ULAC}/src/dsp"
for src in \
    src/dsp/ulac_lpc.cpp src/dsp/ulac_rans4.cpp src/dsp/ulac_codec.cpp \
    src/transport/ulac_packet.cpp src/transport/ulac_fec.cpp src/transport/ulac_plc.cpp src/transport/ulac_rx_matrix.cpp \
    src/sync/ulac_asrc.cpp src/sync/ulac_worker_pool.cpp src/sync/ulac_pll.cpp src/sync/ulac_playout.cpp \
    src/sync/ulac_abr.cpp src/sync/ulac_avsync.cpp src/sync/ulac_av_bridge.cpp; do
    base="$(basename "$src" .cpp)"
    g++ $UFLAGS -c "${ULAC}/${src}" -o "$B/obj/ulac/${base}.o"
done
g++ $UFLAGS -mavx2 -c "${ULAC}/src/dsp/ulac_simd_avx2.cpp" -o "$B/obj/ulac/ulac_simd_avx2.o"
ar rcs "$B/obj/ulac/libulac256.a" "$B/obj/ulac"/*.o
bash "${ULAC}/scripts/check_no_fp.sh" "$B/obj/ulac"/*.o "$B/obj/ulac/libulac256.a"

g++ -std=c++20 -O2 -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/sync" -I"${ULAC}/src/transport" -I"${ULAC}/tests" \
    "${ULAC}/tests/test_signals.cpp" "${ULAC}/tests/test_bit_identity.cpp" \
    "$B/obj/ulac/libulac256.a" -o "$B/bin/test_bit_identity"
"$B/bin/test_bit_identity"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I"${ULAC}/include" -I"${ULAC}/src/sync" -I"${ULAC}/src/transport" -I"${ULAC}/src/hal" -I"${ULAC}/tests" \
    "${ULAC}/tests/test_signals.cpp" "${ULAC}/tests/test_zero_rt_alloc_and_midi.cpp" \
    "$B/obj/ulac/libulac256.a" -o "$B/bin/test_zero_rt_alloc_and_midi"
"$B/bin/test_zero_rt_alloc_and_midi"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I/work/include -I"${ULAC}/include" /work/tests/test_wraparound_64.cpp -o "$B/bin/test_wraparound_64"
"$B/bin/test_wraparound_64"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=4194304 \
    -I/work/include /work/tests/test_server_cfx_stage_runner.cpp -o "$B/bin/test_server_cfx_stage_runner"
"$B/bin/test_server_cfx_stage_runner"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I/work/include /work/tests/test_chrono_fabric_orchestrator.cpp -o "$B/bin/test_chrono_fabric_orchestrator"
"$B/bin/test_chrono_fabric_orchestrator"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I/work/include /work/tests/test_power_button_fsm.cpp -o "$B/bin/test_power_button_fsm"
"$B/bin/test_power_button_fsm"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -static \
    -I/work/include -I"${ULAC}/include" /work/src/tandem_client/chrono_tandem_sdk_example.cpp -o "$B/bin/chrono_tandem_sdk_example"
"$B/bin/chrono_tandem_sdk_example" --self-test

# 2. BroadcastDAW DSP & RF64 objects
DFLAGS="-std=c++20 -O3 -mavx2 -I${DAW}/src -I${DAW}/include"
for src in src/dsp/broadcast_eq.cpp src/dsp/speech_clean.cpp src/dsp/dynamics.cpp src/dsp/automix_duck.cpp src/dsp/loudness_r128.cpp src/disk/wav.cpp src/disk/poly_wav.cpp; do
    base="$(basename "$src" .cpp)"
    g++ $DFLAGS -c "${DAW}/${src}" -o "$B/obj/daw/${base}.o"
done
g++ -std=c++20 -O3 -mavx2 -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" \
    -c "${ULAC}/src/net/ulac_udp_engine.cpp" -o "$B/obj/daw/ulac_udp_engine.o"
g++ -std=c++20 -O3 -mavx2 -I"${ULAC}/include" -I"${ULAC}/tests" \
    -c "${ULAC}/tests/test_signals.cpp" -o "$B/obj/daw/test_signals.o"

# 3. 6 Sovereign Static Daemons (-Werror, 0 NEEDED)
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -I/work/include /work/src/initd/chrono_initd.c -o "$B/bin/chrono_initd"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static /work/src/phase0_beacon/chrono_beacon.c -o "$B/bin/chrono_beacon"
gcc -std=gnu11 -O2 -Wall -Wextra -Werror -static -pthread /work/src/phase0_beacon/chrono_cyclictest.c -o "$B/bin/chrono_cyclictest"
g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I/work/include -I/work/third_party/chrono_iem \
    -DCHRONO_OS_VERSION_STR=\"${VERSION_FULL}\" \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    /work/src/remoted/chrono_remoted.cpp /work/src/remoted/crypto_primitives.cpp -o "$B/bin/chrono_remoted"
g++ -std=c++20 -O3 -mavx2 -mfma -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=4194304 \
    -I/work/include -I/work/src/audiod -I/work/third_party/chrono_iem -I"${ULAC}/include" -I"${ULAC}/src/transport" -I"${ULAC}/src/sync" -I"${ULAC}/src/net" -I"${ULAC}/tests" \
    -I"${DAW}/src" -I"${DAW}/include" \
    /work/src/audiod/alsa_mmap_hal.cpp /work/src/audiod/chrono_audiod.cpp /work/src/remoted/crypto_primitives.cpp \
    /work/third_party/chrono_iem/iem_server.cpp \
    "$B/obj/daw"/*.o "$B/obj/ulac/libulac256.a" -o "$B/bin/chrono_audiod"
g++ -std=c++20 -O2 -Wall -Wextra -Werror -static -pthread -Wl,-z,stack-size=2097152 \
    -I/work/include -I/work/src/installerd -I/usr/include/drm \
    -DCHRONO_OTA_PUBKEY_HEX=\"${OTA_PUBKEY_HEX}\" \
    /work/src/installerd/chrono_installerd.cpp /work/src/remoted/crypto_primitives.cpp -o "$B/bin/chrono_installerd"

strip "$B/bin/chrono_initd" "$B/bin/chrono_beacon" "$B/bin/chrono_cyclictest" \
      "$B/bin/chrono_remoted" "$B/bin/chrono_audiod" "$B/bin/chrono_installerd"

for d in chrono_initd chrono_beacon chrono_cyclictest chrono_remoted chrono_audiod chrono_installerd; do
    if readelf -d "$B/bin/${d}" 2>/dev/null | grep -q NEEDED; then
        echo "[FATAL] ${d} has NEEDED dynamic libraries!" >&2; exit 1
    fi
done
tar -czf "$OUT/ChronoOS-v${VERSION}-linux-x86_64-musl-daemons.tar.gz" -C "$B/bin" \
    chrono_initd chrono_beacon chrono_cyclictest chrono_remoted chrono_audiod chrono_installerd

# 4. Stage RootFS & SquashFS
R="$B/rootfs"
for d in bin sbin usr/bin usr/sbin usr/local/bin usr/lib usr/lib/ssh usr/share/udhcpc lib lib64 etc/ssh etc/chrono var/log var/empty var/rec run tmp proc sys dev root/.ssh; do
    mkdir -p "$R/$d"
done
chmod 0700 "$R/root" "$R/root/.ssh"
chmod 1777 "$R/tmp"
ln -sfn /run "$R/var/run"

cp -f /bin/busybox.static "$R/bin/busybox"
chmod 0755 "$R/bin/busybox"
for app in sh ash ls cp mv rm mkdir rmdir ln cat echo grep awk sed head tail cut tr wc sort uniq \
           ps pidof top free df du mount umount dmesg uname hostname ip ping wget nc chmod chown kill killall \
           sleep usleep sync poweroff reboot tar gzip zcat sha256sum md5sum dd env which touch date \
           seq id whoami stat readlink dirname basename find xargs udhcpc stty clear vi less \
           sysctl mdev taskset nice renice chrt ionice fuser lsof lsmod chroot losetup; do
    ln -sf /bin/busybox "$R/bin/${app}"
done

cp -f "$B/bin/chrono_initd"      "$R/sbin/chrono_initd"
cp -f "$B/bin/chrono_remoted"    "$R/usr/sbin/chrono_remoted"
cp -f "$B/bin/chrono_audiod"     "$R/usr/sbin/chrono_audiod"
cp -f "$B/bin/chrono_installerd" "$R/usr/sbin/chrono_installerd"
cp -f "$B/bin/chrono_beacon"     "$R/usr/local/bin/chrono_beacon"
cp -f "$B/bin/chrono_cyclictest" "$R/usr/local/bin/chrono_cyclictest"
cp -f /work/scripts/chrono_factory_install.sh "$R/usr/sbin/chrono_factory_install"
chmod 0755 "$R/sbin/chrono_initd" "$R/usr/sbin/"* "$R/usr/local/bin/"*

copy_deps() {
    [ -x "$1" ] || return 0
    cp -fL "$1" "$R/$2"
    chmod 0755 "$R/$2"
    lddtree -l "$1" 2>/dev/null | while read -r lib; do
        [ -n "$lib" ] && [ "$lib" != "$1" ] && [ -e "$lib" ] || continue
        case "$lib" in /lib/*|/usr/lib/*) mkdir -p "$R$(dirname "$lib")"; cp -fL "$lib" "$R$lib";; esac
    done
}
for pair in \
    "/usr/sbin/sshd usr/sbin/sshd" "/usr/bin/ssh-keygen usr/bin/ssh-keygen" "/usr/bin/scp usr/bin/scp" \
    "/usr/lib/ssh/sshd-session usr/lib/ssh/sshd-session" "/usr/lib/ssh/sshd-auth usr/lib/ssh/sshd-auth" \
    "/usr/lib/ssh/sftp-server usr/lib/ssh/sftp-server" "/sbin/ip sbin/ip" "/sbin/tc sbin/tc" \
    "/usr/sbin/ethtool usr/sbin/ethtool" "/usr/bin/wg usr/bin/wg" "/usr/bin/grub-editenv usr/bin/grub-editenv" \
    "/sbin/sfdisk sbin/sfdisk" "/usr/sbin/partx sbin/partx" "/sbin/mkfs.vfat sbin/mkfs.vfat" \
    "/sbin/mkfs.ext4 sbin/mkfs.ext4" "/sbin/mkfs.xfs sbin/mkfs.xfs" "/usr/bin/lsblk usr/bin/lsblk" \
    "/usr/bin/lscpu usr/bin/lscpu" "/usr/sbin/nvme usr/sbin/nvme" "/usr/bin/lspci usr/bin/lspci" \
    "/usr/bin/sensors usr/bin/sensors" "/usr/sbin/dmidecode usr/sbin/dmidecode" "/sbin/blkid sbin/blkid" \
    "/bin/mount bin/mount" "/bin/umount bin/umount" "/usr/bin/taskset usr/bin/taskset" "/usr/bin/chrt usr/bin/chrt" \
    "/usr/bin/curl usr/bin/curl"; do
    set -- $pair
    copy_deps "$1" "$2"
done
mkdir -p "$R/etc/ssl/certs"
cp -fL /etc/ssl/certs/ca-certificates.crt "$R/etc/ssl/certs/ca-certificates.crt" 2>/dev/null || true

printf "root:x:0:0:ChronoOS Root:/root:/bin/sh\nsshd:x:22:22:SSH:/var/empty:/sbin/nologin\n" > "$R/etc/passwd"
printf "root:x:0:root\nsshd:x:22:\n" > "$R/etc/group"
printf "127.0.0.1 localhost chrono-os\n" > "$R/etc/hosts"
printf "chrono-os\n" > "$R/etc/hostname"
printf "NAME=\"ChronoOS\"\nVERSION=\"%s\"\nID=chronoos\n" "$VERSION_FULL" > "$R/etc/os-release"
printf "Port 22\nPermitRootLogin prohibit-password\nPubkeyAuthentication yes\nPasswordAuthentication no\nUseDNS no\nSubsystem sftp /usr/lib/ssh/sftp-server\n" > "$R/etc/ssh/sshd_config"
cat << '\''DHCP'\'' > "$R/usr/share/udhcpc/default.script"
#!/bin/sh
case "$1" in
    deconfig) ip addr flush dev "$interface" 2>/dev/null || true ;;
    bound|renew)
        ip addr replace "${ip}/${mask}" dev "$interface"
        [ -n "${router:-}" ] && ip route replace default via "${router%% *}" dev "$interface"
        if [ -n "${dns:-}" ]; then : > /etc/resolv.conf; for d in $dns; do echo "nameserver $d" >> /etc/resolv.conf; done; fi
        ;;
esac
DHCP
chmod 0755 "$R/usr/share/udhcpc/default.script"

mksquashfs "$R" "$OUT/rootfs.squashfs" -comp zstd -Xcompression-level 15 -b 262144 -noappend -quiet

# 5. initramfs-chrono.img (intel-ucode + amd-ucode + toram/installer init)
I="$B/initrd"
mkdir -p "$I/bin" "$I/dev" "$I/proc" "$I/sys" "$I/mnt/slot" "$I/toram" "$I/newroot"
cp -f /bin/busybox.static "$I/bin/busybox"
chmod 0755 "$I/bin/busybox"
for app in sh mount umount mkdir cp cat grep sed cut sha256sum switch_root sleep echo ls mdev losetup blkid; do
    ln -sf /bin/busybox "$I/bin/${app}"
done
cat << '\''INIT'\'' > "$I/init"
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc; mount -t sysfs sysfs /sys; mount -t devtmpfs devtmpfs /dev
SLOT="A"; LIVE_RAM=0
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
    DEV_PART="/dev/nvme0n1p2"; [ "$SLOT" = "B" ] && DEV_PART="/dev/nvme0n1p3"
    i=0; while [ ! -b "$DEV_PART" ] && [ "$i" -lt 40 ]; do sleep 0.1; i=$((i + 1)); done
    mount -t ext4 -o ro "$DEV_PART" /mnt/slot || exec /bin/sh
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
mount --move /proc /newroot/proc; mount --move /sys /newroot/sys; mount --move /dev /newroot/dev
exec switch_root /newroot /sbin/chrono_initd
INIT
chmod 0755 "$I/init"
(cd "$I" && find . -print0 | cpio --null -ov --format=newc 2>/dev/null | gzip -9 > "$B/initrd_body.cpio.gz")
UC=""
[ -f /boot/intel-ucode.img ] && UC="$UC /boot/intel-ucode.img"
[ -f /boot/amd-ucode.img ]   && UC="$UC /boot/amd-ucode.img"
cat $UC "$B/initrd_body.cpio.gz" > "$OUT/initramfs-chrono.img"
'

(cd "$OUT_DIR" && sha256sum vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs > manifest.sha256)

# ------------------------------------------------------------------------------
# Step 4: Pack Signed OTA Capsule (.ota) & Ed25519 Release Manifest (chrono_release.manifest)
# ------------------------------------------------------------------------------
echo "=== [3/5] Packing Ed25519-Signed OTA Capsule & Release Manifest ==="
python3 scripts/pack_ota.py \
    --key "${KEY_DIR}/chrono_ota_signing.key" \
    --pub "${KEY_DIR}/chrono_ota_signing.pub" \
    --release-dir "$OUT_DIR" \
    --version "$VERSION_FULL" \
    --version-short "$VERSION" \
    --out "${OUT_DIR}/chrono_os_v${VERSION}.ota" \
    --manifest-out "${OUT_DIR}/chrono_release.manifest"
cp -f "${OUT_DIR}/chrono_os_v${VERSION}.ota" "${OUT_DIR}/chrono_os.ota"

# ------------------------------------------------------------------------------
# Step 5: Build Hybrid UEFI + Legacy BIOS Bootable Live-ISO (grub-mkrescue / xorriso)
# ------------------------------------------------------------------------------
echo "=== [4/5] Building Hybrid UEFI + Legacy BIOS Live-ISO ==="
ISO_ROOT="${WORK_DIR}/iso_root"
PAY_ROOT="${WORK_DIR}/iso_payload"
rm -rf "$ISO_ROOT" "$PAY_ROOT"
mkdir -p "${ISO_ROOT}/boot/grub" "${PAY_ROOT}/chrono_factory_media"

# Build standalone UEFI BOOTX64.EFI for installed systems
grub-mkstandalone -O x86_64-efi \
    -o "${PAY_ROOT}/chrono_factory_media/BOOTX64.EFI" \
    "boot/grub/grub.cfg=/dev/null" 2>/dev/null || true

cp -f "${OUT_DIR}/vmlinuz-chrono-rt"       "${PAY_ROOT}/chrono_factory_media/"
cp -f "${OUT_DIR}/initramfs-chrono.img"    "${PAY_ROOT}/chrono_factory_media/"
cp -f "${OUT_DIR}/rootfs.squashfs"         "${PAY_ROOT}/chrono_factory_media/"
cp -f "${OUT_DIR}/manifest.sha256"         "${PAY_ROOT}/chrono_factory_media/"
cp -f "${OUT_DIR}/chrono_release.manifest" "${PAY_ROOT}/chrono_factory_media/"

(cd "$PAY_ROOT" && find chrono_factory_media -print0 | cpio --null -ov --format=newc 2>/dev/null > "${WORK_DIR}/iso_payload.cpio")
cat "${OUT_DIR}/initramfs-chrono.img" "${WORK_DIR}/iso_payload.cpio" > "${ISO_ROOT}/boot/initramfs-installer.img"
cp -f "${OUT_DIR}/vmlinuz-chrono-rt"       "${ISO_ROOT}/boot/vmlinuz-chrono-rt"
cp -f "${OUT_DIR}/initramfs-chrono.img"    "${ISO_ROOT}/boot/initramfs-chrono.img"
cp -f "${OUT_DIR}/rootfs.squashfs"         "${ISO_ROOT}/boot/rootfs.squashfs"
cp -f "${OUT_DIR}/chrono_release.manifest" "${ISO_ROOT}/boot/chrono_release.manifest"

cat << EOF > "${ISO_ROOT}/boot/grub/grub.cfg"
set timeout=5
set default=0

menuentry "ChronoOS v${VERSION} - Visual Installer (Local GUI + LAN Web :8080)" {
    linux /boot/vmlinuz-chrono-rt chrono.mode=installer chrono.live=1 pcie_aspm=off console=tty0
    initrd /boot/initramfs-installer.img
}

menuentry "ChronoOS v${VERSION} - Live RAM Stagebox Trial (No Disk Changes)" {
    linux /boot/vmlinuz-chrono-rt chrono.live=1 nosmt pcie_aspm=off processor.max_cstate=1 intel_idle.max_cstate=0 tsc=reliable clocksource=tsc nomodeset quiet loglevel=3 console=tty0
    initrd /boot/initramfs-installer.img
}
EOF

ISO_VER="${OUT_DIR}/chrono_os_v${VERSION}_installer.iso"
ISO_LATEST="${OUT_DIR}/chrono_os_installer.iso"
grub-mkrescue -o "$ISO_VER" "$ISO_ROOT" -- -volid "CHRONO_OS_V${VERSION//./_}"
cp -f "$ISO_VER" "$ISO_LATEST"

echo "=== [5/5] Verifying Hybrid El Torito ISO Catalog & Building Factory Image ==="
xorriso -indev "$ISO_VER" -report_el_torito as_mkisofs
if [ -f "${PAY_ROOT}/chrono_factory_media/BOOTX64.EFI" ]; then
    # Also produce standalone 96 MiB FAT32 Factory Image
    touch "${WORK_DIR}/ipxe_stub.efi"
    python3 scripts/build_factory_image.py \
        --release-dir "$OUT_DIR" \
        --efi-grub "${PAY_ROOT}/chrono_factory_media/BOOTX64.EFI" \
        --ipxe "${WORK_DIR}/ipxe_stub.efi" \
        --out "${OUT_DIR}/chrono_os_v${VERSION}_factory.img"
fi

ls -lh "$OUT_DIR"
