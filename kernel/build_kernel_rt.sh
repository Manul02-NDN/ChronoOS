#!/bin/sh
# ==============================================================================
# ChronoOS Phase-1 Native Monolithic PREEMPT_RT Kernel Builder (64 GB Xeon RAM)
# Compiles Linux 6.12.123 LTS (PREEMPT_RT) inside /tmp/chrono_build (44G tmpfs)
# using all hardware threads of Xeon E5-2670 v3.
# ==============================================================================
set -eu

KERNEL_VER="6.12.123"
KERNEL_TAR="linux-${KERNEL_VER}.tar.xz"
KERNEL_URL="https://cdn.kernel.org/pub/linux/kernel/v6.x/${KERNEL_TAR}"
KERNEL_SHA256="392e4f76ff9c70efabf4dc6d35ed340934b8b8c58e1c02fe8e19c53d842d37d5"

BUILD_ROOT="/tmp/chrono_build"
FW_DIR="${BUILD_ROOT}/firmware"
OUT_DIR="${BUILD_ROOT}/out"
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
FRAG_CFG="${SCRIPT_DIR}/chrono_x99_rt.config"

echo "=== [ChronoOS Kernel Builder] Preparing 44 GiB RAM Build Arena ==="
mkdir -p "$BUILD_ROOT"
if ! mountpoint -q "$BUILD_ROOT"; then
    mount -t tmpfs -o size=44G,mode=0755 chrono_build "$BUILD_ROOT"
fi
mkdir -p "$FW_DIR/rtl_nic" "$OUT_DIR"

# 1. Ensure Alpine v3.25 online repositories + local RAM repository are active
if ! grep -q "dl-cdn.alpinelinux.org" /etc/apk/repositories 2>/dev/null; then
    cat << 'EOF' >> /etc/apk/repositories
https://dl-cdn.alpinelinux.org/alpine/v3.25/main
https://dl-cdn.alpinelinux.org/alpine/v3.25/community
EOF
fi

echo "=== [1/6] Installing Native Kernel & Appliance Build Toolchain in RAM ==="
if [ ! -x /usr/bin/gcc ] || [ ! -x /usr/bin/bc ] || [ ! -x /usr/bin/bison ] || [ ! -x /usr/bin/flex ]; then
apk update
apk add --no-cache \
    gcc g++ make bc bison flex perl patch diffutils findutils \
    musl-dev elfutils-dev openssl-dev linux-headers xz zstd tar gzip cpio \
    squashfs-tools grub grub-efi efibootmgr dosfstools e2fsprogs e2fsprogs-extra \
    xfsprogs util-linux util-linux-misc sfdisk parted blkid \
    intel-ucode wireguard-tools iproute2 ethtool busybox-static curl || \
apk add --force-non-repository \
    gcc g++ make bc bison flex perl patch diffutils findutils \
    musl-dev elfutils-dev openssl-dev linux-headers xz zstd tar gzip cpio \
    squashfs-tools grub grub-efi efibootmgr dosfstools e2fsprogs e2fsprogs-extra \
    xfsprogs util-linux util-linux-misc sfdisk parted blkid \
    intel-ucode wireguard-tools iproute2 ethtool busybox-static curl || [ -x /usr/bin/gcc ]
fi

# 2. Extract uncompressed firmware blobs for built-in CONFIG_EXTRA_FIRMWARE
echo "=== [2/6] Staging Built-In NIC Firmware (rtl_nic/rtl8168h-2.fw) ==="
if [ ! -f /lib/firmware/rtl_nic/rtl8168h-2.fw ] && [ ! -f /lib/firmware/rtl_nic/rtl8168h-2.fw.zst ]; then
    apk add --no-cache linux-firmware-rtl_nic || true
fi
if [ -f /lib/firmware/rtl_nic/rtl8168h-2.fw ]; then
    cp -f /lib/firmware/rtl_nic/rtl8168h-2.fw "$FW_DIR/rtl_nic/rtl8168h-2.fw"
elif [ -f /lib/firmware/rtl_nic/rtl8168h-2.fw.zst ]; then
    zstd -d -f /lib/firmware/rtl_nic/rtl8168h-2.fw.zst -o "$FW_DIR/rtl_nic/rtl8168h-2.fw"
else
    echo "[FATAL] Missing rtl8168h-2.fw in /lib/firmware/rtl_nic!" >&2
    exit 1
fi
ls -lh "$FW_DIR/rtl_nic/rtl8168h-2.fw"

