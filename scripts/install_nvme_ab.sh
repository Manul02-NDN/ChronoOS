#!/bin/sh
# ==============================================================================
# ChronoOS Phase-1 Atomic A/B + Safe iPXE NVMe Installer (scripts/install_nvme_ab.sh)
# Target Drive: /dev/nvme0n1 (WALRAM 512G on Huananzhi X99-QD4)
#
# SAFETY GATE:
#   Requires explicit --confirm-wipe-nvme flag so it can NEVER be invoked accidentally.
#
# Partition Layout (GPT, 1 MiB / 4K aligned):
#   1. nvme0n1p1 :  512 MiB  FAT32  LABEL=CHRONO_EFI (BOOTX64.EFI + ipxe.efi + A/B grubenv)
#   2. nvme0n1p2 : 2048 MiB  ext4   LABEL=CHRONO_A   (Slot A: ChronoOS Core v0.1.0)
#   3. nvme0n1p3 : 2048 MiB  ext4   LABEL=CHRONO_B   (Slot B: Identical Standby Copy)
#   4. nvme0n1p4 : 1024 MiB  ext4   LABEL=CHRONO_CFG (/etc/chrono persistent keys & config)
#   5. nvme0n1p5 : ~471 GiB  XFS    LABEL=CHRONO_REC (4K-aligned RF64 Poly-WAV Blackbox)
# ==============================================================================
set -eu

if [ "${1:-}" != "--confirm-wipe-nvme" ]; then
    echo "[SAFETY BLOCK] Refusing to partition /dev/nvme0n1 without explicit '--confirm-wipe-nvme' argument!" >&2
    exit 1
fi

NVME_DISK="/dev/nvme0n1"
RELEASE_DIR="${2:-/tmp/chrono_build/release}"
AUTH_KEY_FILE="${3:-/tmp/chrono_phase1_src/authorized_keys}"

if [ ! -b "$NVME_DISK" ]; then
    echo "[FATAL] Block device ${NVME_DISK} not found!" >&2
    exit 1
fi

for req in vmlinuz-chrono-rt initramfs-chrono.img rootfs.squashfs BOOTX64.EFI ipxe.efi manifest.sha256; do
    if [ ! -f "${RELEASE_DIR}/${req}" ]; then
        echo "[FATAL] Missing release artifact: ${RELEASE_DIR}/${req}" >&2
        exit 1
    fi
done

# Ensure no partitions on /dev/nvme0n1 are mounted
for mp in $(awk '$1 ~ /^\/dev\/nvme0n1/ {print $2}' /proc/mounts); do
    umount "$mp"
done

echo "=== [1/5] Partitioning ${NVME_DISK} (GPT: EFI + Slot A + Slot B + CFG + XFS Blackbox) ==="
wipefs -a "$NVME_DISK"

sfdisk --wipe always --wipe-partitions always "$NVME_DISK" << 'EOF'
label: gpt
unit: sectors
first-lba: 2048

start=2048,     size=1048576,  type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="CHRONO_EFI"
start=1050624,  size=4194304,  type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_A"
start=5244928,  size=4194304,  type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_B"
start=9439232,  size=2097152,  type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_CFG"
start=11536384,                type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, name="CHRONO_REC"
EOF

partx -u "$NVME_DISK" 2>/dev/null || blockdev --rereadpt "$NVME_DISK" 2>/dev/null || true
mdev -s 2>/dev/null || true
sleep 1

echo "=== [2/5] Formatting Filesystems (FAT32 ESP, ext4 Slots A/B/CFG, 4K XFS CHRONO_REC) ==="
mkfs.vfat -F 32 -n CHRONO_EFI "${NVME_DISK}p1"
mkfs.ext4 -F -L CHRONO_A -m 0 "${NVME_DISK}p2"
mkfs.ext4 -F -L CHRONO_B -m 0 "${NVME_DISK}p3"
mkfs.ext4 -F -L CHRONO_CFG -m 1 "${NVME_DISK}p4"
mkfs.xfs -f -m metadir=0 -i exchange=0 -b size=4096 -s size=512 -L CHRONO_REC "${NVME_DISK}p5"

