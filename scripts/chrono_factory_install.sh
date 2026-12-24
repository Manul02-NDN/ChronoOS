#!/bin/sh
# ==============================================================================
# ChronoOS v1.0.0-certified Offline Bare-Metal Factory Installer
# Usage: chrono_factory_install --target /dev/nvme0n1 --yes [--payload /toram/factory_payload]
# Partitions target NVMe/SSD into:
#   p1: 512 MiB FAT32 CHRONO_EFI (UEFI GRUB A/B + safe ipxe.efi)
#   p2: 2048 MiB ext4 CHRONO_A   (Slot A: v1.0.0-certified)
#   p3: 2048 MiB ext4 CHRONO_B   (Slot B: v1.0.0-certified)
#   p4: 1024 MiB ext4 CHRONO_CFG (Persistent /etc/chrono)
#   p5: Remainder XFS CHRONO_REC (4K-aligned RF64 Blackbox)
# ==============================================================================
set -eu

TARGET=""
CONFIRM=0
PAYLOAD_DIR="/toram/factory_payload"

while [ $# -gt 0 ]; do
    case "$1" in
        --target)  TARGET="${2:-}"; shift 2 ;;
        --yes)     CONFIRM=1; shift ;;
        --payload) PAYLOAD_DIR="${2:-}"; shift 2 ;;
        *)         echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$TARGET" ] || [ "$CONFIRM" -ne 1 ]; then
    echo "Usage: chrono_factory_install --target /dev/nvme0n1 --yes [--payload DIR]" >&2
    exit 2
fi
if [ ! -b "$TARGET" ]; then
    echo "[FATAL] Target block device not found: $TARGET" >&2
    exit 1
fi
for f in vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs manifest.sha256; do
    if [ ! -f "${PAYLOAD_DIR}/${f}" ]; then
        echo "[FATAL] Missing payload file: ${PAYLOAD_DIR}/${f}" >&2
        exit 1
    fi
done

# Determine partition suffix (nvme0n1 -> p1, sda -> 1)
PART_PRE="$TARGET"
case "$TARGET" in
    *nvme*|*mmcblk*|*loop*) PART_PRE="${TARGET}p" ;;
esac

echo "=== [ChronoOS Factory Install v1.0.0-certified] Partitioning ${TARGET} ==="
umount "${PART_PRE}"* 2>/dev/null || true
sfdisk --wipe always "$TARGET" << 'EOF'
label: gpt
unit: sectors
size=1048576, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="CHRONO_EFI"
size=4194304, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_A"
size=4194304, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_B"
size=2097152, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_CFG"
type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_REC"
EOF
sleep 1

mkfs.vfat -F 32 -n CHRONO_EFI "${PART_PRE}1" >/dev/null
mkfs.ext4 -F -q -L CHRONO_A   "${PART_PRE}2"
mkfs.ext4 -F -q -L CHRONO_B   "${PART_PRE}3"
mkfs.ext4 -F -q -L CHRONO_CFG "${PART_PRE}4"
mkfs.xfs  -f -q -L CHRONO_REC "${PART_PRE}5"

MNT="/tmp/chrono_factory_mnt"
mkdir -p "$MNT"

# 1. Populate CHRONO_EFI
mount "${PART_PRE}1" "$MNT"
mkdir -p "${MNT}/EFI/BOOT" "${MNT}/boot/grub"
[ -f "${PAYLOAD_DIR}/BOOTX64.EFI" ] && cp -f "${PAYLOAD_DIR}/BOOTX64.EFI" "${MNT}/EFI/BOOT/BOOTX64.EFI"
[ -f "${PAYLOAD_DIR}/ipxe.efi" ]    && cp -f "${PAYLOAD_DIR}/ipxe.efi"    "${MNT}/EFI/BOOT/ipxe.efi"
grub-editenv "${MNT}/boot/grub/grubenv" create
grub-editenv "${MNT}/boot/grub/grubenv" set active_slot=A boot_ok=1 boot_tries=0
cat << 'EOF' > "${MNT}/boot/grub/grub.cfg"
set timeout=3
set default=0
set kargs="nosmt pcie_aspm=off intremap=no_x2apic_optout processor.max_cstate=1 intel_idle.max_cstate=0 isolcpus=managed_irq,domain,2-11 nohz_full=2-11 rcu_nocbs=2-11 irqaffinity=0-1 tsc=reliable clocksource=tsc nmi_watchdog=0 nosoftlockup audit=0 nomodeset console=tty0"

if [ -f ($root)/boot/grub/grubenv ]; then
    load_env
fi
set boot_slot="${active_slot}"
if [ -z "${boot_slot}" ]; then set boot_slot="A"; fi
if [ "${boot_tries}" = "1" -a -n "${try_slot}" ]; then
    set boot_slot="${try_slot}"
    set boot_tries="0"
    save_env boot_tries
    set trial_arg="chrono.trial=1"
else
    set trial_arg="chrono.trial=0"
fi

menuentry "ChronoOS v1.0.0-certified (Active Slot ${boot_slot})" {
    if [ "${boot_slot}" = "B" ]; then
        search --no-floppy --label --set=sroot CHRONO_B
    else
        search --no-floppy --label --set=sroot CHRONO_A
    fi
    linux ($sroot)/vmlinuz-chrono-rt ${kargs} chrono.slot=${boot_slot} ${trial_arg}
    initrd ($sroot)/initramfs-chrono.img
}
menuentry "ChronoOS iPXE Safe Netboot (X99-QD4 Safe)" {
    chainloader /EFI/BOOT/ipxe.efi
}
EOF
sync
umount "$MNT"

# 2. Populate both Slot A & Slot B with SHA-256 verification
for sinfo in "A:${PART_PRE}2" "B:${PART_PRE}3"; do
    sname="${sinfo%%:*}"
    sdev="${sinfo#*:}"
    mount "$sdev" "$MNT"
    cp -f "${PAYLOAD_DIR}/vmlinuz-chrono-rt" "${PAYLOAD_DIR}/initramfs-chrono.img" \
          "${PAYLOAD_DIR}/rootfs.squashfs" "${PAYLOAD_DIR}/manifest.sha256" "$MNT/"
    printf "SLOT=%s\nVERSION=1.0.0-certified\n" "$sname" > "${MNT}/slot.info"
    (cd "$MNT" && sha256sum -c manifest.sha256)
    sync
    umount "$MNT"
    echo "[OK] Verified Slot ${sname} (${sdev})"
done

echo "=== [ChronoOS Factory Install] COMPLETE! Remove USB and reboot into ChronoOS v1.0.0-certified. ==="
