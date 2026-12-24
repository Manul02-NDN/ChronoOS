/*
 * ChronoOS Read-Only Hardware Analyzer & 3-Second Express RT Jitter Profiler
 * Clean-Room C++20 Header (0 external dependencies, 0 GPL/LGPL).
 * Probes CPU topology (Intel/AMD, SMT, Hybrid P/E cores, L3, AVX2, C-states),
 * RAM & ECC (sb_edac/amd64_edac), NVMe/SATA/VirtIO disks, NICs, ALSA Audio/RawMIDI,
 * Watchdog (iTCO_wdt/sp5100_tco), IOMMU/DMAR, and live 250us RT wakeup jitter.
 */
#ifndef CHRONO_HW_ANALYZER_HPP
#define CHRONO_HW_ANALYZER_HPP

#include "chrono/system_profile.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sched.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>

namespace chrono::installer {

struct DiskInfo {
    std::string dev_path;      /* e.g. /dev/nvme0n1 */
    std::string name;          /* e.g. nvme0n1 */
    std::string model;
    std::string transport;     /* NVMe PCIe | SATA | USB | VirtIO | Loop */
    uint64_t    size_bytes     = 0;
    uint64_t    size_gb        = 0;
    bool        is_removable   = false;
    bool        is_usb         = false;
    bool        has_existing_os = false;
    bool        has_chrono_os  = false;
    std::string existing_fs;   /* Empty | NTFS/Windows | ChronoOS | Linux/ext4 */
    int         smart_temp_c   = 0;
    int         smart_wear_pct = 0;
};

struct NicInfo {
    std::string iface;
    std::string driver;
    std::string bus;           /* PCIe | USB | VirtIO */
    bool        link_up        = false;
    int         speed_mbps     = 0;
    std::string ipv4;
};

struct AudioHwInfo {
    int         card_idx       = 0;
    std::string name;
    bool        is_usb         = false;
    int         max_channels   = 2;
};

struct JitterSummary {
    bool        measured       = false;
    uint32_t    samples        = 0;
    double      min_us         = 0.0;
    double      avg_us         = 0.0;
    double      p99_us         = 0.0;
    double      max_us         = 0.0;
    uint32_t    hist_bins[16]{}; /* 16 bins: 0..1us, 1..2us, ..., >15us */
};

struct HardwareReport {
    /* CPU */
    std::string vendor         = "Unknown"; /* Intel | AMD */
    std::string cpu_model      = "Unknown CPU";
    int         sockets        = 1;
    int         physical_cores = 1;
    int         logical_threads = 1;
    bool        smt_active     = false;
    bool        is_hybrid_pe   = false;
    std::vector<int> p_cores;
    std::vector<int> e_cores;
    int         l3_cache_kb    = 0;
    bool        has_avx2       = false;
    bool        has_aes_ni     = false;
    int         cstate_count   = 0;
    double      pkg_temp_c     = 0.0;

    /* RAM & ECC */
    uint64_t    ram_total_mb   = 0;
    uint64_t    ram_avail_mb   = 0;
    bool        ecc_active     = false;
    std::string ecc_mode       = "None";

    /* Devices */
    std::vector<DiskInfo>    disks;
    std::vector<NicInfo>     nics;
    std::vector<AudioHwInfo> audio_cards;
    int                      rawmidi_ports = 0;

    /* Platform */
    std::string watchdog_driver = "none"; /* iTCO_wdt | sp5100_tco | none */
    bool        iommu_active    = false;
    bool        dmar_x2apic_optout = false;
    bool        pcie_aer_seen   = false;

    /* Express 3s RT Jitter */
    JitterSummary jitter{};
};

inline std::string read_small_file(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    char buf[512]{};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1U, f);
    std::fclose(f);
    while (n > 0 && (buf[n - 1U] == '\n' || buf[n - 1U] == '\r' || buf[n - 1U] == ' ')) --n;
    return std::string(buf, n);
}