echo "=== [3/5] Populating Slot A (CHRONO_A) & Standby Slot B (CHRONO_B) ==="
mkdir -p /mnt/inst_efi /mnt/inst_a /mnt/inst_b /mnt/inst_cfg

for slot_pair in "p2:/mnt/inst_a:A" "p3:/mnt/inst_b:B"; do
    part_sfx="$(printf '%s' "$slot_pair" | cut -d: -f1)"
    mnt_dir="$(printf '%s' "$slot_pair" | cut -d: -f2)"
    slot_id="$(printf '%s' "$slot_pair" | cut -d: -f3)"

    mount -t ext4 "${NVME_DISK}${part_sfx}" "$mnt_dir"
    cp -f "${RELEASE_DIR}/vmlinuz-chrono-rt" "$mnt_dir/vmlinuz-chrono-rt"
    cp -f "${RELEASE_DIR}/initramfs-chrono.img" "$mnt_dir/initramfs-chrono.img"
    cp -f "${RELEASE_DIR}/rootfs.squashfs" "$mnt_dir/rootfs.squashfs"
    cp -f "${RELEASE_DIR}/manifest.sha256" "$mnt_dir/manifest.sha256"
    echo "SLOT=${slot_id}" > "$mnt_dir/slot.info"
    grep -E 'vmlinuz-chrono-rt|initramfs-chrono.img|rootfs.squashfs' "$mnt_dir/manifest.sha256" > /tmp/slot_verify.sha256
    ( cd "$mnt_dir" && sha256sum -c /tmp/slot_verify.sha256 )
    rm -f /tmp/slot_verify.sha256
    sync
    umount "$mnt_dir"
    echo "[OK] Verified Slot ${slot_id} (${NVME_DISK}${part_sfx})"
done

echo "=== [4/5] Provisioning Persistent /etc/chrono (CHRONO_CFG) ==="
mount -t ext4 "${NVME_DISK}p4" /mnt/inst_cfg
mkdir -p /mnt/inst_cfg/ssh /mnt/inst_cfg/wireguard /mnt/inst_cfg/network
chmod 0700 /mnt/inst_cfg/ssh /mnt/inst_cfg/wireguard
echo "chrono-os" > /mnt/inst_cfg/hostname
if [ -f "$AUTH_KEY_FILE" ]; then
    cp -f "$AUTH_KEY_FILE" /mnt/inst_cfg/ssh/authorized_keys
    chmod 0600 /mnt/inst_cfg/ssh/authorized_keys
fi
# Persist current SSH host keys so known_hosts remains stable across reboots
if ls /etc/ssh/ssh_host_* >/dev/null 2>&1; then
    cp -f /etc/ssh/ssh_host_* /mnt/inst_cfg/ssh/
    chmod 0600 /mnt/inst_cfg/ssh/ssh_host_*_key
fi
sync
umount /mnt/inst_cfg

echo "=== [5/5] Installing UEFI A/B Bootloader + Safe Local iPXE on CHRONO_EFI ==="
mount -t vfat "${NVME_DISK}p1" /mnt/inst_efi
mkdir -p /mnt/inst_efi/EFI/BOOT /mnt/inst_efi/boot/grub

cp -f "${RELEASE_DIR}/BOOTX64.EFI" /mnt/inst_efi/EFI/BOOT/BOOTX64.EFI
cp -f "${RELEASE_DIR}/ipxe.efi" /mnt/inst_efi/EFI/BOOT/ipxe.efi

cat << 'EOF' > /mnt/inst_efi/boot/grub/grub.cfg
set timeout=2
set default=0

if [ -s $prefix/grubenv ]; then
    load_env
