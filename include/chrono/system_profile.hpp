/*
 * ChronoOS Dynamic System Profile (/etc/chrono/system_profile.json)
 * Clean-Room C++20 Header (0 external dependencies, 0 GPL/LGPL).
 *
 * Loaded by chrono_audiod and chrono_remoted at startup (with safe 12-core Xeon defaults
 * if the file does not exist yet for 100% backward compatibility).
 */
#ifndef CHRONO_SYSTEM_PROFILE_HPP
#define CHRONO_SYSTEM_PROFILE_HPP

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

namespace chrono::profile {

struct SystemProfile {
    std::string hostname               = "chrono-os";
    std::string cores_os_control       = "0-1";
    std::string cores_io_dma           = "2-3";
    std::string cores_rt_audio         = "4-9";
    std::string cores_storage          = "10-11";
    bool        toram_enabled          = true;
    uint32_t    rf64_preroll_sec       = 30U;
    uint32_t    midi_soundbank_max_mb  = 4096U;
    std::string network_mode           = "dhcp"; /* dhcp | static */
    std::string static_ip              = "";
    std::string static_mask            = "24";
    std::string static_gw              = "";
    std::string static_dns             = "";
    std::string aoip_primary_nic       = "eth0";
    std::string aoip_secondary_nic     = "";
    std::string mgmt_nic               = "eth0";
    uint8_t     default_auto_air_policy = 0U; /* 0=SMART_STAGE, 1=FULL_AUTO_AIR, 2=MANUAL_QUARANTINE */
    std::string preferred_master_audio_uid = "";
    bool        nosmt                  = true;
    bool        pcie_aspm_off          = true;
    bool        cstate_lock            = true;
    bool        x2apic_optout_fix      = true;
    bool        loaded_from_disk       = false;
};

/* Parse CPU list like "0-1,4,6-9" into sorted vector of unique core IDs */
inline std::vector<int> parse_cpu_list(const std::string &spec) {
    std::vector<int> out;
    size_t pos = 0;
    while (pos < spec.size()) {
        size_t comma = spec.find(',', pos);
        std::string tok = (comma == std::string::npos) ? spec.substr(pos) : spec.substr(pos, comma - pos);
        pos = (comma == std::string::npos) ? spec.size() : (comma + 1U);
        if (tok.empty()) continue;
        size_t dash = tok.find('-');
        if (dash != std::string::npos) {
            int a = std::atoi(tok.substr(0, dash).c_str());
            int b = std::atoi(tok.substr(dash + 1U).c_str());
            if (a >= 0 && b >= a && b < 256) {
                for (int c = a; c <= b; ++c) out.push_back(c);
            }
        } else {
            int c = std::atoi(tok.c_str());
            if (c >= 0 && c < 256) out.push_back(c);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

inline int pick_core(const std::string &spec, size_t idx, int fallback_core) {
    auto v = parse_cpu_list(spec);
    if (v.empty()) return fallback_core;
    return v[idx % v.size()];
}

inline std::string json_esc(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 8U);
    for (char c : s) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (static_cast<unsigned char>(c) >= 0x20U) out.push_back(c);
    }
    return out;
}

inline bool extract_str(const std::string &j, const char *key, std::string &out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = j.find(pat);
    if (p == std::string::npos) return false;
    p = j.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    size_t q1 = j.find('"', p + 1U);
    if (q1 == std::string::npos) return false;
    size_t q2 = q1 + 1U;
    std::string val;
    while (q2 < j.size() && j[q2] != '"') {
        if (j[q2] == '\\' && q2 + 1U < j.size()) ++q2;
        val.push_back(j[q2++]);
    }
    out = val;
    return true;
}

inline bool extract_int(const std::string &j, const char *key, int64_t &out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = j.find(pat);
    if (p == std::string::npos) return false;
    p = j.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t' || j[p] == '\n' || j[p] == '\r')) ++p;
    if (p >= j.size()) return false;
    char *endp = nullptr;
    long long v = std::strtoll(j.c_str() + p, &endp, 10);
    if (endp == j.c_str() + p) return false;
    out = static_cast<int64_t>(v);
    return true;
}

inline bool extract_bool(const std::string &j, const char *key, bool &out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = j.find(pat);
    if (p == std::string::npos) return false;
    p = j.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < j.size() && (j[p] == ' ' || j[p] == '\t')) ++p;
    if (j.compare(p, 4, "true") == 0)  { out = true;  return true; }
    if (j.compare(p, 5, "false") == 0) { out = false; return true; }
    return false;
}

inline SystemProfile load_system_profile(const char *path = "/etc/chrono/system_profile.json") {
    SystemProfile sp{};
    FILE *fp = std::fopen(path, "rb");
    if (!fp) return sp;
    std::fseek(fp, 0, SEEK_END);
    long sz = std::ftell(fp);
    std::fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 65536) { std::fclose(fp); return sp; }
    std::string txt(static_cast<size_t>(sz), '\0');
    if (std::fread(txt.data(), 1, static_cast<size_t>(sz), fp) != static_cast<size_t>(sz)) {
        std::fclose(fp);
        return sp;
    }
    std::fclose(fp);