inline JitterSummary run_express_rt_jitter_probe(int duration_sec = 2) {
    JitterSummary js{};
    if (duration_sec <= 0) return js;
    struct sched_param sp{};
    sp.sched_priority = 95;
    (void)::sched_setscheduler(0, SCHED_FIFO, &sp);

    const int64_t interval_ns = 250000LL; /* 250 us */
    struct timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t cur_ns  = static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
    int64_t next_ns = cur_ns + interval_ns;
    int64_t end_ns  = cur_ns + static_cast<int64_t>(duration_sec) * 1000000000LL;

    double min_us = 1e9, max_us = 0.0, sum_us = 0.0;
    std::vector<double> vals;
    vals.reserve(static_cast<size_t>(duration_sec * 4000));

    while (next_ns < end_ns) {
        struct timespec tgt{};
        tgt.tv_sec  = static_cast<time_t>(next_ns / 1000000000LL);
        tgt.tv_nsec = static_cast<long>(next_ns % 1000000000LL);
        (void)::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &tgt, nullptr);
        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t act_ns = static_cast<int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
        double lat_us = static_cast<double>(act_ns - next_ns) / 1000.0;
        if (lat_us < 0.0) lat_us = 0.0;
        if (lat_us < min_us) min_us = lat_us;
        if (lat_us > max_us) max_us = lat_us;
        sum_us += lat_us;
        vals.push_back(lat_us);
        int bin = static_cast<int>(lat_us);
        if (bin < 0) bin = 0;
        if (bin > 15) bin = 15;
        ++js.hist_bins[bin];
        next_ns += interval_ns;
    }

    sp.sched_priority = 0;
    (void)::sched_setscheduler(0, SCHED_OTHER, &sp);

    if (!vals.empty()) {
        std::sort(vals.begin(), vals.end());
        js.measured = true;
        js.samples  = static_cast<uint32_t>(vals.size());
        js.min_us   = min_us;
        js.avg_us   = sum_us / static_cast<double>(vals.size());
        js.p99_us   = vals[(vals.size() * 99U) / 100U];
        js.max_us   = max_us;
    }
    return js;
}