# Check if optional Renesas uPD720201 external firmware exists (07:00.0 uses onboard SPI EEPROM, but log status)
if ls /lib/firmware/renesas_usb_fw.mem* >/dev/null 2>&1; then
    echo "[INFO] Found optional renesas_usb_fw.mem in /lib/firmware."
else
    echo "[INFO] Renesas uPD720201 (07:00.0) runs from onboard SPI ROM (no external renesas_usb_fw.mem needed)."
fi

# 3. Download and verify official Linux 6.12 LTS source tarball
cd "$BUILD_ROOT"
if [ ! -f "$KERNEL_TAR" ]; then
    echo "=== [3/6] Downloading Official Linux ${KERNEL_VER} LTS from cdn.kernel.org ==="
    curl -fL --retry 3 -o "$KERNEL_TAR" "$KERNEL_URL"
fi

echo "=== Verifying SHA-256 of ${KERNEL_TAR} ==="
ACTUAL_SHA="$(sha256sum "$KERNEL_TAR" | awk '{print $1}')"
if [ "$ACTUAL_SHA" != "$KERNEL_SHA256" ]; then
    echo "[FATAL] SHA-256 mismatch! Expected ${KERNEL_SHA256}, got ${ACTUAL_SHA}" >&2
    exit 1
fi
echo "[OK] SHA-256 verified: ${ACTUAL_SHA}"

if [ ! -d "linux-${KERNEL_VER}" ]; then
    echo "=== Extracting ${KERNEL_TAR} into ECC RAM ==="
    tar -xf "$KERNEL_TAR"
fi

# 4. Apply ChronoOS Hard-RT WireGuard Housekeeping CPU Isolation Patch & Configure Kconfig
cd "$BUILD_ROOT/linux-${KERNEL_VER}"

if ! grep -q "housekeeping_test_cpu" drivers/net/wireguard/queueing.h || \
   ! grep -q "sched/isolation.h" drivers/net/wireguard/queueing.h; then
    echo "=== Applying ChronoOS Hard-RT WireGuard Housekeeping Isolation Patch (drivers/net/wireguard/queueing.h) ==="
    tar -xf "../${KERNEL_TAR}" "linux-${KERNEL_VER}/drivers/net/wireguard/queueing.h" --strip-components=1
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
        print "\treturn cpu < nr_cpumask_bits &&";
        print "\t       cpumask_test_cpu(cpu, cpu_online_mask) &&";
        print "\t       housekeeping_test_cpu(cpu, HK_TYPE_DOMAIN);";
        print "}";
        print "";
        print "static inline int wg_cpumask_choose_online(int *stored_cpu, unsigned int id)";
        print "{";
        print "\tunsigned int cpu = *stored_cpu;";
        print "\tif (unlikely(!chrono_wg_cpu_allowed(cpu))) {";
        print "\t\tunsigned int hk_cnt = 0, b;";
        print "\t\tfor_each_online_cpu(b)";
        print "\t\t\tif (housekeeping_test_cpu(b, HK_TYPE_DOMAIN))";
        print "\t\t\t\t++hk_cnt;";
        print "\t\tif (unlikely(hk_cnt == 0)) {";
        print "\t\t\tcpu = cpumask_first(cpu_online_mask);";
        print "\t\t} else {";
        print "\t\t\tunsigned int target = id % hk_cnt, idx = 0;";
        print "\t\t\tfor_each_online_cpu(b) {";
        print "\t\t\t\tif (housekeeping_test_cpu(b, HK_TYPE_DOMAIN)) {";
        print "\t\t\t\t\tif (idx++ == target) {";
        print "\t\t\t\t\t\tcpu = b;";
        print "\t\t\t\t\t\tbreak;";
        print "\t\t\t\t\t}";
        print "\t\t\t\t}";
        print "\t\t\t}";
        print "\t\t}";
        print "\t\t*stored_cpu = cpu;";
        print "\t}";
        print "\treturn cpu;";
        print "}";
        next;
    }
    /^static inline int wg_cpumask_next_online\(/ {
        skip_fn = 1;
        print "static inline int wg_cpumask_next_online(int *next)";
        print "{";
        print "\tint cpu = *next, tries;";
        print "\tif (unlikely(cpu < 0 || cpu >= (int)nr_cpumask_bits))";
        print "\t\tcpu = cpumask_first(cpu_online_mask);";
        print "\tfor (tries = 0; tries < (int)nr_cpumask_bits && !chrono_wg_cpu_allowed(cpu); ++tries) {";
        print "\t\tcpu = cpumask_next(cpu, cpu_online_mask);";
        print "\t\tif (cpu >= (int)nr_cpumask_bits)";
        print "\t\t\tcpu = cpumask_first(cpu_online_mask);";
        print "\t}";
        print "\tif (unlikely(!cpumask_test_cpu(cpu, cpu_online_mask)))";
        print "\t\tcpu = cpumask_first(cpu_online_mask);";
        print "\t*next = cpumask_next(cpu, cpu_online_mask);";
        print "\tif (*next >= (int)nr_cpumask_bits)";
        print "\t\t*next = cpumask_first(cpu_online_mask);";
        print "\treturn cpu;";
        print "}";
        next;
    }
    skip_fn {
        if (/^}$/) skip_fn = 0;
        next;
    }
    { print }
    ' drivers/net/wireguard/queueing.h > drivers/net/wireguard/queueing.h.chrono && \
    mv -f drivers/net/wireguard/queueing.h.chrono drivers/net/wireguard/queueing.h
    grep -q "sched/isolation.h" drivers/net/wireguard/queueing.h
    grep -q "static inline bool chrono_wg_cpu_allowed" drivers/net/wireguard/queueing.h
