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
apk update
apk add --force-non-repository \
    gcc g++ make bc bison flex perl patch diffutils findutils \
    musl-dev elfutils-dev openssl-dev linux-headers xz zstd tar gzip cpio \
    squashfs-tools grub grub-efi efibootmgr dosfstools e2fsprogs e2fsprogs-extra \
    xfsprogs util-linux util-linux-misc sfdisk parted blkid \
    intel-ucode wireguard-tools iproute2 ethtool busybox-static curl || [ -x /usr/bin/gcc ]

# 2. Extract uncompressed firmware blobs for built-in CONFIG_EXTRA_FIRMWARE
echo "=== [2/6] Staging Built-In NIC Firmware (rtl_nic/rtl8168h-2.fw) ==="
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

# 4. Merge x86_64_defconfig + chrono_x99_rt.config and assert critical RT invariants
cd "$BUILD_ROOT/linux-${KERNEL_VER}"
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
    --enable PTP_1588_CLOCK \
    --enable NET_SCH_ETF \
    --enable NET_SCH_FQ \
    --enable NET_SCH_NETEM \
    --enable SOUND \
    --enable SND \
    --enable SND_HRTIMER \
    --enable SND_USB_AUDIO \
    --enable SND_HDA_INTEL \
    --enable SND_HDA_CODEC_REALTEK \
    --disable SND_HDA_CODEC_HDMI \
    --disable DEBUG_INFO \
    --disable DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT \
    --disable DEBUG_INFO_DWARF4 \
    --disable DEBUG_INFO_DWARF5

make olddefconfig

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
    CONFIG_PTP_1588_CLOCK=y \
    CONFIG_NET_SCH_ETF=y \
    CONFIG_NET_SCH_FQ=y \
    CONFIG_NET_SCH_NETEM=y \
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

# 5. Compile monolithic bzImage across all 24 Xeon hardware threads
JOBS="$(nproc)"
echo "=== [5/6] Compiling Linux ${KERNEL_VER}-chrono-rt with make -j${JOBS} ==="
T_START="$(date +%s)"
make -j"$JOBS" bzImage
T_END="$(date +%s)"
echo "[OK] Kernel compilation completed in $((T_END - T_START)) seconds!"

# 6. Export kernel image, resolved config, and release string
cp -f arch/x86/boot/bzImage "$OUT_DIR/vmlinuz-chrono-rt"
cp -f .config "$OUT_DIR/chrono_x99_rt.resolved.config"
make -s kernelrelease > "$OUT_DIR/kernel.release"

echo "=== [6/6] Built Monolithic ChronoOS PREEMPT_RT Kernel ==="
echo "  Release : $(cat "$OUT_DIR/kernel.release")"
ls -lh "$OUT_DIR/vmlinuz-chrono-rt"
sha256sum "$OUT_DIR/vmlinuz-chrono-rt"