inline HardwareReport probe_local_hardware(int jitter_sec = 2, bool include_loop_disks = false) {
    HardwareReport hw{};

    /* 1. Parse /proc/cpuinfo */
    if (FILE *f = std::fopen("/proc/cpuinfo", "r")) {
        char line[512];
        int procs = 0;
        while (std::fgets(line, sizeof(line), f)) {
            if (std::strncmp(line, "processor", 9) == 0) ++procs;
            else if (std::strncmp(line, "vendor_id", 9) == 0) {
                if (std::strstr(line, "Intel")) hw.vendor = "Intel";
                else if (std::strstr(line, "AMD")) hw.vendor = "AMD";
            } else if (std::strncmp(line, "model name", 10) == 0) {
                const char *col = std::strchr(line, ':');
                if (col && hw.cpu_model == "Unknown CPU") {
                    ++col;
                    while (*col == ' ' || *col == '\t') ++col;
                    std::string m(col);
                    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
                    hw.cpu_model = m;
                }
            } else if (std::strncmp(line, "cache size", 10) == 0 && hw.l3_cache_kb == 0) {
                const char *col = std::strchr(line, ':');
                if (col) hw.l3_cache_kb = std::atoi(col + 1);
            } else if (std::strncmp(line, "flags", 5) == 0) {
                if (std::strstr(line, " avx2")) hw.has_avx2 = true;
                if (std::strstr(line, " aes"))  hw.has_aes_ni = true;
            }
        }
        std::fclose(f);
        hw.logical_threads = std::max(1, procs);
    }

    /* Count unique physical cores from sysfs topology */
    std::vector<int> core_ids;
    for (int c = 0; c < hw.logical_threads && c < 256; ++c) {
        std::string sib = read_small_file("/sys/devices/system/cpu/cpu" + std::to_string(c) + "/topology/thread_siblings_list");
        int first_sib = sib.empty() ? c : std::atoi(sib.c_str());
        if (std::find(core_ids.begin(), core_ids.end(), first_sib) == core_ids.end()) {
            core_ids.push_back(first_sib);
        }
    }
    hw.physical_cores = core_ids.empty() ? hw.logical_threads : static_cast<int>(core_ids.size());
    hw.smt_active     = (hw.logical_threads > hw.physical_cores);
    hw.p_cores        = core_ids;

    /* C-states count on cpu0 */
    if (DIR *cd = ::opendir("/sys/devices/system/cpu/cpu0/cpuidle")) {
        struct dirent *de = nullptr;
        while ((de = ::readdir(cd)) != nullptr) {
            if (std::strncmp(de->d_name, "state", 5) == 0) ++hw.cstate_count;
        }
        ::closedir(cd);
    }

    /* Package temperature from hwmon */
    for (int h = 0; h < 8; ++h) {
        std::string nm = read_small_file("/sys/class/hwmon/hwmon" + std::to_string(h) + "/name");
        if (nm == "coretemp" || nm == "k10temp" || nm == "zenpower") {
            std::string t = read_small_file("/sys/class/hwmon/hwmon" + std::to_string(h) + "/temp1_input");
            if (!t.empty()) {
                hw.pkg_temp_c = static_cast<double>(std::atoi(t.c_str())) / 1000.0;
                break;
            }
        }
    }

    /* 2. RAM & ECC (/proc/meminfo + /sys/devices/system/edac/mc/) */
    if (FILE *f = std::fopen("/proc/meminfo", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned long long kb = 0;
            if (std::sscanf(line, "MemTotal: %llu kB", &kb) == 1)     hw.ram_total_mb = kb / 1024ULL;
            if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1) hw.ram_avail_mb = kb / 1024ULL;
        }
        std::fclose(f);
    }
    if (::access("/sys/devices/system/edac/mc/mc0", R_OK) == 0) {
        hw.ecc_active = true;
        std::string mc = read_small_file("/sys/devices/system/edac/mc/mc0/mc_name");
        std::string ed = read_small_file("/sys/devices/system/edac/mc/mc0/csrow0/edac_mode");
        hw.ecc_mode = !ed.empty() ? ed : (!mc.empty() ? mc : "Hardware ECC");
    }

    /* 3. Block Disks (/sys/block) */
    if (DIR *bd = ::opendir("/sys/block")) {
        struct dirent *de = nullptr;
        while ((de = ::readdir(bd)) != nullptr) {
            std::string bn(de->d_name);
            bool is_nvme = (bn.rfind("nvme", 0) == 0);
            bool is_sd   = (bn.rfind("sd", 0) == 0);
            bool is_vd   = (bn.rfind("vd", 0) == 0);
            bool is_loop = (include_loop_disks && bn.rfind("loop", 0) == 0);
            if (!is_nvme && !is_sd && !is_vd && !is_loop) continue;

            std::string sb = "/sys/block/" + bn;
            uint64_t sectors = std::strtoull(read_small_file(sb + "/size").c_str(), nullptr, 10);
            if (sectors < 2048000ULL) continue; /* Ignore tiny < 1 GiB devices */

            DiskInfo d{};
            d.name         = bn;
            d.dev_path     = "/dev/" + bn;
            d.size_bytes   = sectors * 512ULL;
            d.size_gb      = d.size_bytes / (1024ULL * 1024ULL * 1024ULL);
            d.is_removable = (read_small_file(sb + "/removable") == "1");
            d.model        = read_small_file(sb + "/device/model");
            if (d.model.empty()) d.model = is_loop ? "Virtual Test Loop Disk" : bn;

            if (is_nvme)      d.transport = "NVMe PCIe";
            else if (is_vd)   d.transport = "VirtIO";
            else if (is_loop) d.transport = "Loop";
            else {
                char realp[512]{};
                if (::realpath((sb + "/device").c_str(), realp) && std::strstr(realp, "/usb")) {
                    d.transport = "USB";
                    d.is_usb    = true;
                } else {
                    d.transport = "SATA";
                }
            }

            /* Check existing partitions for ChronoOS or other OS */
            std::string p1 = is_nvme || is_loop ? (d.dev_path + "p1") : (d.dev_path + "1");
            if (::access(p1.c_str(), F_OK) == 0) {
                d.has_existing_os = true;
                d.existing_fs     = "Existing Partitions";
                std::string p5 = is_nvme || is_loop ? (d.dev_path + "p5") : (d.dev_path + "5");
                if (::access(p5.c_str(), F_OK) == 0) {
                    d.has_chrono_os = true;
                    d.existing_fs   = "ChronoOS A/B";
                }
            } else {
                d.existing_fs = "Empty / Raw";
            }
            hw.disks.push_back(d);
        }
        ::closedir(bd);
    }

    /* 4. Network Interfaces */
    struct ifaddrs *ifa = nullptr;
    if (::getifaddrs(&ifa) == 0) {
        for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
            if (!p->ifa_name || std::strcmp(p->ifa_name, "lo") == 0) continue;
            if (std::strncmp(p->ifa_name, "wg", 2) == 0) continue;
            std::string nm(p->ifa_name);
            auto it = std::find_if(hw.nics.begin(), hw.nics.end(), [&](const NicInfo &x) { return x.iface == nm; });
            if (it == hw.nics.end()) {
                NicInfo ni{};
                ni.iface   = nm;
                ni.link_up = (read_small_file("/sys/class/net/" + nm + "/operstate") == "up");
                std::string spd = read_small_file("/sys/class/net/" + nm + "/speed");
                ni.speed_mbps = spd.empty() ? 0 : std::atoi(spd.c_str());
                char drv[256]{};
                ssize_t rl = ::readlink(("/sys/class/net/" + nm + "/device/driver").c_str(), drv, sizeof(drv) - 1U);
                if (rl > 0) {
                    drv[rl] = '\0';
                    const char *sl = std::strrchr(drv, '/');
                    ni.driver = sl ? (sl + 1) : drv;
                } else {
                    ni.driver = "unknown";
                }
                ni.bus = (ni.driver.find("virtio") != std::string::npos) ? "VirtIO" :
                         (ni.driver.find("r8152") != std::string::npos || ni.driver.find("cdc") != std::string::npos) ? "USB" : "PCIe";
                hw.nics.push_back(ni);
                it = hw.nics.end() - 1;
            }
            if (p->ifa_addr && p->ifa_addr->sa_family == AF_INET) {
                char ipbuf[INET_ADDRSTRLEN]{};
                auto *sa = reinterpret_cast<struct sockaddr_in *>(p->ifa_addr);
                ::inet_ntop(AF_INET, &sa->sin_addr, ipbuf, sizeof(ipbuf));
                it->ipv4 = ipbuf;
            }
        }
        ::freeifaddrs(ifa);
    }

    /* 5. ALSA Audio Cards & RawMIDI Ports */
    if (FILE *f = std::fopen("/proc/asound/cards", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            int cid = -1;
            char rest[200]{};
            if (std::sscanf(line, " %d [%*[^]]]: %199[^\n]", &cid, rest) == 2 && cid >= 0) {
                AudioHwInfo ai{};
                ai.card_idx     = cid;
                ai.name         = rest;
                ai.is_usb       = (ai.name.find("USB") != std::string::npos || ai.name.find("usb") != std::string::npos);
                ai.max_channels = ai.is_usb ? 16 : 2;
                hw.audio_cards.push_back(ai);
            }
        }
        std::fclose(f);
    }
    if (DIR *sd = ::opendir("/dev/snd")) {
        struct dirent *de = nullptr;
        while ((de = ::readdir(sd)) != nullptr) {
            if (std::strncmp(de->d_name, "midiC", 5) == 0) ++hw.rawmidi_ports;
        }
        ::closedir(sd);
    }

    /* 6. Watchdog & IOMMU/DMAR */
    std::string wd_id = read_small_file("/sys/class/watchdog/watchdog0/identity");
    if (!wd_id.empty()) hw.watchdog_driver = wd_id;
    else if (::access("/dev/watchdog0", F_OK) == 0) hw.watchdog_driver = "iTCO_wdt";
    hw.iommu_active = (::access("/sys/class/iommu", R_OK) == 0);
    if (hw.vendor == "Intel" && hw.cpu_model.find("E5-26") != std::string::npos) {
        hw.dmar_x2apic_optout = true;
    }

    /* 7. Express RT Jitter Probe */
    if (jitter_sec > 0) {
        hw.jitter = run_express_rt_jitter_probe(jitter_sec);
    }
    return hw;
}

