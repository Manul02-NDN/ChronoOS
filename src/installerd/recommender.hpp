/*
 * ChronoOS Adaptive Per-Step Hardware Recommendation Engine
 * Clean-Room C++20 Header (0 external dependencies, 0 GPL/LGPL).
 * Generates tailored CPU core isolation maps, RAM/Pre-Roll/SFZ budgets,
 * disk partitioning schemes, kernel boot flags, and Ukrainian explanations.
 */
#ifndef CHRONO_RECOMMENDER_HPP
#define CHRONO_RECOMMENDER_HPP

#include "hw_analyzer.hpp"
#include "chrono/system_profile.hpp"

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

namespace chrono::installer {

struct StepRecommendation {
    std::string level;     /* OPTIMAL | RECOMMENDED | WARNING */
    std::string reason_ua;
};

struct RecommendationPlan {
    int  readiness_score = 90; /* 0..100 */
    std::string verdict_ua;

    chrono::profile::SystemProfile profile{};
    std::string target_disk;
    std::string secondary_rec_disk;
    bool        dual_disk_split = false;
    bool        preserve_rec    = false;
    std::string kernel_cmdline;

    StepRecommendation step_cpu;
    StepRecommendation step_ram;
    StepRecommendation step_disk;
    StepRecommendation step_net_audio;
    StepRecommendation step_admin;
    StepRecommendation step_kernel;
};

inline std::string format_core_range(int a, int b) {
    if (a == b) return std::to_string(a);
    return std::to_string(a) + "-" + std::to_string(b);
}

inline std::string join_cores(const std::vector<int> &v) {
    if (v.empty()) return "0";
    std::ostringstream os;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) os << ",";
        os << v[i];
    }
    return os.str();
}

inline std::string build_kernel_cmdline(const chrono::profile::SystemProfile &sp,
                                        const HardwareReport &hw,
                                        bool is_slot_b = false) {
    std::ostringstream os;
    os << "chrono.slot=" << (is_slot_b ? "B" : "A");
    if (sp.nosmt) os << " nosmt";
    if (sp.pcie_aspm_off) os << " pcie_aspm=off";
    if (sp.x2apic_optout_fix && hw.vendor == "Intel") os << " intremap=no_x2apic_optout";
    if (sp.cstate_lock) {
        if (hw.vendor == "AMD") {
            os << " processor.max_cstate=1";
        } else {
            os << " processor.max_cstate=1 intel_idle.max_cstate=0";
        }
    }

    /* Collect isolated cores = DMA + RT Audio + Storage */
    std::vector<int> iso;
    for (const auto &s : {sp.cores_io_dma, sp.cores_rt_audio, sp.cores_storage}) {
        auto v = chrono::profile::parse_cpu_list(s);
        iso.insert(iso.end(), v.begin(), v.end());
    }
    /* Remove any OS/Control cores from isolated list */
    auto os_cores = chrono::profile::parse_cpu_list(sp.cores_os_control);
    iso.erase(std::remove_if(iso.begin(), iso.end(), [&](int c) {
        return std::find(os_cores.begin(), os_cores.end(), c) != os_cores.end();
    }), iso.end());
    std::sort(iso.begin(), iso.end());
    iso.erase(std::unique(iso.begin(), iso.end()), iso.end());

    if (!iso.empty()) {
        /* Compact consecutive ranges for clean kernel cmdline */
        std::ostringstream rng;
        size_t i = 0;
        while (i < iso.size()) {
            size_t j = i;
            while (j + 1U < iso.size() && iso[j + 1U] == iso[j] + 1) ++j;
            if (i > 0) rng << ",";
            if (j > i) rng << iso[i] << "-" << iso[j];
            else       rng << iso[i];
            i = j + 1U;
        }
        std::string rstr = rng.str();
        os << " isolcpus=managed_irq,domain," << rstr
           << " nohz_full=" << rstr
           << " rcu_nocbs=" << rstr;
    }
    if (!sp.cores_os_control.empty()) {
        os << " irqaffinity=" << sp.cores_os_control;
    }
    os << " tsc=reliable clocksource=tsc nmi_watchdog=0 nosoftlockup audit=0 nomodeset quiet loglevel=3 console=tty0";
    return os.str();
}

