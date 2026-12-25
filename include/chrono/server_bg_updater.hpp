/*
 * ChronoOS v1.6.1 Background Release Poller & Unobtrusive Update Policy
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Runs strictly on service cores (CPU 0-1 / CPU 11).
 *   - Persists /etc/chrono/update_prefs.json atomically (tmp -> rename).
 *   - Offline LAN -> silent OFFLINE_IDLE (0 errors, 0 popups).
 *   - Ed25519 manifest verification + semver comparison.
 *   - Prompt visible ONLY to OwnerAdmin/Admin when !on_air_locked && !rf64_recording &&
 *     !session_dismissed && latest_version != skipped_version.
 */
#ifndef CHRONO_SERVER_BG_UPDATER_HPP
#define CHRONO_SERVER_BG_UPDATER_HPP

#include "chrono/release_manifest.hpp"

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>

namespace chrono::updater {

inline constexpr const char *kDefaultManifestUrl =
    "https://github.com/Manul02-NDN/ChronoOS/releases/latest/download/chrono_release.manifest";

struct UpdatePrefs {
    bool        auto_check_github   = true;
    uint32_t    check_interval_sec  = 21600u; /* 6 hours */
    std::string skipped_version;
    std::string custom_manifest_url = kDefaultManifestUrl;
};

struct BgUpdateSnapshot {
    bool        auto_check_enabled = true;
    uint32_t    check_interval_sec = 21600u;
    std::string bg_state           = "IDLE"; /* IDLE | OFFLINE_IDLE | UP_TO_DATE | UPDATE_AVAILABLE | TAMPER_REJECTED */
    bool        update_available   = false;
    bool        ed25519_verified   = false;
    bool        session_dismissed  = false;
    std::string latest_version;
    uint64_t    ota_size           = 0u;
    std::string ota_sha256;
    std::string skipped_version;
    uint64_t    last_check_unix    = 0u;

    bool prompt_visible(bool is_admin_or_owner, bool on_air_locked, bool rf64_recording) const noexcept {
        if (!is_admin_or_owner) return false;
        if (on_air_locked || rf64_recording) return false;
        if (!update_available || !ed25519_verified) return false;
        if (session_dismissed) return false;
        if (!skipped_version.empty() && skipped_version == latest_version) return false;
        return true;
    }
};

class ServerBgUpdater {
public:
    explicit ServerBgUpdater(std::string prefs_path = "/etc/chrono/update_prefs.json")
        : prefs_path_(std::move(prefs_path)) {}

    bool load_prefs() {
        std::lock_guard<std::mutex> lk(m_);
        std::ifstream f(prefs_path_, std::ios::binary);
        if (!f) return false;
        std::ostringstream ss;
        ss << f.rdbuf();
        const std::string raw = ss.str();
        if (raw.find("\"auto_check_github\":false") != std::string::npos) prefs_.auto_check_github = false;
        else if (raw.find("\"auto_check_github\":true") != std::string::npos) prefs_.auto_check_github = true;
        uint64_t iv = 0;
        if (chrono::manifest::extract_json_u64(raw, "check_interval_sec", iv) && iv >= 60u) {
            prefs_.check_interval_sec = static_cast<uint32_t>(iv);
        }
        std::string sv, url;
        if (chrono::manifest::extract_json_str(raw, "skipped_version", sv)) prefs_.skipped_version = sv;
        if (chrono::manifest::extract_json_str(raw, "custom_manifest_url", url) && !url.empty()) {
            prefs_.custom_manifest_url = url;
        }
        return true;
    }

    bool save_prefs() const {
        std::lock_guard<std::mutex> lk(m_);
        return save_prefs_locked();
    }