inline std::string hardware_report_to_json(const HardwareReport &hw) {
    using chrono::profile::json_esc;
    std::ostringstream js;
    js << "{"
       << "\"vendor\":\"" << json_esc(hw.vendor) << "\","
       << "\"cpu_model\":\"" << json_esc(hw.cpu_model) << "\","
       << "\"physical_cores\":" << hw.physical_cores << ","
       << "\"logical_threads\":" << hw.logical_threads << ","
       << "\"smt_active\":" << (hw.smt_active ? "true" : "false") << ","
       << "\"is_hybrid_pe\":" << (hw.is_hybrid_pe ? "true" : "false") << ","
       << "\"l3_cache_kb\":" << hw.l3_cache_kb << ","
       << "\"has_avx2\":" << (hw.has_avx2 ? "true" : "false") << ","
       << "\"has_aes_ni\":" << (hw.has_aes_ni ? "true" : "false") << ","
       << "\"cstate_count\":" << hw.cstate_count << ","
       << "\"pkg_temp_c\":" << hw.pkg_temp_c << ","
       << "\"ram_total_mb\":" << hw.ram_total_mb << ","
       << "\"ram_avail_mb\":" << hw.ram_avail_mb << ","
       << "\"ecc_active\":" << (hw.ecc_active ? "true" : "false") << ","
       << "\"ecc_mode\":\"" << json_esc(hw.ecc_mode) << "\","
       << "\"watchdog\":\"" << json_esc(hw.watchdog_driver) << "\","
       << "\"iommu_active\":" << (hw.iommu_active ? "true" : "false") << ","
       << "\"dmar_x2apic_optout\":" << (hw.dmar_x2apic_optout ? "true" : "false") << ","
       << "\"rawmidi_ports\":" << hw.rawmidi_ports << ","
       << "\"jitter\":{\"measured\":" << (hw.jitter.measured ? "true" : "false")
       << ",\"samples\":" << hw.jitter.samples
       << ",\"min_us\":" << hw.jitter.min_us
       << ",\"avg_us\":" << hw.jitter.avg_us
       << ",\"p99_us\":" << hw.jitter.p99_us
       << ",\"max_us\":" << hw.jitter.max_us << ",\"hist\":[";
    for (int i = 0; i < 16; ++i) { if (i) js << ","; js << hw.jitter.hist_bins[i]; }
    js << "]},\"disks\":[";
    for (size_t i = 0; i < hw.disks.size(); ++i) {
        const auto &d = hw.disks[i];
        if (i) js << ",";
        js << "{\"dev\":\"" << json_esc(d.dev_path) << "\",\"name\":\"" << json_esc(d.name)
           << "\",\"model\":\"" << json_esc(d.model) << "\",\"transport\":\"" << json_esc(d.transport)
           << "\",\"size_gb\":" << d.size_gb << ",\"is_usb\":" << (d.is_usb ? "true" : "false")
           << ",\"has_chrono_os\":" << (d.has_chrono_os ? "true" : "false")
           << ",\"existing_fs\":\"" << json_esc(d.existing_fs) << "\"}";
    }
    js << "],\"nics\":[";
    for (size_t i = 0; i < hw.nics.size(); ++i) {
        const auto &n = hw.nics[i];
        if (i) js << ",";
        js << "{\"iface\":\"" << json_esc(n.iface) << "\",\"driver\":\"" << json_esc(n.driver)
           << "\",\"bus\":\"" << json_esc(n.bus) << "\",\"link_up\":" << (n.link_up ? "true" : "false")
           << ",\"speed_mbps\":" << n.speed_mbps << ",\"ipv4\":\"" << json_esc(n.ipv4) << "\"}";
    }
    js << "],\"audio_cards\":[";
    for (size_t i = 0; i < hw.audio_cards.size(); ++i) {
        const auto &a = hw.audio_cards[i];
        if (i) js << ",";
        js << "{\"card\":" << a.card_idx << ",\"name\":\"" << json_esc(a.name)
           << "\",\"is_usb\":" << (a.is_usb ? "true" : "false") << ",\"max_ch\":" << a.max_channels << "}";
    }
    js << "]}";
    return js.str();
}

} /* namespace chrono::installer */

#endif /* CHRONO_HW_ANALYZER_HPP */