inline RecommendationPlan generate_recommendations(const HardwareReport &hw) {
    RecommendationPlan plan{};
    auto &sp = plan.profile;
    int score = 100;

    /* 1. CPU Core Topology Recommendation */
    const int nc = std::max(1, hw.physical_cores);
    if (hw.is_hybrid_pe && !hw.p_cores.empty() && !hw.e_cores.empty()) {
        /* Hybrid Intel P+E: P-cores strictly for Hard-RT Audio, E-cores for OS/Control & Storage */
        std::vector<int> e_os, e_st;
        for (size_t i = 0; i < hw.e_cores.size(); ++i) {
            if (i < (hw.e_cores.size() + 1U) / 2U) e_os.push_back(hw.e_cores[i]);
            else                                   e_st.push_back(hw.e_cores[i]);
        }
        if (e_st.empty()) e_st = e_os;
        sp.cores_os_control = join_cores(e_os);
        sp.cores_io_dma     = std::to_string(hw.p_cores.front());
        std::vector<int> rt_p(hw.p_cores.begin() + (hw.p_cores.size() > 1U ? 1U : 0U), hw.p_cores.end());
        sp.cores_rt_audio   = join_cores(rt_p);
        sp.cores_storage    = join_cores(e_st);
        sp.nosmt            = true;
        plan.step_cpu.level = "RECOMMENDED";
        plan.step_cpu.reason_ua = "Виявлено гібридний CPU (P+E ядра): продуктивні P-ядра виділено виключно під Hard-RT Audio, а енергоефективні E-ядра — під OS/Control та Storage.";
    } else if (nc >= 12) {
        sp.cores_os_control = "0-1";
        sp.cores_io_dma     = "2-3";
        sp.cores_rt_audio   = format_core_range(4, nc - 3);
        sp.cores_storage    = format_core_range(nc - 2, nc - 1);
        sp.nosmt            = true;
        plan.step_cpu.level = "OPTIMAL";
        plan.step_cpu.reason_ua = "Виявлено " + std::to_string(nc) + " фізичних ядер: оптимальна 4-рівнева ізоляція (2 OS/WAN, 2 NIC/USB DMA, " +
                                  std::to_string(nc - 6) + " Hard-RT Audio/MIDI, 2 NVMe Storage) із вимкненням SMT.";
    } else if (nc >= 8) {
        sp.cores_os_control = "0-1";
        sp.cores_io_dma     = "2";
        sp.cores_rt_audio   = format_core_range(3, nc - 2);
        sp.cores_storage    = std::to_string(nc - 1);
        sp.nosmt            = true;
        plan.step_cpu.level = "OPTIMAL";
        plan.step_cpu.reason_ua = "Виявлено " + std::to_string(nc) + " фізичних ядер: збалансовано 2 OS/WAN, 1 DMA, " +
                                  std::to_string(nc - 4) + " Hard-RT Audio та 1 Storage із nosmt.";
    } else if (nc >= 6) {
        sp.cores_os_control = "0";
        sp.cores_io_dma     = "1";
        sp.cores_rt_audio   = "2-4";
        sp.cores_storage    = "5";
        sp.nosmt            = true;
        plan.step_cpu.level = "RECOMMENDED";
        plan.step_cpu.reason_ua = "6 фізичних ядер: виділено 3 чисті Hard-RT ядра (2-4) під аудіо/MIDI, 1 OS, 1 DMA та 1 Storage.";
        score -= 5;
    } else if (nc >= 4) {
        sp.cores_os_control = "0";
        sp.cores_io_dma     = "0";
        sp.cores_rt_audio   = "1-2";
        sp.cores_storage    = "3";
        sp.nosmt            = true;
        plan.step_cpu.level = "WARNING";
        plan.step_cpu.reason_ua = "Компактний 4-ядерний бюджет: OS та DMA суміщено на CPU 0, під Hard-RT Audio виділено CPU 1-2, Storage на CPU 3.";
        score -= 15;
    } else {
        sp.cores_os_control = "0";
        sp.cores_io_dma     = "0";
        sp.cores_rt_audio   = (nc == 2) ? "1" : "0";
        sp.cores_storage    = "0";
        sp.nosmt            = false;
        plan.step_cpu.level = "WARNING";
        plan.step_cpu.reason_ua = "Мало фізичних ядер (<=2): жорстка ізоляція обмежена, рекомендовано помірну поліфонію.";
        score -= 35;
    }

    /* 2. RAM Budget Recommendation */
    const uint64_t ram_gb = hw.ram_total_mb / 1024ULL;
    if (ram_gb >= 60ULL) {
        sp.toram_enabled         = true;
        sp.rf64_preroll_sec      = 45U;
        sp.midi_soundbank_max_mb = 32768U;
        plan.step_ram.level      = "OPTIMAL";
        plan.step_ram.reason_ua  = std::to_string(ram_gb) + " GiB ОЗП" + (hw.ecc_active ? (" + апаратний ECC (" + hw.ecc_mode + ")") : "") +
                                   ": рекомендовано повний режим toram, 45 с RF64 Pre-Roll та 32 GiB під SFZ банки.";
    } else if (ram_gb >= 30ULL) {
        sp.toram_enabled         = true;
        sp.rf64_preroll_sec      = 30U;
        sp.midi_soundbank_max_mb = 16384U;
        plan.step_ram.level      = "OPTIMAL";
        plan.step_ram.reason_ua  = std::to_string(ram_gb) + " GiB ОЗП: режим toram, 30 с RF64 Pre-Roll (~1.12 GiB) та 16 GiB під MIDI SFZ.";
    } else if (ram_gb >= 15ULL) {
        sp.toram_enabled         = true;
        sp.rf64_preroll_sec      = 20U;
        sp.midi_soundbank_max_mb = 6144U;
        plan.step_ram.level      = "RECOMMENDED";
        plan.step_ram.reason_ua  = std::to_string(ram_gb) + " GiB ОЗП: режим toram, 20 с RF64 Pre-Roll (~760 MiB) та 6 GiB під MIDI SFZ.";
        score -= 5;
    } else if (ram_gb >= 7ULL) {
        sp.toram_enabled         = true;
        sp.rf64_preroll_sec      = 10U;
        sp.midi_soundbank_max_mb = 2048U;
        plan.step_ram.level      = "RECOMMENDED";
        plan.step_ram.reason_ua  = std::to_string(ram_gb) + " GiB ОЗП: компактний toram, 10 с Pre-Roll (~380 MiB) та 2 GiB під MIDI SFZ.";
        score -= 12;
    } else {
        sp.toram_enabled         = false;
        sp.rf64_preroll_sec      = 5U;
        sp.midi_soundbank_max_mb = 512U;
        plan.step_ram.level      = "WARNING";
        plan.step_ram.reason_ua  = "Менше 8 GiB ОЗП: рекомендовано мінімальний Pre-Roll (5 с) та 512 MiB SFZ-пул.";
        score -= 25;
    }

    /* 3. Disk Recommendation (NVMe -> SATA -> VirtIO -> Loop, skip USB) */
    auto disk_prio = [](const DiskInfo &d) -> int {
        if (d.is_usb) return 0;
        if (d.transport == "NVMe PCIe") return 4;
        if (d.transport == "SATA") return 3;
        if (d.transport == "VirtIO") return 2;
        return 1;
    };
    std::vector<DiskInfo> candidates = hw.disks;
    std::sort(candidates.begin(), candidates.end(), [&](const DiskInfo &a, const DiskInfo &b) {
        int pa = disk_prio(a), pb = disk_prio(b);
        if (pa != pb) return pa > pb;
        return a.size_bytes > b.size_bytes;
    });

    std::vector<DiskInfo> internal;
    for (const auto &d : candidates) {
        if (!d.is_usb) internal.push_back(d);
    }

    if (!internal.empty()) {
        plan.target_disk = internal[0].dev_path;
        plan.preserve_rec = internal[0].has_chrono_os;
        if (internal.size() >= 2U) {
            plan.dual_disk_split    = true;
            plan.secondary_rec_disk = internal[1].dev_path;
            plan.step_disk.level    = "OPTIMAL";
            plan.step_disk.reason_ua = "Виявлено 2+ внутрішні диски: рекомендовано систему Slot A/B на " + internal[0].dev_path +
                                       " та окремий XFS-розділ запису CHRONO_REC на " + internal[1].dev_path + ".";
        } else if (internal[0].has_chrono_os) {
            plan.step_disk.level    = "RECOMMENDED";
            plan.step_disk.reason_ua = "На " + internal[0].dev_path + " знайдено встановлену ChronoOS: рекомендовано оновити слоти A/B зі збереженням /var/rec.";
        } else {
            plan.step_disk.level    = "OPTIMAL";
            plan.step_disk.reason_ua = "Рекомендовано найшвидший внутрішній накопичувач " + internal[0].dev_path +
                                       " (" + internal[0].transport + ", " + std::to_string(internal[0].size_gb) + " GiB) для A/B + XFS.";
        }
    } else {
        plan.step_disk.level    = "WARNING";
        plan.step_disk.reason_ua = "Внутрішніх дисків не знайдено — доступний режим Live RAM Stagebox без запису на диск.";
        score -= 20;
    }

    /* 4. Network & Audio Recommendation */
    std::vector<NicInfo> pcie_nics;
    for (const auto &n : hw.nics) {
        if (n.bus != "USB") pcie_nics.push_back(n);
    }
    if (!pcie_nics.empty()) {
        sp.aoip_primary_nic = pcie_nics[0].iface;
        sp.mgmt_nic         = pcie_nics[0].iface;
        if (pcie_nics.size() >= 2U) {
            sp.aoip_secondary_nic = pcie_nics[1].iface;
            plan.step_net_audio.level = "OPTIMAL";
            plan.step_net_audio.reason_ua = "Виявлено 2+ PCIe NIC: рекомендовано Dual-Path SMPTE 2022-7 (" +
                                            pcie_nics[0].iface + " + " + pcie_nics[1].iface + ") та політику Auto-Air SMART_STAGE.";
        } else {
            plan.step_net_audio.level = "RECOMMENDED";
            plan.step_net_audio.reason_ua = "Основний інтерфейс " + pcie_nics[0].iface + " (" + pcie_nics[0].driver +
                                            "), політика Auto-Air SMART_STAGE (350 ms anti-pop + 5 ms fade).";
        }
    } else {
        plan.step_net_audio.level = "WARNING";
        plan.step_net_audio.reason_ua = "PCIe Ethernet не знайдено — використовується базовий інтерфейс.";
        score -= 10;
    }

    /* 5. Admin Account Recommendation */
    plan.step_admin.level = "RECOMMENDED";
    plan.step_admin.reason_ua = "Створіть власний нік та надійний пароль для Головного адміністратора (OwnerAdmin, хеш PBKDF2-HMAC-SHA256) або залиште стандартні admin/admin.";

    /* 6. Kernel Flags Recommendation */
    sp.pcie_aspm_off     = true;
    sp.cstate_lock       = true;
    sp.x2apic_optout_fix = hw.dmar_x2apic_optout;
    plan.kernel_cmdline  = build_kernel_cmdline(sp, hw, false);
    plan.step_kernel.level = "OPTIMAL";
    plan.step_kernel.reason_ua = "Сформовано індивідуальний командний рядок ядра під " + hw.vendor + " (" +
                                 (hw.dmar_x2apic_optout ? "intremap=no_x2apic_optout, " : "") + "pcie_aspm=off, C-States Lock).";

    plan.readiness_score = std::clamp(score, 10, 100);
    if (plan.readiness_score >= 85)      plan.verdict_ua = "ІДЕАЛЬНА АПАРАТНА ПЛАТФОРМА ДЛЯ CHRONO-OS (256-CH HARD-RT)";
    else if (plan.readiness_score >= 65) plan.verdict_ua = "СУМІСНА ПЛАТФОРМА — РЕКОМЕНДОВАНО ОПТИМІЗОВАНИЙ ПРОФІЛЬ";
    else                                 plan.verdict_ua = "ОБМЕЖЕНІ РЕСУРСИ — ПРАЦЮВАТИМЕ У КОМПАКТНОМУ РЕЖИМІ";
    return plan;
}