fi

if [ ! -f .config ] || ! grep -q "^CONFIG_SND_ALOOP=y$" .config; then
echo "=== [4/6] Configuring Monolithic PREEMPT_RT Kernel for Huananzhi X99-QD4 ==="
make x86_64_defconfig
KCONFIG_CONFIG=.config ./scripts/kconfig/merge_config.sh -m .config "$FRAG_CFG"

# Explicitly enforce PREEMPT_RT and disable conflicting preemption/GPU/HDMI symbols via scripts/config
./scripts/config \
    --enable EXPERT \
    --disable PREEMPT_NONE \
    --disable PREEMPT_VOLUNTARY \
    --disable PREEMPT \
    --disable PREEMPT_DYNAMIC \
    --enable PREEMPT_RT \
    --enable HZ_1000 \
    --set-val HZ 1000 \
    --disable NO_HZ_IDLE \
    --enable NO_HZ_FULL \
    --enable RCU_NOCB_CPU \
    --enable HIGH_RES_TIMERS \
    --enable IRQ_FORCED_THREADING \
    --enable EDAC \
    --enable EDAC_SBRIDGE \
    --enable SENSORS_CORETEMP \
    --enable SENSORS_NCT6775 \
    --enable LPC_ICH \
    --enable ITCO_WDT \
    --enable ITCO_VENDOR_SUPPORT \
    --enable BLK_DEV_NVME \
    --enable SQUASHFS \
    --enable SQUASHFS_ZSTD \
    --enable OVERLAY_FS \
    --enable TMPFS \
    --enable BLK_DEV_LOOP \
    --enable EXT4_FS \
    --enable XFS_FS \
    --enable VFAT_FS \
    --enable EFI_STUB \
    --enable SYSFB_SIMPLEFB \
    --enable DRM_SIMPLEDRM \
    --enable FB_EFI \
    --disable DRM_NOUVEAU \
    --enable R8169 \
    --set-str EXTRA_FIRMWARE "rtl_nic/rtl8168h-2.fw" \
    --set-str EXTRA_FIRMWARE_DIR "${FW_DIR}" \
    --enable IGB \
    --enable IGC \
    --enable IXGBE \
    --enable E1000E \
    --enable WIREGUARD \
    --enable VETH \
    --enable TUN \
    --enable USB_NET_DRIVERS \
    --enable USB_USBNET \
    --enable USB_NET_CDCETHER \
    --enable USB_NET_CDC_NCM \
    --enable USB_NET_RNDIS_HOST \
    --enable USB_IPHETH \
    --enable PTP_1588_CLOCK \
    --enable NET_SCH_ETF \
    --enable NET_SCH_FQ \
    --enable NET_SCH_NETEM \
    --enable SOUND \
    --enable SND \
    --enable SND_HRTIMER \
    --enable SND_RAWMIDI \
    --enable SND_DRIVERS \
    --enable SND_ALOOP \
    --enable SND_USB_AUDIO \
    --enable SND_HDA_INTEL \
    --enable SND_HDA_CODEC_REALTEK \
    --disable SND_HDA_CODEC_HDMI \
    --disable DEBUG_INFO \
    --disable DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT \
    --disable DEBUG_INFO_DWARF4 \
    --disable DEBUG_INFO_DWARF5