    bool process_fetched_manifest(bool fetch_ok,
                                  std::string_view raw_json,
                                  const uint8_t trusted_pubkey[32],
                                  std::string_view current_version,
                                  uint64_t now_unix = 0u) {
        std::lock_guard<std::mutex> lk(m_);
        st_.last_check_unix = now_unix ? now_unix : static_cast<uint64_t>(std::time(nullptr));
        if (!fetch_ok || raw_json.empty()) {
            /* Quiet offline LAN: never emit error popups */
            st_.bg_state = "OFFLINE_IDLE";
            st_.update_available = false;
            return false;
        }
        chrono::manifest::ReleaseManifest mf{};
        std::string err;
        if (!chrono::manifest::parse_and_verify_manifest(raw_json, trusted_pubkey, mf, err)) {
            st_.bg_state = "TAMPER_REJECTED";
            st_.ed25519_verified = false;
            st_.update_available = false;
            return false;
        }
        st_.ed25519_verified = true;
        st_.latest_version = mf.version;
        st_.ota_size = mf.ota_size;
        st_.ota_sha256 = mf.ota_sha256;
        if (chrono::manifest::semver_compare(mf.version, current_version) > 0) {
            st_.update_available = true;
            st_.bg_state = "UPDATE_AVAILABLE";
            /* If a newer version than previously dismissed arrives, re-arm prompt */
            if (!last_prompted_ver_.empty() && last_prompted_ver_ != mf.version) {
                st_.session_dismissed = false;
            }
            last_prompted_ver_ = mf.version;
        } else {
            st_.update_available = false;
            st_.bg_state = "UP_TO_DATE";
        }
        return true;
    }

    bool apply_pref_action(std::string_view action, std::string_view ver, bool enabled) {
        std::lock_guard<std::mutex> lk(m_);
        if (action == "dismiss_later") {
            st_.session_dismissed = true;
            return true;
        }
        if (action == "skip_version") {
            prefs_.skipped_version = ver.empty() ? st_.latest_version : std::string(ver);
            return save_prefs_locked();
        }
        if (action == "set_auto_check") {
            prefs_.auto_check_github = enabled;
            return save_prefs_locked();
        }
        return false;
    }

    bool should_poll_now(uint64_t now_unix, bool admin_login_trigger) const {
        std::lock_guard<std::mutex> lk(m_);
        if (!prefs_.auto_check_github) return false;
        if (st_.last_check_unix == 0u) return true;
        const uint64_t elapsed = (now_unix > st_.last_check_unix) ? (now_unix - st_.last_check_unix) : 0u;
        if (admin_login_trigger) return elapsed >= 1800u; /* 30 min */
        return elapsed >= prefs_.check_interval_sec;
    }

    std::string manifest_url() const {
        std::lock_guard<std::mutex> lk(m_);
        return prefs_.custom_manifest_url.empty() ? std::string(kDefaultManifestUrl) : prefs_.custom_manifest_url;
    }

    BgUpdateSnapshot snapshot() const {
        std::lock_guard<std::mutex> lk(m_);
        BgUpdateSnapshot out = st_;
        out.auto_check_enabled = prefs_.auto_check_github;
        out.check_interval_sec = prefs_.check_interval_sec;
        out.skipped_version    = prefs_.skipped_version;
        return out;
    }

private:
    bool save_prefs_locked() const {
        const std::string tmp = prefs_path_ + ".tmp";
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << "{\"auto_check_github\":" << (prefs_.auto_check_github ? "true" : "false")
          << ",\"check_interval_sec\":" << prefs_.check_interval_sec
          << ",\"skipped_version\":\"" << prefs_.skipped_version
          << "\",\"custom_manifest_url\":\"" << prefs_.custom_manifest_url << "\"}\n";
        f.close();
        std::remove(prefs_path_.c_str());
        return std::rename(tmp.c_str(), prefs_path_.c_str()) == 0;
    }

    std::string        prefs_path_;
    mutable std::mutex m_;
    UpdatePrefs        prefs_{};
    BgUpdateSnapshot   st_{};
    std::string        last_prompted_ver_;
};

} /* namespace chrono::updater */
#endif /* CHRONO_SERVER_BG_UPDATER_HPP */