inline std::string recommendation_plan_to_json(const RecommendationPlan &p) {
    using chrono::profile::json_esc;
    std::ostringstream js;
    js << "{"
       << "\"readiness_score\":" << p.readiness_score << ","
       << "\"verdict_ua\":\"" << json_esc(p.verdict_ua) << "\","
       << "\"target_disk\":\"" << json_esc(p.target_disk) << "\","
       << "\"secondary_rec_disk\":\"" << json_esc(p.secondary_rec_disk) << "\","
       << "\"dual_disk_split\":" << (p.dual_disk_split ? "true" : "false") << ","
       << "\"preserve_rec\":" << (p.preserve_rec ? "true" : "false") << ","
       << "\"kernel_cmdline\":\"" << json_esc(p.kernel_cmdline) << "\","
       << "\"profile\":" << chrono::profile::serialize_system_profile(p.profile) << ","
       << "\"steps\":{"
       << "\"cpu\":{\"level\":\"" << p.step_cpu.level << "\",\"reason_ua\":\"" << json_esc(p.step_cpu.reason_ua) << "\"},"
       << "\"ram\":{\"level\":\"" << p.step_ram.level << "\",\"reason_ua\":\"" << json_esc(p.step_ram.reason_ua) << "\"},"
       << "\"disk\":{\"level\":\"" << p.step_disk.level << "\",\"reason_ua\":\"" << json_esc(p.step_disk.reason_ua) << "\"},"
       << "\"net_audio\":{\"level\":\"" << p.step_net_audio.level << "\",\"reason_ua\":\"" << json_esc(p.step_net_audio.reason_ua) << "\"},"
       << "\"admin\":{\"level\":\"" << p.step_admin.level << "\",\"reason_ua\":\"" << json_esc(p.step_admin.reason_ua) << "\"},"
       << "\"kernel\":{\"level\":\"" << p.step_kernel.level << "\",\"reason_ua\":\"" << json_esc(p.step_kernel.reason_ua) << "\"}"
       << "}}";
    return js.str();
}

} /* namespace chrono::installer */

#endif /* CHRONO_RECOMMENDER_HPP */
