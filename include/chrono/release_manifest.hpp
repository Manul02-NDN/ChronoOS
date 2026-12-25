/*
 * ChronoOS Signed Release Manifest (CHRMNF01) Verifier & SemVer Utility
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Shared by chrono_remoted (USB Live-ISO / Ventoy .iso / GitHub Cloud Updater)
 * and chrono_installerd (Live-ISO A/B Upgrade & Pull Latest Release from GitHub).
 */
#ifndef CHRONO_RELEASE_MANIFEST_HPP
#define CHRONO_RELEASE_MANIFEST_HPP

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace chrono::crypto {
bool ed25519_verify_detached(const uint8_t pk[32], const uint8_t *msg, size_t msg_len, const uint8_t sig[64]) noexcept;
bool from_hex(std::string_view hex, uint8_t *out, size_t out_len) noexcept;
}

namespace chrono::manifest {

struct CompEntry {
    std::string name;
    uint64_t    size = 0;
    std::string sha256;
};

struct ReleaseManifest {
    std::string            version;       /* e.g. "1.5.1" */
    std::string            version_full;  /* e.g. "1.5.1-pwrbtn-ota" */
    std::string            kernel;
    uint64_t               build_timestamp = 0;
    std::string            ota_filename;
    uint64_t               ota_size = 0;
    std::string            ota_sha256;
    std::string            signer_pubkey;
    std::vector<CompEntry> components;
};

inline bool extract_json_str(std::string_view js, const char *key, std::string &out) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = js.find(pat);
    if (p == std::string_view::npos) return false;
    p += pat.size();
    size_t e = js.find('"', p);
    if (e == std::string_view::npos) return false;
    out.assign(js.substr(p, e - p));
    return true;
}

inline bool extract_json_u64(std::string_view js, const char *key, uint64_t &out) {
    std::string pat = std::string("\"") + key + "\":";
    size_t p = js.find(pat);
    if (p == std::string_view::npos) return false;
    p += pat.size();
    while (p < js.size() && (js[p] == ' ' || js[p] == '\t')) ++p;
    if (p >= js.size() || js[p] < '0' || js[p] > '9') return false;
    out = std::strtoull(js.data() + p, nullptr, 10);
    return true;
}

inline int semver_compare(std::string_view a, std::string_view b) {
    auto parse3 = [](std::string_view s) -> std::array<int, 3> {
        std::array<int, 3> v{0, 0, 0};
        if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s.remove_prefix(1);
        int idx = 0;
        for (size_t i = 0; i < s.size() && idx < 3; ++i) {
            char c = s[i];
            if (c >= '0' && c <= '9') {
                v[idx] = v[idx] * 10 + (c - '0');
            } else if (c == '.') {
                ++idx;
            } else {
                break;
            }
        }
        return v;
    };
    auto va = parse3(a);
    auto vb = parse3(b);
    for (int i = 0; i < 3; ++i) {
        if (va[i] != vb[i]) return (va[i] > vb[i]) ? 1 : -1;
    }
    return 0;
}

/*
 * Verifies Ed25519 signature of CHRMNF01 manifest JSON using trusted 32-byte public key.
 * Format produced by pack_ota.py:
 *   {...canonical core JSON...,"ed25519_sig_hex":"<128 hex chars>"}
 * Signed message = "CHRMNF01" || ({...canonical core JSON...})
 */
inline bool parse_and_verify_manifest(std::string_view raw_json,
                                      const uint8_t trusted_pubkey[32],
                                      ReleaseManifest &out,
                                      std::string &err_out) {
    out = ReleaseManifest{};
    const std::string_view sig_marker = ",\"ed25519_sig_hex\":\"";
    size_t sp = raw_json.rfind(sig_marker);
    if (sp == std::string_view::npos) {
        err_out = "MANIFEST_MISSING_SIGNATURE";
        return false;
    }
    size_t hex_start = sp + sig_marker.size();
    size_t hex_end   = raw_json.find('"', hex_start);
    if (hex_end == std::string_view::npos || (hex_end - hex_start) != 128u) {
        err_out = "MANIFEST_BAD_SIG_HEX";
        return false;
    }

    uint8_t sig[64]{};
    if (!chrono::crypto::from_hex(raw_json.substr(hex_start, 128u), sig, sizeof(sig))) {
        err_out = "MANIFEST_BAD_SIG_HEX";
        return false;
    }

    /* Reconstruct exact canonical core_bytes signed by pack_ota.py */
    size_t open_brace = raw_json.find('{');
    if (open_brace == std::string_view::npos || open_brace >= sp) {
        err_out = "MANIFEST_MALFORMED_JSON";
        return false;
    }
    std::string core_json(raw_json.substr(open_brace, sp - open_brace));
    core_json.push_back('}');

    std::vector<uint8_t> msg(8u + core_json.size());
    std::memcpy(msg.data(), "CHRMNF01", 8u);
    std::memcpy(msg.data() + 8u, core_json.data(), core_json.size());

    if (!chrono::crypto::ed25519_verify_detached(trusted_pubkey, msg.data(), msg.size(), sig)) {
        err_out = "MANIFEST_ED25519_INVALID";
        return false;
    }

    std::string fmt;
    if (!extract_json_str(core_json, "format", fmt) || fmt != "CHRMNF01") {
        err_out = "MANIFEST_BAD_FORMAT";
        return false;
    }
    (void)extract_json_str(core_json, "version", out.version);
    (void)extract_json_str(core_json, "version_full", out.version_full);
    (void)extract_json_str(core_json, "kernel", out.kernel);
    (void)extract_json_u64(core_json, "build_timestamp", out.build_timestamp);
    (void)extract_json_str(core_json, "ota_filename", out.ota_filename);
    (void)extract_json_u64(core_json, "ota_size", out.ota_size);
    (void)extract_json_str(core_json, "ota_sha256", out.ota_sha256);
    (void)extract_json_str(core_json, "signer_pubkey", out.signer_pubkey);

    size_t cp = core_json.find("\"components\":[");
    if (cp == std::string::npos) {
        err_out = "MANIFEST_NO_COMPONENTS";
        return false;
    }
    size_t pos = cp + 14u;
    while (pos < core_json.size()) {
        size_t ob = core_json.find('{', pos);
        if (ob == std::string::npos) break;
        size_t cb = core_json.find('}', ob);
        if (cb == std::string::npos) break;
        std::string_view item(core_json.data() + ob, cb - ob + 1u);
        CompEntry ce{};
        if (extract_json_str(item, "name", ce.name) &&
            extract_json_u64(item, "size", ce.size) &&
            extract_json_str(item, "sha256", ce.sha256) &&
            ce.sha256.size() == 64u) {
            out.components.push_back(ce);
        }
        pos = cb + 1u;
        if (pos < core_json.size() && core_json[pos] == ']') break;
    }

    if (out.components.size() < 3u || out.version.empty()) {
        err_out = "MANIFEST_INCOMPLETE_COMPONENTS";
        return false;
    }
    return true;
}

} /* namespace chrono::manifest */

#endif /* CHRONO_RELEASE_MANIFEST_HPP */