fi

if [ -z "$active_slot" ]; then
    set active_slot="A"
fi

set boot_slot="$active_slot"
set extra_chrono_args=""

if [ -n "$try_slot" ]; then
    if [ "$boot_tries" = "1" ]; then
        set boot_tries="0"
        save_env boot_tries
        set boot_slot="$try_slot"
        set extra_chrono_args="chrono.trial=1"
        if [ "$simulate_fault" = "1" ]; then
            set extra_chrono_args="chrono.trial=1 chrono.simulate_fault=1"
        fi
    else
        # Trial slot did not commit boot_ok=1 (or iTCO_wdt reset fired) -> automatic rollback!
        set last_rollback_from="$try_slot"
        set try_slot=""
        set simulate_fault=""
        set boot_tries="0"
        save_env try_slot simulate_fault boot_tries last_rollback_from
        set boot_slot="$active_slot"
    fi
fi

set RT_CMDLINE="nosmt pcie_aspm=off nvme_core.io_queues=2 intremap=no_x2apic_optout processor.max_cstate=1 intel_idle.max_cstate=0 isolcpus=managed_irq,domain,2-11 nohz_full=2-11 rcu_nocbs=2-11 irqaffinity=0-1 tsc=reliable clocksource=tsc nmi_watchdog=0 nosoftlockup audit=0 nomodeset snd_hda_intel.enable=1,0 console=tty0"

menuentry "ChronoOS Core v0.1.0 PREEMPT_RT (Auto A/B — Current: Slot ${boot_slot})" {
    search --no-floppy --set=slotroot --label "CHRONO_${boot_slot}"
    linux ($slotroot)/vmlinuz-chrono-rt ${RT_CMDLINE} chrono.slot=${boot_slot} ${extra_chrono_args}
    initrd ($slotroot)/initramfs-chrono.img
}

menuentry "ChronoOS Core v0.1.0 — Force Slot A (CHRONO_A)" {
    search --no-floppy --set=slotroot --label CHRONO_A
    linux ($slotroot)/vmlinuz-chrono-rt ${RT_CMDLINE} chrono.slot=A
    initrd ($slotroot)/initramfs-chrono.img
}

menuentry "ChronoOS Core v0.1.0 — Force Slot B (CHRONO_B)" {
    search --no-floppy --set=slotroot --label CHRONO_B
    linux ($slotroot)/vmlinuz-chrono-rt ${RT_CMDLINE} chrono.slot=B
    initrd ($slotroot)/initramfs-chrono.img
}

menuentry "iPXE Safe Netboot (Local \EFI\BOOT\ipxe.efi — Huananzhi X99-QD4 Safe)" {
    search --no-floppy --set=efiroot --label CHRONO_EFI
    chainloader ($efiroot)/EFI/BOOT/ipxe.efi
}
EOF

grub-editenv /mnt/inst_efi/boot/grub/grubenv create
grub-editenv /mnt/inst_efi/boot/grub/grubenv set active_slot=A boot_ok=1 boot_tries=0

# Register ChronoOS UEFI Boot Entry in NVRAM if efivarfs is writable (fallback \EFI\BOOT\BOOTX64.EFI always works too)
if command -v efibootmgr >/dev/null 2>&1; then
    mount -t efivarfs efivarfs /sys/firmware/efi/efivars 2>/dev/null || true
    efibootmgr -c -d "$NVME_DISK" -p 1 -L "ChronoOS RT Appliance" -l '\EFI\BOOT\BOOTX64.EFI' >/dev/null 2>&1 || true
fi

sync
umount /mnt/inst_efi
sync

echo "=== [SUCCESS] ChronoOS Core v0.1.0 Installed to ${NVME_DISK} (Slot A + Slot B + iPXE + XFS Blackbox) ==="
lsblk -o NAME,SIZE,TYPE,FSTYPE,LABEL,PARTLABEL "$NVME_DISK"
