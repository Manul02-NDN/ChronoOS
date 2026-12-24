#!/bin/sh
# ==============================================================================
# ChronoOS Phase-0B Comprehensive Read-Only Hardware, PCIe, ECC, NVMe & BIOS Audit
# Target: Huananzhi X99-QD4 + Intel Xeon E5-2670 v3 + 64 GB DDR4 ECC + NVMe
#
# STRICT SAFETY INVARIANTS:
#   - Executes strictly in 64 GB RAM (/tmp).
#   - NEVER mounts, formats, or writes a single byte to /dev/nvme* or SATA/USB disks.
#   - Reads SPI BIOS flash TWICE in strict Read-Only mode (flashrom -p internal -r)
#     and cross-verifies identical SHA-256 digests (NEVER uses -w or -E!).
# ==============================================================================
set -u

REPORT="/tmp/xeon_hardware_passport.txt"
BIOS_PASS1="/tmp/bios_pass1.rom"
BIOS_PASS2="/tmp/bios_pass2.rom"
BIOS_ROM="/tmp/huananzhi_x99_qd4_bios_backup.rom"

# Install offline cached diagnostic packages from /opt/chrono/pkgs if not yet installed
if [ -d /opt/chrono/pkgs ]; then
    REPO_ARG=""
    [ -d /media/chrono_ram/apks ] && REPO_ARG="--repository /media/chrono_ram/apks"
    apk add --force-non-repository --allow-untrusted --no-network $REPO_ARG /opt/chrono/pkgs/*.apk >/dev/null 2>&1 || \
        apk add --allow-untrusted --no-network $REPO_ARG /opt/chrono/pkgs/*.apk >/dev/null 2>&1 || true
fi

section() {
    printf '\n================================================================================\n'
    printf '## %s\n' "$1"
    printf '================================================================================\n'
}

{
    printf 'CHRONO-OS PHASE-0B HARDWARE PASSPORT (VENTOY RAM-EMBEDDED EDITION)\n'
    printf 'Timestamp (UTC): %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    printf 'Hostname       : %s\n' "$(hostname)"
    printf 'Kernel         : %s\n' "$(uname -a)"
    printf 'Kernel Cmdline : %s\n' "$(cat /proc/cmdline)"
    printf 'RAM Mounts     :\n'
    df -h / /media/chrono_ram 2>/dev/null || df -h /

    # 1. CPU Microcode, Hyper-Threading, Frequency Governors, C-States & Thermal
    section "1. CPU MICROCODE, SMT/HT, FREQUENCY GOVERNORS, C-STATES & TEMPERATURES"
    if command -v lscpu >/dev/null 2>&1; then
        lscpu
    else
        grep -E 'processor|vendor_id|cpu family|model|model name|stepping|microcode|cpu MHz|cache size|physical id|siblings|core id|cpu cores|flags' /proc/cpuinfo | head -n 60
    fi
    printf '\n--- Microcode, SMT & Isolation Sysfs ---\n'
    grep -m1 'microcode' /proc/cpuinfo || true
    for f in /sys/devices/system/cpu/smt/active /sys/devices/system/cpu/smt/control \
             /sys/devices/system/cpu/isolated /sys/devices/system/cpu/nohz_full \
             /sys/devices/system/cpu/cpufreq/policy0/scaling_driver \
             /sys/devices/system/cpu/cpufreq/policy0/scaling_governor \
             /sys/devices/system/cpu/cpufreq/policy0/cpuinfo_min_freq \
             /sys/devices/system/cpu/cpufreq/policy0/cpuinfo_max_freq \
             /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq; do
        [ -r "$f" ] && printf '%s = %s\n' "$f" "$(cat "$f" 2>/dev/null)"
    done

    printf '\n--- Active CPUIdle C-States (CPU0) ---\n'
    if [ -d /sys/devices/system/cpu/cpu0/cpuidle ]; then
        for st in /sys/devices/system/cpu/cpu0/cpuidle/state*; do
            [ -d "$st" ] || continue
            printf '  %-8s name=%-10s desc=%-18s latency=%-5s residency=%-6s disable=%s usage=%s\n' \
                "$(basename "$st")" \
                "$(cat "$st/name" 2>/dev/null)" \
                "$(cat "$st/desc" 2>/dev/null)" \
                "$(cat "$st/latency" 2>/dev/null)" \
                "$(cat "$st/residency" 2>/dev/null)" \
                "$(cat "$st/disable" 2>/dev/null)" \
                "$(cat "$st/usage" 2>/dev/null)"
        done
    else
        printf '  [INFO] No cpuidle states directory exposed.\n'
    fi

    printf '\n--- Package & Core Thermal Sensors ---\n'
    modprobe coretemp >/dev/null 2>&1 || true
    if command -v sensors >/dev/null 2>&1; then
        sensors 2>&1 || true
    fi
    for hw in /sys/class/hwmon/hwmon*; do
        [ -d "$hw" ] || continue
        printf 'hwmon %s (%s):\n' "$(basename "$hw")" "$(cat "$hw/name" 2>/dev/null)"
        for tin in "$hw"/temp*_input; do
            [ -r "$tin" ] || continue
            lbl_f="${tin%_input}_label"
            lbl="$(cat "$lbl_f" 2>/dev/null || basename "$tin")"
            val="$(cat "$tin" 2>/dev/null)"
            printf '  %-18s: %s mC\n' "$lbl" "$val"
        done
    done

    # 2. 64 GB DDR4 Memory Topology, NUMA/Snoop Mode & sb_edac ECC Verification
    section "2. 64 GB DDR4 ECC-REG MEMORY, NUMA/SNOOP & sb_edac VERIFICATION"
    free -h
    printf '\n--- NUMA Nodes & Haswell-EP Uncore IMC/HomeAgent ---\n'
    for nd in /sys/devices/system/node/node*; do
        [ -d "$nd" ] || continue
        printf '%s: cpulist=%s meminfo_MemTotal=%s\n' \
            "$(basename "$nd")" \
            "$(cat "$nd/cpulist" 2>/dev/null)" \
            "$(grep -m1 MemTotal "$nd/meminfo" 2>/dev/null)"
    done
    if command -v lspci >/dev/null 2>&1; then
        lspci -nn | grep -iE 'Integrated Memory Controller|Home Agent|System Address Decoder|QPI|PCU' || true
    fi

    printf '\n--- EDAC (sb_edac) Real-Time ECC Status ---\n'
    modprobe sb_edac >/dev/null 2>&1 || true
    dmesg | grep -iE 'EDAC|sb_edac|ECC' | tail -n 35 || true
    if [ -d /sys/devices/system/edac/mc ]; then
        for mc in /sys/devices/system/edac/mc/mc*; do
            [ -d "$mc" ] || continue
            printf 'EDAC Memory Controller: %s (name=%s)\n' \
                "$(basename "$mc")" "$(cat "$mc/mc_name" 2>/dev/null)"
            for attr in size_mb ce_count ue_count ce_noinfo_count ue_noinfo_count sdram_scrub_rate; do
                [ -r "$mc/$attr" ] && printf '  %-18s: %s\n' "$attr" "$(cat "$mc/$attr" 2>/dev/null)"
            done
            for dimm in "$mc"/dimm* "$mc"/csrow*; do
                [ -d "$dimm" ] || continue
                printf '  [%s] label=%s size=%s edac_mode=%s mem_type=%s dev_type=%s\n' \
                    "$(basename "$dimm")" \
                    "$(cat "$dimm/dimm_label" 2>/dev/null || cat "$dimm/ch0_dimm_label" 2>/dev/null)" \
                    "$(cat "$dimm/size" 2>/dev/null || cat "$dimm/size_mb" 2>/dev/null)" \
                    "$(cat "$dimm/dimm_edac_mode" 2>/dev/null || cat "$dimm/edac_mode" 2>/dev/null)" \
                    "$(cat "$dimm/dimm_mem_type" 2>/dev/null || cat "$dimm/mem_type" 2>/dev/null)" \
                    "$(cat "$dimm/dimm_dev_type" 2>/dev/null)"
            done
        done
    fi
    if command -v dmidecode >/dev/null 2>&1; then
        printf '\n--- SMBIOS Memory Array (Type 16) & Installed DIMMs (Type 17) ---\n'
        dmidecode -t 16
        dmidecode -t 17
    fi

    # 3. Motherboard DMI, Exact PCH PCI ID, PCIe Tree, IOMMU/VT-d & Watchdogs
    section "3. PCH CHIPSET PCI ID, PCIe LANE TOPOLOGY, IOMMU/VT-d & WATCHDOGS"
    if command -v dmidecode >/dev/null 2>&1; then
        dmidecode -t bios -t system -t baseboard
    fi
    if command -v lspci >/dev/null 2>&1; then
        printf '\n--- Exact PCH LPC/ISA, SATA, USB & SMBus PCI IDs (00:1f.* / 00:14.* / 00:1a.* / 00:1d.*) ---\n'
        lspci -nnv -s 00:1f.
        lspci -nn | sort
        printf '\n--- Full PCIe Bus & Root-Port Topology Tree ---\n'
        lspci -tvnn
        printf '\n--- Detailed PCIe Link Capabilities & Negotiated Width/Speed (LnkCap vs LnkSta) ---\n'
        lspci -vvnn | awk '
            /^[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-9]/ { dev=$0; printed=0 }
            /LnkCap:|LnkSta:|Slot #|Physical Slot|Kernel driver in use:|Kernel modules:/ {
                if (!printed) { print "\n" dev; printed=1 }
                print "  " $0
            }
        '
    fi

    printf '\n--- IOMMU / Intel VT-d & ACPI DMAR Check ---\n'
    if [ -e /sys/firmware/acpi/tables/DMAR ]; then
        printf '[PRESENT] ACPI DMAR table exposed by BIOS (/sys/firmware/acpi/tables/DMAR, %s bytes)\n' \
            "$(wc -c < /sys/firmware/acpi/tables/DMAR 2>/dev/null)"
    else
        printf '[ABSENT] No ACPI DMAR table exposed (Intel VT-d currently Disabled in BIOS).\n'
    fi
    dmesg | grep -iE 'DMAR|IOMMU|VT-d' | head -n 40 || true
    if [ -d /sys/kernel/iommu_groups ] && [ -n "$(ls -A /sys/kernel/iommu_groups 2>/dev/null)" ]; then
        for g in $(ls /sys/kernel/iommu_groups | sort -n); do
            printf 'IOMMU Group %s:\n' "$g"
            for d in /sys/kernel/iommu_groups/"$g"/devices/*; do
                bdf="$(basename "$d")"
                printf '  %s\n' "$(lspci -nns "$bdf" 2>/dev/null || echo "$bdf")"
            done
        done
    else
        printf '[INFO] 0 active IOMMU groups in current kernel run.\n'
    fi

    printf '\n--- Hardware Watchdog Audit (iTCO_wdt & SuperIO WDTs) ---\n'
    for wmod in iTCO_vendor_support iTCO_wdt it87_wdt w83627ehf f71808e_wdt nct6775; do
        modprobe "$wmod" >/dev/null 2>&1 || true
    done
    dmesg | grep -iE 'iTCO|watchdog|wdt|tco|it87|w83627|nct6775|f718' | tail -n 35 || true
    for wd in /sys/class/watchdog/watchdog*; do
        [ -e "$wd" ] || continue
        printf 'Watchdog Device: %s\n' "$(basename "$wd")"
        for attr in identity state status timeout min_timeout max_timeout nowayout bootstatus; do
            [ -r "$wd/$attr" ] && printf '  %-15s: %s\n' "$attr" "$(cat "$wd/$attr" 2>/dev/null)"
        done
    done

    # 4. Realtek RTL8111/8168 Revision, Queues, PTP Timestamping & ALSA Audio Cards
    section "4. REALTEK RTL8111/8168 NIC REVISION, QUEUES, PTP & ALSA AUDIO CARDS"
    dmesg | grep -iE 'r8169|rtl81|eth0|enp' || true
    ip addr show
    for iface_path in /sys/class/net/*; do
        iface="$(basename "$iface_path")"
        [ "$iface" = "lo" ] && continue
        printf '\n--- Interface: %s ---\n' "$iface"
        if command -v ethtool >/dev/null 2>&1; then
            printf '[Driver & Firmware]\n'
            ethtool -i "$iface" 2>&1 || true
            printf '[Multi-Queue Channels]\n'
            ethtool -l "$iface" 2>&1 || true
            printf '[Ring Sizes]\n'
            ethtool -g "$iface" 2>&1 || true
            printf '[PTP / Hardware & Software Timestamping]\n'
            ethtool -T "$iface" 2>&1 || true
            printf '[Interrupt Coalescing]\n'
            ethtool -c "$iface" 2>&1 || true
        fi
    done
    printf '\n--- NIC, NVMe & xHCI Interrupt Vectors (/proc/interrupts) ---\n'
    grep -iE 'CPU0|eth|enp|r8169|nvme|xhci|snd|hda' /proc/interrupts || true

    printf '\n--- ALSA Sound Cards (/proc/asound/cards) ---\n'
    modprobe snd_hda_intel >/dev/null 2>&1 || true
    modprobe snd_usb_audio >/dev/null 2>&1 || true
    sleep 1
    if [ -r /proc/asound/cards ]; then
        cat /proc/asound/cards
        cat /proc/asound/pcm 2>/dev/null || true
    else
        printf '[INFO] /proc/asound/cards not populated.\n'
    fi

    # 5. Strict Read-Only Internal NVMe SSD Audit (Partitions, SMART, Wear)
    section "5. INTERNAL NVMe SSD AUDIT (STRICT READ-ONLY: SMART & PARTITIONS)"
    printf '--- Active Mounts Check (Verifying 0 mounts on /dev/nvme*) ---\n'
    mount | grep -E 'nvme|sd' || printf 'Clean: zero internal disks mounted!\n'
    printf '\n--- lsblk Block Topology ---\n'
    if command -v lsblk >/dev/null 2>&1; then
        lsblk -o NAME,SIZE,TYPE,RO,RM,FSTYPE,LABEL,PARTLABEL,UUID,MOUNTPOINT,MODEL
    else
        cat /proc/partitions
    fi
    printf '\n--- Read-Only Partition Table Inspection (fdisk -l /dev/nvme*) ---\n'
    for nvdev in /dev/nvme*n1; do
        [ -b "$nvdev" ] || continue
        fdisk -l "$nvdev" 2>&1 || true
        blkid "$nvdev"* 2>&1 || true
    done
    printf '\n--- NVMe Controller Identification & SMART Health Log ---\n'
    for nvctrl in /dev/nvme[0-9]; do
        [ -c "$nvctrl" ] || continue
        if command -v nvme >/dev/null 2>&1; then
            nvme id-ctrl "$nvctrl" 2>&1 | head -n 45 || true
            nvme smart-log "$nvctrl" 2>&1 || true
        fi
        if command -v smartctl >/dev/null 2>&1; then
            smartctl -a "$nvctrl" 2>&1 || true
        fi
    done

    # 6. GPU Passive Framebuffer Verification
    section "6. GPU PASSIVE FRAMEBUFFER ISOLATION (RTX 3050 efifb/simpledrm)"
    lsmod | grep -iE 'nouveau|nvidia|drm|fb' || printf 'Clean: zero nouveau/nvidia modules loaded.\n'
    for fb in /sys/class/graphics/fb*; do
        [ -e "$fb" ] || continue
        printf 'Framebuffer %s: name=%s\n' "$(basename "$fb")" "$(cat "$fb/name" 2>/dev/null)"
    done

    # 7. Strict Read-Only Dual-Pass SPI BIOS Dump & Protection Registers
    section "7. STRICT READ-ONLY DUAL-PASS SPI BIOS DUMP & LOCK REGISTERS"
    if command -v setpci >/dev/null 2>&1; then
        BIOS_CNTL_HEX="$(setpci -s 00:1f.0 dc.b 2>/dev/null || echo unknown)"
        printf 'PCH LPC 00:1f.0 BIOS_CNTL (offset 0xDC) = 0x%s\n' "$BIOS_CNTL_HEX"
        if [ "$BIOS_CNTL_HEX" != "unknown" ]; then
            VAL=$((0x$BIOS_CNTL_HEX))
            printf '  bit0 BIOSWE  (Write Enable)     = %d\n' "$(( (VAL >> 0) & 1 ))"
            printf '  bit1 BLE     (BIOS Lock Enable) = %d\n' "$(( (VAL >> 1) & 1 ))"
            printf '  bit5 SMM_BWP (SMM Write Prot)   = %d\n' "$(( (VAL >> 5) & 1 ))"
        fi
    fi

    if command -v flashrom >/dev/null 2>&1; then
        # Release lpc_ich / iTCO_wdt exclusive IORESOURCE_BUSY claim on 0xfed1c000 RCRB
        # so CONFIG_IO_STRICT_DEVMEM allows strictly Read-Only SPI flash mapping via /dev/mem
        modprobe -r iTCO_wdt iTCO_vendor_support lpc_ich >/dev/null 2>&1 || true
        rm -f "$BIOS_PASS1" "$BIOS_PASS2" "$BIOS_ROM"
        printf '\n--- Pass 1: flashrom -p internal -r %s ---\n' "$BIOS_PASS1"
        FLASH_ARGS="-p internal"
        if ! flashrom -p internal -r "$BIOS_PASS1" 2>&1; then
            printf '[INFO] Full SPI flash read restricted (likely Intel ME region lock); retrying BIOS IFD region only (--ifd -i bios)...\n'
            FLASH_ARGS="-p internal --ifd -i bios"
            flashrom -p internal --ifd -i bios -r "$BIOS_PASS1" 2>&1 || true
        fi

        if [ -f "$BIOS_PASS1" ]; then
            printf '\n--- Pass 2: flashrom %s -r %s ---\n' "$FLASH_ARGS" "$BIOS_PASS2"
            flashrom $FLASH_ARGS -r "$BIOS_PASS2" 2>&1 || true
        fi

        if [ -f "$BIOS_PASS1" ] && [ -f "$BIOS_PASS2" ]; then
            H1="$(sha256sum "$BIOS_PASS1" | awk '{print $1}')"
            H2="$(sha256sum "$BIOS_PASS2" | awk '{print $1}')"
            printf 'Pass 1 SHA-256: %s\n' "$H1"
            printf 'Pass 2 SHA-256: %s\n' "$H2"
            if [ "$H1" = "$H2" ]; then
                mv "$BIOS_PASS1" "$BIOS_ROM"
                rm -f "$BIOS_PASS2"
                printf '[PASS] Dual-pass Read-Only BIOS SPI dump BIT-EXACT match! Saved to %s (%s bytes)\n' \
                    "$BIOS_ROM" "$(wc -c < "$BIOS_ROM")"
            else
                printf '[FAIL] SHA-256 mismatch between Pass 1 and Pass 2 SPI reads!\n'
            fi
        else
            printf '[WARN] BIOS binary dump could not be completed in Read-Only mode; probe verbose chip/lock info:\n'
            flashrom -p internal -V 2>&1 | grep -iE 'Found|chip|flash|PR0|FLOCKDN|HSFS|BIOS_CNTL|lock|region|descriptor' | head -n 60 || true
        fi
        # Re-bind lpc_ich and iTCO_wdt hardware watchdog driver after Read-Only SPI dump
        modprobe lpc_ich iTCO_wdt >/dev/null 2>&1 || true
    else
        printf '[WARN] flashrom binary not found.\n'
    fi

    # 8. Baseline Scheduling Jitter Benchmark (Idle + Cores 0-1 Load)
    section "8. BASELINE RT SCHEDULING JITTER (BEFORE BIOS TUNING & PREEMPT_RT)"
    if [ ! -x /usr/local/bin/chrono_cyclictest ] && command -v tcc >/dev/null 2>&1 && [ -f /opt/chrono/src/chrono_cyclictest.c ]; then
        tcc -O2 -lpthread /opt/chrono/src/chrono_cyclictest.c -o /usr/local/bin/chrono_cyclictest || true
    fi

    if [ -x /usr/local/bin/chrono_cyclictest ]; then
        printf '--- [8A] 10-Second Idle Baseline (SCHED_FIFO 95, step 250 us) ---\n'
        /usr/local/bin/chrono_cyclictest -d 10 -p 95 -i 250 2>&1

        printf '\n--- [8B] 30-Second Baseline WITH Synthetic Control-Plane Load on Cores 0-1 ---\n'
        taskset -c 0 sha256sum /dev/zero >/dev/null 2>&1 &
        LOAD_PID0=$!
        taskset -c 1 sha256sum /dev/zero >/dev/null 2>&1 &
        LOAD_PID1=$!
        /usr/local/bin/chrono_cyclictest -d 30 -p 95 -i 250 2>&1
        kill "$LOAD_PID0" "$LOAD_PID1" 2>/dev/null || true
        wait "$LOAD_PID0" "$LOAD_PID1" 2>/dev/null || true
    else
        printf '[WARN] chrono_cyclictest binary unavailable.\n'
    fi

    printf '\n=== END OF CHRONO-OS PHASE-0B HARDWARE PASSPORT ===\n'
} >"$REPORT" 2>&1

cat "$REPORT"