    extract_str(txt, "hostname", sp.hostname);
    extract_str(txt, "cores_os_control", sp.cores_os_control);
    extract_str(txt, "cores_io_dma", sp.cores_io_dma);
    extract_str(txt, "cores_rt_audio", sp.cores_rt_audio);
    extract_str(txt, "cores_storage", sp.cores_storage);
    extract_bool(txt, "toram_enabled", sp.toram_enabled);
    int64_t v = 0;
    if (extract_int(txt, "rf64_preroll_sec", v))
        sp.rf64_preroll_sec = static_cast<uint32_t>(std::clamp<int64_t>(v, 0, 120));
    if (extract_int(txt, "midi_soundbank_max_mb", v))
        sp.midi_soundbank_max_mb = static_cast<uint32_t>(std::clamp<int64_t>(v, 256, 65536));
    extract_str(txt, "network_mode", sp.network_mode);
    extract_str(txt, "static_ip", sp.static_ip);
    extract_str(txt, "static_mask", sp.static_mask);
    extract_str(txt, "static_gw", sp.static_gw);
    extract_str(txt, "static_dns", sp.static_dns);
    extract_str(txt, "aoip_primary_nic", sp.aoip_primary_nic);
    extract_str(txt, "aoip_secondary_nic", sp.aoip_secondary_nic);
    extract_str(txt, "mgmt_nic", sp.mgmt_nic);
    if (extract_int(txt, "default_auto_air_policy", v))
        sp.default_auto_air_policy = static_cast<uint8_t>(std::clamp<int64_t>(v, 0, 2));
    extract_str(txt, "preferred_master_audio_uid", sp.preferred_master_audio_uid);
    extract_bool(txt, "nosmt", sp.nosmt);
    extract_bool(txt, "pcie_aspm_off", sp.pcie_aspm_off);
    extract_bool(txt, "cstate_lock", sp.cstate_lock);
    extract_bool(txt, "x2apic_optout_fix", sp.x2apic_optout_fix);
    sp.loaded_from_disk = true;
    return sp;
}

inline std::string serialize_system_profile(const SystemProfile &sp) {
    std::ostringstream os;
    os << "{\n"
       << "  \"version\": \"1.3.0-installer\",\n"
       << "  \"hostname\": \"" << json_esc(sp.hostname) << "\",\n"
       << "  \"cores_os_control\": \"" << json_esc(sp.cores_os_control) << "\",\n"
       << "  \"cores_io_dma\": \"" << json_esc(sp.cores_io_dma) << "\",\n"
       << "  \"cores_rt_audio\": \"" << json_esc(sp.cores_rt_audio) << "\",\n"
       << "  \"cores_storage\": \"" << json_esc(sp.cores_storage) << "\",\n"
       << "  \"toram_enabled\": " << (sp.toram_enabled ? "true" : "false") << ",\n"
       << "  \"rf64_preroll_sec\": " << sp.rf64_preroll_sec << ",\n"
       << "  \"midi_soundbank_max_mb\": " << sp.midi_soundbank_max_mb << ",\n"
       << "  \"network_mode\": \"" << json_esc(sp.network_mode) << "\",\n"
       << "  \"static_ip\": \"" << json_esc(sp.static_ip) << "\",\n"
       << "  \"static_mask\": \"" << json_esc(sp.static_mask) << "\",\n"
       << "  \"static_gw\": \"" << json_esc(sp.static_gw) << "\",\n"
       << "  \"static_dns\": \"" << json_esc(sp.static_dns) << "\",\n"
       << "  \"aoip_primary_nic\": \"" << json_esc(sp.aoip_primary_nic) << "\",\n"
       << "  \"aoip_secondary_nic\": \"" << json_esc(sp.aoip_secondary_nic) << "\",\n"
       << "  \"mgmt_nic\": \"" << json_esc(sp.mgmt_nic) << "\",\n"
       << "  \"default_auto_air_policy\": " << static_cast<unsigned>(sp.default_auto_air_policy) << ",\n"
       << "  \"preferred_master_audio_uid\": \"" << json_esc(sp.preferred_master_audio_uid) << "\",\n"
       << "  \"nosmt\": " << (sp.nosmt ? "true" : "false") << ",\n"
       << "  \"pcie_aspm_off\": " << (sp.pcie_aspm_off ? "true" : "false") << ",\n"
       << "  \"cstate_lock\": " << (sp.cstate_lock ? "true" : "false") << ",\n"
       << "  \"x2apic_optout_fix\": " << (sp.x2apic_optout_fix ? "true" : "false") << "\n"
       << "}\n";
    return os.str();
}

inline bool save_system_profile_atomic(const char *path, const SystemProfile &sp) {
    std::string body = serialize_system_profile(sp);
    std::string tmp  = std::string(path) + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const char *p = body.data();
    size_t rem = body.size();
    while (rem > 0) {
        ssize_t w = ::write(fd, p, rem);
        if (w <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
        p += w;
        rem -= static_cast<size_t>(w);
    }
    (void)::fsync(fd);
    ::close(fd);
    return (::rename(tmp.c_str(), path) == 0);
}

} /* namespace chrono::profile */

#endif /* CHRONO_SYSTEM_PROFILE_HPP */