make olddefconfig
fi

echo "=== Validating Mandatory Kconfig Invariants ==="
for sym in \
    CONFIG_PREEMPT_RT=y \
    CONFIG_HZ_1000=y \
    CONFIG_NO_HZ_FULL=y \
    CONFIG_RCU_NOCB_CPU=y \
    CONFIG_HIGH_RES_TIMERS=y \
    CONFIG_IRQ_FORCED_THREADING=y \
    CONFIG_MICROCODE=y \
    CONFIG_EDAC_SBRIDGE=y \
    CONFIG_SENSORS_CORETEMP=y \
    CONFIG_SENSORS_NCT6775=y \
    CONFIG_LPC_ICH=y \
    CONFIG_ITCO_WDT=y \
    CONFIG_BLK_DEV_NVME=y \
    CONFIG_SQUASHFS=y \
    CONFIG_SQUASHFS_ZSTD=y \
    CONFIG_OVERLAY_FS=y \
    CONFIG_EXT4_FS=y \
    CONFIG_XFS_FS=y \
    CONFIG_VFAT_FS=y \
    CONFIG_EFI_STUB=y \
    CONFIG_DRM_SIMPLEDRM=y \
    CONFIG_R8169=y \
    CONFIG_WIREGUARD=y \
    CONFIG_VETH=y \
    CONFIG_USB_USBNET=y \
    CONFIG_USB_NET_CDCETHER=y \
    CONFIG_USB_NET_RNDIS_HOST=y \
    CONFIG_USB_IPHETH=y \
    CONFIG_PTP_1588_CLOCK=y \
    CONFIG_NET_SCH_ETF=y \
    CONFIG_NET_SCH_FQ=y \
    CONFIG_NET_SCH_NETEM=y \
    CONFIG_SND_ALOOP=y \
    CONFIG_SND_RAWMIDI=y \
    CONFIG_SND_USB_AUDIO=y \
    CONFIG_SND_HDA_INTEL=y \
    CONFIG_SND_HDA_CODEC_REALTEK=y
do
    if ! grep -q "^${sym}$" .config; then
        echo "[FATAL] Required Kconfig symbol missing or not =y: ${sym}" >&2
        grep "${sym%%=*}" .config || true
        exit 1
    fi
done

for disabled_sym in CONFIG_DRM_NOUVEAU CONFIG_SND_HDA_CODEC_HDMI; do
    if grep -q "^${disabled_sym}=[ym]$" .config; then
        echo "[FATAL] Forbidden Kconfig symbol remained enabled: ${disabled_sym}" >&2
        exit 1
    fi
done
echo "[OK] All 32 Hard-RT, Hardware, WireGuard, Storage, and Audio Kconfig invariants verified!"

# 5. Compile monolithic bzImage across all 12 Xeon physical cores (round-robin taskset bypasses isolcpus during build!)
NCORES="$(nproc)"
mkdir -p /tmp/chrono_cc_wrap
cat << EOF > /tmp/chrono_cc_wrap/gcc
#!/bin/sh
exec /usr/bin/taskset -c "\$(( \$\$ % ${NCORES} ))" /usr/bin/gcc "\$@"
EOF
chmod 0755 /tmp/chrono_cc_wrap/gcc

JOBS="$(( NCORES * 2 ))"
echo "=== [5/6] Compiling Linux ${KERNEL_VER}-chrono-rt with 12-core distributed make -j${JOBS} ==="
T_START="$(date +%s)"
PATH="/tmp/chrono_cc_wrap:${PATH}" make -j"$JOBS" bzImage
T_END="$(date +%s)"
rm -rf /tmp/chrono_cc_wrap
echo "[OK] Kernel compilation completed in $((T_END - T_START)) seconds!"

# 6. Export kernel image, resolved config, and release string
cp -f arch/x86/boot/bzImage "$OUT_DIR/vmlinuz-chrono-rt"
cp -f .config "$OUT_DIR/chrono_x99_rt.resolved.config"
make -s kernelrelease > "$OUT_DIR/kernel.release"

echo "=== [6/6] Built Monolithic ChronoOS PREEMPT_RT Kernel ==="
echo "  Release : $(cat "$OUT_DIR/kernel.release")"
ls -lh "$OUT_DIR/vmlinuz-chrono-rt"
sha256sum "$OUT_DIR/vmlinuz-chrono-rt"
