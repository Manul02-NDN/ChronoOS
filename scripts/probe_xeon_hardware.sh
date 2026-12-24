#!/bin/sh
# ==============================================================================
# ChronoOS Phase-0 Hardware Passport Collector (Read-Only RAM Execution)
# Target: Huananzhi X99-QD4 + Intel Xeon E5-2670 v3 + 64 GB DDR4 ECC + NVMe
#
# SAFETY GUARANTEE:
#   - Runs strictly in RAM (/tmp).
#   - NEVER mounts, formats, or writes a single byte to /dev/nvme* or SATA disks.
#   - Uses flashrom strictly in Read-Only mode (-r) to archive BIOS SPI flash.
# ==============================================================================
set -u

REPORT="/tmp/xeon_hardware_passport.txt"
BIOS_ROM="/tmp/huananzhi_x99_qd4_bios_backup.rom"

# Install offline cached diagnostic packages from /opt/chrono/pkgs if not yet installed
if [ -d /opt/chrono/pkgs ]; then
    apk add --allow-untrusted --no-network /opt/chrono/pkgs/*.apk >/dev/null 2>&1 || true
fi

section() {
    printf '\n================================================================================\n'
    printf '## %s\n' "$1"
    printf '================================================================================\n'
}

{
    printf 'CHRONO-OS PHASE-0 HARDWARE PASSPORT\n'
    printf 'Timestamp (UTC): %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    printf 'Hostname       : %s\n' "$(hostname)"
    printf 'Kernel         : %s\n' "$(uname -a)"
    printf 'Kernel Cmdline : %s\n' "$(cat /proc/cmdline)"

    # 1. CPU, SMT, Microcode & Cache Topology
    section "1. CPU & CACHE TOPOLOGY (Xeon Haswell-EP)"
    if command -v lscpu >/dev/null 2>&1; then
        lscpu
    else
        grep -E 'processor|vendor_id|cpu family|model|model name|stepping|microcode|cpu MHz|cache size|physical id|siblings|core id|cpu cores|flags' /proc/cpuinfo | head -n 60
    fi
    printf '\n--- Kernel Vulnerabilities & SMT State ---\n'
    for f in /sys/devices/system/cpu/smt/active /sys/devices/system/cpu/smt/control /sys/devices/system/cpu/isolated /sys/devices/system/cpu/nohz_full; do
        [ -r "$f" ] && printf '%s = %s\n' "$f" "$(cat "$f")"
    done
    for f in /sys/devices/system/cpu/cpu0/cache/index*/size /sys/devices/system/cpu/cpu0/cache/index*/level; do
        [ -r "$f" ] && printf '%s : %s\n' "$f" "$(cat "$f")"
    done

    # 2. DMI / SMBIOS & PCH Chipset Revision
    section "2. MOTHERBOARD, BIOS & INTEL PCH CHIPSET REVISION"
    if command -v dmidecode >/dev/null 2>&1; then
        dmidecode -t bios -t system -t baseboard
    else
        for d in /sys/class/dmi/id/board_* /sys/class/dmi/id/bios_* /sys/class/dmi/id/product_*; do
            [ -r "$d" ] && printf '%s: %s\n' "$(basename "$d")" "$(cat "$d" 2>/dev/null)"
        done
    fi
    printf '\n--- PCH LPC/ISA Bridge, SMBus, SATA & USB Controllers ---\n'
    if command -v lspci >/dev/null 2>&1; then
        lspci -nnv -s 00:1f.
        lspci -nn | grep -iE 'bridge|sata|usb|smbus|ethernet|nvme|vga|audio'
    fi

    # 3. PCIe Lane Topology (CPU Root Ports vs PCH Root Ports) & Link Width/Speed
    section "3. PCIe LANE TOPOLOGY (CPU vs PCH) & LINK WIDTH/SPEED"
    if command -v lspci >/dev/null 2>&1; then
        printf '--- PCIe Bus Tree ---\n'
        lspci -tvnn
        printf '\n--- Detailed PCIe Link Capabilities (LnkCap vs LnkSta) ---\n'
        lspci -vvnn | awk '
            /^[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-9]/ { dev=$0; printed=0 }
            /LnkCap:|LnkSta:|Kernel driver in use:|Kernel modules:/ {
                if (!printed) { print "\n" dev; printed=1 }
                print "  " $0
            }
        '
    else
        printf '[WARN] lspci not available; listing /sys/bus/pci/devices:\n'
        for d in /sys/bus/pci/devices/*; do
            printf '%s vendor=%s device=%s max_speed=%s cur_speed=%s width=x%s\n' \
                "$(basename "$d")" \
                "$(cat "$d/vendor" 2>/dev/null)" \
                "$(cat "$d/device" 2>/dev/null)" \
                "$(cat "$d/max_link_speed" 2>/dev/null)" \
                "$(cat "$d/current_link_speed" 2>/dev/null)" \
                "$(cat "$d/current_link_width" 2>/dev/null)"
        done
    fi

    # 4. IOMMU / Intel VT-d Groups
    section "4. IOMMU / INTEL VT-d ISOLATION GROUPS"
    dmesg | grep -iE 'DMAR|IOMMU|VT-d' | head -n 40 || true
    if [ -d /sys/kernel/iommu_groups ] && [ -n "$(ls -A /sys/kernel/iommu_groups 2>/dev/null)" ]; then
        for g in $(ls /sys/kernel/iommu_groups | sort -n); do
            printf 'IOMMU Group %s:\n' "$g"
            for d in /sys/kernel/iommu_groups/"$g"/devices/*; do
                bdf="$(basename "$d")"
                if command -v lspci >/dev/null 2>&1; then
                    printf '  %s\n' "$(lspci -nns "$bdf")"
                else
                    printf '  %s\n' "$bdf"
                fi
            done
        done
    else
        printf '[INFO] No active IOMMU groups populated (check BIOS Intel VT-d setting or kernel intel_iommu=on iommu=pt).\n'
    fi

    # 5. Read-Only NVMe & Block Storage Audit
    section "5. BLOCK STORAGE & NVMe SSD AUDIT (STRICT READ-ONLY)"
    printf '--- Mounted Filesystems Verification (Ensuring 0 NVMe mounts) ---\n'
    mount | grep -E 'nvme|sd' || true
    printf '\n--- lsblk -f Topology ---\n'
    if command -v lsblk >/dev/null 2>&1; then
        lsblk -f -o NAME,FSTYPE,FSVER,LABEL,UUID,SIZE,RO,RM,TYPE,MOUNTPOINTS,MODEL
    else
        cat /proc/partitions
    fi
    printf '\n--- NVMe Controller Sysfs Metadata ---\n'
    for nv in /sys/class/nvme/nvme*; do
        [ -e "$nv" ] || continue
        printf 'Controller: %s\n' "$(basename "$nv")"
        for attr in model serial firmware_rev state transport numa_node queue_count; do
            [ -r "$nv/$attr" ] && printf '  %-15s: %s\n' "$attr" "$(cat "$nv/$attr")"
        done
    done

    # 6. Network Interfaces, RTL8111 Queues, Interrupts & PTP Timestamping
    section "6. NETWORK CONTROLLERS (RTL8111 / GbE QUEUES, IRQs & PTP TIMESTAMPING)"
    ip -d addr show
    for iface_path in /sys/class/net/*; do
        iface="$(basename "$iface_path")"
        [ "$iface" = "lo" ] && continue
        printf '\n--- Interface: %s ---\n' "$iface"
        if command -v ethtool >/dev/null 2>&1; then
            printf '[Driver Info]\n'
            ethtool -i "$iface" 2>&1 || true
            printf '[Channels / Multi-Queue]\n'
            ethtool -l "$iface" 2>&1 || true
            printf '[Hardware / Software Timestamping & PTP]\n'
            ethtool -T "$iface" 2>&1 || true
            printf '[Interrupt Coalescing]\n'
            ethtool -c "$iface" 2>&1 || true
        fi
    done
    printf '\n--- Active NIC & NVMe Interrupt Vectors (/proc/interrupts) ---\n'
    grep -iE 'eth|enp|r8169|nvme|xhci|timer' /proc/interrupts || true

    # 7. Hardware Watchdog (iTCO_wdt) Verification
    section "7. HARDWARE WATCHDOG (iTCO_wdt) CAPABILITY CHECK"
    modprobe iTCO_wdt >/dev/null 2>&1 || true
    dmesg | grep -iE 'iTCO|watchdog|wdt' | tail -n 25 || true
    for wd in /sys/class/watchdog/watchdog*; do
        [ -e "$wd" ] || continue
        printf 'Watchdog Device: %s\n' "$(basename "$wd")"
        for attr in identity state status timeout min_timeout max_timeout nowayout bootstatus; do
            [ -r "$wd/$attr" ] && printf '  %-15s: %s\n' "$attr" "$(cat "$wd/$attr" 2>/dev/null)"
        done
    done

    # 8. 64 GB DDR4 ECC-REG Verification (sb_edac & SMBIOS Type 16/17)
    section "8. ECC-REG MEMORY VERIFICATION (64 GB DDR4 & sb_edac)"
    free -h
    modprobe sb_edac >/dev/null 2>&1 || true
    dmesg | grep -iE 'EDAC|sb_edac|ECC' | tail -n 30 || true
    if [ -d /sys/devices/system/edac/mc ]; then
        for mc in /sys/devices/system/edac/mc/mc*; do
            [ -d "$mc" ] || continue
            printf 'EDAC Memory Controller: %s (name=%s)\n' \
                "$(basename "$mc")" "$(cat "$mc/mc_name" 2>/dev/null)"
            for attr in size_mb ce_count ue_count ce_noinfo_count ue_noinfo_count; do
                [ -r "$mc/$attr" ] && printf '  %-18s: %s\n' "$attr" "$(cat "$mc/$attr" 2>/dev/null)"
            done
            for dimm in "$mc"/dimm* "$mc"/csrow*; do
                [ -d "$dimm" ] || continue
                printf '  [%s] label=%s size=%s edac_mode=%s mem_type=%s\n' \
                    "$(basename "$dimm")" \
                    "$(cat "$dimm/dimm_label" 2>/dev/null || cat "$dimm/ch0_dimm_label" 2>/dev/null)" \
                    "$(cat "$dimm/size" 2>/dev/null || cat "$dimm/size_mb" 2>/dev/null)" \
                    "$(cat "$dimm/dimm_edac_mode" 2>/dev/null || cat "$dimm/edac_mode" 2>/dev/null)" \
                    "$(cat "$dimm/dimm_mem_type" 2>/dev/null || cat "$dimm/mem_type" 2>/dev/null)"
            done
        done
    fi
    if command -v dmidecode >/dev/null 2>&1; then
        printf '\n--- SMBIOS Physical Memory Array & Installed DIMMs ---\n'
        dmidecode -t 16
        dmidecode -t 17 | grep -E 'Memory Device|Size:|Locator:|Type:|Speed:|Manufacturer:|Part Number:|Total Width:|Data Width:|Rank:' | grep -v 'No Module Installed'
    fi

    # 9. GPU Framebuffer Isolation Verification (RTX 3050 Passive efifb/simpledrm)
    section "9. GPU PASSIVE FRAMEBUFFER ISOLATION (NO NOUVEAU / NO NVIDIA)"
    lsmod | grep -iE 'nouveau|nvidia|drm|fb' || printf 'Clean: zero nouveau/nvidia modules loaded.\n'
    for fb in /sys/class/graphics/fb*; do
        [ -e "$fb" ] || continue
        printf 'Framebuffer %s: name=%s modes=%s\n' \
            "$(basename "$fb")" "$(cat "$fb/name" 2>/dev/null)" "$(cat "$fb/modes" 2>/dev/null)"
    done

    # 10. Safe Read-Only SPI BIOS Flash Backup via flashrom
    section "10. SAFE READ-ONLY BIOS SPI FLASH BACKUP (flashrom -p internal -r)"
    if command -v flashrom >/dev/null 2>&1; then
        rm -f "$BIOS_ROM"
        if flashrom -p internal -r "$BIOS_ROM" 2>&1; then
            printf '\n[PASS] BIOS SPI ROM read succeeded: %s\n' "$BIOS_ROM"
            ls -lh "$BIOS_ROM"
            sha256sum "$BIOS_ROM"
        else
            printf '\n[INFO] flashrom -p internal -r returned non-zero (chipset flash descriptor/PR0 lock may require --ifd -i bios or internal:laptop=force_I_want_a_brick avoidance). No write attempted.\n'
            if [ -f "$BIOS_ROM" ]; then
                ls -lh "$BIOS_ROM"
                sha256sum "$BIOS_ROM"
            fi
        fi
    else
        printf '[WARN] flashrom binary not installed in RAM environment.\n'
    fi

    # 11. Baseline 30-Second Scheduling Jitter Benchmark (cyclictest / chrono_cyclictest)
    section "11. BASELINE 30-SECOND SCHEDULING JITTER TEST (Stock LTS Kernel)"
    if command -v cyclictest >/dev/null 2>&1; then
        printf 'Running: cyclictest --mlockall --smp --priority=95 --interval=250 --distance=0 -D 30s -q\n'
        cyclictest --mlockall --smp --priority=95 --interval=250 --distance=0 -D 30s -q 2>&1
    elif [ -x /usr/local/bin/chrono_cyclictest ]; then
        printf 'Running sovereign ChronoOS RT profiler: /usr/local/bin/chrono_cyclictest -d 30 -p 95 -i 250\n'
        /usr/local/bin/chrono_cyclictest -d 30 -p 95 -i 250 2>&1
    elif command -v tcc >/dev/null 2>&1 && [ -f /opt/chrono/src/chrono_cyclictest.c ]; then
        tcc -O2 -lpthread /opt/chrono/src/chrono_cyclictest.c -o /tmp/chrono_cyclictest && \
            /tmp/chrono_cyclictest -d 30 -p 95 -i 250 2>&1
    else
        printf '[WARN] Neither cyclictest nor chrono_cyclictest binary found.\n'
    fi

    printf '\n=== END OF CHRONO-OS PHASE-0 HARDWARE PASSPORT ===\n'
} >"$REPORT" 2>&1

cat "$REPORT"
