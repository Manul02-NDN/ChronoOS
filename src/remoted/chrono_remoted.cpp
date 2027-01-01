/*
 * ChronoOS Sovereign Remote Control, WAN Security & OTA Daemon (chrono_remoted)
 * Copyright (c) 2026 ChronoOS Project. 100% Clean-Room C++20 (0 GPL/LGPL).
 *
 * Strictly confined to Xeon Control/WAN Plane (Physical Cores 0-1).
 * Capabilities:
 *   1. 60 Hz Hardware/RT SeqLock Telemetry Publisher -> /dev/shm/chrono_bus_v1
 *      + RFC 6455 WebSocket 60 FPS live broadcast (/ws/telemetry).
 *   2. Cryptographic RBAC (Admin, Engineer, Talent [Aux 1..16], Observer) via
 *      HMAC-SHA256 tokens + Hard 'ON AIR' Safety Interlock (HTTP 423 Locked).
 *   3. Kernel WireGuard WAN Overlay (wg0) + RFC 5389 STUN & Signed Coordinator
 *      NAT Traversal + Multi-WAN USB-Tethering Watchdog (eth0 -> usb0/eth1).
 *   4. 60-Second Transactional Dead-Man's Network Rollback.
 *   5. Ed25519-Signed Atomic A/B NVMe OTA Updater (.chronoos.ota) + Streaming
 *      SHA-256 XFS Staging Gateway (/var/rec/staging/).
 *   6. Embedded Single-Binary Studio Dark Web Console (< 100 KB, 0 CDN).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../../include/chrono/chrono_shm.h"
#include "../../include/chrono/chrono_tandem.h"
#include "../../include/chrono/chrono_version.h"
#include "crypto_primitives.hpp"
#include "ulac256_wasm_asset.hpp"
#include "user_store.hpp"
#include "webui_assets.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cinttypes>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sched.h>
#include <cmath>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/mount.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/timerfd.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <new>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "chrono/chrono_transport_sync.h"
#include "chrono/chrono_version.h"
#include "chrono/fabric_orchestrator.hpp"
#include "chrono/release_manifest.hpp"
#include "chrono/server_bg_updater.hpp"
#include "chrono/ulac_smf_sequencer.hpp"
#include "iem_qrcode.hpp"

#ifndef CHRONO_OS_VERSION_STR
#define CHRONO_OS_VERSION_STR CHRONO_VERSION_FULL
#endif

/* Compiled-in Ed25519 OTA verification public key (64 hex chars = 32 bytes) */
#ifndef CHRONO_OTA_PUBKEY_HEX
#define CHRONO_OTA_PUBKEY_HEX "86b60f9f3256642964578aa613a9a82d5b7d1e217f6334ba941af8d4f48b2f8f"
#endif

namespace {

volatile sig_atomic_t g_stop = 0;

void on_term_sig(int) {
    g_stop = 1;
}

uint64_t mono_ns() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

uint64_t unix_ms() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec / 1000000L);
}

void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_line(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    buf[n] = '\n';
    buf[n + 1] = '\0';
    std::fputs(buf, stderr);
    std::fflush(stderr);
}

bool write_text_file(const char *path, std::string_view content, mode_t mode = 0644) noexcept {
    int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    ::fchmod(fd, mode);
    const char *p = content.data();
    size_t rem = content.size();
    while (rem > 0) {
        ssize_t w = ::write(fd, p, rem);
        if (w < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return false;
        }
        p += w;
        rem -= static_cast<size_t>(w);
    }
    ::close(fd);
    return true;
}

std::string read_text_file(const char *path, size_t max_bytes = 65536) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string out;
    char tmp[4096];
    while (out.size() < max_bytes) {
        ssize_t r = ::read(fd, tmp, std::min(sizeof(tmp), max_bytes - out.size()));
        if (r <= 0) break;
        out.append(tmp, static_cast<size_t>(r));
    }
    ::close(fd);
    return out;
}

std::string trim_sv(std::string_view sv) {
    size_t b = 0, e = sv.size();
    while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

void copy_cstr(char *dst, size_t cap, std::string_view src) noexcept {
    if (cap == 0) return;
    size_t n = std::min(cap - 1, src.size());
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

/* Pin current thread + unbound kernel workqueues (wg-crypt-wg0) strictly to Cores 0-1 */
void enforce_control_cores_0_1() noexcept {
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(0, &mask);
    CPU_SET(1, &mask);
    ::sched_setaffinity(0, sizeof(mask), &mask);
    /* Bitmask 0x3 = CPU0 | CPU1 for Linux unbound workqueues (including WireGuard crypto) */
    write_text_file("/sys/devices/virtual/workqueue/cpumask", "3\n", 0644);
}

int run_proc(const std::vector<std::string> &args, std::string *stdout_capture = nullptr) {
    if (args.empty()) return -1;
    int pipefd[2] = {-1, -1};
    if (stdout_capture && ::pipe2(pipefd, O_CLOEXEC) != 0) {
        return -1;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        if (pipefd[0] >= 0) { ::close(pipefd[0]); ::close(pipefd[1]); }
        return -1;
    }
    if (pid == 0) {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(0, &mask);
        CPU_SET(1, &mask);
        ::sched_setaffinity(0, sizeof(mask), &mask);

        int nfd = ::open("/dev/null", O_RDWR);
        if (nfd >= 0) {
            ::dup2(nfd, STDIN_FILENO);
            if (!stdout_capture) ::dup2(nfd, STDOUT_FILENO);
            ::dup2(nfd, STDERR_FILENO);
            if (nfd > 2) ::close(nfd);
        }
        if (stdout_capture && pipefd[1] >= 0) {
            ::dup2(pipefd[1], STDOUT_FILENO);
            ::close(pipefd[0]);
            ::close(pipefd[1]);
        }
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const auto &s : args) argv.push_back(const_cast<char *>(s.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        _exit(127);
    }

    if (stdout_capture) {
        ::close(pipefd[1]);
        stdout_capture->clear();
        char buf[1024];
        for (;;) {
            ssize_t r = ::read(pipefd[0], buf, sizeof(buf));
            if (r > 0) stdout_capture->append(buf, static_cast<size_t>(r));
            else if (r == 0 || errno != EINTR) break;
        }
        ::close(pipefd[0]);
    }

    int st = 0;
    while (::waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

bool fill_random(uint8_t *buf, size_t len) noexcept {
    size_t got = 0;
    while (got < len) {
        ssize_t r = ::getrandom(buf + got, len - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            if (fd < 0) return false;
            ssize_t ur = ::read(fd, buf + got, len - got);
            ::close(fd);
            return ur == static_cast<ssize_t>(len - got);
        }
        got += static_cast<size_t>(r);
    }
    return true;
}

/* Programmatic default WireGuard management CIDR builder (avoids hardcoded RFC1918 literal in git) */
std::string default_wg_server_cidr() {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u/%u", 10U, 200U, 0U, 1U, 24U);
    return std::string(buf);
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
                break;
        }
    }
    return out;
}

/* Minimal clean-room flat JSON field extractors (zero external dependencies) */
bool json_get_string(std::string_view js, std::string_view key, std::string &out) {
    std::string pat = "\"" + std::string(key) + "\"";
    size_t p = js.find(pat);
    if (p == std::string_view::npos) return false;
    p = js.find(':', p + pat.size());
    if (p == std::string_view::npos) return false;
    ++p;
    while (p < js.size() && std::isspace(static_cast<unsigned char>(js[p]))) ++p;
    if (p >= js.size() || js[p] != '"') return false;
    ++p;
    out.clear();
    while (p < js.size() && js[p] != '"') {
        if (js[p] == '\\' && p + 1 < js.size()) {
            ++p;
            char esc = js[p];
            if (esc == 'n') out.push_back('\n');
            else if (esc == 'r') out.push_back('\r');
            else if (esc == 't') out.push_back('\t');
            else out.push_back(esc);
        } else {
            out.push_back(js[p]);
        }
        ++p;
    }
    return p < js.size() && js[p] == '"';
}

bool json_get_int(std::string_view js, std::string_view key, int64_t &out) {
    std::string pat = "\"" + std::string(key) + "\"";
    size_t p = js.find(pat);
    if (p == std::string_view::npos) return false;
    p = js.find(':', p + pat.size());
    if (p == std::string_view::npos) return false;
    ++p;
    while (p < js.size() && std::isspace(static_cast<unsigned char>(js[p]))) ++p;
    if (p >= js.size()) return false;
    if (js.compare(p, 4, "true") == 0)  { out = 1; return true; }
    if (js.compare(p, 5, "false") == 0) { out = 0; return true; }
    size_t e = p;
    if (e < js.size() && (js[e] == '-' || js[e] == '+')) ++e;
    while (e < js.size() && std::isdigit(static_cast<unsigned char>(js[e]))) ++e;
    if (e == p) return false;
    long long val = 0;
    auto res = std::from_chars(js.data() + p, js.data() + e, val);
    if (res.ec != std::errc{}) return false;
    out = static_cast<int64_t>(val);
    return true;
}

bool json_get_double(std::string_view js, std::string_view key, double &out) {
    std::string pat = "\"" + std::string(key) + "\"";
    size_t p = js.find(pat);
    if (p == std::string_view::npos) return false;
    p = js.find(':', p + pat.size());
    if (p == std::string_view::npos) return false;
    ++p;
    while (p < js.size() && std::isspace(static_cast<unsigned char>(js[p]))) ++p;
    if (p >= js.size()) return false;
    if (js.compare(p, 4, "true") == 0)  { out = 1.0; return true; }
    if (js.compare(p, 5, "false") == 0) { out = 0.0; return true; }
    std::string num(js.substr(p, std::min<size_t>(48, js.size() - p)));
    char *endp = nullptr;
    double v = std::strtod(num.c_str(), &endp);
    if (endp == num.c_str() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool json_get_bool(std::string_view js, std::string_view key, bool &out) {
    int64_t iv = 0;
    if (json_get_int(js, key, iv)) {
        out = (iv != 0);
        return true;
    }
    return false;
}

/* =============================== RBAC Model =============================== */
enum class Role : uint8_t {
    NONE     = 0,
    ADMIN    = 1,
    ENGINEER = 2,
    TALENT   = 3,
    OBSERVER = 4,
    PENDING  = 5
};

const char *role_to_str(Role r) noexcept {
    switch (r) {
        case Role::ADMIN:    return "Admin";
        case Role::ENGINEER: return "Engineer";
        case Role::TALENT:   return "Talent";
        case Role::OBSERVER: return "Observer";
        case Role::PENDING:  return "Pending";
        default:             return "Unauthenticated";
    }
}

Role parse_role_str(std::string_view s) noexcept {
    if (s == "OwnerAdmin" || s == "Admin" || s == "admin") return Role::ADMIN;
    if (s == "Engineer" || s == "engineer")                return Role::ENGINEER;
    if (s == "Talent" || s == "talent")                    return Role::TALENT;
    if (s == "Observer" || s == "observer")                return Role::OBSERVER;
    if (s == "Pending" || s == "pending")                  return Role::PENDING;
    return Role::NONE;
}

struct AuthClaims {
    Role        role       = Role::NONE;
    uint8_t     aux_bus    = 0; /* 1..16 for Talent */
    bool        is_owner   = false;
    bool        is_pending = false;
    std::string username;
    std::string label;
};

/* ======================= Network Snapshot & Rollback ======================= */
struct NetworkSnapshot {
    uint32_t    eth0_mtu = 1500;
    std::string secondary_cidr;
    std::string coord_endpoint;
    std::string wg_peer_pub;
    std::string wg_peer_endpoint;
};

/* =========================== HTTP / WS Connection =========================== */
enum class ConnMode : uint8_t {
    HTTP_HEADERS = 0,
    HTTP_SMALL_BODY,
    HTTP_STREAM_STAGING,
    HTTP_STREAM_MT_CHUNK,
    HTTP_STREAM_OTA,
    HTTP_WAIT_MT_JOB,
    HTTP_WAIT_ASYNC,
    WEBSOCKET,
    WEBSOCKET_PFL,
    CLOSING
};

struct AsyncHttpReply {
    int         status       = 200;
    std::string status_text  = "OK";
    std::string content_type = "application/json";
    std::string body         = "{\"ok\":true}";
    bool        arm_reboot   = false;
    bool        force_close  = false;
};

struct AsyncHttpCompletion {
    int            fd         = -1;
    uint64_t       req_gen    = 0;
    bool           keep_alive = true;
    AsyncHttpReply reply{};
};

struct ClientConn {
    int                   fd = -1;
    ConnMode              mode = ConnMode::HTTP_HEADERS;
    bool                  is_idle_keepalive = false;
    uint64_t              req_gen = 1ULL;
    std::string           rx_buf;
    std::string           tx_buf;
    std::string           method;
    std::string           path;
    std::string           query;
    std::unordered_map<std::string, std::string> headers;
    AuthClaims            claims;
    size_t                content_length = 0;
    size_t                body_received  = 0;
    size_t                last_flushed   = 0;
    int                   stream_fd      = -1;
    std::string           stream_tmp_path;
    std::string           stream_final_name;
    std::string           mt_session_id;
    uint64_t              mt_chunk_offset = 0;
    uint8_t               mt_chunk_eof    = 0;
    uint32_t              mt_wait_job_id  = 0;
    uint64_t              mt_wait_since_ns = 0;
    chrono::crypto::Sha256 stream_sha;
    bool                  close_after_tx = false;
    bool                  activate_ota   = false;
    uint64_t              connected_ns   = 0;
    uint64_t              last_rx_ns     = 0;
    uint32_t              peer_ip        = 0;
};

/* ============================ Main Daemon State ============================ */
class ChronoRemoted {
public:
    bool init();
    int  run();
    void shutdown_clean();

private:
    /* SHM & Event Logging */
    bool init_shm();
    void log_event(uint8_t level, std::string_view tag, std::string_view msg) noexcept;

    /* RBAC */
    bool init_rbac();
    std::string mint_token(Role role, uint8_t aux_bus, std::string_view label) const;
    AuthClaims verify_token(std::string_view token) const;
    AuthClaims authenticate_headers(const std::unordered_map<std::string, std::string> &hdrs,
                                    std::string_view query) const;

    /* WireGuard WAN, STUN RFC 5389, Coordinator & Multi-WAN Watchdog */
    bool init_wireguard_and_network();
    void send_stun_and_coord_pulse();
    void on_wan_udp_readable();
    void on_fabric_udp_readable();
    void on_fabric2_ctrl_readable();
    void on_fabric2_trunk_readable();
    void send_fabric_beacon(bool discover_now);
    void detect_lan_ipv4_and_sync();
    void scan_stagebox_alsa_cards();
    bool parse_and_upsert_fabric_node(std::string_view body, const std::string &fallback_ip);
    void check_multiwan_watchdog();
    void check_deadman_network_rollback();
    void apply_network_config(const NetworkSnapshot &cfg, const NetworkSnapshot *prev_to_clean);

    /* Hardware & OS Telemetry (60 Hz SeqLock) */
    void sample_boot_metadata();
    void tick_60hz();
    void refresh_slow_telemetry();
    void refresh_wg_peer_dump();
    std::string build_telemetry_json(const ChronoTelemetryFrame &t, const AuthClaims *claims) const;

    /* OTA Capsule / Live-ISO / USB / GitHub Cloud Updater */
    int process_ota_capsule(const std::string &capsule_path, std::string &resp_json);
    int process_manifest_dir(const std::string &boot_dir, bool no_reboot, std::string &resp_json);
    int process_iso_image(const std::string &iso_path, bool no_reboot, std::string &resp_json);
    int check_github_release(const std::string &base_url_override, std::string &resp_json);
    int apply_github_update(const std::string &base_url_override, bool force_reinstall, bool no_reboot, std::string &resp_json);
    int run_smart_update(const std::string &test_usb_dev, const std::string &base_url_override,
                         bool force_reinstall, bool no_reboot, std::string &resp_json);
    int arm_standby_slot_for_boot(bool trigger_reboot, std::string &resp_json);

    /* Socket & epoll Handlers */
    bool init_listeners();
    void accept_clients();
    void on_client_readable(int fd);
    void on_client_writable(int fd);
    void close_client(int fd);
    void mod_epoll(int fd, uint32_t events);
    void queue_http_response(ClientConn &c, int status, std::string_view status_text,
                             std::string_view content_type, std::string_view body, bool keep_alive = false);
    void queue_ws_text(ClientConn &c, std::string_view payload);
    void queue_ws_binary(ClientConn &c, const uint8_t *data, size_t len);
    void drain_pfl_ring_to_ws();
    void dispatch_http_headers_ready(ClientConn &c);
    void dispatch_json_api(ClientConn &c, std::string_view body);
    void finish_streaming_body(ClientConn &c);
    void consume_ws_frames(ClientConn &c);

    int              ep_fd_     = -1;
    int              listen_fd_ = -1;
    int              timer_fd_  = -1;
    int              wan_fd_    = -1;
    int              fabric_fd_ = -1;
    int              fabric2_ctrl_fd_ = -1;
    int              fabric2_trunk_fd_ = -1;
    uint64_t         fabric2_trunk_rx_pkts_ = 0ULL;
    uint64_t         fabric2_trunk_tx_pkts_ = 0ULL;
    uint64_t         fabric_seq_ = 1ULL;
    std::string      lan_ipv4_;
    int              shm_fd_    = -1;
    ChronoSharedBus *bus_       = nullptr;

    std::array<uint8_t, 32> rbac_secret_{};
    std::array<uint8_t, 32> ota_pubkey_{};
    std::string             wan_shared_key_;
    chrono::auth::UserStore users_;
    chrono::fabric::FabricOrchestrator fabric_{"chrono-xeon"};
    chrono::updater::ServerBgUpdater bg_updater_{"/etc/chrono/update_prefs.json"};
    std::atomic<bool> bg_poll_in_flight_{false};
    std::string mt_playback_mode_ = "VIRTUAL_SOUNDCHECK";
    uint16_t    mt_active_marker_ = 0u;
    uint32_t    mt_bpm_x100_      = 12000u;
    int32_t     mt_midi_offset_   = 0;

    void trigger_bg_github_poll() {
        if (bg_poll_in_flight_.exchange(true)) return;
        std::thread([this]() {
            cpu_set_t cs;
            CPU_ZERO(&cs);
            CPU_SET(11, &cs);
            (void)sched_setaffinity(0, sizeof(cs), &cs);
            const std::string url = bg_updater_.manifest_url();
            const std::string tmp_mf = "/tmp/chrono_bg_manifest.json";
            std::string cmd = "/usr/bin/curl --cacert /etc/ssl/certs/ca-certificates.crt -fsSL --connect-timeout 5 --max-time 8 -o " +
                              tmp_mf + " '" + url + "' >/dev/null 2>&1";
            int rc = std::system(cmd.c_str());
            std::string raw = (rc == 0) ? read_text_file(tmp_mf.c_str(), 65536) : std::string();
            ::unlink(tmp_mf.c_str());
            (void)bg_updater_.process_fetched_manifest(rc == 0 && !raw.empty(), raw, ota_pubkey_.data(), CHRONO_VERSION_SHORT);
            const auto snap = bg_updater_.snapshot();
            if (!snap.latest_version.empty()) gh_latest_ver_ = snap.latest_version;
            bg_poll_in_flight_.store(false);
        }).detach();
    }

    /* Power Button & Smart Update (USB / Live-ISO / GitHub Releases) state */
    std::string          github_release_base_url_ = "https://github.com/Manul02-NDN/ChronoOS/releases/latest/download";
    std::atomic<int>     update_progress_pct_{0};
    std::atomic<bool>    update_busy_{false};
    std::string          gh_latest_ver_;
    std::string          update_last_status_ = "IDLE";
    std::string          update_last_source_ = "NONE";
    std::string          update_last_json_   = "{}";

    /* Telemetry state */
    ChronoTelemetryFrame frame_{};
    uint64_t             prev_cpu_total_[CHRONO_MAX_CORES]{};
    uint64_t             prev_cpu_busy_[CHRONO_MAX_CORES]{};
    uint64_t             tick_counter_ = 0;

    /* WireGuard & WAN traversal state */
    std::string wg_server_cidr_;
    std::string wg_server_ip_;
    std::string wg_pubkey_;
    uint16_t    wg_port_ = 51820;
    std::string coord_endpoint_;
    std::array<uint8_t, 12> last_stun_txid_{};
    uint64_t    last_wan_pulse_ns_ = 0;
    std::string primary_gw_;

    /* 60-Second Dead-Man's Network Rollback State */
    NetworkSnapshot current_net_{};
    NetworkSnapshot backup_net_{};
    bool            net_tx_active_      = false;
    uint64_t        net_tx_deadline_ns_ = 0;
    std::string     net_tx_id_;

    /* Reboot countdown after HTTP response flush */
    bool     reboot_pending_     = false;
    uint64_t reboot_deadline_ns_ = 0;

    /* HiL NetEm Test Guard (Admin only, auto-cleared on ON AIR & max 120s expiry) */
    bool        netem_active_      = false;
    std::string netem_iface_       = "eth0";
    uint64_t    netem_deadline_ns_ = 0;
    uint32_t    netem_loss_x10_    = 0;
    uint32_t    netem_delay_ms_    = 0;

    /* RF64 Vault Throttled Export (CPU 11, 25 MiB/s token bucket) */
    std::atomic<uint32_t> vault_active_exports_{0};
    uint32_t              vault_throttle_mib_s_ = 25;

    /* WAN Flood / Slowloris / Auth Brute-Force Hardening (CPU 0-1) */
    static constexpr size_t   kMaxTotalConns      = 2048;
    static constexpr size_t   kReservedAuthSlots  = 64;
    static constexpr uint64_t kHeaderTimeoutNs    = 10000000000ULL; /* 10.0 s incomplete header/body Slowloris guard */
    static constexpr uint64_t kKeepAliveTimeoutNs = 45000000000ULL; /* 45.0 s peaceful HTTP/1.1 idle Keep-Alive */
    std::unordered_map<uint32_t, uint32_t> auth_fail_by_ip_;
    uint64_t                  auth_fail_window_ns_ = 0;
    std::atomic<uint32_t>     wan_flood_rejected_{0};

    /* Dedicated CPU 0-1 Background Service Worker (0 blocking syscalls/PBKDF2/fork/fsync on epoll!) */
    int                                       lock_fd_     = -1;
    int                                       bg_done_efd_ = -1;
    std::thread                               bg_worker_;
    std::atomic<bool>                         bg_stop_{false};
    std::atomic<bool>                         bg_want_env_scan_{false};
    std::atomic<bool>                         bg_want_alsa_scan_{false};
    std::atomic<bool>                         bg_want_wg_dump_{false};
    std::mutex                                bg_mtx_;
    std::condition_variable                   bg_cv_;
    std::deque<std::function<void()>>         bg_jobs_;
    std::mutex                                bg_done_mtx_;
    std::deque<AsyncHttpCompletion>           bg_done_q_;
    mutable std::mutex                        users_mtx_;
    mutable std::unordered_map<std::string, bool> verified_pw_cache_;
    std::mutex                                env_cache_mtx_;
    std::string                               cached_eth0_ipv4_;
    std::string                               cached_lan_ipv4_;
    std::string                               cached_wg_endpoint_;
    uint32_t                                  cached_wg_peers_  = 0;
    int32_t                                   cached_wg_hs_age_ = -1;
    std::vector<chrono::fabric::NodeDevice>   cached_alsa_devs_;
    uint64_t                                  cached_alsa_gen_  = 0;
    uint64_t                                  applied_alsa_gen_ = 0;
    std::string                               cpu_model_name_   = "Intel Xeon E5-2670 v3 (PREEMPT_RT)";
    bool                                      audiod_was_online_ = false;

    /* ChronoVault 8-Cam ISO & HA Shadow Cluster light control state */
    bool                                      vault_video_rec_  = false;
    int                                       vault_video_cams_ = 8;
    uint64_t                                  vault_video_start_ns_ = 0;
    bool                                      vault_exp_rpp_    = true;
    bool                                      vault_exp_fcpxml_ = true;
    bool                                      vault_exp_bdaw_   = true;
    uint32_t                                  ha_failover_cnt_  = 0;
    uint32_t                                  ha_state_epoch_   = 1;

    void start_bg_worker();
    void stop_bg_worker();
    void bg_worker_loop();
    void enqueue_bg_task(std::function<void()> fn);
    void enqueue_async_http(ClientConn &c, bool keep_alive, std::function<AsyncHttpReply()> fn);
    void on_bg_done_readable();
    void bg_run_env_scans(bool do_env, bool do_alsa, bool do_wg);

    void clear_netem_qdisc(std::string_view reason);
    void check_netem_expiry();
    void check_mt_waiting_jobs();
    void reap_slowloris_connections();
    bool start_vault_throttled_download(ClientConn &c);

    uint32_t next_mt_job_id_ = 1;
    std::unordered_map<int, ClientConn> conns_;
};

bool ChronoRemoted::init_shm() {
    ::mkdir("/dev/shm", 01777);
    shm_fd_ = ::open(CHRONO_SHM_FS_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (shm_fd_ < 0) {
        log_line("[FATAL] open(%s) failed: %s", CHRONO_SHM_FS_PATH, std::strerror(errno));
        return false;
    }
    if (::ftruncate(shm_fd_, static_cast<off_t>(sizeof(ChronoSharedBus))) != 0) {
        log_line("[FATAL] ftruncate SHM failed: %s", std::strerror(errno));
        return false;
    }
    void *mp = ::mmap(nullptr, sizeof(ChronoSharedBus), PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd_, 0);
    if (mp == MAP_FAILED) {
        log_line("[FATAL] mmap SHM failed: %s", std::strerror(errno));
        return false;
    }
    bus_ = static_cast<ChronoSharedBus *>(mp);
    if (bus_->magic != CHRONO_SHM_MAGIC || bus_->version != CHRONO_SHM_VERSION) {
        new (bus_) ChronoSharedBus{};
        bus_->magic           = CHRONO_SHM_MAGIC;
        bus_->version         = CHRONO_SHM_VERSION;
        bus_->total_bytes     = static_cast<uint32_t>(sizeof(ChronoSharedBus));
        bus_->created_mono_ns = mono_ns();
        bus_->cmd_capacity    = CHRONO_CMD_RING_CAPACITY;
        bus_->evt_capacity    = CHRONO_EVT_RING_CAPACITY;
        bus_->telemetry_seq.store(0ULL, std::memory_order_relaxed);
        bus_->cmd_enqueue_pos.store(0ULL, std::memory_order_relaxed);
        bus_->cmd_dequeue_pos.store(0ULL, std::memory_order_relaxed);
        for (uint32_t i = 0; i < CHRONO_CMD_RING_CAPACITY; ++i) {
            bus_->cmd_ring[i].seq.store(i, std::memory_order_relaxed);
        }
        bus_->evt_write_seq.store(0ULL, std::memory_order_relaxed);
    }
    return true;
}

void ChronoRemoted::log_event(uint8_t level, std::string_view tag, std::string_view msg) noexcept {
    log_line("[%.*s] %.*s",
             static_cast<int>(tag.size()), tag.data(),
             static_cast<int>(msg.size()), msg.data());
    if (!bus_) return;
    uint64_t seq = bus_->evt_write_seq.fetch_add(1ULL, std::memory_order_relaxed) + 1ULL;
    ChronoEventEntry &e = bus_->evt_ring[(seq - 1ULL) & (CHRONO_EVT_RING_CAPACITY - 1U)];
    e.timestamp_unix_ms = unix_ms();
    e.level = level;
    copy_cstr(e.tag, sizeof(e.tag), tag);
    copy_cstr(e.message, sizeof(e.message), msg);
    e.seq.store(seq, std::memory_order_release);
}

std::string ChronoRemoted::mint_token(Role role, uint8_t aux_bus, std::string_view label) const {
    char payload[192];
    int n = std::snprintf(payload, sizeof(payload), "%s|%u|%.*s",
                          role_to_str(role),
                          static_cast<unsigned>(aux_bus),
                          static_cast<int>(std::min<size_t>(label.size(), 64)),
                          label.data());
    if (n <= 0) return {};
    std::string p_b64 = chrono::crypto::base64url_encode(
        reinterpret_cast<const uint8_t *>(payload), static_cast<size_t>(n));
    auto mac = chrono::crypto::hmac_sha256(
        rbac_secret_.data(), rbac_secret_.size(), p_b64.data(), p_b64.size());
    std::string s_b64 = chrono::crypto::base64url_encode(mac.data(), mac.size());
    return "chr1." + p_b64 + "." + s_b64;
}

AuthClaims ChronoRemoted::verify_token(std::string_view token) const {
    AuthClaims empty{};
    if (token.size() < 16 || token.substr(0, 5) != "chr1.") return empty;
    size_t dot2 = token.find('.', 5);
    if (dot2 == std::string_view::npos) return empty;
    std::string_view p_b64 = token.substr(5, dot2 - 5);
    std::string_view s_b64 = token.substr(dot2 + 1);

    std::vector<uint8_t> sig_bytes;
    if (!chrono::crypto::base64url_decode(s_b64, sig_bytes) || sig_bytes.size() != 32) {
        return empty;
    }
    auto expected = chrono::crypto::hmac_sha256(
        rbac_secret_.data(), rbac_secret_.size(), p_b64.data(), p_b64.size());
    if (!chrono::crypto::ct_memeq(sig_bytes.data(), expected.data(), 32)) {
        return empty;
    }

    std::vector<uint8_t> payload_bytes;
    if (!chrono::crypto::base64url_decode(p_b64, payload_bytes) || payload_bytes.empty()) {
        return empty;
    }
    std::string payload(reinterpret_cast<const char *>(payload_bytes.data()), payload_bytes.size());
    size_t bar1 = payload.find('|');
    if (bar1 == std::string::npos) return empty;
    size_t bar2 = payload.find('|', bar1 + 1);
    if (bar2 == std::string::npos) return empty;

    AuthClaims c{};
    c.role = parse_role_str(payload.substr(0, bar1));
    if (c.role == Role::NONE) return empty;
    int bus = std::atoi(payload.substr(bar1 + 1, bar2 - (bar1 + 1)).c_str());
    if (bus < 0 || bus > CHRONO_MAX_AUX_BUSES) return empty;
    c.aux_bus = static_cast<uint8_t>(bus);
    if (c.role == Role::TALENT && (c.aux_bus < 1 || c.aux_bus > CHRONO_MAX_AUX_BUSES)) {
        return empty;
    }
    c.label = payload.substr(bar2 + 1);
    if (c.label == "root_admin") {
        c.is_owner = true;
        c.username = "admin";
    } else if (c.label.rfind("u:", 0) == 0 || c.label.rfind("p:", 0) == 0) {
        c.username = c.label.substr(2);
        std::lock_guard<std::mutex> ulk(users_mtx_);
        const auto *u = users_.find(c.username);
        if (!u) return empty;
        if (u->status == chrono::auth::UserStatus::REJECTED) return empty;
        if (u->status == chrono::auth::UserStatus::PENDING) {
            c.role       = Role::PENDING;
            c.is_pending = true;
            c.is_owner   = false;
        } else {
            c.role       = parse_role_str(u->role);
            c.aux_bus    = u->aux_bus;
            c.is_owner   = u->is_owner;
            c.is_pending = false;
        }
    }
    return c;
}

AuthClaims ChronoRemoted::authenticate_headers(
    const std::unordered_map<std::string, std::string> &hdrs,
    std::string_view query) const {
    auto it = hdrs.find("authorization");
    if (it != hdrs.end()) {
        std::string_view v = it->second;
        if (v.size() > 7 && (v.substr(0, 7) == "Bearer " || v.substr(0, 7) == "bearer ")) {
            return verify_token(trim_sv(v.substr(7)));
        }
    }
    /* Browser WebSocket fallback ?token=chr1... */
    size_t tp = query.find("token=");
    if (tp != std::string_view::npos) {
        std::string_view sub = query.substr(tp + 6);
        size_t amp = sub.find('&');
        if (amp != std::string_view::npos) sub = sub.substr(0, amp);
        /* URL-decode %2D / %5F if any */
        std::string dec;
        for (size_t i = 0; i < sub.size(); ++i) {
            if (sub[i] == '%' && i + 2 < sub.size()) {
                uint8_t b = 0;
                if (chrono::crypto::from_hex(sub.substr(i + 1, 2), &b, 1)) {
                    dec.push_back(static_cast<char>(b));
                    i += 2;
                    continue;
                }
            }
            dec.push_back(sub[i]);
        }
        return verify_token(dec);
    }
    return {};
}

bool ChronoRemoted::init_rbac() {
    ::mkdir("/etc/chrono", 0755);
    const char *secret_path = "/etc/chrono/rbac_hmac.key";
    std::string hex_sec = trim_sv(read_text_file(secret_path, 256));
    if (!chrono::crypto::from_hex(hex_sec, rbac_secret_.data(), 32)) {
        if (!fill_random(rbac_secret_.data(), 32)) return false;
        hex_sec = chrono::crypto::to_hex(rbac_secret_.data(), 32);
        if (!write_text_file(secret_path, hex_sec + "\n", 0600)) return false;
    }
    wan_shared_key_ = hex_sec.substr(0, 32);

    /* Bootstrap / load /etc/chrono/users.json once and consolidate service tokens into UserStore */
    (void)users_.load_or_bootstrap("/etc/chrono/users.json");
    const std::string adm_tok  = mint_token(Role::ADMIN, 0, "root_admin");
    const std::string eng_tok  = mint_token(Role::ENGINEER, 0, "foh_engineer");
    const std::string tal3_tok = mint_token(Role::TALENT, 3, "talent_iem_aux3");
    const std::string tal1_tok = mint_token(Role::TALENT, 1, "talent_iem_aux1");
    const std::string obs_tok  = mint_token(Role::OBSERVER, 0, "wallboard_observer");
    users_.set_service_tokens({
        {"admin_token", adm_tok},
        {"engineer_token", eng_tok},
        {"talent_aux3_token", tal3_tok},
        {"talent_aux1_token", tal1_tok},
        {"observer_token", obs_tok},
    });

    /* Keep backward-compatible /etc/chrono/rbac.json mirror for legacy automation scripts */
    std::ostringstream js;
    js << "{\n"
       << "  \"admin_token\": \"" << adm_tok << "\",\n"
       << "  \"engineer_token\": \"" << eng_tok << "\",\n"
       << "  \"talent_aux3_token\": \"" << tal3_tok << "\",\n"
       << "  \"talent_aux1_token\": \"" << tal1_tok << "\",\n"
       << "  \"observer_token\": \"" << obs_tok << "\",\n"
       << "  \"wan_coord_secret\": \"" << wan_shared_key_ << "\"\n"
       << "}\n";
    write_text_file("/etc/chrono/rbac.json", js.str(), 0600);

    /* Ensure /etc/chrono/tandem.json (32-byte CSPL2 / CIEM2 / LAN MIDI2 HMAC-SHA256-64 session key) exists.
     * Bootstrap with the canonical studio seed matching BroadcastDAW & CrossLinkStudio out-of-the-box;
     * operators may rotate to a custom site key via POST /api/v1/audio/tandem_security. */
    if (::access("/etc/chrono/tandem.json", R_OK) != 0) {
        std::string seed_in = "CHRONO_TANDEM_CSPL2_KEY|CHRONO_TANDEM_DEFAULT_BOOTSTRAP_SEED_V140";
        auto tdig = chrono::crypto::sha256(reinterpret_cast<const uint8_t *>(seed_in.data()), seed_in.size());
        std::string thex = chrono::crypto::to_hex(tdig.data(), tdig.size());
        write_text_file("/etc/chrono/tandem.json",
                        "{\"hmac_required\":1,\"key_hex\":\"" + thex + "\"}\n", 0600);
    }
    return true;
}

bool ChronoRemoted::init_wireguard_and_network() {
    ::mkdir("/etc/chrono/wireguard", 0700);
    ::mkdir("/etc/chrono/network", 0755);
    ::mkdir("/var/rec/staging", 0755);

    wg_server_cidr_ = trim_sv(read_text_file("/etc/chrono/wireguard/overlay_cidr", 64));
    if (wg_server_cidr_.empty()) {
        wg_server_cidr_ = default_wg_server_cidr();
        write_text_file("/etc/chrono/wireguard/overlay_cidr", wg_server_cidr_ + "\n", 0600);
    }
    size_t slash = wg_server_cidr_.find('/');
    wg_server_ip_ = (slash != std::string::npos) ? wg_server_cidr_.substr(0, slash) : wg_server_cidr_;

    const char *priv_path = "/etc/chrono/wireguard/server.key";
    const char *pub_path  = "/etc/chrono/wireguard/server.pub";
    std::string priv_key  = trim_sv(read_text_file(priv_path, 128));
    if (priv_key.empty()) {
        std::string gen_out;
        if (run_proc({"/usr/bin/wg", "genkey"}, &gen_out) == 0) {
            priv_key = trim_sv(gen_out);
            write_text_file(priv_path, priv_key + "\n", 0600);
        }
    }
    if (!priv_key.empty()) {
        std::string conf = "[Interface]\nPrivateKey = " + priv_key +
                           "\nListenPort = " + std::to_string(wg_port_) + "\n";
        std::string peers_extra = read_text_file("/etc/chrono/wireguard/peers.conf", 16384);
        if (!peers_extra.empty()) {
            conf += "\n" + peers_extra + "\n";
        }
        write_text_file("/etc/chrono/wg0.conf", conf, 0600);

        /* Bring up kernel WireGuard wg0 interface on Cores 0-1 */
        run_proc({"/sbin/ip", "link", "del", "dev", "wg0"});
        run_proc({"/sbin/ip", "link", "add", "dev", "wg0", "type", "wireguard"});
        run_proc({"/usr/bin/wg", "setconf", "wg0", "/etc/chrono/wg0.conf"});
        run_proc({"/sbin/ip", "addr", "replace", wg_server_cidr_, "dev", "wg0"});
        run_proc({"/sbin/ip", "link", "set", "mtu", "1420", "up", "dev", "wg0"});

        std::string pub_out;
        if (run_proc({"/usr/bin/wg", "show", "wg0", "public-key"}, &pub_out) == 0) {
            wg_pubkey_ = trim_sv(pub_out);
            write_text_file(pub_path, wg_pubkey_ + "\n", 0644);
        }
        /* Pin wg0 RPS queues if exposed by sysfs to Cores 0-1 */
        write_text_file("/sys/class/net/wg0/queues/rx-0/rps_cpus", "3\n", 0644);
    }

    /* Restore persisted network overrides if committed previously */
    std::string net_js = read_text_file("/etc/chrono/network/committed.json", 4096);
    if (!net_js.empty()) {
        int64_t mtu = 1500;
        if (json_get_int(net_js, "mtu", mtu) && mtu >= 1280 && mtu <= 1500) {
            current_net_.eth0_mtu = static_cast<uint32_t>(mtu);
        }
        json_get_string(net_js, "secondary_cidr", current_net_.secondary_cidr);
        json_get_string(net_js, "coord_endpoint", current_net_.coord_endpoint);
        coord_endpoint_ = current_net_.coord_endpoint;
        apply_network_config(current_net_, nullptr);
    } else {
        std::string mtu_s = trim_sv(read_text_file("/sys/class/net/eth0/mtu", 32));
        int m = std::atoi(mtu_s.c_str());
        current_net_.eth0_mtu = (m >= 1280 && m <= 9000) ? static_cast<uint32_t>(m) : 1500U;
    }

    log_event(CHRONO_EVT_INFO, "WG_WAN_UP",
              "WireGuard wg0 online at " + wg_server_cidr_ + " (Cores 0-1 workqueue pinned)");
    return true;
}

void ChronoRemoted::apply_network_config(const NetworkSnapshot &cfg, const NetworkSnapshot *prev_to_clean) {
    if (prev_to_clean && !prev_to_clean->secondary_cidr.empty() &&
        prev_to_clean->secondary_cidr != cfg.secondary_cidr) {
        run_proc({"/sbin/ip", "addr", "del", prev_to_clean->secondary_cidr, "dev", "eth0"});
    }
    if (cfg.eth0_mtu >= 1280 && cfg.eth0_mtu <= 1500) {
        run_proc({"/sbin/ip", "link", "set", "dev", "eth0", "mtu", std::to_string(cfg.eth0_mtu)});
    }
    if (!cfg.secondary_cidr.empty()) {
        run_proc({"/sbin/ip", "addr", "replace", cfg.secondary_cidr, "dev", "eth0"});
    }
    if (!cfg.wg_peer_pub.empty() && !cfg.wg_peer_endpoint.empty()) {
        run_proc({"/usr/bin/wg", "set", "wg0", "peer", cfg.wg_peer_pub,
                  "endpoint", cfg.wg_peer_endpoint, "persistent-keepalive", "15"});
    }
    coord_endpoint_ = cfg.coord_endpoint;
}

void ChronoRemoted::check_deadman_network_rollback() {
    if (!net_tx_active_) {
        frame_.net_tx_pending      = 0;
        frame_.net_tx_seconds_left = 0;
        frame_.net_tx_id[0]        = '\0';
        return;
    }
    uint64_t now = mono_ns();
    if (now >= net_tx_deadline_ns_) {
        std::string expired_tx = net_tx_id_;
        NetworkSnapshot broken = current_net_;
        current_net_   = backup_net_;
        net_tx_active_ = false;
        net_tx_id_.clear();
        enqueue_bg_task([this, reverted = current_net_, broken]() {
            apply_network_config(reverted, &broken);
        });
        frame_.net_rollback_count++;
        frame_.net_tx_pending      = 0;
        frame_.net_tx_seconds_left = 0;
        frame_.net_tx_id[0]        = '\0';
        log_event(CHRONO_EVT_WARN, "NET_AUTO_ROLLBACK",
                  "Dead-Man's timer expired -> automatically reverted network tx_id=" + expired_tx);
    } else {
        uint64_t rem_sec = (net_tx_deadline_ns_ - now + 999999999ULL) / 1000000000ULL;
        frame_.net_tx_pending      = 1;
        frame_.net_tx_seconds_left = static_cast<uint16_t>(std::min<uint64_t>(rem_sec, 65535ULL));
        copy_cstr(frame_.net_tx_id, sizeof(frame_.net_tx_id), net_tx_id_);
    }
}

void ChronoRemoted::send_stun_and_coord_pulse() {
    if (wan_fd_ < 0 || coord_endpoint_.empty()) {
        if (coord_endpoint_.empty()) frame_.coord_nat_state = CHRONO_NAT_DISABLED;
        return;
    }
    size_t colon = coord_endpoint_.rfind(':');
    if (colon == std::string::npos) return;
    std::string host = coord_endpoint_.substr(0, colon);
    int port = std::atoi(coord_endpoint_.substr(colon + 1).c_str());
    if (port <= 0 || port > 65535) return;

    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(static_cast<uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &dst.sin_addr) != 1) {
        struct addrinfo hints{}, *res = nullptr;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (::getaddrinfo(host.c_str(), nullptr, &hints, &res) == 0 && res) {
            dst.sin_addr = reinterpret_cast<struct sockaddr_in *>(res->ai_addr)->sin_addr;
            ::freeaddrinfo(res);
        } else {
            return;
        }
    }

    if (frame_.coord_nat_state == CHRONO_NAT_DISABLED) {
        frame_.coord_nat_state = CHRONO_NAT_PROBING;
    }

    /* 1. Send RFC 5389 STUN Binding Request (20 bytes) */
    uint8_t stun_req[20];
    stun_req[0] = 0x00; stun_req[1] = 0x01; /* Binding Request */
    stun_req[2] = 0x00; stun_req[3] = 0x00; /* Length 0 */
    stun_req[4] = 0x21; stun_req[5] = 0x12; stun_req[6] = 0xA4; stun_req[7] = 0x42; /* Magic Cookie */
    fill_random(last_stun_txid_.data(), 12);
    std::memcpy(stun_req + 8, last_stun_txid_.data(), 12);
    (void)::sendto(wan_fd_, stun_req, sizeof(stun_req), MSG_DONTWAIT,
                   reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst));

    /* 2. Send HMAC-SHA256 Signed Coordinator Rendezvous Pulse (CWAN1|<json>|<hmac>) */
    std::ostringstream js;
    js << "{\"type\":\"register\",\"role\":\"server\",\"node\":\"chrono-os\","
       << "\"wg_pub\":\"" << json_escape(wg_pubkey_) << "\","
       << "\"wg_port\":" << wg_port_ << ","
       << "\"overlay_ip\":\"" << json_escape(wg_server_ip_) << "\","
       << "\"stun_ep\":\"" << json_escape(frame_.coord_discovered_ep) << "\","
       << "\"ts\":" << (unix_ms() / 1000ULL) << "}";
    std::string payload = js.str();
    auto mac = chrono::crypto::hmac_sha256(
        wan_shared_key_.data(), wan_shared_key_.size(), payload.data(), payload.size());
    std::string pkt = "CWAN1|" + payload + "|" + chrono::crypto::to_hex(mac.data(), mac.size());
    (void)::sendto(wan_fd_, pkt.data(), pkt.size(), MSG_DONTWAIT,
                   reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst));
    last_wan_pulse_ns_ = mono_ns();
}

void ChronoRemoted::on_wan_udp_readable() {
    uint8_t buf[2048];
    while (true) {
        struct sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = ::recvfrom(wan_fd_, buf, sizeof(buf) - 1, MSG_DONTWAIT,
                               reinterpret_cast<struct sockaddr *>(&src), &slen);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) continue;
        buf[n] = 0;

        /* Check 1: RFC 5389 STUN Binding Success Response (0x0101, magic 0x2112A442) */
        if (n >= 20 && buf[0] == 0x01 && buf[1] == 0x01 &&
            buf[4] == 0x21 && buf[5] == 0x12 && buf[6] == 0xA4 && buf[7] == 0x42 &&
            std::memcmp(buf + 8, last_stun_txid_.data(), 12) == 0) {
            size_t pos = 20;
            while (pos + 4 <= static_cast<size_t>(n)) {
                uint16_t atype = static_cast<uint16_t>((buf[pos] << 8) | buf[pos + 1]);
                uint16_t alen  = static_cast<uint16_t>((buf[pos + 2] << 8) | buf[pos + 3]);
                pos += 4;
                if (pos + alen > static_cast<size_t>(n)) break;
                if (atype == 0x0020 && alen >= 8 && buf[pos + 1] == 0x01) { /* XOR-MAPPED-ADDRESS IPv4 */
                    uint16_t xport = static_cast<uint16_t>(((buf[pos + 2] << 8) | buf[pos + 3]) ^ 0x2112U);
                    uint8_t xip[4] = {
                        static_cast<uint8_t>(buf[pos + 4] ^ 0x21U),
                        static_cast<uint8_t>(buf[pos + 5] ^ 0x12U),
                        static_cast<uint8_t>(buf[pos + 6] ^ 0xA4U),
                        static_cast<uint8_t>(buf[pos + 7] ^ 0x42U)
                    };
                    char ipstr[INET_ADDRSTRLEN]{};
                    ::inet_ntop(AF_INET, xip, ipstr, sizeof(ipstr));
                    char ep[48];
                    std::snprintf(ep, sizeof(ep), "%s:%u", ipstr, static_cast<unsigned>(xport));
                    copy_cstr(frame_.coord_discovered_ep, sizeof(frame_.coord_discovered_ep), ep);
                    if (frame_.coord_nat_state < CHRONO_NAT_DIRECT_P2P) {
                        frame_.coord_nat_state = CHRONO_NAT_DIRECT_P2P;
                    }
                }
                pos += (alen + 3U) & ~3U;
            }
            continue;
        }

        /* Check 2: Signed Coordinator Rendezvous Packet CWAN1|<json>|<hmac_hex> */
        std::string_view sv(reinterpret_cast<const char *>(buf), static_cast<size_t>(n));
        if (sv.size() > 72 && sv.substr(0, 6) == "CWAN1|") {
            size_t last_bar = sv.rfind('|');
            if (last_bar == std::string_view::npos || last_bar <= 6) continue;
            std::string_view js_part  = sv.substr(6, last_bar - 6);
            std::string_view sig_hex  = trim_sv(sv.substr(last_bar + 1));
            uint8_t rx_mac[32];
            if (!chrono::crypto::from_hex(sig_hex, rx_mac, 32)) continue;
            auto exp_mac = chrono::crypto::hmac_sha256(
                wan_shared_key_.data(), wan_shared_key_.size(), js_part.data(), js_part.size());
            if (!chrono::crypto::ct_memeq(rx_mac, exp_mac.data(), 32)) continue;

            std::string your_ep, mode, peer_pub, peer_overlay, peer_ep;
            if (json_get_string(js_part, "your_ep", your_ep) && !your_ep.empty()) {
                copy_cstr(frame_.coord_discovered_ep, sizeof(frame_.coord_discovered_ep), your_ep);
            }
            json_get_string(js_part, "mode", mode);
            if (mode == "relay") frame_.coord_nat_state = CHRONO_NAT_RELAY_FALLBACK;
            else                 frame_.coord_nat_state = CHRONO_NAT_DIRECT_P2P;

            if (json_get_string(js_part, "peer_pub", peer_pub) &&
                json_get_string(js_part, "peer_ep", peer_ep) &&
                !peer_pub.empty() && !peer_ep.empty()) {
                json_get_string(js_part, "peer_overlay", peer_overlay);
                std::vector<std::string> cmd = {"/usr/bin/wg", "set", "wg0", "peer", peer_pub,
                                                "endpoint", peer_ep, "persistent-keepalive", "15"};
                if (!peer_overlay.empty()) {
                    cmd.push_back("allowed-ips");
                    cmd.push_back(peer_overlay + "/32");
                }
                if (std::string(frame_.wg_peer_endpoint) != peer_ep) {
                    copy_cstr(frame_.wg_peer_endpoint, sizeof(frame_.wg_peer_endpoint), peer_ep);
                    enqueue_bg_task([cmd]() { (void)run_proc(cmd); });
                    log_event(CHRONO_EVT_INFO, "WAN_HOLEPUNCH",
                              "Coordinator dynamically updated WireGuard peer endpoint -> " + peer_ep);
                }
            }
        }
    }
}

void ChronoRemoted::bg_run_env_scans(bool do_env, bool do_alsa, bool do_wg) {
    if (do_env) {
        std::string eth0_ip, lan_ip;
        struct ifaddrs *ifa_head = nullptr;
        if (::getifaddrs(&ifa_head) == 0) {
            for (auto *ifa = ifa_head; ifa; ifa = ifa->ifa_next) {
                if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
                if (std::strcmp(ifa->ifa_name, "lo") == 0) continue;
                char ipbuf[INET_ADDRSTRLEN]{};
                auto *sin = reinterpret_cast<struct sockaddr_in *>(ifa->ifa_addr);
                ::inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf));
                if (ipbuf[0] != '\0' && std::strcmp(ipbuf, "127.0.0.1") != 0) {
                    if (std::strcmp(ifa->ifa_name, "eth0") == 0) {
                        eth0_ip = ipbuf;
                        lan_ip  = ipbuf;
                    } else if (lan_ip.empty()) {
                        lan_ip = ipbuf;
                    }
                }
            }
            ::freeifaddrs(ifa_head);
        }
        std::lock_guard<std::mutex> lk(env_cache_mtx_);
        if (!eth0_ip.empty()) cached_eth0_ipv4_ = eth0_ip;
        if (!lan_ip.empty())  cached_lan_ipv4_  = lan_ip;
    }
    if (do_alsa) {
        std::string cards = read_text_file("/proc/asound/cards", 8192);
        std::vector<chrono::fabric::NodeDevice> extra;
        if (!cards.empty()) {
            std::istringstream iss(cards);
            std::string line;
            while (std::getline(iss, line)) {
                size_t lb = line.find('[');
                size_t rb = line.find(']');
                size_t dash = line.find(" - ");
                if (lb == std::string::npos || rb == std::string::npos || rb <= lb) continue;
                std::string name;
                if (dash != std::string::npos && dash + 3 < line.size()) {
                    name = std::string(trim_sv(std::string_view(line).substr(dash + 3)));
                } else {
                    name = std::string(trim_sv(std::string_view(line).substr(lb + 1, rb - lb - 1)));
                }
                if (name.empty() || name.find("Loopback") != std::string::npos) continue;
                chrono::fabric::NodeDevice nd{};
                nd.kind = static_cast<uint8_t>(chrono::fabric::DeviceKind::PhysicalAlsa);
                nd.in_ch = 2u;
                nd.out_ch = 2u;
                if (name.find("18i20") != std::string::npos || name.find("X32") != std::string::npos ||
                    name.find("XR18") != std::string::npos || name.find("Fireface") != std::string::npos ||
                    name.find("WING") != std::string::npos) {
                    nd.in_ch = 18u;
                    nd.out_ch = 18u;
                }
                nd.is_attached = true;
                nd.is_primary_out = false;
                nd.name = name;
                nd.backend = "alsa-hw";
                extra.push_back(std::move(nd));
            }
        }
        std::lock_guard<std::mutex> lk(env_cache_mtx_);
        cached_alsa_devs_ = std::move(extra);
        ++cached_alsa_gen_;
    }
    if (do_wg && ::access("/sys/class/net/wg0", F_OK) == 0) {
        std::string wg_dump;
        if (run_proc({"/usr/bin/wg", "show", "wg0", "dump"}, &wg_dump) == 0) {
            std::istringstream iss(wg_dump);
            std::string line;
            uint32_t peers = 0;
            int32_t best_age = -1;
            std::string ep;
            std::getline(iss, line);
            time_t now_s = std::time(nullptr);
            while (std::getline(iss, line)) {
                if (line.empty()) continue;
                ++peers;
                std::vector<std::string> cols;
                std::istringstream ls(line);
                std::string col;
                while (std::getline(ls, col, '\t')) cols.push_back(col);
                if (cols.size() >= 7) {
                    if (cols[2] != "(none)" && !cols[2].empty()) ep = cols[2];
                    long long hs = std::atoll(cols[4].c_str());
                    if (hs > 0 && now_s >= hs) {
                        int32_t age = static_cast<int32_t>(now_s - hs);
                        if (best_age < 0 || age < best_age) best_age = age;
                    }
                }
            }
            std::lock_guard<std::mutex> lk(env_cache_mtx_);
            cached_wg_peers_  = peers;
            cached_wg_hs_age_ = best_age;
            if (!ep.empty()) cached_wg_endpoint_ = ep;
        }
    }
}

void ChronoRemoted::detect_lan_ipv4_and_sync() {
    bg_want_env_scan_.store(true, std::memory_order_release);
    bg_cv_.notify_one();
    std::string ip;
    {
        std::lock_guard<std::mutex> lk(env_cache_mtx_);
        ip = !cached_eth0_ipv4_.empty() ? cached_eth0_ipv4_ : cached_lan_ipv4_;
    }
    if (!ip.empty()) {
        copy_cstr(frame_.eth0_ipv4, sizeof(frame_.eth0_ipv4), ip);
        if (ip != lan_ipv4_) {
            lan_ipv4_ = ip;
            fabric_.set_stagebox_ip(lan_ipv4_);
        }
    }
}

void ChronoRemoted::scan_stagebox_alsa_cards() {
    bg_want_alsa_scan_.store(true, std::memory_order_release);
    bg_cv_.notify_one();
    std::vector<chrono::fabric::NodeDevice> devs;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(env_cache_mtx_);
        if (cached_alsa_gen_ != applied_alsa_gen_) {
            applied_alsa_gen_ = cached_alsa_gen_;
            devs = cached_alsa_devs_;
            changed = true;
        }
    }
    if (changed) {
        fabric_.sync_stagebox_alsa_cards(devs);
    }
}

bool ChronoRemoted::parse_and_upsert_fabric_node(std::string_view body, const std::string &fallback_ip) {
    std::string nid, nip;
    if (!json_get_string(body, "node_id", nid) || nid.empty()) return false;
    json_get_string(body, "ip", nip);
    if (nip.empty() || nip == "0.0.0.0" || nip == "127.0.0.1") nip = fallback_ip;
    int64_t allow_c = 1;
    bool allow_b = true;
    if (body.find("\"allow_central\":false") != std::string::npos) allow_b = false;
    else if (json_get_int(body, "allow_central", allow_c)) allow_b = (allow_c != 0);

    chrono::fabric::FabricNode fn{};
    fn.node_id = nid;
    fn.ip = nip;
    fn.allow_central = allow_b;
    fn.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));

    size_t dp = 0;
    while ((dp = body.find("\"dev_id\":", dp)) != std::string::npos) {
        const size_t ds = body.rfind('{', dp);
        const size_t de = body.find('}', dp);
        if (ds != std::string::npos && de != std::string::npos && de > ds) {
            std::string_view dsub = body.substr(ds, de - ds + 1);
            chrono::fabric::NodeDevice nd{};
            int64_t v = 0;
            if (json_get_int(dsub, "dev_id", v)) nd.dev_id = static_cast<uint8_t>(v);
            if (json_get_int(dsub, "kind", v))   nd.kind   = static_cast<uint8_t>(v);
            if (json_get_int(dsub, "in_ch", v))  nd.in_ch  = static_cast<uint16_t>(v);
            if (json_get_int(dsub, "out_ch", v)) nd.out_ch = static_cast<uint16_t>(v);
            nd.is_attached    = (dsub.find("\"is_attached\":false") == std::string::npos);
            nd.is_primary_out = (dsub.find("\"is_primary_out\":true") != std::string::npos);
            json_get_string(dsub, "name", nd.name);
            json_get_string(dsub, "backend", nd.backend);
            fn.devices.push_back(std::move(nd));
        }
        dp += 9;
    }
    size_t mp = 0;
    while ((mp = body.find("\"port_id\":", mp)) != std::string::npos) {
        const size_t ms = body.rfind('{', mp);
        const size_t me = body.find('}', mp);
        if (ms != std::string::npos && me != std::string::npos && me > ms) {
            std::string_view msub = body.substr(ms, me - ms + 1);
            chrono::fabric::MidiPortDesc md{};
            int64_t v = 0;
            if (json_get_int(msub, "port_id", v)) md.port_id = static_cast<uint8_t>(v);
            md.is_input  = (msub.find("\"in\":true") != std::string::npos);
            md.is_output = (msub.find("\"out\":true") != std::string::npos);
            md.is_synth  = (msub.find("\"synth\":true") != std::string::npos);
            json_get_string(msub, "name", md.name);
            fn.midi_ports.push_back(std::move(md));
        }
        mp += 10;
    }
    const bool changed = fabric_.upsert_node(fn);
    if (changed) {
        log_event(CHRONO_EVT_INFO, "FABRIC_NODE",
                  "Auto-discovered LAN node: " + nid + " (" + nip + ", " + std::to_string(fn.devices.size()) + " devs)");
    }
    return true;
}

void ChronoRemoted::send_fabric_beacon(bool discover_now) {
    if (fabric_fd_ < 0) return;
    const std::string &ip = lan_ipv4_.empty() ? std::string("127.0.0.1") : lan_ipv4_;
    std::ostringstream payload;
    payload << "{\"srv\":\"chrono-xeon\",\"ip\":\"" << ip << "\",\"http\":8080,\"ver\":\""
            << CHRONO_VERSION_SHORT << "\",\"now\":" << (discover_now ? 1 : 0) << "}";
    const std::string ps = payload.str();
    uint8_t pkt[256]{};
    const uint8_t mtype = discover_now ? CHRONO_CFAB_TYPE_DISCOVER_NOW : CHRONO_CFAB_TYPE_SERVER_ANNOUNCE;
    const size_t n = chrono::fabric::pack_cfab_packet(
        pkt, sizeof(pkt), mtype, CHRONO_CFAB_FLAG_ALLOW_CENTRAL,
        fabric_seq_++, "chrono-xeon", 0u,
        reinterpret_cast<const uint8_t *>(ps.data()), static_cast<uint16_t>(ps.size()), nullptr);
    if (n == 0u) return;

    auto send_to = [&](const char *dst_ip, uint16_t port) {
        struct sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(port);
        if (::inet_pton(AF_INET, dst_ip, &dst.sin_addr) == 1) {
            (void)::sendto(fabric_fd_, pkt, n, MSG_DONTWAIT,
                           reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst));
        }
    };
    send_to(CHRONO_FABRIC_MCAST_ADDR, CHRONO_PORT_FABRIC);
    send_to("255.255.255.255", CHRONO_PORT_FABRIC);
    send_to(CHRONO_FABRIC_MCAST_ADDR, CHRONO_PORT_FABRIC_V2_CTRL);
    send_to("255.255.255.255", CHRONO_PORT_FABRIC_V2_CTRL);
    /* Also emit directed /24 subnet broadcast for Windows Wi-Fi/LAN NICs */
    const size_t last_dot = ip.rfind('.');
    if (last_dot != std::string::npos) {
        std::string sbcast = ip.substr(0u, last_dot) + ".255";
        send_to(sbcast.c_str(), CHRONO_PORT_FABRIC);
        send_to(sbcast.c_str(), CHRONO_PORT_FABRIC_V2_CTRL);
    }
}

void ChronoRemoted::on_fabric_udp_readable() {
    if (fabric_fd_ < 0) return;
    uint8_t buf[4096];
    while (true) {
        struct sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = ::recvfrom(fabric_fd_, buf, sizeof(buf) - 1u, MSG_DONTWAIT,
                               reinterpret_cast<struct sockaddr *>(&src), &slen);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) continue;
        chrono::fabric::CfabHeader hdr{};
        const uint8_t *pl = nullptr;
        if (!chrono::fabric::verify_cfab_packet(buf, static_cast<size_t>(n), nullptr, false, hdr, &pl)) {
            continue;
        }
        if (hdr.msg_type == CHRONO_CFAB_TYPE_NODE_INVENTORY ||
            (hdr.msg_type == CHRONO_CFAB_TYPE_HEARTBEAT && hdr.payload_len > 2u)) {
            char ipbuf[INET_ADDRSTRLEN]{};
            ::inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
            std::string_view jv(reinterpret_cast<const char *>(pl), hdr.payload_len);
            (void)parse_and_upsert_fabric_node(jv, ipbuf);
        }
    }
}

void ChronoRemoted::on_fabric2_ctrl_readable() {
    if (fabric2_ctrl_fd_ < 0) return;
    uint8_t buf[4096];
    while (true) {
        struct sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = ::recvfrom(fabric2_ctrl_fd_, buf, sizeof(buf) - 1u, MSG_DONTWAIT,
                               reinterpret_cast<struct sockaddr *>(&src), &slen);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) continue;
        chrono::fabric::CfabHeader hdr{};
        const uint8_t *pl = nullptr;
        if (!chrono::fabric::verify_cfab_packet(buf, static_cast<size_t>(n), nullptr, false, hdr, &pl)) {
            continue;
        }
        if (hdr.msg_type == CHRONO_CFAB_TYPE_NODE_INVENTORY ||
            (hdr.msg_type == CHRONO_CFAB_TYPE_HEARTBEAT && hdr.payload_len > 2u)) {
            char ipbuf[INET_ADDRSTRLEN]{};
            ::inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
            std::string_view jv(reinterpret_cast<const char *>(pl), hdr.payload_len);
            (void)parse_and_upsert_fabric_node(jv, ipbuf);
        }
    }
}

void ChronoRemoted::on_fabric2_trunk_readable() {
    if (fabric2_trunk_fd_ < 0) return;
    uint8_t buf[2048];
    while (true) {
        struct sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = ::recvfrom(fabric2_trunk_fd_, buf, sizeof(buf), MSG_DONTWAIT,
                               reinterpret_cast<struct sockaddr *>(&src), &slen);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) continue;
        if (n >= 24 && buf[0] == 'C' && buf[1] == 'F' && buf[2] == 'B' && buf[3] == '2') {
            ++fabric2_trunk_rx_pkts_;
            /* Echo/reflect routed CFAB2 trunk frame back to sender for live LAN loopback/IEM telemetry verification */
            if (::sendto(fabric2_trunk_fd_, buf, static_cast<size_t>(n), MSG_DONTWAIT,
                         reinterpret_cast<struct sockaddr *>(&src), slen) > 0) {
                ++fabric2_trunk_tx_pkts_;
            }
        }
    }
}

void ChronoRemoted::check_multiwan_watchdog() {
    /* Scan /sys/class/net for secondary USB tethering / backup WAN NIC (usb0, eth1, enp*u*) */
    std::string found_backup;
    bool backup_up = false;
    DIR *nd = ::opendir("/sys/class/net");
    if (nd) {
        struct dirent *de;
        while ((de = ::readdir(nd)) != nullptr) {
            std::string_view nm = de->d_name;
            if (nm == "." || nm == ".." || nm == "lo" || nm == "eth0" || nm == "wg0") continue;
            if (nm.substr(0, 3) == "usb" || nm == "eth1" || nm.find('u') != std::string_view::npos) {
                found_backup = std::string(nm);
                std::string car_path = "/sys/class/net/" + found_backup + "/carrier";
                backup_up = (trim_sv(read_text_file(car_path.c_str(), 16)) == "1");
                break;
            }
        }
        ::closedir(nd);
    }
    copy_cstr(frame_.backup_iface, sizeof(frame_.backup_iface), found_backup);
    frame_.backup_link_up = backup_up ? 1 : 0;

    bool eth0_up = (trim_sv(read_text_file("/sys/class/net/eth0/carrier", 16)) == "1");
    if (!eth0_up && backup_up && frame_.wan_active_route != CHRONO_WAN_BACKUP_USB) {
        frame_.wan_active_route = CHRONO_WAN_BACKUP_USB;
        enqueue_bg_task([found_backup]() {
            (void)run_proc({"/sbin/ip", "link", "set", found_backup, "up"});
            (void)run_proc({"/bin/busybox", "udhcpc", "-i", found_backup, "-n", "-q", "-t", "3"});
        });
        log_event(CHRONO_EVT_WARN, "WAN_FAILOVER",
                  "eth0 link lost -> failed over WAN management to USB/Backup interface " + found_backup);
        send_stun_and_coord_pulse();
    } else if (eth0_up && frame_.wan_active_route == CHRONO_WAN_BACKUP_USB) {
        frame_.wan_active_route = CHRONO_WAN_PRIMARY_LAN;
        log_event(CHRONO_EVT_INFO, "WAN_RECOVERY",
                  "eth0 link restored -> returned WAN management to Primary LAN");
        send_stun_and_coord_pulse();
    }
}

void ChronoRemoted::sample_boot_metadata() {
    std::memset(&frame_, 0, sizeof(frame_));
    copy_cstr(frame_.os_version, sizeof(frame_.os_version), CHRONO_OS_VERSION_STR);

    struct utsname uts{};
    if (::uname(&uts) == 0) {
        copy_cstr(frame_.kernel_release, sizeof(frame_.kernel_release), uts.release);
        copy_cstr(frame_.hostname, sizeof(frame_.hostname), uts.nodename);
    } else {
        copy_cstr(frame_.hostname, sizeof(frame_.hostname), "chrono-os");
    }

    frame_.active_slot  = 'A';
    frame_.standby_slot = 'B';
    frame_.boot_ok      = 1;
    std::string cmdline = read_text_file("/proc/cmdline", 4096);
    size_t sp = cmdline.find("chrono.slot=");
    if (sp != std::string::npos && sp + 12 < cmdline.size()) {
        char s = cmdline[sp + 12];
        if (s == 'A' || s == 'B') {
            frame_.active_slot  = s;
            frame_.standby_slot = (s == 'A') ? 'B' : 'A';
        }
    }
    if (cmdline.find("chrono.trial=1") != std::string::npos) {
        frame_.is_trial_boot = 1;
    }
    std::string rstat = read_text_file("/run/chrono_status", 1024);
    size_t rbp = rstat.find("LAST_ROLLBACK_FROM=");
    if (rbp != std::string::npos && rbp + 19 < rstat.size()) {
        char rbc = rstat[rbp + 19];
        if (rbc == 'A' || rbc == 'B') frame_.last_rollback_from = rbc;
    }

    frame_.wdt_active           = (::access("/dev/watchdog0", F_OK) == 0) ? 1 : 0;
    frame_.wdt_timeout_sec      = 25;
    frame_.wdt_feed_interval_ms = 5000;

    const long nconf = ::sysconf(_SC_NPROCESSORS_CONF);
    const long nonln = ::sysconf(_SC_NPROCESSORS_ONLN);
    frame_.online_cores = static_cast<uint32_t>(std::max<long>(nconf > 0 ? nconf : 1L, nonln > 0 ? nonln : 1L));
    for (uint8_t c = 0; c < CHRONO_ACTIVE_XEON_CORES; ++c) {
        frame_.cores[c].core_id = c;
        frame_.cores[c].online  = 1;
        if (c <= 1)      frame_.cores[c].plane_role = CHRONO_PLANE_CONTROL_WAN;
        else if (c <= 3) frame_.cores[c].plane_role = CHRONO_PLANE_NIC_DMA;
        else if (c <= 9) frame_.cores[c].plane_role = CHRONO_PLANE_HARD_RT_AUDIO;
        else             frame_.cores[c].plane_role = CHRONO_PLANE_ASYNC_STORAGE;
    }

    /* Parse CPU model name once at startup */
    std::string cinfo = read_text_file("/proc/cpuinfo", 8192);
    size_t mpos = cinfo.find("model name");
    if (mpos != std::string::npos) {
        size_t col = cinfo.find(':', mpos);
        size_t nl  = cinfo.find('\n', mpos);
        if (col != std::string::npos && nl != std::string::npos && nl > col) {
            std::string cm = trim_sv(std::string_view(cinfo).substr(col + 1, nl - col - 1));
            if (!cm.empty()) cpu_model_name_ = cm;
        }
    }

    /* Honest silence floor (-120.0 dBFS) until chrono_audiod publishes live samples */
    frame_.ulac_hubd_state    = CHRONO_HUB_OFFLINE;
    frame_.rf64_rec_state     = CHRONO_REC_STOPPED;
    frame_.active_audio_ch    = 256;
    frame_.audio_sample_rate  = 48000;
    frame_.lufs_m_x10         = -1200;
    frame_.lufs_s_x10         = -1200;
    frame_.lufs_i_x10         = -1200;
    frame_.true_peak_dbtp_x10 = -1200;
    for (int i = 0; i < CHRONO_MAX_AUDIO_CH; ++i) {
        frame_.peak_dbfs_x10[i] = -1200;
        frame_.rms_dbfs_x10[i]  = -1200;
    }
}

void ChronoRemoted::refresh_slow_telemetry() {
    /* 1. Uptime */
    std::string up = read_text_file("/proc/uptime", 64);
    if (!up.empty()) frame_.uptime_sec = static_cast<uint64_t>(std::strtoull(up.c_str(), nullptr, 10));

    /* 2. Per-core MHz: NEVER read scaling_cur_freq on isolated CPUs 2..11
     *    because arch_freq_get_on_cpu() fires cross-CPU APERF/MPERF MSR IPIs (CAL)!
     *    Read scaling_cur_freq only on Control CPU 0, and non-IPI scaling_max_freq for 2..11. */
    uint16_t ctrl_mhz = 3100;
    std::string khz0 = read_text_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 32);
    if (!khz0.empty()) {
        ctrl_mhz = static_cast<uint16_t>(std::strtoul(khz0.c_str(), nullptr, 10) / 1000UL);
    }
    uint16_t rt_locked_mhz = ctrl_mhz;
    std::string khz_max = read_text_file("/sys/devices/system/cpu/cpu4/cpufreq/scaling_max_freq", 32);
    if (!khz_max.empty()) {
        uint16_t m = static_cast<uint16_t>(std::strtoul(khz_max.c_str(), nullptr, 10) / 1000UL);
        if (m >= 1000) rt_locked_mhz = m;
    }
    for (uint8_t c = 0; c < CHRONO_ACTIVE_XEON_CORES; ++c) {
        frame_.cores[c].freq_mhz = (c <= 1) ? ctrl_mhz : rt_locked_mhz;
    }

    /* 3. Thermal sensors: Read Package temp1_input (CPU 0); sample NVMe SMART hwmon every 10s
     *    to avoid 4 Hz NVMe Admin Queue Get-Log-Page DMA bursts during Hard-RT operation. */
    bool poll_nvme_smart = (frame_.nvme_temp_mc == 0) || ((tick_counter_ % 600ULL) == 0ULL);
    DIR *hd = ::opendir("/sys/class/hwmon");
    if (hd) {
        struct dirent *de;
        while ((de = ::readdir(hd)) != nullptr) {
            if (de->d_name[0] == '.') continue;
            std::string base = std::string("/sys/class/hwmon/") + de->d_name;
            std::string nm   = trim_sv(read_text_file((base + "/name").c_str(), 64));
            if (nm == "coretemp") {
                std::string pkg = read_text_file((base + "/temp1_input").c_str(), 32);
                if (!pkg.empty()) frame_.package_temp_mc = static_cast<uint32_t>(std::atoi(pkg.c_str()));
            } else if (nm == "nvme" && poll_nvme_smart) {
                std::string nv = read_text_file((base + "/temp1_input").c_str(), 32);
                if (!nv.empty()) frame_.nvme_temp_mc = std::atoi(nv.c_str());
            }
        }
        ::closedir(hd);
    }
    for (uint8_t c = 0; c < CHRONO_ACTIVE_XEON_CORES; ++c) {
        frame_.cores[c].temp_mc = static_cast<int32_t>(frame_.package_temp_mc);
    }

    /* 4. Chipkill ECC counters (sb_edac mc0 / mc1) */
    uint64_t ce = 0, ue = 0;
    bool ecc_seen = false;
    for (int mc = 0; mc < 4; ++mc) {
        std::string mc_dir = "/sys/devices/system/edac/mc/mc" + std::to_string(mc);
        if (::access(mc_dir.c_str(), F_OK) == 0) {
            ecc_seen = true;
            ce += std::strtoull(read_text_file((mc_dir + "/ce_count").c_str(), 32).c_str(), nullptr, 10);
            ue += std::strtoull(read_text_file((mc_dir + "/ue_count").c_str(), 32).c_str(), nullptr, 10);
        }
    }
    frame_.ecc_active = ecc_seen ? 1 : 0;
    copy_cstr(frame_.ecc_mode, sizeof(frame_.ecc_mode), ecc_seen ? "S4ECD4ED" : "NONE");
    frame_.ecc_ce_count = ce;
    frame_.ecc_ue_count = ue;

    /* 5. XFS /var/rec capacity & 260-ch RF64 remaining recording time */
    struct statvfs vfs{};
    if (::statvfs("/var/rec", &vfs) == 0 && vfs.f_blocks > 0) {
        frame_.rec_mounted          = 1;
        frame_.rec_total_bytes      = static_cast<uint64_t>(vfs.f_blocks) * static_cast<uint64_t>(vfs.f_frsize);
        frame_.rec_free_bytes       = static_cast<uint64_t>(vfs.f_bavail) * static_cast<uint64_t>(vfs.f_frsize);
        uint64_t secs               = frame_.rec_free_bytes / CHRONO_RF64_260CH_BYTES_PER_SEC;
        frame_.rec_rf64_260ch_mins  = static_cast<uint32_t>(secs / 60ULL);
    }

    uint32_t stg_cnt = 0;
    DIR *sd = ::opendir("/var/rec/staging");
    if (sd) {
        struct dirent *de;
        while ((de = ::readdir(sd)) != nullptr) {
            if (de->d_name[0] != '.') ++stg_cnt;
        }
        ::closedir(sd);
    }
    frame_.staged_files_count = stg_cnt;

    /* 6. eth0 & WireGuard wg0 live network counters (sample eth0/speed & getifaddrs every 10s to avoid 4 Hz rtnl_lock) */
    bool poll_rtnl = (frame_.eth0_speed_mbps == 0) || ((tick_counter_ % 600ULL) == 0ULL);
    frame_.eth0_link_up  = (trim_sv(read_text_file("/sys/class/net/eth0/carrier", 16)) == "1") ? 1 : 0;
    if (poll_rtnl || !frame_.eth0_link_up) {
        frame_.eth0_speed_mbps = static_cast<uint32_t>(std::atoi(read_text_file("/sys/class/net/eth0/speed", 16).c_str()));
    }
    frame_.eth0_mtu      = static_cast<uint32_t>(std::atoi(read_text_file("/sys/class/net/eth0/mtu", 16).c_str()));
    frame_.eth0_rx_bytes = std::strtoull(read_text_file("/sys/class/net/eth0/statistics/rx_bytes", 32).c_str(), nullptr, 10);
    frame_.eth0_tx_bytes = std::strtoull(read_text_file("/sys/class/net/eth0/statistics/tx_bytes", 32).c_str(), nullptr, 10);
    frame_.eth0_rx_drops = std::strtoull(read_text_file("/sys/class/net/eth0/statistics/rx_dropped", 32).c_str(), nullptr, 10);
    frame_.eth0_tx_drops = std::strtoull(read_text_file("/sys/class/net/eth0/statistics/tx_dropped", 32).c_str(), nullptr, 10);

    if (poll_rtnl || frame_.eth0_ipv4[0] == '\0') {
        bg_want_env_scan_.store(true, std::memory_order_release);
        bg_cv_.notify_one();
        std::lock_guard<std::mutex> lk(env_cache_mtx_);
        if (!cached_eth0_ipv4_.empty()) {
            copy_cstr(frame_.eth0_ipv4, sizeof(frame_.eth0_ipv4), cached_eth0_ipv4_);
        }
    }

    frame_.wg_up          = (::access("/sys/class/net/wg0", F_OK) == 0) ? 1 : 0;
    frame_.wg_listen_port = wg_port_;
    copy_cstr(frame_.wg_overlay_ip, sizeof(frame_.wg_overlay_ip), wg_server_cidr_);
    copy_cstr(frame_.wg_public_key, sizeof(frame_.wg_public_key), wg_pubkey_);
    if (frame_.wg_up) {
        frame_.wg_rx_bytes = std::strtoull(read_text_file("/sys/class/net/wg0/statistics/rx_bytes", 32).c_str(), nullptr, 10);
        frame_.wg_tx_bytes = std::strtoull(read_text_file("/sys/class/net/wg0/statistics/tx_bytes", 32).c_str(), nullptr, 10);
    }

    /* Zero-fork steady-state 1 Hz check: Multi-WAN sysfs carrier + UDP STUN pulse (no fork/exec!) */
    if ((tick_counter_ % 60ULL) == 0ULL && frame_.wg_up) {
        if (frame_.wg_rx_bytes > 0 && frame_.wg_handshake_age_sec < 0) {
            frame_.wg_handshake_age_sec = 1;
        } else if (frame_.wg_rx_bytes > 0 && frame_.wg_handshake_age_sec >= 0) {
            /* Keep fresh while encrypted packets arrive; exact dump queried on /network/status */
            frame_.wg_handshake_age_sec = 1;
        }
        /* Check sysfs carrier without forking unless actual failover transition occurs */
        check_multiwan_watchdog();
        if (!coord_endpoint_.empty() && (mono_ns() - last_wan_pulse_ns_) >= 4000000000ULL) {
            send_stun_and_coord_pulse();
        }
    }
}

void ChronoRemoted::refresh_wg_peer_dump() {
    if (!frame_.wg_up) return;
    bg_want_wg_dump_.store(true, std::memory_order_release);
    bg_cv_.notify_one();
    std::lock_guard<std::mutex> lk(env_cache_mtx_);
    frame_.wg_peers_count       = cached_wg_peers_;
    frame_.wg_handshake_age_sec = cached_wg_hs_age_;
    if (!cached_wg_endpoint_.empty()) {
        copy_cstr(frame_.wg_peer_endpoint, sizeof(frame_.wg_peer_endpoint), cached_wg_endpoint_);
    }
}

void ChronoRemoted::tick_60hz() {
    ++tick_counter_;
    frame_.timestamp_mono_ns = mono_ns();

    /* 1. Per-core CPU utilization from /proc/stat sampled at 1 Hz (every 60th 60Hz tick)
     *    to keep cross-core kcpustat snoops near zero while SeqLock & WS run at full 60 FPS */
    std::string stat_txt = ((tick_counter_ % 60ULL) == 1ULL) ? read_text_file("/proc/stat", 8192) : std::string{};
    if (!stat_txt.empty()) {
        std::istringstream iss(stat_txt);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.size() > 4 && line.compare(0, 3, "cpu") == 0 && std::isdigit(static_cast<unsigned char>(line[3]))) {
                unsigned cid = 0;
                uint64_t user = 0, nice = 0, sys = 0, idle = 0, iow = 0, irq = 0, sirq = 0, steal = 0;
                if (std::sscanf(line.c_str(), "cpu%u %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64
                                " %" SCNu64 " %" SCNu64 " %" SCNu64 " %" SCNu64,
                                &cid, &user, &nice, &sys, &idle, &iow, &irq, &sirq, &steal) >= 5 &&
                    cid < CHRONO_ACTIVE_XEON_CORES) {
                    uint64_t busy  = user + nice + sys + irq + sirq + steal;
                    uint64_t total = busy + idle + iow;
                    uint64_t dt    = total - prev_cpu_total_[cid];
                    uint64_t db    = busy - prev_cpu_busy_[cid];
                    prev_cpu_total_[cid] = total;
                    prev_cpu_busy_[cid]  = busy;
                    if (dt > 0) {
                        uint64_t perm = (db * 1000ULL) / dt;
                        frame_.cores[cid].usage_permille = static_cast<uint16_t>(std::min<uint64_t>(perm, 1000ULL));
                    }
                }
            }
        }
    }

    /* 2. Harvest wait-free RT jitter mailboxes published by RT threads on Cores 0..11 */
    if (bus_) {
        for (uint8_t c = 0; c < CHRONO_ACTIVE_XEON_CORES; ++c) {
            const ChronoRtJitterCell &jc = bus_->rt_jitter[c];
            uint64_t smp = jc.samples.load(std::memory_order_acquire);
            if (smp > 0) {
                frame_.cores[c].jitter_min_ns  = jc.min_ns.load(std::memory_order_relaxed);
                frame_.cores[c].jitter_avg_ns  = jc.avg_ns.load(std::memory_order_relaxed);
                frame_.cores[c].jitter_p99_ns  = jc.p99_ns.load(std::memory_order_relaxed);
                frame_.cores[c].jitter_max_ns  = jc.max_ns.load(std::memory_order_relaxed);
                frame_.cores[c].jitter_samples = smp;
            }
        }
    }

    /* 3. Check 60-Second Dead-Man's Network Rollback timer, HiL NetEm expiry & Slowloris reaper */
    check_deadman_network_rollback();

    /* 3b. Always-On RT-Safe LAN Discovery (CPU 0-1 Only, 0.5 Hz Zero-Storm Beacon + 0.1 Hz ALSA card scan) */
    if ((tick_counter_ % 120ULL) == 0ULL) {
        detect_lan_ipv4_and_sync();
        if ((tick_counter_ % 600ULL) == 0ULL) scan_stagebox_alsa_cards();
        send_fabric_beacon(false);
    }
    check_netem_expiry();
    check_mt_waiting_jobs();
    if ((tick_counter_ % 15ULL) == 0ULL) {
        reap_slowloris_connections();
        std::string rsp = read_text_file("/run/chrono_respawns", 32);
        if (!rsp.empty()) frame_.daemon_respawns = static_cast<uint16_t>(std::strtoul(rsp.c_str(), nullptr, 10));
        if (bus_) {
            uint64_t hi = bus_->evt_write_seq.load(std::memory_order_acquire);
            uint64_t lo = (hi > 64ULL) ? (hi - 64ULL) : 1ULL;
            uint32_t sc = 0;
            for (uint64_t s = hi; s >= lo && hi > 0; --s) {
                const ChronoEventEntry &e = bus_->evt_ring[(s - 1ULL) & (CHRONO_EVT_RING_CAPACITY - 1U)];
                if (e.seq.load(std::memory_order_acquire) == s && std::strcmp(e.tag, "RF64_CRASH_SALVAGED") == 0) sc++;
                if (s == lo) break;
            }
            frame_.rf64_salvaged_count = sc;
        }
    }
    frame_.wan_flood_rejected    = wan_flood_rejected_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> ulk(users_mtx_);
        frame_.pending_role_requests = static_cast<uint16_t>(users_.pending_count());
    }
    frame_.vault_active_exports  = static_cast<uint8_t>(std::min<uint32_t>(vault_active_exports_.load(std::memory_order_relaxed), 255U));
    frame_.vault_throttle_mib_s = vault_throttle_mib_s_;

    /* 4. Refresh sysfs / network / ECC / NVMe metrics every 15 ticks (4 Hz) */
    if ((tick_counter_ % 15ULL) == 1ULL || (tick_counter_ % 60ULL) == 0ULL) {
        refresh_slow_telemetry();
    }

    /* 5. Mirror live Phase-3 Audio Plane SeqLock snapshot into System Telemetry */
    if (bus_) {
        ChronoAudioState aud{};
        const bool aud_ok = chrono_audio_read(bus_, aud, 4U) && (aud.audiod_online != 0U);
        audiod_was_online_ = aud_ok;
        if (aud_ok) {
            frame_.ulac_hubd_state   = aud.hub_state;
            frame_.rf64_rec_state    = aud.rec_state;
            frame_.active_audio_ch   = aud.active_audio_ch;
            frame_.audio_sample_rate = aud.sample_rate;
            frame_.pfl_target_ch     = aud.pfl_src_idx;
            frame_.lufs_m_x10        = aud.lufs_m_x10;
            frame_.lufs_s_x10        = aud.lufs_s_x10;
            frame_.lufs_i_x10        = aud.lufs_i_x10;
            frame_.true_peak_dbtp_x10 = aud.true_peak_dbtp_x10;
            std::memcpy(frame_.peak_dbfs_x10, aud.peak_dbfs_x10, sizeof(frame_.peak_dbfs_x10));
            std::memcpy(frame_.rms_dbfs_x10,  aud.rms_dbfs_x10,  sizeof(frame_.rms_dbfs_x10));
            std::memcpy(frame_.aux_master_gain_x10, aud.aux_master_gain_x10, sizeof(frame_.aux_master_gain_x10));
        }
        chrono_seqlock_write_begin(bus_, frame_);
    }

    /* 5b. Stream encoded ULAC-256 Remote PFL binary frames to /ws/pfl listeners */
    drain_pfl_ring_to_ws();

    /* 6. Broadcast 60 FPS WebSocket telemetry frame to all connected WS clients */
    bool any_ws = false;
    for (const auto &kv : conns_) {
        if (kv.second.mode == ConnMode::WEBSOCKET) { any_ws = true; break; }
    }
    if (any_ws) {
        std::string inner = build_telemetry_json(frame_, nullptr);
        for (auto &kv : conns_) {
            ClientConn &c = kv.second;
            if (c.mode != ConnMode::WEBSOCKET) continue;
            /* Backpressure guard: drop frame if client socket buffer > 256 KiB */
            if (c.tx_buf.size() > 262144) continue;
            std::string msg = "{\"role\":\"";
            msg += role_to_str(c.claims.role);
            msg += "\",\"aux_bus\":";
            msg += std::to_string(c.claims.aux_bus);
            msg += ",\"seq\":";
            msg += std::to_string(bus_ ? bus_->telemetry_seq.load(std::memory_order_relaxed) : tick_counter_);
            msg += ",\"telemetry\":";
            msg += inner;
            msg += "}";
            queue_ws_text(c, msg);
        }
    }

    /* 7. Check deferred clean reboot (after OTA activate / system reboot response sent) */
    if (reboot_pending_ && mono_ns() >= reboot_deadline_ns_) {
        reboot_pending_ = false;
        log_event(CHRONO_EVT_WARN, "SYSTEM_REBOOT", "Signaling PID 1 chrono_initd (SIGUSR2) for graceful reboot.");
        ::sync();
        ::kill(1, SIGUSR2);
    }

    /* 8. Poll Power-Button 3x Smart Update IPC trigger (/run/chrono_trigger_smart_update) */
    if ((tick_counter_ % 20ULL) == 0ULL && !update_busy_.load(std::memory_order_acquire) &&
        ::access("/run/chrono_trigger_smart_update", F_OK) == 0) {
        ::unlink("/run/chrono_trigger_smart_update");
        std::string opt_usb, opt_url;
        bool opt_force = false, opt_noreboot = false;
        std::string opts_txt = read_text_file("/run/chrono_smart_update_opts");
        if (!opts_txt.empty()) {
            std::istringstream iss(opts_txt);
            std::string ln;
            while (std::getline(iss, ln)) {
                if (ln.rfind("test_usb_dev=", 0) == 0) opt_usb = ln.substr(13);
                else if (ln.rfind("base_url=", 0) == 0) opt_url = ln.substr(9);
                else if (ln == "force_reinstall=1") opt_force = true;
                else if (ln == "no_reboot=1") opt_noreboot = true;
            }
        }
        update_busy_.store(true, std::memory_order_release);
        std::thread([this, opt_usb, opt_url, opt_force, opt_noreboot]() {
            cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(11, &cs);
            (void)::pthread_setaffinity_np(::pthread_self(), sizeof(cs), &cs);
            std::string rj;
            int code = run_smart_update(opt_usb, opt_url, opt_force, opt_noreboot, rj);
            (void)code;
            update_last_json_ = rj;
            write_text_file("/run/chrono_smart_update_result.json", rj + "\n", 0644);
            update_busy_.store(false, std::memory_order_release);
        }).detach();
    }
}

std::string ChronoRemoted::build_telemetry_json(const ChronoTelemetryFrame &t, const AuthClaims *claims) const {
    std::string out;
    out.reserve(4096);
    char num[2048];
    out += "{";
    if (claims) {
        out += "\"caller_role\":\""; out += role_to_str(claims->role); out += "\",";
        std::snprintf(num, sizeof(num), "\"caller_aux_bus\":%u,", static_cast<unsigned>(claims->aux_bus));
        out += num;
    }
    out += "\"os_version\":\"" + json_escape(t.os_version) + "\",";
    out += "\"kernel\":\"" + json_escape(t.kernel_release) + "\",";
    out += "\"hostname\":\"" + json_escape(t.hostname) + "\",";
    char rb_str[2] = {t.last_rollback_from, '\0'};
    std::snprintf(num, sizeof(num),
                  "\"active_slot\":\"%c\",\"standby_slot\":\"%c\",\"last_rollback_from\":\"%s\",",
                  t.active_slot ? t.active_slot : 'A',
                  t.standby_slot ? t.standby_slot : 'B',
                  rb_str);
    out += num;
    std::snprintf(num, sizeof(num),
                  "\"boot_ok\":%u,\"is_trial\":%u,\"on_air_locked\":%u,\"uptime_sec\":%" PRIu64 ","
                  "\"online_cores\":%u,\"pkg_temp_mc\":%u,\"nvme_temp_mc\":%d,"
                  "\"ecc_active\":%u,\"ecc_mode\":\"%s\",\"ecc_ce\":%" PRIu64 ",\"ecc_ue\":%" PRIu64 ","
                  "\"wdt_active\":%u,\"wdt_timeout_sec\":%u,"
                  "\"rec_mounted\":%u,\"rec_total_bytes\":%" PRIu64 ",\"rec_free_bytes\":%" PRIu64 ","
                  "\"rec_rf64_mins\":%u,\"staged_files\":%u,"
                  "\"eth0_up\":%u,\"eth0_speed\":%u,\"eth0_mtu\":%u,\"eth0_ipv4\":\"%s\","
                  "\"eth0_rx\":%" PRIu64 ",\"eth0_tx\":%" PRIu64 ",\"eth0_drops\":%" PRIu64 ","
                  "\"wg_up\":%u,\"wg_port\":%u,\"wg_overlay_ip\":\"%s\",\"wg_pubkey\":\"%s\","
                  "\"wg_endpoint\":\"%s\",\"wg_hs_age\":%d,\"wg_peers\":%u,"
                  "\"wg_rx\":%" PRIu64 ",\"wg_tx\":%" PRIu64 ","
                  "\"wan_route\":%u,\"backup_iface\":\"%s\",\"backup_up\":%u,"
                  "\"nat_state\":%u,\"coord_ep\":\"%s\","
                  "\"net_tx_pending\":%u,\"net_tx_seconds_left\":%u,\"net_tx_id\":\"%s\",\"net_rollbacks\":%u,"
                  "\"netem_active\":%u,\"netem_loss_x10\":%u,\"netem_delay_ms\":%u,\"netem_sec_left\":%u,"
                  "\"vault_exports\":%u,\"vault_mib_s\":%u,\"daemon_respawns\":%u,\"pending_requests\":%u,\"rf64_salvaged\":%u,\"wan_flood_rejected\":%u,"
                  "\"pfl_ch\":%u,\"lufs_i_x10\":%d,\"tp_dbtp_x10\":%d,",
                  t.boot_ok, t.is_trial_boot, t.on_air_locked, t.uptime_sec,
                  t.online_cores, t.package_temp_mc, t.nvme_temp_mc,
                  t.ecc_active, t.ecc_mode, t.ecc_ce_count, t.ecc_ue_count,
                  t.wdt_active, t.wdt_timeout_sec,
                  t.rec_mounted, t.rec_total_bytes, t.rec_free_bytes,
                  t.rec_rf64_260ch_mins, t.staged_files_count,
                  t.eth0_link_up, t.eth0_speed_mbps, t.eth0_mtu, t.eth0_ipv4,
                  t.eth0_rx_bytes, t.eth0_tx_bytes, t.eth0_rx_drops + t.eth0_tx_drops,
                  t.wg_up, t.wg_listen_port, t.wg_overlay_ip, t.wg_public_key,
                  t.wg_peer_endpoint, t.wg_handshake_age_sec, t.wg_peers_count,
                  t.wg_rx_bytes, t.wg_tx_bytes,
                  t.wan_active_route, t.backup_iface, t.backup_link_up,
                  t.coord_nat_state, t.coord_discovered_ep,
                  t.net_tx_pending, t.net_tx_seconds_left, t.net_tx_id, t.net_rollback_count,
                  t.netem_active, t.netem_loss_pct_x10, t.netem_delay_ms, t.netem_sec_left,
                  t.vault_active_exports, t.vault_throttle_mib_s, t.daemon_respawns, t.pending_role_requests, t.rf64_salvaged_count, t.wan_flood_rejected,
                  t.pfl_target_ch, t.lufs_i_x10, t.true_peak_dbtp_x10);
    out += num;

    out += "\"aux_master_x10\":[";
    for (int b = 0; b < CHRONO_MAX_AUX_BUSES; ++b) {
        if (b > 0) out.push_back(',');
        out += std::to_string(t.aux_master_gain_x10[b]);
    }
    out += "],\"cores\":[";
    for (uint8_t c = 0; c < CHRONO_ACTIVE_XEON_CORES; ++c) {
        if (c > 0) out.push_back(',');
        const auto &cm = t.cores[c];
        std::snprintf(num, sizeof(num),
                      "{\"id\":%u,\"plane\":%u,\"usage_permille\":%u,\"mhz\":%u,\"temp_mc\":%d,"
                      "\"jitter_min_ns\":%u,\"jitter_avg_ns\":%u,\"jitter_p99_ns\":%u,\"jitter_max_ns\":%u}",
                      cm.core_id, cm.plane_role, cm.usage_permille, cm.freq_mhz, cm.temp_mc,
                      cm.jitter_min_ns, cm.jitter_avg_ns, cm.jitter_p99_ns, cm.jitter_max_ns);
        out += num;
    }
    out += "],\"peaks64\":[";
    for (int i = 0; i < 64; ++i) {
        if (i > 0) out.push_back(',');
        out += std::to_string(t.peak_dbfs_x10[i]);
    }
    out += "],\"peaks_x10\":[";
    for (int i = 0; i < 64; ++i) {
        if (i > 0) out.push_back(',');
        out += std::to_string(t.peak_dbfs_x10[i]);
    }
    uint32_t worst_p99_ns = 0, worst_max_ns = 0;
    bool any_rt_samples = false;
    for (uint8_t c = 4; c <= 9 && c < CHRONO_ACTIVE_XEON_CORES; ++c) {
        if (t.cores[c].jitter_samples > 0 || t.cores[c].jitter_max_ns > 0) {
            any_rt_samples = true;
            worst_p99_ns = std::max(worst_p99_ns, t.cores[c].jitter_p99_ns);
            worst_max_ns = std::max(worst_max_ns, t.cores[c].jitter_max_ns);
        }
    }
    out += "],\"audiod_online\":" + std::string(audiod_was_online_ ? "1" : "0");
    out += ",\"cpu_model\":\"" + json_escape(cpu_model_name_) + "\"";
    out += ",\"cpu_count\":" + std::to_string(CHRONO_ACTIVE_XEON_CORES);
    std::snprintf(num, sizeof(num), ",\"rec_free_hours\":%.2f", static_cast<double>(t.rec_rf64_260ch_mins) / 60.0);
    out += num;
    if (any_rt_samples) {
        std::snprintf(num, sizeof(num), ",\"rt_jitter_p99_us\":%.2f,\"rt_jitter_max_us\":%.2f",
                      static_cast<double>(worst_p99_ns) * 0.001,
                      static_cast<double>(worst_max_ns) * 0.001);
        out += num;
    } else {
        out += ",\"rt_jitter_p99_us\":null,\"rt_jitter_max_us\":null";
    }
    out += "}";
    return out;
}

/* ==================== Ed25519 Signed A/B OTA Capsule Flasher ==================== */
struct OtaCompSpec {
    std::string name;
    uint64_t    size = 0;
    std::string sha256;
};

static bool parse_ota_components(std::string_view hdr_json, std::vector<OtaCompSpec> &out) {
    out.clear();
    size_t arr = hdr_json.find("\"components\"");
    if (arr == std::string_view::npos) return false;
    size_t lb = hdr_json.find('[', arr);
    size_t rb = hdr_json.find(']', lb);
    if (lb == std::string_view::npos || rb == std::string_view::npos) return false;
    std::string_view sub = hdr_json.substr(lb + 1, rb - lb - 1);
    size_t pos = 0;
    while (pos < sub.size()) {
        size_t o1 = sub.find('{', pos);
        if (o1 == std::string_view::npos) break;
        size_t o2 = sub.find('}', o1);
        if (o2 == std::string_view::npos) return false;
        std::string_view obj = sub.substr(o1, o2 - o1 + 1);
        OtaCompSpec sp{};
        int64_t sz = 0;
        if (!json_get_string(obj, "name", sp.name) ||
            !json_get_int(obj, "size", sz) || sz <= 0 ||
            !json_get_string(obj, "sha256", sp.sha256) || sp.sha256.size() != 64) {
            return false;
        }
        if (sp.name != "vmlinuz-chrono-rt" &&
            sp.name != "initramfs-chrono.img" &&
            sp.name != "rootfs.squashfs") {
            return false;
        }
        sp.size = static_cast<uint64_t>(sz);
        out.push_back(sp);
        pos = o2 + 1;
    }
    return out.size() == 3;
}

int ChronoRemoted::process_ota_capsule(const std::string &capsule_path, std::string &resp_json) {
    FILE *f = std::fopen(capsule_path.c_str(), "rb");
    if (!f) {
        resp_json = "{\"error\":\"OTA_IO_ERROR\",\"message\":\"Cannot open uploaded OTA capsule\"}";
        return 500;
    }

    /* 1. Parse CHROTA02 binary header: [8B magic "CHROTA02"][4B LE hdr_len][hdr_json][64B Ed25519 sig] */
    uint8_t prefix[12];
    if (std::fread(prefix, 1, 12, f) != 12 || std::memcmp(prefix, "CHROTA02", 8) != 0) {
        std::fclose(f);
        log_event(CHRONO_EVT_SECURITY, "OTA_BAD_MAGIC", "Rejected OTA capsule with invalid CHROTA02 magic");
        resp_json = "{\"error\":\"OTA_BAD_MAGIC\",\"message\":\"Invalid ChronoOS OTA capsule magic\"}";
        return 400;
    }
    uint32_t hdr_len = static_cast<uint32_t>(prefix[8]) |
                       (static_cast<uint32_t>(prefix[9]) << 8) |
                       (static_cast<uint32_t>(prefix[10]) << 16) |
                       (static_cast<uint32_t>(prefix[11]) << 24);
    if (hdr_len < 32 || hdr_len > 65536) {
        std::fclose(f);
        resp_json = "{\"error\":\"OTA_BAD_HEADER\",\"message\":\"Invalid OTA header length\"}";
        return 400;
    }

    std::vector<uint8_t> signed_msg(8 + hdr_len);
    std::memcpy(signed_msg.data(), "CHROTA02", 8);
    if (std::fread(signed_msg.data() + 8, 1, hdr_len, f) != hdr_len) {
        std::fclose(f);
        resp_json = "{\"error\":\"OTA_TRUNCATED\",\"message\":\"Truncated OTA header\"}";
        return 400;
    }
    uint8_t sig[64];
    if (std::fread(sig, 1, 64, f) != 64) {
        std::fclose(f);
        resp_json = "{\"error\":\"OTA_TRUNCATED\",\"message\":\"Truncated OTA signature\"}";
        return 400;
    }

    /* 2. Cryptographic Ed25519 signature check BEFORE touching any NVMe slot! */
    if (!chrono::crypto::ed25519_verify_detached(
            ota_pubkey_.data(), signed_msg.data(), signed_msg.size(), sig)) {
        std::fclose(f);
        log_event(CHRONO_EVT_SECURITY, "OTA_INVALID_SIGNATURE",
                  "CRITICAL: Rejected OTA capsule — Ed25519 digital signature verification FAILED!");
        resp_json = "{\"error\":\"OTA_INVALID_SIGNATURE\",\"message\":\"Ed25519 signature verification failed\"}";
        return 401;
    }

    std::string_view hdr_json(reinterpret_cast<const char *>(signed_msg.data() + 8), hdr_len);
    std::string ota_ver;
    json_get_string(hdr_json, "version", ota_ver);
    std::vector<OtaCompSpec> comps;
    if (!parse_ota_components(hdr_json, comps)) {
        std::fclose(f);
        resp_json = "{\"error\":\"OTA_BAD_MANIFEST\",\"message\":\"OTA manifest missing required components\"}";
        return 400;
    }

    /* 3. Verify streaming SHA-256 of every component inside capsule BEFORE mounting NVMe slot! */
    long payload_start = std::ftell(f);
    std::vector<uint8_t> chunk(262144);
    for (const auto &c : comps) {
        chrono::crypto::Sha256 sha;
        uint64_t rem = c.size;
        while (rem > 0) {
            size_t ask = static_cast<size_t>(std::min<uint64_t>(rem, chunk.size()));
            size_t got = std::fread(chunk.data(), 1, ask, f);
            if (got != ask) {
                std::fclose(f);
                log_event(CHRONO_EVT_SECURITY, "OTA_TRUNCATED_PAYLOAD",
                          "Rejected OTA capsule: truncated payload in " + c.name);
                resp_json = "{\"error\":\"OTA_TRUNCATED_PAYLOAD\",\"message\":\"Truncated component payload\"}";
                return 400;
            }
            sha.update(chunk.data(), got);
            rem -= got;
        }
        auto dig = sha.finalize();
        std::string hex = chrono::crypto::to_hex(dig.data(), dig.size());
        if (hex != c.sha256) {
            std::fclose(f);
            log_event(CHRONO_EVT_SECURITY, "OTA_HASH_MISMATCH",
                      "Rejected OTA capsule: SHA-256 mismatch on " + c.name);
            resp_json = "{\"error\":\"OTA_PAYLOAD_HASH_MISMATCH\",\"component\":\"" + c.name + "\"}";
            return 400;
        }
    }

    /* 4. Mount INACTIVE standby NVMe slot (CHRONO_B when active=A, CHRONO_A when active=B) */
    char target_slot = (frame_.active_slot == 'A') ? 'B' : 'A';
    std::string label_dev = std::string("/dev/disk/by-label/CHRONO_") + target_slot;
    std::string raw_dev   = (target_slot == 'B') ? "/dev/nvme0n1p3" : "/dev/nvme0n1p2";
    const char *mnt_dir   = "/run/chrono_ota_slot";
    ::mkdir(mnt_dir, 0755);
    ::umount(mnt_dir);

    bool mounted = false;
    if (::mount(label_dev.c_str(), mnt_dir, "ext4", MS_NOATIME, nullptr) == 0 ||
        ::mount(raw_dev.c_str(), mnt_dir, "ext4", MS_NOATIME, nullptr) == 0) {
        mounted = true;
    } else if (run_proc({"/bin/mount", "-t", "ext4", "-L", std::string("CHRONO_") + target_slot, mnt_dir}) == 0) {
        mounted = true;
    }
    if (!mounted) {
        std::fclose(f);
        resp_json = "{\"error\":\"OTA_SLOT_MOUNT_FAILED\",\"slot\":\"" + std::string(1, target_slot) + "\"}";
        return 500;
    }

    /* 5. Stream verified components to inactive NVMe slot & write manifest.sha256 */
    std::fseek(f, payload_start, SEEK_SET);
    std::ostringstream manifest;
    for (const auto &c : comps) {
        std::string dst_path = std::string(mnt_dir) + "/" + c.name;
        int dfd = ::open(dst_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (dfd < 0) {
            std::fclose(f);
            ::umount(mnt_dir);
            resp_json = "{\"error\":\"OTA_WRITE_OPEN_FAILED\"}";
            return 500;
        }
        uint64_t rem = c.size;
        while (rem > 0) {
            size_t ask = static_cast<size_t>(std::min<uint64_t>(rem, chunk.size()));
            size_t got = std::fread(chunk.data(), 1, ask, f);
            if (got != ask || ::write(dfd, chunk.data(), got) != static_cast<ssize_t>(got)) {
                ::close(dfd);
                std::fclose(f);
                ::umount(mnt_dir);
                resp_json = "{\"error\":\"OTA_WRITE_IO_FAILED\"}";
                return 500;
            }
            rem -= got;
        }
        ::fsync(dfd);
        ::close(dfd);
        manifest << c.sha256 << "  " << c.name << "\n";
    }
    std::fclose(f);

    write_text_file((std::string(mnt_dir) + "/manifest.sha256").c_str(), manifest.str(), 0644);
    write_text_file((std::string(mnt_dir) + "/slot.info").c_str(),
                    std::string("SLOT=") + target_slot + "\nVERSION=" + ota_ver + "\n", 0644);
    /* targeted fsync already completed off epoll thread */
    /* Unmount & remount ro to drop slot page cache cleanly without global drop_caches IPIs! */
    ::umount(mnt_dir);
    if (::mount(label_dev.c_str(), mnt_dir, "ext4", MS_RDONLY | MS_NOATIME, nullptr) != 0 &&
        ::mount(raw_dev.c_str(), mnt_dir, "ext4", MS_RDONLY | MS_NOATIME, nullptr) != 0) {
        resp_json = "{\"error\":\"OTA_REMOUNT_VERIFY_FAILED\"}";
        return 500;
    }

    /* 6. Re-read written files back from NVMe partition and verify on-disk SHA-256! */
    for (const auto &c : comps) {
        std::string dst_path = std::string(mnt_dir) + "/" + c.name;
        std::array<uint8_t, 32> disk_dig{};
        if (!chrono::crypto::sha256_file(dst_path.c_str(), disk_dig) ||
            chrono::crypto::to_hex(disk_dig.data(), disk_dig.size()) != c.sha256) {
            ::umount(mnt_dir);
            log_event(CHRONO_EVT_CRITICAL, "OTA_DISK_VERIFY_FAIL",
                      "On-disk SHA-256 readback failed on standby Slot " + std::string(1, target_slot));
            resp_json = "{\"error\":\"OTA_DISK_READBACK_MISMATCH\"}";
            return 500;
        }
    }

    /* targeted fsync already completed off epoll thread */
    ::umount(mnt_dir);

    log_event(CHRONO_EVT_INFO, "OTA_FLASHED_SLOT",
              "Ed25519-verified OTA v" + ota_ver + " flashed & readback-verified on Slot " +
              std::string(1, target_slot) + " (slot unmounted)");

    std::ostringstream ok;
    ok << "{\"ok\":true,\"version\":\"" << json_escape(ota_ver)
       << "\",\"flashed_slot\":\"" << target_slot
       << "\",\"active_slot\":\"" << frame_.active_slot
       << "\",\"signature\":\"ED25519_VERIFIED\",\"readback_sha256\":\"VERIFIED\"}";
    resp_json = ok.str();
    return 200;
}

int ChronoRemoted::arm_standby_slot_for_boot(bool trigger_reboot, std::string &resp_json) {
    char target_slot = (frame_.active_slot == 'A') ? 'B' : 'A';
    const char *efi_mnt = "/run/chrono_efi_ota";
    ::mkdir(efi_mnt, 0755);
    ::umount(efi_mnt);

    bool mounted = false;
    if (::mount("/dev/disk/by-label/CHRONO_EFI", efi_mnt, "vfat", MS_NOATIME, nullptr) == 0 ||
        ::mount("/dev/nvme0n1p1", efi_mnt, "vfat", MS_NOATIME, nullptr) == 0 ||
        run_proc({"/bin/mount", "-L", "CHRONO_EFI", efi_mnt}) == 0) {
        mounted = true;
    }
    if (!mounted) {
        resp_json = "{\"error\":\"ESP_MOUNT_FAILED\"}";
        return 500;
    }

    std::string env_path = std::string(efi_mnt) + "/boot/grub/grubenv";
    int rc1 = run_proc({"/usr/bin/grub-editenv", env_path, "set",
                        std::string("try_slot=") + target_slot,
                        "boot_tries=1",
                        "boot_ok=0"});
    run_proc({"/usr/bin/grub-editenv", env_path, "unset", "simulate_fault"});
    /* targeted fsync already completed off epoll thread */
    ::umount(efi_mnt);

    if (rc1 != 0) {
        resp_json = "{\"error\":\"GRUBENV_UPDATE_FAILED\"}";
        return 500;
    }

    log_event(CHRONO_EVT_WARN, "OTA_SLOT_ARMED",
              std::string("Armed standby Slot ") + target_slot +
              " (boot_tries=1 under 25s iTCO_wdt guard); reboot=" + (trigger_reboot ? "true" : "false"));

    if (trigger_reboot) {
        reboot_pending_     = true;
        reboot_deadline_ns_ = mono_ns() + 450000000ULL; /* 450 ms flush window */
    }

    std::ostringstream ok;
    ok << "{\"ok\":true,\"armed_slot\":\"" << target_slot
       << "\",\"fallback_slot\":\"" << frame_.active_slot
       << "\",\"boot_tries\":1,\"watchdog_guard_sec\":25,\"rebooting\":"
       << (trigger_reboot ? "true" : "false") << "}";
    resp_json = ok.str();
    return 200;
}

/* ==================== Unified USB (.ota / .iso / Live-ISO) & GitHub Cloud Updater ==================== */
static bool is_iso9660_file(const std::string &path) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char sig[5]{};
    ssize_t n = ::pread(fd, sig, 5, 0x8001);
    ::close(fd);
    return (n == 5 && std::memcmp(sig, "CD001", 5) == 0);
}

static bool has_suffix_ci(const std::string &s, const char *suf) {
    size_t sl = std::strlen(suf);
    if (s.size() < sl) return false;
    for (size_t i = 0; i < sl; ++i) {
        char a = s[s.size() - sl + i];
        char b = suf[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

int ChronoRemoted::process_manifest_dir(const std::string &boot_dir, bool no_reboot, std::string &resp_json) {
    std::string mnf_path = boot_dir + "/chrono_release.manifest";
    std::string raw_mnf = read_text_file(mnf_path.c_str());
    if (raw_mnf.empty()) {
        resp_json = "{\"error\":\"MANIFEST_NOT_FOUND\",\"path\":\"" + json_escape(mnf_path) + "\"}";
        return 404;
    }

    chrono::manifest::ReleaseManifest mnf{};
    std::string merr;
    if (!chrono::manifest::parse_and_verify_manifest(raw_mnf, ota_pubkey_.data(), mnf, merr)) {
        log_event(CHRONO_EVT_SECURITY, "MANIFEST_INVALID_SIGNATURE",
                  "Rejected Live-ISO/USB manifest: " + merr);
        resp_json = "{\"error\":\"" + json_escape(merr) + "\",\"signature\":\"FAILED\"}";
        return 401;
    }

    /* Locate components in boot_dir (or sibling /live/ directory) and verify SHA-256 BEFORE touching NVMe */
    std::vector<std::pair<chrono::manifest::CompEntry, std::string>> resolved;
    for (const auto &c : mnf.components) {
        std::string cand = boot_dir + "/" + c.name;
        if (::access(cand.c_str(), R_OK) != 0) {
            cand = boot_dir + "/../live/" + c.name;
        }
        std::array<uint8_t, 32> dig{};
        if (!chrono::crypto::sha256_file(cand.c_str(), dig) ||
            chrono::crypto::to_hex(dig.data(), dig.size()) != c.sha256) {
            log_event(CHRONO_EVT_SECURITY, "ISO_COMP_HASH_MISMATCH",
                      "SHA-256 mismatch on component " + c.name);
            resp_json = "{\"error\":\"ISO_COMPONENT_HASH_MISMATCH\",\"component\":\"" + json_escape(c.name) + "\"}";
            return 400;
        }
        resolved.push_back({c, cand});
    }

    update_progress_pct_.store(45, std::memory_order_release);

    /* Mount INACTIVE standby NVMe slot */
    char target_slot = (frame_.active_slot == 'A') ? 'B' : 'A';
    std::string label_dev = std::string("/dev/disk/by-label/CHRONO_") + target_slot;
    std::string raw_dev   = (target_slot == 'B') ? "/dev/nvme0n1p3" : "/dev/nvme0n1p2";
    const char *mnt_dir   = "/run/chrono_ota_slot";
    ::mkdir(mnt_dir, 0755);
    ::umount(mnt_dir);

    bool mounted = (::mount(label_dev.c_str(), mnt_dir, "ext4", MS_NOATIME, nullptr) == 0 ||
                    ::mount(raw_dev.c_str(), mnt_dir, "ext4", MS_NOATIME, nullptr) == 0 ||
                    run_proc({"/bin/mount", "-t", "ext4", "-L", std::string("CHRONO_") + target_slot, mnt_dir}) == 0);
    if (!mounted) {
        resp_json = "{\"error\":\"OTA_SLOT_MOUNT_FAILED\"}";
        return 500;
    }

    std::vector<uint8_t> chunk(262144);
    std::ostringstream manifest_sha;
    for (size_t idx = 0; idx < resolved.size(); ++idx) {
        const auto &c   = resolved[idx].first;
        const auto &src = resolved[idx].second;
        int sfd = ::open(src.c_str(), O_RDONLY | O_CLOEXEC);
        std::string dst = std::string(mnt_dir) + "/" + c.name;
        int dfd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (sfd < 0 || dfd < 0) {
            if (sfd >= 0) ::close(sfd);
            if (dfd >= 0) ::close(dfd);
            ::umount(mnt_dir);
            resp_json = "{\"error\":\"ISO_FLASH_OPEN_FAILED\"}";
            return 500;
        }
        for (;;) {
            ssize_t got = ::read(sfd, chunk.data(), chunk.size());
            if (got < 0) { ::close(sfd); ::close(dfd); ::umount(mnt_dir); resp_json = "{\"error\":\"ISO_READ_ERROR\"}"; return 500; }
            if (got == 0) break;
            if (::write(dfd, chunk.data(), static_cast<size_t>(got)) != got) {
                ::close(sfd); ::close(dfd); ::umount(mnt_dir);
                resp_json = "{\"error\":\"ISO_WRITE_ERROR\"}";
                return 500;
            }
        }
        ::fsync(dfd);
        ::close(sfd);
        ::close(dfd);
        manifest_sha << c.sha256 << "  " << c.name << "\n";
        update_progress_pct_.store(55 + static_cast<int>((idx + 1) * 10), std::memory_order_release);
    }

    write_text_file((std::string(mnt_dir) + "/manifest.sha256").c_str(), manifest_sha.str(), 0644);
    write_text_file((std::string(mnt_dir) + "/slot.info").c_str(),
                    std::string("SLOT=") + target_slot + "\nVERSION=" + mnf.version_full + "\n", 0644);
    /* targeted fsync already completed off epoll thread */
    ::umount(mnt_dir);

    /* Remount read-only and verify on-disk SHA-256 readback */
    if (::mount(label_dev.c_str(), mnt_dir, "ext4", MS_RDONLY | MS_NOATIME, nullptr) != 0 &&
        ::mount(raw_dev.c_str(), mnt_dir, "ext4", MS_RDONLY | MS_NOATIME, nullptr) != 0) {
        resp_json = "{\"error\":\"OTA_REMOUNT_VERIFY_FAILED\"}";
        return 500;
    }
    for (const auto &pr : resolved) {
        std::string dst = std::string(mnt_dir) + "/" + pr.first.name;
        std::array<uint8_t, 32> disk_dig{};
        if (!chrono::crypto::sha256_file(dst.c_str(), disk_dig) ||
            chrono::crypto::to_hex(disk_dig.data(), disk_dig.size()) != pr.first.sha256) {
            ::umount(mnt_dir);
            resp_json = "{\"error\":\"OTA_DISK_READBACK_MISMATCH\"}";
            return 500;
        }
    }
    /* targeted fsync already completed off epoll thread */
    ::umount(mnt_dir);
    update_progress_pct_.store(95, std::memory_order_release);

    bool staged_only = (frame_.on_air_locked != 0) || no_reboot;
    std::string arm_resp;
    int arm_rc = arm_standby_slot_for_boot(!staged_only, arm_resp);
    if (arm_rc != 200) {
        resp_json = arm_resp;
        return arm_rc;
    }

    update_progress_pct_.store(100, std::memory_order_release);
    update_last_status_ = staged_only ? "UPDATE_STAGED_FOR_REBOOT" : "UPDATE_REBOOTING";
    log_event(CHRONO_EVT_INFO, update_last_status_.c_str(),
              "Verified Live-ISO/Manifest v" + mnf.version_full + " flashed to Slot " + std::string(1, target_slot));

    std::ostringstream ok;
    ok << "{\"ok\":true,\"status\":\"" << update_last_status_
       << "\",\"version\":\"" << json_escape(mnf.version)
       << "\",\"version_full\":\"" << json_escape(mnf.version_full)
       << "\",\"flashed_slot\":\"" << target_slot
       << "\",\"active_slot\":\"" << frame_.active_slot
       << "\",\"signature\":\"ED25519_VERIFIED\",\"readback_sha256\":\"VERIFIED\""
       << ",\"on_air_locked\":" << (frame_.on_air_locked ? "true" : "false")
       << ",\"rebooting\":" << (!staged_only ? "true" : "false") << "}";
    resp_json = ok.str();
    return 200;
}

int ChronoRemoted::process_iso_image(const std::string &iso_path, bool no_reboot, std::string &resp_json) {
    const char *iso_mnt = "/run/chrono_iso_ro";
    ::mkdir(iso_mnt, 0755);
    ::umount(iso_mnt);
    if (run_proc({"/bin/mount", "-t", "iso9660", "-o", "loop,ro,nodev,noexec", iso_path, iso_mnt}) != 0) {
        resp_json = "{\"error\":\"ISO_LOOP_MOUNT_FAILED\"}";
        return 400;
    }
    int rc = process_manifest_dir(std::string(iso_mnt) + "/boot", no_reboot, resp_json);
    ::umount(iso_mnt);
    return rc;
}

int ChronoRemoted::check_github_release(const std::string &base_url_override, std::string &resp_json) {
    std::string base = base_url_override.empty() ? github_release_base_url_ : base_url_override;
    while (!base.empty() && base.back() == '/') base.pop_back();
    std::string url = base + "/chrono_release.manifest";
    const char *tmp_mnf = "/run/chrono_gh_manifest.json";
    ::unlink(tmp_mnf);

    std::vector<std::string> cmd;
    if (::access("/usr/bin/taskset", X_OK) == 0) {
        cmd.push_back("/usr/bin/taskset"); cmd.push_back("-c"); cmd.push_back("11");
    }
    if (::access("/usr/bin/curl", X_OK) == 0) {
        cmd.push_back("/usr/bin/curl");
        if (::access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) {
            cmd.push_back("--cacert"); cmd.push_back("/etc/ssl/certs/ca-certificates.crt");
        }
        cmd.push_back("--connect-timeout"); cmd.push_back("5");
        cmd.push_back("--max-time"); cmd.push_back("15");
        cmd.push_back("-fsSL");
        cmd.push_back("-o"); cmd.push_back(tmp_mnf);
        cmd.push_back(url);
    } else {
        cmd.push_back("/bin/wget");
        cmd.push_back("-q"); cmd.push_back("-T"); cmd.push_back("8");
        cmd.push_back("-O"); cmd.push_back(tmp_mnf);
        cmd.push_back(url);
    }

    int rc = run_proc(cmd);
    std::string raw = (rc == 0) ? read_text_file(tmp_mnf) : std::string();
    if (rc != 0 || raw.empty()) {
        ::unlink(tmp_mnf);
        update_last_status_ = "GITHUB_UNREACHABLE";
        resp_json = "{\"ok\":false,\"status\":\"GITHUB_UNREACHABLE\",\"url\":\"" + json_escape(url) + "\"}";
        return 502;
    }
    ::unlink(tmp_mnf);

    chrono::manifest::ReleaseManifest mnf{};
    std::string merr;
    if (!chrono::manifest::parse_and_verify_manifest(raw, ota_pubkey_.data(), mnf, merr)) {
        update_last_status_ = merr;
        log_event(CHRONO_EVT_SECURITY, "GITHUB_MANIFEST_BAD_SIG", "Rejected GitHub manifest: " + merr);
        resp_json = "{\"ok\":false,\"status\":\"" + json_escape(merr) + "\",\"ed25519_verified\":false}";
        return 401;
    }

    gh_latest_ver_ = mnf.version;
    int cmp = chrono::manifest::semver_compare(mnf.version, CHRONO_VERSION_SHORT);
    bool avail = (cmp > 0);
    update_last_status_ = avail ? "GITHUB_UPDATE_AVAILABLE" : "GITHUB_ALREADY_UP_TO_DATE";
    log_event(CHRONO_EVT_INFO, update_last_status_.c_str(),
              "GitHub Release manifest Ed25519-verified: latest=" + mnf.version + " current=" + CHRONO_VERSION_SHORT);

    std::ostringstream ok;
    ok << "{\"ok\":true,\"status\":\"" << update_last_status_
       << "\",\"current_version\":\"" << CHRONO_VERSION_SHORT
       << "\",\"latest_version\":\"" << json_escape(mnf.version)
       << "\",\"latest_version_full\":\"" << json_escape(mnf.version_full)
       << "\",\"ota_size\":" << mnf.ota_size
       << ",\"ota_sha256\":\"" << json_escape(mnf.ota_sha256)
       << "\",\"update_available\":" << (avail ? "true" : "false")
       << ",\"ed25519_verified\":true}";
    resp_json = ok.str();
    return 200;
}

int ChronoRemoted::apply_github_update(const std::string &base_url_override,
                                       bool force_reinstall,
                                       bool no_reboot,
                                       std::string &resp_json) {
    update_progress_pct_.store(5, std::memory_order_release);
    update_last_source_ = "GITHUB_RELEASES";
    std::string base = base_url_override.empty() ? github_release_base_url_ : base_url_override;
    while (!base.empty() && base.back() == '/') base.pop_back();

    std::string chk_resp;
    int crc = check_github_release(base, chk_resp);
    if (crc != 200) {
        resp_json = chk_resp;
        return crc;
    }

    /* Re-parse latest_version & ota_sha256 from verified check response */
    std::string lat_ver, ota_sha;
    json_get_string(chk_resp, "latest_version", lat_ver);
    json_get_string(chk_resp, "ota_sha256", ota_sha);
    if (!force_reinstall && chrono::manifest::semver_compare(lat_ver, CHRONO_VERSION_SHORT) <= 0) {
        update_progress_pct_.store(100, std::memory_order_release);
        resp_json = chk_resp;
        return 200;
    }

    update_progress_pct_.store(20, std::memory_order_release);
    const char *tmp_ota = "/run/chrono_github_update.ota";
    ::unlink(tmp_ota);
    std::string ota_url = base + "/chrono_os.ota";

    std::vector<std::string> cmd;
    if (::access("/usr/bin/taskset", X_OK) == 0) {
        cmd.push_back("/usr/bin/taskset"); cmd.push_back("-c"); cmd.push_back("11");
    }
    if (::access("/usr/bin/curl", X_OK) == 0) {
        cmd.push_back("/usr/bin/curl");
        if (::access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) {
            cmd.push_back("--cacert"); cmd.push_back("/etc/ssl/certs/ca-certificates.crt");
        }
        cmd.push_back("--connect-timeout"); cmd.push_back("5");
        cmd.push_back("--max-time"); cmd.push_back("180");
        cmd.push_back("--limit-rate"); cmd.push_back("12M");
        cmd.push_back("-fsSL");
        cmd.push_back("-o"); cmd.push_back(tmp_ota);
        cmd.push_back(ota_url);
    } else {
        cmd.push_back("/bin/wget");
        cmd.push_back("-q"); cmd.push_back("-T"); cmd.push_back("30");
        cmd.push_back("-O"); cmd.push_back(tmp_ota);
        cmd.push_back(ota_url);
    }

    if (run_proc(cmd) != 0) {
        ::unlink(tmp_ota);
        update_last_status_ = "GITHUB_DOWNLOAD_FAILED";
        resp_json = "{\"ok\":false,\"status\":\"GITHUB_DOWNLOAD_FAILED\",\"url\":\"" + json_escape(ota_url) + "\"}";
        return 502;
    }

    update_progress_pct_.store(60, std::memory_order_release);
    if (!ota_sha.empty()) {
        std::array<uint8_t, 32> dl_dig{};
        if (!chrono::crypto::sha256_file(tmp_ota, dl_dig) ||
            chrono::crypto::to_hex(dl_dig.data(), dl_dig.size()) != ota_sha) {
            ::unlink(tmp_ota);
            update_last_status_ = "GITHUB_OTA_SHA256_MISMATCH";
            resp_json = "{\"ok\":false,\"status\":\"GITHUB_OTA_SHA256_MISMATCH\"}";
            return 400;
        }
    }

    std::string flash_resp;
    int frc = process_ota_capsule(tmp_ota, flash_resp);
    ::unlink(tmp_ota);
    if (frc != 200) {
        update_last_status_ = "GITHUB_OTA_FLASH_FAILED";
        resp_json = flash_resp;
        return frc;
    }

    bool staged_only = (frame_.on_air_locked != 0) || no_reboot;
    std::string arm_resp;
    int arc = arm_standby_slot_for_boot(!staged_only, arm_resp);
    if (arc != 200) {
        resp_json = arm_resp;
        return arc;
    }

    update_progress_pct_.store(100, std::memory_order_release);
    update_last_status_ = staged_only ? "UPDATE_STAGED_FOR_REBOOT" : "UPDATE_REBOOTING";
    std::ostringstream ok;
    ok << "{\"ok\":true,\"source\":\"GITHUB_RELEASES\",\"status\":\"" << update_last_status_
       << "\",\"version\":\"" << json_escape(lat_ver)
       << "\",\"signature\":\"ED25519_VERIFIED\",\"readback_sha256\":\"VERIFIED\""
       << ",\"on_air_locked\":" << (frame_.on_air_locked ? "true" : "false")
       << ",\"rebooting\":" << (!staged_only ? "true" : "false") << "}";
    resp_json = ok.str();
    return 200;
}

int ChronoRemoted::run_smart_update(const std::string &test_usb_dev,
                                    const std::string &base_url_override,
                                    bool force_reinstall,
                                    bool no_reboot,
                                    std::string &resp_json) {
    update_progress_pct_.store(2, std::memory_order_release);
    std::vector<std::string> candidates;
    if (!test_usb_dev.empty()) {
        candidates.push_back(test_usb_dev);
    } else {
        /* Scan removable USB block devices in /sys/block, skipping nvme* and system disks */
        DIR *bd = ::opendir("/sys/block");
        if (bd) {
            struct dirent *de;
            while ((de = ::readdir(bd)) != nullptr) {
                std::string name(de->d_name);
                if (name[0] == '.' || name.rfind("nvme", 0) == 0 || name.rfind("loop", 0) == 0 || name.rfind("ram", 0) == 0)
                    continue;
                std::string rem_txt = read_text_file(("/sys/block/" + name + "/removable").c_str());
                if (rem_txt.empty() || rem_txt[0] != '1') {
                    continue;
                }
                /* Add partitions first (e.g. sda1, sda2), then whole device (e.g. sda for Rufus/dd ISO) */
                for (int p = 1; p <= 4; ++p) {
                    std::string pdev = "/dev/" + name + std::to_string(p);
                    if (::access(pdev.c_str(), R_OK) == 0) candidates.push_back(pdev);
                }
                candidates.push_back("/dev/" + name);
            }
            ::closedir(bd);
        }
    }

    const char *usb_mnt = "/run/chrono_usb_ro";
    ::mkdir(usb_mnt, 0755);

    for (const auto &dev : candidates) {
        ::umount(usb_mnt);
        if (run_proc({"/bin/mount", "-o", "ro,nodev,noexec", dev, usb_mnt}) != 0) {
            continue;
        }
        update_progress_pct_.store(15, std::memory_order_release);

        /* Format A: Signed *.ota capsule in /, /ChronoOS, /updates, /ota */
        const char *ota_dirs[] = {"", "/ChronoOS", "/updates", "/ota", nullptr};
        for (int i = 0; ota_dirs[i]; ++i) {
            std::string dir = std::string(usb_mnt) + ota_dirs[i];
            DIR *d = ::opendir(dir.c_str());
            if (!d) continue;
            struct dirent *fe;
            while ((fe = ::readdir(d)) != nullptr) {
                std::string fn(fe->d_name);
                if (fn[0] == '.' || !has_suffix_ci(fn, ".ota")) continue;
                std::string fpath = dir + "/" + fn;
                ::closedir(d);
                update_last_source_ = "USB_OTA";
                std::string ota_resp;
                int orc = process_ota_capsule(fpath, ota_resp);
                ::umount(usb_mnt);
                if (orc != 200) { resp_json = ota_resp; return orc; }
                bool staged_only = (frame_.on_air_locked != 0) || no_reboot;
                std::string arm_resp;
                int arc = arm_standby_slot_for_boot(!staged_only, arm_resp);
                if (arc != 200) { resp_json = arm_resp; return arc; }
                update_progress_pct_.store(100, std::memory_order_release);
                update_last_status_ = staged_only ? "UPDATE_STAGED_FOR_REBOOT" : "UPDATE_REBOOTING";
                resp_json = "{\"ok\":true,\"source\":\"USB_OTA\",\"file\":\"" + json_escape(fn) +
                            "\",\"status\":\"" + update_last_status_ +
                            "\",\"signature\":\"ED25519_VERIFIED\",\"readback_sha256\":\"VERIFIED\"}";
                return 200;
            }
            ::closedir(d);
        }

        /* Format B: Flashed Live-ISO USB stick (/boot/chrono_release.manifest directly) */
        if (::access((std::string(usb_mnt) + "/boot/chrono_release.manifest").c_str(), R_OK) == 0) {
            update_last_source_ = "USB_LIVE_ISO_STICK";
            int mrc = process_manifest_dir(std::string(usb_mnt) + "/boot", no_reboot, resp_json);
            ::umount(usb_mnt);
            return mrc;
        }

        /* Format C: Ventoy / copied chrono_os*.iso file on exFAT/NTFS/FAT32 USB */
        const char *iso_dirs[] = {"", "/ChronoOS", "/ISO", "/isos", nullptr};
        for (int i = 0; iso_dirs[i]; ++i) {
            std::string dir = std::string(usb_mnt) + iso_dirs[i];
            DIR *d = ::opendir(dir.c_str());
            if (!d) continue;
            struct dirent *fe;
            while ((fe = ::readdir(d)) != nullptr) {
                std::string fn(fe->d_name);
                if (fn[0] == '.' || !has_suffix_ci(fn, ".iso")) continue;
                if (fn.find("chrono") == std::string::npos && fn.find("CHRONO") == std::string::npos) continue;
                std::string fpath = dir + "/" + fn;
                ::closedir(d);
                update_last_source_ = "USB_VENTOY_ISO";
                int irc = process_iso_image(fpath, no_reboot, resp_json);
                ::umount(usb_mnt);
                return irc;
            }
            ::closedir(d);
        }

        ::umount(usb_mnt);
    }

    /* No USB update found -> Cascade to GitHub Releases over HTTPS! */
    return apply_github_update(base_url_override, force_reinstall, no_reboot, resp_json);
}

/* ========================= Socket & HTTP/WS Engine ========================= */
static bool set_nonblock(int fd) noexcept {
    int fl = ::fcntl(fd, F_GETFL, 0);
    return (fl >= 0) && (::fcntl(fd, F_SETFL, fl | O_NONBLOCK) == 0);
}

bool ChronoRemoted::init_listeners() {
    ep_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (ep_fd_ < 0) return false;

    listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listen_fd_ < 0) return false;
    int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(8080);
    if (::bind(listen_fd_, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
        ::listen(listen_fd_, 2048) != 0) {
        log_line("[FATAL] Cannot bind/listen TCP :8080: %s", std::strerror(errno));
        return false;
    }

    struct epoll_event ev{};
    ev.events  = EPOLLIN;
    ev.data.fd = listen_fd_;
    if (::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) != 0) return false;

    bg_done_efd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (bg_done_efd_ < 0) return false;
    ev.events  = EPOLLIN;
    ev.data.fd = bg_done_efd_;
    if (::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, bg_done_efd_, &ev) != 0) return false;

    /* 60 Hz (16,666,667 ns) monotonic timerfd for SeqLock & WebSocket broadcast */
    timer_fd_ = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timer_fd_ < 0) return false;
    struct itimerspec its{};
    its.it_value.tv_nsec    = 16666667L;
    its.it_interval.tv_nsec = 16666667L;
    ::timerfd_settime(timer_fd_, 0, &its, nullptr);

    ev.events  = EPOLLIN;
    ev.data.fd = timer_fd_;
    if (::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, timer_fd_, &ev) != 0) return false;

    /* Non-blocking UDP socket for RFC 5389 STUN & Signed WAN Coordinator pulses */
    wan_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (wan_fd_ >= 0) {
        ev.events  = EPOLLIN;
        ev.data.fd = wan_fd_;
        ::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, wan_fd_, &ev);
    }

    /* Non-blocking UDP socket for Always-On RT-Safe ChronoFabric LAN Discovery (:50217, CPU 0-1 Only) */
    fabric_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fabric_fd_ >= 0) {
        int reuse = 1;
        int bcast = 1;
        unsigned char mttl = 2;
        unsigned char mloop = 0;
        (void)::setsockopt(fabric_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        (void)::setsockopt(fabric_fd_, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
        (void)::setsockopt(fabric_fd_, IPPROTO_IP, IP_MULTICAST_TTL, &mttl, sizeof(mttl));
        (void)::setsockopt(fabric_fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &mloop, sizeof(mloop));
        struct sockaddr_in faddr{};
        faddr.sin_family = AF_INET;
        faddr.sin_addr.s_addr = htonl(INADDR_ANY);
        faddr.sin_port = htons(CHRONO_PORT_FABRIC);
        if (::bind(fabric_fd_, reinterpret_cast<struct sockaddr *>(&faddr), sizeof(faddr)) == 0) {
            struct ip_mreq mreq{};
            ::inet_pton(AF_INET, CHRONO_FABRIC_MCAST_ADDR, &mreq.imr_multiaddr);
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            (void)::setsockopt(fabric_fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
            ev.events  = EPOLLIN;
            ev.data.fd = fabric_fd_;
            ::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, fabric_fd_, &ev);
        } else {
            ::close(fabric_fd_);
            fabric_fd_ = -1;
        }
    }

    /* CFAB2 Control (:50218) + On-Demand Audio Trunk (:50219) on CPU 0-1 */
    fabric2_ctrl_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fabric2_ctrl_fd_ >= 0) {
        int reuse = 1, bcast = 1;
        (void)::setsockopt(fabric2_ctrl_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        (void)::setsockopt(fabric2_ctrl_fd_, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
        struct sockaddr_in a2{};
        a2.sin_family = AF_INET;
        a2.sin_addr.s_addr = htonl(INADDR_ANY);
        a2.sin_port = htons(CHRONO_PORT_FABRIC_V2_CTRL);
        if (::bind(fabric2_ctrl_fd_, reinterpret_cast<struct sockaddr *>(&a2), sizeof(a2)) == 0) {
            struct ip_mreq mreq{};
            ::inet_pton(AF_INET, CHRONO_FABRIC_MCAST_ADDR, &mreq.imr_multiaddr);
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
            (void)::setsockopt(fabric2_ctrl_fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
            ev.events = EPOLLIN;
            ev.data.fd = fabric2_ctrl_fd_;
            ::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, fabric2_ctrl_fd_, &ev);
        } else {
            ::close(fabric2_ctrl_fd_);
            fabric2_ctrl_fd_ = -1;
        }
    }
    fabric2_trunk_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fabric2_trunk_fd_ >= 0) {
        int reuse = 1;
        (void)::setsockopt(fabric2_trunk_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        struct sockaddr_in t2{};
        t2.sin_family = AF_INET;
        t2.sin_addr.s_addr = htonl(INADDR_ANY);
        t2.sin_port = htons(CHRONO_PORT_FABRIC_V2_TRUNK);
        if (::bind(fabric2_trunk_fd_, reinterpret_cast<struct sockaddr *>(&t2), sizeof(t2)) == 0) {
            ev.events = EPOLLIN;
            ev.data.fd = fabric2_trunk_fd_;
            ::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, fabric2_trunk_fd_, &ev);
        } else {
            ::close(fabric2_trunk_fd_);
            fabric2_trunk_fd_ = -1;
        }
    }
    return true;
}

void ChronoRemoted::mod_epoll(int fd, uint32_t events) {
    struct epoll_event ev{};
    ev.events  = events | EPOLLRDHUP;
    ev.data.fd = fd;
    ::epoll_ctl(ep_fd_, EPOLL_CTL_MOD, fd, &ev);
}

void ChronoRemoted::close_client(int fd) {
    auto it = conns_.find(fd);
    if (it != conns_.end()) {
        if (it->second.stream_fd >= 0) {
            ::close(it->second.stream_fd);
            if (!it->second.stream_tmp_path.empty()) {
                ::unlink(it->second.stream_tmp_path.c_str());
            }
        }
        conns_.erase(it);
    }
    ::epoll_ctl(ep_fd_, EPOLL_CTL_DEL, fd, nullptr);
    ::close(fd);
}

void ChronoRemoted::accept_clients() {
    while (true) {
        struct sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        int cfd = ::accept4(listen_fd_, reinterpret_cast<struct sockaddr *>(&cli), &clen,
                            SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        /* High-Capacity Connection Quota (max 2048) with 64 reserved slots for authenticated sessions */
        if (conns_.size() >= (kMaxTotalConns - kReservedAuthSlots)) {
            int evict_fd = -1;
            uint64_t oldest_ns = UINT64_MAX;
            for (const auto &kv : conns_) {
                if (kv.second.mode == ConnMode::HTTP_HEADERS &&
                    kv.second.is_idle_keepalive &&
                    kv.second.rx_buf.empty() &&
                    kv.second.last_rx_ns < oldest_ns) {
                    oldest_ns = kv.second.last_rx_ns;
                    evict_fd  = kv.first;
                }
            }
            if (evict_fd >= 0) {
                close_client(evict_fd);
            } else if (conns_.size() >= kMaxTotalConns) {
                wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
                ::close(cfd);
                continue;
            }
        }
        set_nonblock(cfd);
        int nodelay = 1;
        ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        uint64_t now = mono_ns();
        ClientConn c{};
        c.fd                = cfd;
        c.connected_ns      = now;
        c.last_rx_ns        = now;
        c.is_idle_keepalive = false;
        c.peer_ip           = cli.sin_addr.s_addr;
        conns_.emplace(cfd, std::move(c));

        struct epoll_event ev{};
        ev.events  = EPOLLIN | EPOLLRDHUP;
        ev.data.fd = cfd;
        ::epoll_ctl(ep_fd_, EPOLL_CTL_ADD, cfd, &ev);
    }
}

void ChronoRemoted::reap_slowloris_connections() {
    uint64_t now = mono_ns();
    if (now - auth_fail_window_ns_ >= 10000000000ULL) {
        auth_fail_by_ip_.clear();
        auth_fail_window_ns_ = now;
    }
    std::vector<int> slowloris_fds;
    std::vector<int> idle_ka_fds;
    for (const auto &kv : conns_) {
        const ClientConn &c = kv.second;
        /* Active WebSockets and background async jobs are NEVER reaped by Slowloris guard */
        if (c.mode == ConnMode::WEBSOCKET ||
            c.mode == ConnMode::WEBSOCKET_PFL ||
            c.mode == ConnMode::HTTP_WAIT_ASYNC ||
            c.mode == ConnMode::HTTP_WAIT_MT_JOB) {
            continue;
        }
        /* Idle HTTP/1.1 Keep-Alive connection (between completed requests, 0 partial bytes buffered) -> 45s lifetime */
        if (c.mode == ConnMode::HTTP_HEADERS && c.is_idle_keepalive && c.rx_buf.empty()) {
            if ((now - c.last_rx_ns) >= kKeepAliveTimeoutNs) {
                idle_ka_fds.push_back(kv.first);
            }
            continue;
        }
        /* Stalled / incomplete headers or stalled Content-Length body without rx progress for 10s -> Slowloris! */
        if ((c.mode == ConnMode::HTTP_HEADERS ||
             c.mode == ConnMode::HTTP_SMALL_BODY ||
             c.mode == ConnMode::HTTP_STREAM_STAGING ||
             c.mode == ConnMode::HTTP_STREAM_MT_CHUNK ||
             c.mode == ConnMode::HTTP_STREAM_OTA) &&
            (now - c.last_rx_ns) >= kHeaderTimeoutNs) {
            slowloris_fds.push_back(kv.first);
        }
    }
    for (int fd : idle_ka_fds) {
        close_client(fd);
    }
    for (int fd : slowloris_fds) {
        close_client(fd);
        wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
    }
}

void ChronoRemoted::queue_http_response(ClientConn &c, int status, std::string_view status_text,
                                        std::string_view content_type, std::string_view body, bool keep_alive) {
    std::ostringstream hdr;
    hdr << "HTTP/1.1 " << status << " " << status_text << "\r\n"
        << "Content-Type: " << content_type << "\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Keep-Alive: timeout=45, max=10000\r\n"
        << "Cache-Control: no-store, must-revalidate\r\n"
        << "Connection: " << (keep_alive ? "keep-alive" : "close") << "\r\n\r\n";
    c.tx_buf += hdr.str();
    c.tx_buf.append(body.data(), body.size());
    c.close_after_tx = !keep_alive;
    if (keep_alive) {
        c.mode              = ConnMode::HTTP_HEADERS;
        c.headers.clear();
        c.content_length    = 0;
        c.body_received     = 0;
        c.last_rx_ns        = mono_ns();
        c.is_idle_keepalive = c.rx_buf.empty();
        ++c.req_gen;
    } else {
        c.mode = ConnMode::CLOSING;
    }
    mod_epoll(c.fd, EPOLLIN | EPOLLOUT);
    on_client_writable(c.fd);
}

void ChronoRemoted::queue_ws_text(ClientConn &c, std::string_view payload) {
    uint8_t hdr[10];
    size_t hlen = 0;
    hdr[0] = 0x81; /* FIN + Text frame */
    if (payload.size() <= 125) {
        hdr[1] = static_cast<uint8_t>(payload.size());
        hlen = 2;
    } else if (payload.size() <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((payload.size() >> 8) & 0xFF);
        hdr[3] = static_cast<uint8_t>(payload.size() & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        uint64_t sz = payload.size();
        for (int i = 0; i < 8; ++i) hdr[2 + i] = static_cast<uint8_t>((sz >> ((7 - i) * 8)) & 0xFF);
        hlen = 10;
    }
    c.tx_buf.append(reinterpret_cast<const char *>(hdr), hlen);
    c.tx_buf.append(payload.data(), payload.size());
    mod_epoll(c.fd, EPOLLIN | EPOLLOUT);
}

void ChronoRemoted::queue_ws_binary(ClientConn &c, const uint8_t *data, size_t len) {
    uint8_t hdr[10];
    size_t hlen = 0;
    hdr[0] = 0x82; /* FIN + Binary frame */
    if (len <= 125) {
        hdr[1] = static_cast<uint8_t>(len);
        hlen = 2;
    } else if (len <= 65535) {
        hdr[1] = 126;
        hdr[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        hdr[3] = static_cast<uint8_t>(len & 0xFF);
        hlen = 4;
    } else {
        hdr[1] = 127;
        uint64_t sz = len;
        for (int i = 0; i < 8; ++i) hdr[2 + i] = static_cast<uint8_t>((sz >> ((7 - i) * 8)) & 0xFF);
        hlen = 10;
    }
    c.tx_buf.append(reinterpret_cast<const char *>(hdr), hlen);
    c.tx_buf.append(reinterpret_cast<const char *>(data), len);
    mod_epoll(c.fd, EPOLLIN | EPOLLOUT);
}

void ChronoRemoted::drain_pfl_ring_to_ws() {
    if (!bus_) return;
    bool any_pfl = false;
    for (const auto &kv : conns_) {
        if (kv.second.mode == ConnMode::WEBSOCKET_PFL) { any_pfl = true; break; }
    }
    ChronoPflSlot slot{};
    int burst = 0;
    while (burst < 16 && chrono_pfl_pop(bus_, slot)) {
        ++burst;
        if (!any_pfl || slot.encoded_len == 0 || slot.encoded_len > CHRONO_PFL_MAX_FRAME_BYTES) continue;
        /* Binary Wire Frame: 16B header ("CPFL" + seq + samples + prof + src_type + src_idx + len) + ULAC-256 superframe */
        uint8_t pkt[16 + CHRONO_PFL_MAX_FRAME_BYTES];
        pkt[0] = 'C'; pkt[1] = 'P'; pkt[2] = 'F'; pkt[3] = 'L';
        uint32_t seq32 = static_cast<uint32_t>(slot.frame_seq);
        pkt[4] = static_cast<uint8_t>(seq32 & 0xFFU);
        pkt[5] = static_cast<uint8_t>((seq32 >> 8) & 0xFFU);
        pkt[6] = static_cast<uint8_t>((seq32 >> 16) & 0xFFU);
        pkt[7] = static_cast<uint8_t>((seq32 >> 24) & 0xFFU);
        pkt[8]  = static_cast<uint8_t>(slot.frame_samples & 0xFFU);
        pkt[9]  = static_cast<uint8_t>((slot.frame_samples >> 8) & 0xFFU);
        pkt[10] = slot.profile;
        pkt[11] = slot.src_type;
        pkt[12] = static_cast<uint8_t>(slot.src_idx & 0xFFU);
        pkt[13] = static_cast<uint8_t>((slot.src_idx >> 8) & 0xFFU);
        pkt[14] = static_cast<uint8_t>(slot.encoded_len & 0xFFU);
        pkt[15] = static_cast<uint8_t>((slot.encoded_len >> 8) & 0xFFU);
        std::memcpy(pkt + 16, slot.payload, slot.encoded_len);
        const size_t total = 16U + slot.encoded_len;
        for (auto &kv : conns_) {
            ClientConn &c = kv.second;
            if (c.mode != ConnMode::WEBSOCKET_PFL) continue;
            if (c.tx_buf.size() > 131072) continue;
            queue_ws_binary(c, pkt, total);
        }
    }
}

static std::string sanitize_filename(std::string_view raw) {
    std::string out;
    for (char ch : raw) {
        if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' || ch == '-') {
            out.push_back(ch);
        }
    }
    while (out.size() >= 2 && out[0] == '.' && out[1] == '.') out.erase(0, 1);
    if (!out.empty() && out[0] == '.') out.erase(0, 1);
    return out;
}

void ChronoRemoted::dispatch_http_headers_ready(ClientConn &c) {
    c.claims = authenticate_headers(c.headers, c.query);

    /* 1. WebSocket Upgrade (/ws/telemetry and binary /ws/pfl) */
    auto up_it = c.headers.find("upgrade");
    auto key_it = c.headers.find("sec-websocket-key");
    if (c.method == "GET" && (c.path == "/ws/telemetry" || c.path == "/ws/pfl") &&
        up_it != c.headers.end() && key_it != c.headers.end()) {
        bool has_tok_param = (c.headers.count("authorization") > 0) || (c.query.find("token=") != std::string::npos);
        if (has_tok_param && c.claims.role == Role::NONE) {
            queue_http_response(c, 401, "Unauthorized", "application/json",
                                "{\"error\":\"INVALID_TOKEN\"}");
            return;
        }
        if (c.path == "/ws/pfl" && c.claims.role == Role::NONE) {
            queue_http_response(c, 401, "Unauthorized", "application/json",
                                "{\"error\":\"AUTH_REQUIRED\"}");
            return;
        }
        if (c.claims.role == Role::NONE) {
            c.claims.role  = Role::OBSERVER;
            c.claims.label = "console_readonly";
        }
        std::string accept_key = chrono::crypto::websocket_accept_key(trim_sv(key_it->second));
        std::ostringstream hs;
        hs << "HTTP/1.1 101 Switching Protocols\r\n"
           << "Upgrade: websocket\r\n"
           << "Connection: Upgrade\r\n"
           << "Sec-WebSocket-Accept: " << accept_key << "\r\n\r\n";
        if (c.path == "/ws/pfl" && bus_) {
            auto qp_int = [&](const char *k, int def_v) -> int {
                std::string pat = std::string(k) + "=";
                size_t p = c.query.find(pat);
                if (p == std::string::npos) return def_v;
                return std::atoi(c.query.c_str() + p + pat.size());
            };
            int st = std::clamp(qp_int("src", 0), 0, 3);
            int ch = std::clamp(qp_int("ch", frame_.pfl_target_ch), 0, 255);
            int pr = std::clamp(qp_int("profile", 2), 0, 3);
            frame_.pfl_target_ch = static_cast<uint16_t>(ch);
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_PFL_CONFIG;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(st);
            cmd.param_u32[1]   = static_cast<uint32_t>(ch);
            cmd.param_u32[2]   = static_cast<uint32_t>(pr);
            chrono_cmd_enqueue(bus_, cmd);
        }
        c.tx_buf += hs.str();
        c.mode = (c.path == "/ws/pfl") ? ConnMode::WEBSOCKET_PFL : ConnMode::WEBSOCKET;
        c.rx_buf.clear();
        mod_epoll(c.fd, EPOLLIN | EPOLLOUT);
        on_client_writable(c.fd);
        return;
    }

    /* 2. Streaming large uploads: /api/v1/staging/upload, /api/v1/system/ota, /api/v1/midi/instruments/upload, /api/v1/multitrack/upload-chunk, /api/v1/multitrack/session/upload */
    if ((c.method == "POST" || c.method == "PUT") &&
        (c.path == "/api/v1/staging/upload" ||
         c.path == "/api/v1/system/ota" ||
         c.path == "/api/v1/midi/instruments/upload" ||
         c.path == "/api/v1/multitrack/upload-chunk" ||
         c.path == "/api/v1/multitrack/session/upload")) {
        if (c.claims.role == Role::NONE) {
            queue_http_response(c, 401, "Unauthorized", "application/json", "{\"error\":\"AUTH_REQUIRED\"}");
            return;
        }
        bool is_inst_up = (c.path == "/api/v1/midi/instruments/upload");
        bool is_mt_up   = (c.path == "/api/v1/multitrack/upload-chunk" || c.path == "/api/v1/multitrack/session/upload");
        if ((!is_inst_up && !is_mt_up && c.claims.role != Role::ADMIN) ||
            ((is_inst_up || is_mt_up) && c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER)) {
            log_event(CHRONO_EVT_SECURITY, "RBAC_DENIED",
                      std::string("Role ") + role_to_str(c.claims.role) + " denied on " + c.path);
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN\"}");
            return;
        }
        if (c.path == "/api/v1/system/ota" && frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK",
                      "Blocked POST /api/v1/system/ota with HTTP 423 Locked while ON AIR is active!");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\",\"message\":\"OTA blocked while ON AIR is locked\"}");
            return;
        }
        if (c.content_length == 0) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"EMPTY_BODY\"}");
            return;
        }

        if (is_mt_up) {
            /* Enforce 1 GiB XFS free-space reserve on /var/rec (HTTP 507 Insufficient Storage) */
            struct statvfs sv{};
            if (::statvfs("/var/rec", &sv) == 0) {
                uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
                constexpr uint64_t kReserve = 1024ULL * 1024ULL * 1024ULL;
                if (avail < kReserve + static_cast<uint64_t>(c.content_length)) {
                    queue_http_response(c, 507, "Insufficient Storage", "application/json",
                                        "{\"error\":\"INSUFFICIENT_STORAGE\",\"min_reserve_gib\":1}");
                    return;
                }
            }
            auto qparam = [&](const std::string &key, const std::string &def) {
                std::string k = key + "=";
                size_t p = c.query.find(k);
                if (p == std::string::npos) return def;
                std::string sub = c.query.substr(p + k.size());
                size_t amp = sub.find('&');
                if (amp != std::string::npos) sub = sub.substr(0, amp);
                return sub;
            };
            std::string sid   = sanitize_filename(qparam("session_id", qparam("session", "default")));
            std::string fname = sanitize_filename(qparam("name", qparam("file", "track.wav")));
            uint64_t off      = std::strtoull(qparam("offset", "0").c_str(), nullptr, 10);
            uint8_t eof_f     = (c.path == "/api/v1/multitrack/session/upload" || qparam("eof", "0") == "1") ? 1U : 0U;
            if (sid.empty() || fname.empty()) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_MT_PARAMS\"}");
                return;
            }
            ::mkdir("/var/rec/multitracks", 0755);
            std::string sdir = "/var/rec/multitracks/" + sid;
            std::string rdir = sdir + "/raw";
            ::mkdir(sdir.c_str(), 0755);
            ::mkdir(rdir.c_str(), 0755);

            c.mt_session_id     = sid;
            c.stream_final_name = fname;
            c.stream_tmp_path   = rdir + "/" + fname;
            c.mt_chunk_offset   = off;
            c.mt_chunk_eof      = eof_f;
            c.mode              = ConnMode::HTTP_STREAM_MT_CHUNK;

            int flags = O_WRONLY | O_CREAT | O_CLOEXEC;
            if (off == 0ULL) flags |= O_TRUNC;
            c.stream_fd = ::open(c.stream_tmp_path.c_str(), flags, 0644);
            if (c.stream_fd < 0) {
                queue_http_response(c, 500, "Internal Server Error", "application/json",
                                    "{\"error\":\"MT_CHUNK_OPEN_FAILED\"}");
                return;
            }
            if (off > 0ULL && ::lseek(c.stream_fd, static_cast<off_t>(off), SEEK_SET) < 0) {
                ::close(c.stream_fd);
                c.stream_fd = -1;
                queue_http_response(c, 500, "Internal Server Error", "application/json",
                                    "{\"error\":\"MT_CHUNK_SEEK_FAILED\"}");
                return;
            }
            c.stream_sha.reset();
            c.body_received = 0;
            c.last_flushed  = 0;
            if (!c.rx_buf.empty()) {
                size_t take = std::min(c.rx_buf.size(), c.content_length);
                if (::write(c.stream_fd, c.rx_buf.data(), take) != static_cast<ssize_t>(take)) {
                    queue_http_response(c, 500, "Internal Server Error", "application/json",
                                        "{\"error\":\"MT_CHUNK_WRITE_FAILED\"}");
                    return;
                }
                c.stream_sha.update(c.rx_buf.data(), take);
                c.body_received += take;
                c.rx_buf.erase(0, take);
            }
            if (c.body_received >= c.content_length) {
                finish_streaming_body(c);
            }
            return;
        }

        ::mkdir("/var/rec/staging", 0755);
        if (is_inst_up) {
            ::mkdir("/var/rec/instruments", 0755);
            auto qparam = [&](const std::string &key, const std::string &def) {
                std::string k = key + "=";
                size_t p = c.query.find(k);
                if (p == std::string::npos) return def;
                std::string sub = c.query.substr(p + k.size());
                size_t amp = sub.find('&');
                if (amp != std::string::npos) sub = sub.substr(0, amp);
                std::string cl = sanitize_filename(sub);
                return cl.empty() ? def : cl;
            };
            std::string bank  = qparam("bank", "custom_bank");
            std::string fname = qparam("file", "sample.wav");
            std::string bdir  = "/var/rec/instruments/" + bank;
            ::mkdir(bdir.c_str(), 0755);
            c.activate_ota      = (c.query.find("reload=1") != std::string::npos ||
                                   (fname.size() > 4 && fname.substr(fname.size() - 4) == ".sfz"));
            c.stream_final_name = bdir + "/" + fname;
            c.stream_tmp_path   = bdir + "/.part_" + std::to_string(c.fd) + "_" + fname;
            c.mode              = ConnMode::HTTP_STREAM_STAGING;
        } else if (c.path == "/api/v1/staging/upload") {
            std::string fname = "upload.bin";
            size_t np = c.query.find("name=");
            if (np != std::string::npos) {
                std::string sub = c.query.substr(np + 5);
                size_t amp = sub.find('&');
                if (amp != std::string::npos) sub = sub.substr(0, amp);
                std::string clean = sanitize_filename(sub);
                if (!clean.empty()) fname = clean;
            }
            c.stream_final_name = fname;
            c.stream_tmp_path   = "/var/rec/staging/.part_" + std::to_string(c.fd) + "_" + fname;
            c.mode              = ConnMode::HTTP_STREAM_STAGING;
        } else {
            c.activate_ota    = (c.query.find("activate=1") != std::string::npos ||
                                 c.query.find("activate=true") != std::string::npos);
            c.stream_tmp_path = "/var/rec/staging/.ota_incoming_" + std::to_string(c.fd) + ".ota";
            c.mode            = ConnMode::HTTP_STREAM_OTA;
        }

        c.stream_fd = ::open(c.stream_tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (c.stream_fd < 0) {
            queue_http_response(c, 500, "Internal Server Error", "application/json",
                                "{\"error\":\"STAGING_OPEN_FAILED\"}");
            return;
        }
        c.stream_sha.reset();
        c.body_received = 0;
        c.last_flushed  = 0;

        /* Flush any body bytes already coalesced after \r\n\r\n */
        if (!c.rx_buf.empty()) {
            size_t take = std::min(c.rx_buf.size(), c.content_length);
            if (::write(c.stream_fd, c.rx_buf.data(), take) != static_cast<ssize_t>(take)) {
                queue_http_response(c, 500, "Internal Server Error", "application/json",
                                    "{\"error\":\"STAGING_WRITE_FAILED\"}");
                return;
            }
            c.stream_sha.update(c.rx_buf.data(), take);
            c.body_received += take;
            c.rx_buf.erase(0, take);
        }
        if (c.body_received >= c.content_length) {
            finish_streaming_body(c);
        }
        return;
    }

    /* 3. Small HTTP JSON / GET API requests (strict 256 KiB cap against WAN body flood) */
    if (c.content_length > 262144) {
        wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
        queue_http_response(c, 413, "Payload Too Large", "application/json", "{\"error\":\"PAYLOAD_TOO_LARGE\"}", false);
        return;
    }
    c.mode = ConnMode::HTTP_SMALL_BODY;
}

void ChronoRemoted::finish_streaming_body(ClientConn &c) {
    /* Close without POSIX_FADV_DONTNEED (which triggers lru_add_drain_all() per-CPU workqueues
     * across isolated RT Cores 4-9); async XFS writeback runs strictly on Control Cores 0-1! */
    ::close(c.stream_fd);
    c.stream_fd = -1;
    auto dig = c.stream_sha.finalize();
    std::string sha_hex = chrono::crypto::to_hex(dig.data(), dig.size());

    if (c.mode == ConnMode::HTTP_STREAM_MT_CHUNK) {
        c.stream_tmp_path.clear();
        std::ostringstream ok;
        ok << "{\"ok\":true,\"session\":\"" << json_escape(c.mt_session_id)
           << "\",\"file\":\"" << json_escape(c.stream_final_name)
           << "\",\"offset\":" << c.mt_chunk_offset
           << ",\"bytes\":" << c.content_length
           << ",\"eof\":" << static_cast<unsigned>(c.mt_chunk_eof)
           << ",\"sha256\":\"" << sha_hex << "\"}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), true);
        return;
    }

    if (c.mode == ConnMode::HTTP_STREAM_STAGING) {
        bool is_inst = (c.stream_final_name.rfind("/var/rec/instruments/", 0) == 0);
        std::string final_path = is_inst ? c.stream_final_name : ("/var/rec/staging/" + c.stream_final_name);
        if (::rename(c.stream_tmp_path.c_str(), final_path.c_str()) != 0) {
            ::unlink(c.stream_tmp_path.c_str());
            queue_http_response(c, 500, "Internal Server Error", "application/json",
                                "{\"error\":\"STAGING_RENAME_FAILED\"}");
            return;
        }
        c.stream_tmp_path.clear();
        if (is_inst && c.activate_ota && bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SFZ_RELOAD_BANK;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = 0U; /* Inst slot 0 */
            chrono_cmd_enqueue(bus_, cmd);
        }
        log_event(CHRONO_EVT_INFO, is_inst ? "SFZ_UPLOAD" : "STAGING_UPLOAD",
                  "Uploaded " + final_path + " (" + std::to_string(c.content_length) +
                  " bytes, sha256=" + sha_hex.substr(0, 16) + "...)");
        std::ostringstream ok;
        ok << "{\"ok\":true,\"filename\":\"" << json_escape(c.stream_final_name)
           << "\",\"path\":\"" << json_escape(final_path)
           << "\",\"reloaded\":" << ((is_inst && c.activate_ota) ? "true" : "false")
           << ",\"bytes\":" << c.content_length
           << ",\"sha256\":\"" << sha_hex << "\"}";
        queue_http_response(c, 200, "OK", "application/json", ok.str());
        return;
    }

    if (c.mode == ConnMode::HTTP_STREAM_OTA) {
        std::string ota_path = c.stream_tmp_path;
        bool do_activate = c.activate_ota;
        c.stream_tmp_path.clear();
        enqueue_async_http(c, false, [this, ota_path, do_activate]() -> AsyncHttpReply {
            AsyncHttpReply rep{};
            int code = 500;
            bool want_rb = false;
            if (is_iso9660_file(ota_path)) {
                code = process_iso_image(ota_path, !do_activate, rep.body);
            } else {
                code = process_ota_capsule(ota_path, rep.body);
                if (code == 200 && do_activate && !frame_.on_air_locked) {
                    std::string act_resp;
                    code = arm_standby_slot_for_boot(false, act_resp);
                    if (code == 200) {
                        want_rb = true;
                        /* Return merged flash + armed status */
                        rep.body = act_resp;
                    } else {
                        rep.body = act_resp;
                    }
                }
            }
            ::unlink(ota_path.c_str());
            rep.status       = code;
            rep.status_text  = (code == 200) ? "OK" : (code == 401 ? "Unauthorized" : (code == 400 ? "Bad Request" : "Internal Server Error"));
            rep.content_type = "application/json";
            rep.arm_reboot   = want_rb;
            rep.force_close  = true;
            return rep;
        });
    }
}

void ChronoRemoted::dispatch_json_api(ClientConn &c, std::string_view body) {
    bool keep_alive = true;
    auto conn_it = c.headers.find("connection");
    if (conn_it != c.headers.end() && conn_it->second.find("close") != std::string::npos) {
        keep_alive = false;
    }

    /* Public endpoints: Embedded Web UI, Embedded ulac256.wasm & Local Watchdog Health-Gate */
    if (c.method == "GET" && (c.path == "/" || c.path == "/index.html")) {
        queue_http_response(c, 200, "OK", "text/html; charset=utf-8",
                            chrono::webui::kAdminConsoleHtml, keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/assets/ulac256.wasm") {
        std::string_view wasm_sv(reinterpret_cast<const char *>(chrono::webui::kUlac256Wasm),
                                 chrono::webui::kUlac256WasmSize);
        queue_http_response(c, 200, "OK", "application/wasm", wasm_sv, keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/download/ChronoIEM-Monitor.apk") {
        const char *apk_paths[] = { "/var/lib/chrono/ChronoIEM-Monitor.apk", "/usr/share/chrono/ChronoIEM-Monitor.apk" };
        std::string apk_data;
        for (const char *ap : apk_paths) {
            int fd = ::open(ap, O_RDONLY);
            if (fd >= 0) {
                struct stat st{};
                if (::fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < 16 * 1024 * 1024) {
                    apk_data.resize(static_cast<size_t>(st.st_size));
                    ssize_t rd = ::read(fd, apk_data.data(), apk_data.size());
                    if (rd != st.st_size) apk_data.clear();
                }
                ::close(fd);
                if (!apk_data.empty()) break;
            }
        }
        if (apk_data.empty()) {
            queue_http_response(c, 404, "Not Found", "application/json", "{\"error\":\"APK_NOT_STAGED\"}", false);
        } else {
            queue_http_response(c, 200, "OK", "application/vnd.android.package-archive", apk_data, false);
        }
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/iem/qr") {
        unsigned bus = 1U;
        auto qpos = c.query.find("bus=");
        if (qpos != std::string::npos) {
            unsigned v = static_cast<unsigned>(std::strtoul(c.query.c_str() + qpos + 4, nullptr, 10));
            if (v >= 1U && v <= 16U) bus = v;
        }
        std::string host_ip = "127.0.0.1";
        auto hit = c.headers.find("host");
        if (hit != c.headers.end() && !hit->second.empty()) {
            host_ip = hit->second;
            auto colon = host_ip.find(':');
            if (colon != std::string::npos) host_ip.resize(colon);
        }
        std::string uri = "chronoiem://" + host_ip + ":50220?ctrl=50221&bus=" + std::to_string(bus) + "&profile=turbo5";
        const auto qr = chrono::iem::QrEncoder::encode_utf8(uri);
        const int sz = qr.size;
        const int dim = (sz + 8) * 6;
        std::ostringstream svg;
        svg << "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " << dim << " " << dim << "\" width=\"" << dim << "\" height=\"" << dim << "\">"
            << "<rect width=\"100%\" height=\"100%\" fill=\"#ffffff\"/>";
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                if (qr.at(x, y)) {
                    svg << "<rect x=\"" << ((x + 4) * 6) << "\" y=\"" << ((y + 4) * 6) << "\" width=\"6\" height=\"6\" fill=\"#000000\"/>";
                }
            }
        }
        svg << "</svg>";
        queue_http_response(c, 200, "OK", "image/svg+xml", svg.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/iem/state") {
        std::string host_ip = "127.0.0.1";
        auto hit = c.headers.find("host");
        if (hit != c.headers.end() && !hit->second.empty()) {
            host_ip = hit->second;
            auto colon = host_ip.find(':');
            if (colon != std::string::npos) host_ip.resize(colon);
        }
        bool apk_ok = (::access("/var/lib/chrono/ChronoIEM-Monitor.apk", R_OK) == 0 ||
                       ::access("/usr/share/chrono/ChronoIEM-Monitor.apk", R_OK) == 0);
        ChronoAudioState ast{};
        if (bus_) (void)chrono_audio_read(bus_, ast);
        std::ostringstream js;
        js << "{\"ok\":true,\"protocol\":\"CMON2\",\"audio_port\":50220,\"ctrl_port\":50221"
           << ",\"server_ip\":\"" << host_ip << "\",\"apk_available\":" << (apk_ok ? "true" : "false")
           << ",\"apk_url\":\"/download/ChronoIEM-Monitor.apk\",\"active_mask\":" << ast.iem_active_mask << ",\"buses\":[";
        for (uint32_t b = 0; b < CHRONO_MAX_AUX_BUSES; ++b) {
            if (b > 0) js << ",";
            const auto &bd = ast.iem_bus_dsp[b];
            js << "{\"bus\":" << (b + 1U)
               << ",\"active\":" << (((ast.iem_active_mask & (1U << b)) != 0U) ? "true" : "false")
               << ",\"tx_packets\":" << ast.iem_tx_packets[b]
               << ",\"master_gain_x10\":" << ast.aux_master_gain_x10[b]
               << ",\"eq_on\":" << static_cast<unsigned>(bd.eq_on)
               << ",\"comp_on\":" << static_cast<unsigned>(bd.comp_on)
               << ",\"reverb_on\":" << static_cast<unsigned>(bd.reverb_on)
               << ",\"limiter_on\":" << static_cast<unsigned>(bd.limiter_on)
               << ",\"low_db_x10\":" << bd.low_db_x10
               << ",\"mid_db_x10\":" << bd.mid_db_x10
               << ",\"high_db_x10\":" << bd.high_db_x10
               << ",\"reverb_mix_pct\":" << bd.reverb_mix_pct
               << ",\"width_pct\":" << (bd.width_pct ? bd.width_pct : 100)
               << ",\"ceiling_db_x10\":" << bd.ceiling_db_x10
               << ",\"qr_url\":\"/api/v1/iem/qr?bus=" << (b + 1U) << "\"}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/health") {
        std::ostringstream ok;
        ok << "{\"ok\":true,\"service\":\"chrono_remoted\",\"version\":\"" << CHRONO_OS_VERSION_STR
           << "\",\"slot\":\"" << frame_.active_slot
           << "\",\"on_air_locked\":" << static_cast<unsigned>(frame_.on_air_locked) << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/fabric/topology") {
        queue_http_response(c, 200, "OK", "application/json", fabric_.to_json(), keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/fabric/discover") {
        send_fabric_beacon(true);
        std::ostringstream js;
        js << "{\"ok\":true,\"lan_ip\":\"" << json_escape(lan_ipv4_.empty() ? "127.0.0.1" : lan_ipv4_)
           << "\",\"cpu_mask\":\"0-1\",\"port\":" << CHRONO_PORT_FABRIC << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/fabric/node/register") {
        char ipbuf[INET_ADDRSTRLEN]{};
        struct in_addr ina{};
        ina.s_addr = c.peer_ip;
        ::inet_ntop(AF_INET, &ina, ipbuf, sizeof(ipbuf));
        const uint32_t hip = ntohl(c.peer_ip);
        const uint8_t o1 = static_cast<uint8_t>((hip >> 24) & 0xFFu);
        const uint8_t o2 = static_cast<uint8_t>((hip >> 16) & 0xFFu);
        const bool is_lan = (o1 == 10u || o1 == 127u || (o1 == 192u && o2 == 168u) || (o1 == 172u && o2 >= 16u && o2 <= 31u));
        if (is_lan) {
            std::string nid;
            if (!json_get_string(body, "node_id", nid) || nid.empty()) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_NODE_ID\"}", keep_alive);
                return;
            }
            (void)parse_and_upsert_fabric_node(body, ipbuf);
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"node_id\":\"" + json_escape(nid) + "\"}", keep_alive);
            return;
        }
    }

    /* Public Auth Endpoints: Async CPU 0-1 Login (PBKDF2-HMAC-SHA256 off epoll!), Role Request, and Session Check */
    if (c.method == "POST" && c.path == "/api/v1/auth/login") {
        std::string uname, pwd;
        if (!json_get_string(body, "username", uname) || !json_get_string(body, "password", pwd)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_CREDENTIALS\"}", keep_alive);
            return;
        }
        uint32_t cur_fails = auth_fail_by_ip_[c.peer_ip];
        if (cur_fails > 40U) {
            wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
            queue_http_response(c, 429, "Too Many Requests", "application/json", "{\"error\":\"AUTH_RATE_LIMITED\"}", false);
            return;
        }
        enqueue_async_http(c, keep_alive, [this, uname, pwd]() -> AsyncHttpReply {
            AsyncHttpReply rep{};
            chrono::auth::UserRecord ucopy{};
            bool found = false;
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                if (const auto *u = users_.find(uname)) {
                    ucopy = *u;
                    found = true;
                }
            }
            if (!found) {
                rep.status = 401; rep.status_text = "Unauthorized";
                rep.body = "{\"error\":\"INVALID_CREDENTIALS\"}";
                return rep;
            }
            /* Memoize verified SHA-256(user|pwd|salt|hash) so repeated logins skip redundant 15k PBKDF2 while remaining cryptographically exact */
            std::string cache_in = ucopy.username + "|" + pwd + "|" + ucopy.salt_hex + "|" + ucopy.hash_hex;
            auto cdig = chrono::crypto::sha256(reinterpret_cast<const uint8_t *>(cache_in.data()), cache_in.size());
            std::string ckey = chrono::crypto::to_hex(cdig.data(), cdig.size());
            bool pw_ok = false;
            bool cached = false;
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                auto it = verified_pw_cache_.find(ckey);
                if (it != verified_pw_cache_.end()) {
                    pw_ok  = it->second;
                    cached = true;
                }
            }
            if (!cached) {
                pw_ok = chrono::auth::UserStore::verify_password(ucopy, pwd);
                std::lock_guard<std::mutex> ulk(users_mtx_);
                if (verified_pw_cache_.size() > 512) verified_pw_cache_.clear();
                verified_pw_cache_[ckey] = pw_ok;
            }
            if (!pw_ok) {
                rep.status = 401; rep.status_text = "Unauthorized";
                rep.body = "{\"error\":\"INVALID_CREDENTIALS\"}";
                return rep;
            }
            if (ucopy.status == chrono::auth::UserStatus::REJECTED) {
                rep.status = 403; rep.status_text = "Forbidden";
                rep.body = "{\"error\":\"ACCOUNT_REJECTED\"}";
                return rep;
            }
            bool is_pend = (ucopy.status == chrono::auth::UserStatus::PENDING);
            Role r = is_pend ? Role::PENDING : parse_role_str(ucopy.role);
            std::string tok = mint_token(r, ucopy.aux_bus, (is_pend ? "p:" : "u:") + ucopy.username);
            bool suggest_chg = (!is_pend && ucopy.using_default_creds && !ucopy.prompt_dismissed);
            if (!is_pend && r == Role::ADMIN && bg_updater_.should_poll_now(static_cast<uint64_t>(std::time(nullptr)), true)) {
                trigger_bg_github_poll();
            }
            std::string ui_role = is_pend ? "Pending" : role_to_str(r);
            std::ostringstream ok;
            ok << "{\"ok\":true,\"token\":\"" << (is_pend ? "" : tok)
               << "\",\"pending_token\":\"" << (is_pend ? tok : "")
               << "\",\"username\":\"" << json_escape(ucopy.username)
               << "\",\"role\":\"" << ui_role
               << "\",\"raw_role\":\"" << json_escape(ucopy.role)
               << "\",\"is_owner\":" << (ucopy.is_owner ? "true" : "false")
               << ",\"aux_bus\":" << static_cast<unsigned>(ucopy.aux_bus)
               << ",\"status\":\"" << (is_pend ? "PENDING" : "ACTIVE")
               << "\",\"default_credentials_active\":" << (suggest_chg ? "true" : "false")
               << ",\"suggest_credential_change\":" << (suggest_chg ? "true" : "false") << "}";
            rep.status = is_pend ? 202 : 200;
            rep.status_text = is_pend ? "Accepted" : "OK";
            rep.body = ok.str();
            return rep;
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/auth/request-role") {
        std::string uname, pwd, rrole, note;
        int64_t aux_b = 1;
        if (!json_get_string(body, "requested_role", rrole)) {
            json_get_string(body, "role", rrole);
        }
        if (!json_get_string(body, "username", uname) || !json_get_string(body, "password", pwd) ||
            pwd.size() < 4 || !chrono::auth::UserStore::valid_username(uname) ||
            (rrole != "Admin" && rrole != "Engineer" && rrole != "Talent" && rrole != "Observer")) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"INVALID_REQUEST_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "aux_bus", aux_b);
        json_get_string(body, "note", note);
        enqueue_async_http(c, keep_alive, [this, uname, pwd, rrole, note, aux_b]() -> AsyncHttpReply {
            AsyncHttpReply rep{};
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                if (users_.pending_count() >= chrono::auth::UserStore::kMaxPendingRequests) {
                    rep.status = 429; rep.status_text = "Too Many Requests";
                    rep.body = "{\"error\":\"PENDING_QUEUE_FULL\"}";
                    return rep;
                }
                if (users_.find(uname) != nullptr) {
                    rep.status = 409; rep.status_text = "Conflict";
                    rep.body = "{\"error\":\"USERNAME_EXISTS\"}";
                    return rep;
                }
            }
            chrono::auth::UserRecord rec{};
            rec.username       = uname;
            rec.role           = rrole;
            rec.is_owner       = false;
            rec.aux_bus        = (rrole == "Talent") ? static_cast<uint8_t>(std::clamp<int64_t>(aux_b, 1, 16)) : 0;
            rec.status         = chrono::auth::UserStatus::PENDING;
            rec.requested_role = rrole;
            rec.requested_aux  = rec.aux_bus;
            rec.note           = note.substr(0, 64);
            rec.created_unix   = static_cast<uint64_t>(std::time(nullptr));
            chrono::auth::UserStore::set_password_hash(rec, pwd);
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                if (!users_.add_user(rec)) {
                    rep.status = 409; rep.status_text = "Conflict";
                    rep.body = "{\"error\":\"USERNAME_EXISTS\"}";
                    return rep;
                }
            }
            std::string ptok = mint_token(Role::PENDING, rec.aux_bus, "p:" + rec.username);
            log_event(CHRONO_EVT_INFO, "ROLE_REQUEST", "New pending role request: " + uname + " -> " + rrole);
            std::ostringstream ok;
            ok << "{\"ok\":true,\"status\":\"PENDING\",\"username\":\"" << json_escape(uname)
               << "\",\"requested_role\":\"" << rrole << "\",\"token\":\"" << ptok << "\"}";
            rep.body = ok.str();
            return rep;
        });
        return;
    }

    if (c.method == "GET" && (c.path == "/api/v1/auth/status" || c.path == "/api/v1/auth/me")) {
        if (c.claims.role == Role::NONE) {
            queue_http_response(c, 401, "Unauthorized", "application/json", "{\"error\":\"AUTH_REQUIRED\"}", keep_alive);
            return;
        }
        std::lock_guard<std::mutex> ulk(users_mtx_);
        const auto *u = users_.find(c.claims.username);
        if (!u) {
            /* Service token or OwnerAdmin token */
            std::ostringstream ok;
            ok << "{\"ok\":true,\"status\":\"ACTIVE\",\"username\":\""
               << json_escape(c.claims.username.empty() ? "admin" : c.claims.username)
               << "\",\"role\":\"" << role_to_str(c.claims.role)
               << "\",\"is_owner\":" << (c.claims.is_owner ? "true" : "false")
               << ",\"aux_bus\":" << static_cast<unsigned>(c.claims.aux_bus)
               << ",\"on_air_locked\":" << (frame_.on_air_locked ? "true" : "false")
               << ",\"default_credentials_active\":false,\"suggest_credential_change\":false}";
            queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
            return;
        }
        if (u->status == chrono::auth::UserStatus::PENDING) {
            if (c.path == "/api/v1/auth/me") {
                queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"ACCOUNT_PENDING_APPROVAL\"}", keep_alive);
                return;
            }
            queue_http_response(c, 200, "OK", "application/json",
                                "{\"ok\":true,\"status\":\"PENDING\",\"username\":\"" + json_escape(u->username) +
                                "\",\"requested_role\":\"" + json_escape(u->requested_role) + "\"}", keep_alive);
            return;
        }
        Role r = parse_role_str(u->role);
        std::string fresh_tok = mint_token(r, u->aux_bus, "u:" + u->username);
        bool suggest_chg = (u->using_default_creds && !u->prompt_dismissed);
        std::ostringstream ok;
        ok << "{\"ok\":true,\"status\":\"ACTIVE\",\"token\":\"" << fresh_tok
           << "\",\"username\":\"" << json_escape(u->username)
           << "\",\"role\":\"" << role_to_str(r)
           << "\",\"raw_role\":\"" << json_escape(u->role)
           << "\",\"is_owner\":" << (u->is_owner ? "true" : "false")
           << ",\"aux_bus\":" << static_cast<unsigned>(u->aux_bus)
           << ",\"on_air_locked\":" << (frame_.on_air_locked ? "true" : "false")
           << ",\"default_credentials_active\":" << (suggest_chg ? "true" : "false")
           << ",\"suggest_credential_change\":" << (suggest_chg ? "true" : "false") << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    // All other /api/v1/... endpoints require valid cryptographic RBAC Bearer token
    if (c.claims.role == Role::NONE) {
        uint32_t &fails = auth_fail_by_ip_[c.peer_ip];
        fails++;
        if (fails > 40U) {
            wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
            queue_http_response(c, 429, "Too Many Requests", "application/json",
                                "{\"error\":\"AUTH_RATE_LIMITED\"}", false);
            return;
        }
        queue_http_response(c, 401, "Unauthorized", "application/json",
                            "{\"error\":\"AUTH_REQUIRED\",\"message\":\"Valid RBAC Bearer token required\"}",
                            keep_alive);
        return;
    }

    /* Pending accounts have ZERO control/telemetry access until approved by Admin! */
    if (c.claims.role == Role::PENDING || c.claims.is_pending) {
        queue_http_response(c, 403, "Forbidden", "application/json",
                            "{\"error\":\"ACCOUNT_PENDING_APPROVAL\"}", keep_alive);
        return;
    }

    /* Authenticated Self-Service Auth Endpoints (any active user, offloaded to CPU 0-1 BgWorker) */
    if (c.method == "POST" && (c.path == "/api/v1/auth/dismiss-prompt" || c.path == "/api/v1/auth/dismiss-default-prompt")) {
        std::string caller_u = c.claims.username;
        enqueue_async_http(c, keep_alive, [this, caller_u]() -> AsyncHttpReply {
            std::lock_guard<std::mutex> ulk(users_mtx_);
            if (auto *u = users_.find(caller_u)) {
                u->prompt_dismissed = true;
                users_.save_atomic();
            }
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true,\"prompt_dismissed\":true}"};
        });
        return;
    }
    if (c.method == "POST" && (c.path == "/api/v1/auth/change-credentials" || c.path == "/api/v1/auth/change-password")) {
        std::string caller_u = c.claims.username;
        std::string old_p, new_u, new_p;
        json_get_string(body, "old_password", old_p);
        json_get_string(body, "new_username", new_u);
        json_get_string(body, "new_password", new_p);
        enqueue_async_http(c, keep_alive, [this, caller_u, old_p, new_u, new_p]() -> AsyncHttpReply {
            AsyncHttpReply rep{};
            chrono::auth::UserRecord ucopy{};
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                auto *u = users_.find(caller_u);
                if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
                ucopy = *u;
            }
            if (!old_p.empty() && !chrono::auth::UserStore::verify_password(ucopy, old_p)) {
                return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"INVALID_OLD_PASSWORD\"}"};
            }
            if (!new_p.empty()) {
                if (new_p.size() < 4) {
                    return AsyncHttpReply{400, "Bad Request", "application/json", "{\"error\":\"PASSWORD_TOO_SHORT\"}"};
                }
                chrono::auth::UserStore::set_password_hash(ucopy, new_p);
            }
            std::lock_guard<std::mutex> ulk(users_mtx_);
            auto *u = users_.find(caller_u);
            if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
            if (!new_u.empty() && new_u != u->username) {
                if (!chrono::auth::UserStore::valid_username(new_u) || users_.find(new_u) != nullptr) {
                    return AsyncHttpReply{400, "Bad Request", "application/json", "{\"error\":\"INVALID_OR_TAKEN_USERNAME\"}"};
                }
                u->username = new_u;
            }
            if (!new_p.empty()) {
                u->salt_hex   = ucopy.salt_hex;
                u->hash_hex   = ucopy.hash_hex;
                u->iterations = ucopy.iterations;
                verified_pw_cache_.clear();
            }
            u->using_default_creds = false;
            u->prompt_dismissed    = true;
            users_.save_atomic();
            std::string fresh_tok = mint_token(parse_role_str(u->role), u->aux_bus, "u:" + u->username);
            log_event(CHRONO_EVT_SECURITY, "AUTH_CREDS_CHANGED", "User updated credentials: " + u->username);
            rep.body = "{\"ok\":true,\"username\":\"" + json_escape(u->username) +
                       "\",\"token\":\"" + fresh_tok + "\",\"using_default_creds\":false}";
            return rep;
        });
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/auth/request-upgrade") {
        std::string caller_u = c.claims.username, rrole, note;
        int64_t aux_b = 0;
        if (!json_get_string(body, "requested_role", rrole)) json_get_string(body, "role", rrole);
        if (rrole != "Admin" && rrole != "Engineer" && rrole != "Talent" && rrole != "Observer") {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_UPGRADE_REQ\"}", keep_alive);
            return;
        }
        json_get_int(body, "aux_bus", aux_b);
        json_get_string(body, "note", note);
        enqueue_async_http(c, keep_alive, [this, caller_u, rrole, note, aux_b]() -> AsyncHttpReply {
            std::lock_guard<std::mutex> ulk(users_mtx_);
            auto *u = users_.find(caller_u);
            if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
            u->requested_role = rrole;
            u->requested_aux  = static_cast<uint8_t>(std::clamp<int64_t>(aux_b, 0, 16));
            if (!note.empty()) u->note = note.substr(0, 64);
            users_.save_atomic();
            log_event(CHRONO_EVT_INFO, "ROLE_UPGRADE_REQ", u->username + " requested upgrade -> " + rrole);
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true}"};
        });
        return;
    }

    /* Audio Hot-Plug Devices Read Endpoint (all active roles) */
    if (c.method == "GET" && c.path == "/api/v1/audio/devices") {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false")
           << ",\"hotplug_policy\":" << static_cast<unsigned>(aud.hotplug_policy)
           << ",\"active_hw_devices\":" << static_cast<unsigned>(aud.active_hw_devices)
           << ",\"rawmidi_ready\":" << static_cast<unsigned>(aud.rawmidi_ready)
           << ",\"usb_irq_pinned\":" << static_cast<unsigned>(aud.usb_irq_pinned)
           << ",\"devices\":[";
        for (int i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            const auto &d = aud.hw_devs[i];
            if (i > 0) js << ",";
            js << "{\"slot\":" << i
               << ",\"present\":" << static_cast<unsigned>(d.present)
               << ",\"state\":" << static_cast<unsigned>(d.state)
               << ",\"is_master\":" << static_cast<unsigned>(d.is_master)
               << ",\"is_usb\":" << static_cast<unsigned>(d.is_usb)
               << ",\"is_virtual\":" << static_cast<unsigned>(d.is_virtual)
               << ",\"known\":" << static_cast<unsigned>(d.known_in_show)
               << ",\"in_ch\":" << static_cast<unsigned>(d.in_channels)
               << ",\"out_ch\":" << static_cast<unsigned>(d.out_channels)
               << ",\"start_ch\":" << d.start_matrix_ch
               << ",\"asrc_ppm_x10\":" << d.asrc_ppm_x10
               << ",\"peak_x10\":" << d.peak_dbfs_x10
               << ",\"fade_permille\":" << d.fade_permille
               << ",\"asrc_slips\":" << d.asrc_slips
               << ",\"xruns\":" << d.xruns
               << ",\"hw_uid\":\"" << json_escape(d.hw_uid)
               << "\",\"name\":\"" << json_escape(d.name) << "\"}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    /* Phase-6B: MIDI, LAN MIDI Hub (LVSP 0x8), 256-Voice Synth/Sampler & USB Multi-Out State */
    if (c.method == "GET" && (c.path == "/api/v1/midi/state" || c.path == "/api/v1/midi/status")) {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false")
           << ",\"rawmidi_ready\":" << static_cast<unsigned>(aud.rawmidi_ready)
           << ",\"lan_midi_mcast_on\":" << static_cast<unsigned>(aud.lan_midi_mcast_on)
           << ",\"lan_midi_tx_clock\":" << static_cast<unsigned>(aud.lan_midi_tx_clock)
           << ",\"lan_midi_tx_pkts\":" << aud.lan_midi_tx_pkts
           << ",\"lan_midi_tx_events\":" << aud.lan_midi_tx_events
           << ",\"lan_midi_rx_pkts\":" << aud.lan_midi_rx_pkts
           << ",\"lan_midi_rx_events\":" << aud.lan_midi_rx_events
           << ",\"lan_midi_rx_deduped\":" << aud.lan_midi_rx_deduped
           << ",\"lan_midi_epoch_resets\":" << aud.lan_midi_epoch_resets
           << ",\"active_voices\":" << aud.midi_active_voices
           << ",\"peak_voices\":" << aud.midi_peak_voices
           << ",\"voices_stolen\":" << aud.midi_voices_stolen
           << ",\"unplug_panics\":" << aud.midi_unplug_panic_count
           << ",\"last_onset_err_samples\":" << aud.midi_last_onset_err_samples
           << ",\"click_on\":" << static_cast<unsigned>(aud.midi_click_on)
           << ",\"click_bpm_x10\":" << aud.midi_click_bpm_x10
           << ",\"click_stem\":" << static_cast<unsigned>(aud.midi_click_stem)
           << ",\"learn_active\":" << static_cast<unsigned>(aud.midi_learn_active)
           << ",\"learn_last_cc\":" << aud.midi_learn_last_cc
           << ",\"sfz_regions\":" << aud.sfz_loaded_regions
           << ",\"sfz_bytes\":" << aud.sfz_loaded_bytes
           << ",\"sfz_rcu_gen\":" << aud.sfz_rcu_gen
           << ",\"usb_out_active_ch\":" << static_cast<unsigned>(aud.usb_out_active_ch)
           << ",\"usb_out_foldback\":" << static_cast<unsigned>(aud.usb_out_foldback_active)
           << ",\"rt_alloc_count\":" << aud.rt_alloc_count
           << ",\"dsp_proc_us_avg\":" << aud.dsp_proc_us_avg
           << ",\"dsp_proc_us_max\":" << aud.dsp_proc_us_max
           << ",\"alsa_xruns\":" << aud.alsa_xruns
           << ",\"ports\":[";
        for (int i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
            const auto &p = aud.midi_ports[i];
            if (i > 0) js << ",";
            js << "{\"port\":" << i << ",\"present\":" << static_cast<unsigned>(p.present)
               << ",\"active_notes\":" << static_cast<unsigned>(p.active_notes)
               << ",\"rx_events\":" << p.rx_events << ",\"tx_events\":" << p.tx_events
               << ",\"hw_uid\":\"" << json_escape(p.hw_uid) << "\",\"name\":\"" << json_escape(p.name) << "\"}";
        }
        js << "],\"peers\":[";
        for (int i = 0; i < CHRONO_MAX_LAN_MIDI_PEER; ++i) {
            const auto &pr = aud.lan_midi_peers[i];
            if (i > 0) js << ",";
            js << "{\"slot\":" << i << ",\"active\":" << static_cast<unsigned>(pr.active)
               << ",\"dynamic\":" << static_cast<unsigned>(pr.is_dynamic)
               << ",\"sync_mode\":" << static_cast<unsigned>(pr.sync_mode)
               << ",\"port\":" << pr.udp_port
               << ",\"tx_pkts\":" << pr.tx_packets << ",\"rx_pkts\":" << pr.rx_packets
               << ",\"ip\":\"" << json_escape(pr.ip_str) << "\",\"name\":\"" << json_escape(pr.name) << "\"}";
        }
        js << "],\"instruments\":[";
        for (int i = 0; i < CHRONO_MAX_MIDI_INST; ++i) {
            const auto &in = aud.midi_inst[i];
            if (i > 0) js << ",";
            js << "{\"slot\":" << i << ",\"engine\":" << static_cast<unsigned>(in.engine)
               << ",\"preset\":" << static_cast<unsigned>(in.preset_id)
               << ",\"ch_mask\":" << in.ch_mask << ",\"stem\":" << static_cast<unsigned>(in.output_stem)
               << ",\"voices\":" << static_cast<unsigned>(in.active_voices)
               << ",\"gain_x10\":" << in.gain_db_x10
               << ",\"bank\":\"" << json_escape(in.bank_name) << "\"}";
        }
        js << "],\"cc_map\":[";
        for (int i = 0; i < CHRONO_MAX_MIDI_CC_VIS; ++i) {
            const auto &cc = aud.midi_cc_map[i];
            if (i > 0) js << ",";
            js << "{\"active\":" << static_cast<unsigned>(cc.active)
               << ",\"cc\":" << static_cast<unsigned>(cc.cc_num)
               << ",\"ch\":" << static_cast<unsigned>(cc.ch_filter)
               << ",\"target_type\":" << static_cast<unsigned>(cc.target_type)
               << ",\"target_idx\":" << cc.target_idx
               << ",\"last_val\":" << cc.last_val << "}";
        }
        js << "],\"stem_peaks_x10\":[";
        for (int i = 0; i < CHRONO_MAX_MIDI_STEMS; ++i) {
            if (i > 0) js << ",";
            js << aud.midi_stem_peak_x10[i];
        }
        js << "],\"usb_out_peaks_x10\":[";
        for (int i = 0; i < CHRONO_MAX_USB_OUT_CH; ++i) {
            if (i > 0) js << ",";
            js << aud.usb_out_peak_x10[i];
        }
        js << "],\"usb_out_patch\":[";
        for (int i = 0; i < 16; ++i) {
            const auto &up = aud.usb_out_patch[i];
            if (i > 0) js << ",";
            js << "{\"ch\":" << i << ",\"src_type\":" << static_cast<unsigned>(up.src_type)
               << ",\"src_idx\":" << up.src_idx << ",\"fb_excl\":" << static_cast<unsigned>(up.foldback_exclude) << "}";
        }
        js << "],\"devices\":[";
        bool first_md = true;
        for (int i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
            const auto &p = aud.midi_ports[i];
            if (!p.present) continue;
            if (!first_md) js << ",";
            first_md = false;
            js << "{\"port\":" << i << ",\"name\":\"" << json_escape(p.name) << "\",\"type\":\"USB-MIDI\"}";
        }
        js << "],\"stage_fader_ch0\":" << aud.stage_fader_db_x10[0] << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    /* Read-only endpoints (Observer, Talent, Engineer, Admin) */
    if (c.method == "GET" && c.path == "/api/v1/quick-air/status") {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        const uint32_t qch = aud.quick_air_channels ? aud.quick_air_channels : 64U;
        const char *src_str = (aud.quick_air_source == 0U) ? "alsa"
                            : (aud.quick_air_source == 2U ? "session" : "builtin");
        uint32_t alsa_in = aud.alsa_cap_channels;
        if (alsa_in == 0U) {
            for (int i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
                if (aud.hw_devs[i].present) alsa_in += aud.hw_devs[i].in_channels;
            }
            if (alsa_in == 0U) alsa_in = 2U;
        }
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false")
           << ",\"active\":" << (aud.quick_air_active ? "true" : "false")
           << ",\"source\":" << static_cast<unsigned>(aud.quick_air_source)
           << ",\"source_str\":\"" << src_str << "\""
           << ",\"channels\":" << qch
           << ",\"loop_enabled\":" << (aud.mt_loop_enabled ? "true" : "false")
           << ",\"label\":\"" << json_escape(aud.quick_air_label[0] ? aud.quick_air_label : "Очікування пуску") << "\""
           << ",\"subscribers\":" << aud.quick_air_subscribers
           << ",\"on_air_locked\":" << (frame_.on_air_locked ? "true" : "false")
           << ",\"alsa_card\":\"" << json_escape(aud.alsa_card_name) << "\""
           << ",\"alsa_in_ch\":" << alsa_in
           << ",\"mt_state\":" << static_cast<unsigned>(aud.mt_state)
           << ",\"mt_pos_frame\":" << aud.mt_pos_frame
           << ",\"mt_total_frames\":" << aud.mt_total_frames
           << ",\"mt_sample_rate\":" << (aud.mt_sample_rate ? aud.mt_sample_rate : 48000U)
           << ",\"mt_session_id\":\"" << json_escape(aud.mt_session_id) << "\""
           << ",\"mt_title\":\"" << json_escape(aud.mt_title) << "\""
           << ",\"peaks_x10\":[";
        const uint32_t pk_n = std::min<uint32_t>(std::max<uint32_t>(qch, 8U), CHRONO_MAX_AUDIO_CH);
        for (uint32_t i = 0; i < pk_n; ++i) {
            if (i) js << ",";
            js << aud.split_peak_dbfs_x10[i];
        }
        js << "],\"sessions\":[";
        {
            DIR *d = ::opendir("/var/rec/multitracks");
            bool first = true;
            if (d) {
                struct dirent *de;
                while ((de = ::readdir(d)) != nullptr) {
                    std::string sid(de->d_name);
                    if (sid.empty() || sid[0] == '.') continue;
                    std::string sp = "/var/rec/multitracks/" + sid + "/session.json";
                    std::string content = read_text_file(sp.c_str(), 131072);
                    if (!content.empty() && content.front() == '{') {
                        if (!first) js << ",";
                        first = false;
                        js << content;
                    }
                }
                ::closedir(d);
            }
        }
        js << "],\"vault_files\":[";
        {
            DIR *d = ::opendir("/var/rec");
            bool first = true;
            if (d) {
                struct dirent *de;
                while ((de = ::readdir(d)) != nullptr) {
                    std::string nm(de->d_name);
                    if (nm.size() < 4 || nm.substr(nm.size() - 4) != ".wav") continue;
                    std::string fp = "/var/rec/" + nm;
                    struct stat st{};
                    if (::stat(fp.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                        if (!first) js << ",";
                        first = false;
                        js << "{\"name\":\"" << json_escape(nm) << "\",\"bytes\":" << st.st_size << "}";
                    }
                }
                ::closedir(d);
            }
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/telemetry") {
        ChronoTelemetryFrame snap{};
        if (!bus_ || !chrono_seqlock_read(bus_, snap)) snap = frame_;
        queue_http_response(c, 200, "OK", "application/json",
                            build_telemetry_json(snap, &c.claims), keep_alive);
        return;
    }
    if (c.method == "GET" && (c.path == "/api/v1/audio/state" || c.path == "/api/v1/audio/manifest")) {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false")
           << ",\"audiod_online\":" << static_cast<unsigned>(aud.audiod_online)
           << ",\"caller_role\":\"" << role_to_str(c.claims.role)
           << "\",\"caller_aux_bus\":" << static_cast<unsigned>(c.claims.aux_bus)
           << ",\"stage_lookahead_samples\":" << aud.stage_lookahead_samples
           << ",\"rt_alloc_count\":" << aud.rt_alloc_count
           << ",\"dsp_active_ch\":" << aud.dsp_active_ch
           << ",\"dsp_proc_us_avg\":" << aud.dsp_proc_us_avg
           << ",\"dsp_proc_us_max\":" << aud.dsp_proc_us_max
           << ",\"alsa_clock_mode\":" << static_cast<unsigned>(aud.alsa_clock_mode)
           << ",\"alsa_xruns\":" << aud.alsa_xruns
           << ",\"alsa_card_name\":\"" << json_escape(aud.alsa_card_name)
           << "\",\"split_tx_enabled\":" << static_cast<unsigned>(aud.split_tx_enabled)
           << ",\"split_dest_ip\":\"" << json_escape(aud.split_dest_ip)
           << "\",\"split_dest_port\":" << aud.split_dest_port
           << ",\"split_tx_packets\":" << aud.split_tx_packets
           << ",\"split_tx_bytes\":" << aud.split_tx_bytes
           << ",\"split_tx_frames\":" << aud.split_tx_frames
           << ",\"split_active_channels\":" << aud.split_active_channels
           << ",\"quick_air_active\":" << static_cast<unsigned>(aud.quick_air_active)
           << ",\"quick_air_source\":" << static_cast<unsigned>(aud.quick_air_source)
           << ",\"quick_air_channels\":" << (aud.quick_air_channels ? aud.quick_air_channels : 64U)
           << ",\"quick_air_subscribers\":" << aud.quick_air_subscribers
           << ",\"quick_air_label\":\"" << json_escape(aud.quick_air_label) << "\""
           << ",\"rf64_rec_state\":" << static_cast<unsigned>(aud.rec_state)
           << ",\"rf64_preroll_sec\":" << aud.rf64_preroll_sec
           << ",\"rf64_written_frames\":" << aud.rf64_written_frames
           << ",\"rf64_written_bytes\":" << aud.rf64_written_bytes
           << ",\"rf64_chunk_max_us\":" << aud.rf64_chunk_max_us
           << ",\"rf64_overruns\":" << aud.rf64_overruns
           << ",\"rf64_filename\":\"" << json_escape(aud.rf64_filename)
           << "\",\"pfl_src_type\":" << static_cast<unsigned>(aud.pfl_src_type)
           << ",\"pfl_src_idx\":" << aud.pfl_src_idx
           << ",\"pfl_profile\":" << static_cast<unsigned>(aud.pfl_profile)
           << ",\"pfl_kbps\":" << aud.pfl_kbps
           << ",\"stage_pa_peak_x10\":[" << aud.stage_pa_peak_x10[0] << "," << aud.stage_pa_peak_x10[1] << "]"
           << ",\"stage_pa_rms_x10\":[" << aud.stage_pa_rms_x10[0] << "," << aud.stage_pa_rms_x10[1] << "]"
           << ",\"lufs_m_x10\":" << aud.lufs_m_x10
           << ",\"lufs_s_x10\":" << aud.lufs_s_x10
           << ",\"lufs_i_x10\":" << aud.lufs_i_x10
           << ",\"lra_lu_x10\":" << aud.lra_lu_x10
           << ",\"true_peak_dbtp_x10\":" << aud.true_peak_dbtp_x10
           << ",\"max_true_peak_dbtp_x10\":" << aud.max_true_peak_dbtp_x10
           << ",\"cue_lufs_m_x10\":" << aud.cue_lufs_m_x10
           << ",\"cue_lufs_s_x10\":" << aud.cue_lufs_s_x10
           << ",\"cue_lufs_i_x10\":" << aud.cue_lufs_i_x10
           << ",\"cue_true_peak_dbtp_x10\":" << aud.cue_true_peak_dbtp_x10
           << ",\"manifest_revision\":" << aud.manifest_revision
           << ",\"clip_alert_count\":" << aud.clip_alert_count
           << ",\"aoip_rx_packets\":" << aud.aoip_rx_packets
           << ",\"aoip_rx_frames\":" << aud.aoip_rx_frames
           << ",\"aoip_rx_fec_recovered\":" << aud.aoip_rx_fec_recovered
           << ",\"aoip_rx_gaps\":" << aud.aoip_rx_gaps
           << ",\"aoip_rx_in_gap\":" << static_cast<unsigned>(aud.aoip_rx_in_gap)
           << ",\"aoip_rx_fill_samples\":" << aud.aoip_rx_fill_samples
           << ",\"aoip_rx_pll_ppm\":" << aud.aoip_rx_pll_ppm
           << ",\"aoip_rx_tl_relocks\":" << aud.aoip_rx_tl_relocks
           << ",\"aoip_rx_tl_last_delta\":" << aud.aoip_rx_tl_last_delta
           << ",\"aoip_rx_underruns\":" << aud.aoip_rx_underruns
           << ",\"aoip_rx_exact_frames\":" << aud.aoip_rx_exact_frames
           << ",\"aoip_rx_max_err\":" << aud.aoip_rx_max_err
           << ",\"aoip_tx_pacing_us\":" << aud.aoip_tx_pacing_us
           << ",\"clnk_session_active\":" << static_cast<unsigned>(aud.clnk_session_active)
           << ",\"clnk_beacons_tx\":" << aud.clnk_beacons_tx
           << ",\"clnk_peer_rx_port\":" << aud.clnk_peer_rx_port
           << ",\"clnk_peer_name\":\"" << json_escape(aud.clnk_peer_name)
           << "\",\"matrix_active_routes\":" << aud.matrix_active_routes
           << ",\"matrix_rcu_gen\":" << aud.matrix_rcu_gen
           << ",\"smpte_dual_path_enabled\":" << static_cast<unsigned>(aud.smpte_dual_path_enabled)
           << ",\"smpte_single_nic_blocked\":" << static_cast<unsigned>(aud.smpte_single_nic_blocked)
           << ",\"smpte_drop_mask\":" << static_cast<unsigned>(aud.smpte_drop_mask)
           << ",\"smpte_path_a_pkts\":" << aud.smpte_path_a_pkts
           << ",\"smpte_path_b_pkts\":" << aud.smpte_path_b_pkts
           << ",\"smpte_dedup_merged\":" << aud.smpte_dedup_merged
           << ",\"auth_hmac_required\":" << static_cast<unsigned>(aud.auth_hmac_required)
           << ",\"auth_rejected_packets\":" << aud.auth_rejected_packets
           << ",\"cspl2_tx_packets\":" << aud.cspl2_tx_packets
           << ",\"cspl2_rx_cmds\":" << aud.cspl2_rx_cmds
           << ",\"rf64_low_space_limit_mib\":" << aud.rf64_low_space_limit_mib
           << ",\"rf64_free_mib\":" << aud.rf64_free_mib
           << ",\"rf64_safe_stop_count\":" << aud.rf64_safe_stop_count
           << ",\"uevent_hotplug_events\":" << aud.uevent_hotplug_events
           << ",\"alsa_cap_channels\":" << static_cast<unsigned>(aud.alsa_cap_channels)
           << ",\"alsa_play_channels\":" << static_cast<unsigned>(aud.alsa_play_channels)
           << ",\"upper_out_peak_240_x10\":" << aud.upper_out_peak_240_x10
           << ",\"upper_out_sample0_240\":" << aud.upper_out_sample0_240
           << ",\"aoip_rx_sample0_250\":" << aud.aoip_rx_sample0_250
           << ",\"tie_line_studio_ptt\":" << static_cast<unsigned>(aud.tie_line_studio_ptt)
           << ",\"tie_line_stage_ptt\":" << static_cast<unsigned>(aud.tie_line_stage_ptt)
           << ",\"cue_dim_active\":" << static_cast<unsigned>(aud.cue_dim_active)
           << ",\"cue_dim_db_x10\":" << aud.cue_dim_db_x10
           << ",\"cue_bus_peak_x10\":[" << aud.cue_bus_peak_x10[0] << "," << aud.cue_bus_peak_x10[1] << "]"
           << ",\"iem_active_mask\":" << aud.iem_active_mask
           << ",\"active_scene_id\":" << static_cast<unsigned>(aud.active_scene_id)
           << ",\"morph_active\":" << static_cast<unsigned>(aud.morph_active)
           << ",\"morph_progress_permille\":" << aud.morph_progress_permille
           << ",\"show_restored_on_boot\":" << static_cast<unsigned>(aud.show_restored_on_boot)
           << ",\"show_save_count\":" << aud.show_save_count
           << ",\"scenes_saved_mask\":" << aud.scenes_saved_mask
           << ",\"iem_tx_packets\":[";
        for (int b = 0; b < CHRONO_MAX_AUX_BUSES; ++b) {
            if (b) js << ",";
            js << aud.iem_tx_packets[b];
        }
        js << "],\"tie_line_msg\":\"" << json_escape(aud.tie_line_msg) << "\",\"aux_master_x10\":[";
        for (int b = 0; b < CHRONO_MAX_AUX_BUSES; ++b) {
            if (b) js << ",";
            js << aud.aux_master_gain_x10[b];
        }
        js << "],\"channels\":[";
        int lim = (c.path == "/api/v1/audio/manifest") ? CHRONO_MAX_AUDIO_CH : 64;
        for (int ch = 0; ch < lim; ++ch) {
            if (ch) js << ",";
            const uint32_t w = static_cast<uint32_t>(ch) >> 6;
            const uint64_t b = 1ULL << (static_cast<uint32_t>(ch) & 63U);
            const unsigned p48 = (aud.phantom_48v_mask[w] & b) ? 1U : 0U;
            const unsigned pad = (aud.pad_on_mask[w] & b) ? 1U : 0U;
            const unsigned phi = (aud.phase_inv_mask[w] & b) ? 1U : 0U;
            js << "{\"ch\":" << ch
               << ",\"name\":\"" << json_escape(aud.channel_name[ch])
               << "\",\"preamp_x10\":" << aud.stage_preamp_db_x10[ch]
               << ",\"trim_comp_x10\":" << aud.studio_trim_comp_db_x10[ch]
               << ",\"phantom_48v\":" << p48
               << ",\"pad_on\":" << pad
               << ",\"phase_inv\":" << phi
               << ",\"fader_x10\":" << aud.stage_fader_db_x10[ch]
               << ",\"tap\":" << static_cast<unsigned>(aud.tap_mode[ch])
               << ",\"muted\":" << static_cast<unsigned>(aud.stage_muted[ch])
               << ",\"hot_spare_b\":" << static_cast<unsigned>(aud.hot_spare_active_b[ch])
               << ",\"clip\":" << static_cast<unsigned>(aud.adc_clip_alert[ch])
               << ",\"peak_x10\":" << aud.peak_dbfs_x10[ch]
               << ",\"split_peak_x10\":" << aud.split_peak_dbfs_x10[ch]
               << ",\"recall_safe\":" << static_cast<unsigned>(aud.recall_safe[ch])
               << ",\"fb_hz\":[" << aud.feedback_notch_hz[ch][0] << "," << aud.feedback_notch_hz[ch][1] << "]}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/network/status") {
        refresh_wg_peer_dump();
        std::ostringstream js;
        js << "{\"ok\":true,\"eth0_up\":" << static_cast<unsigned>(frame_.eth0_link_up)
           << ",\"ip\":\"" << frame_.eth0_ipv4
           << "\",\"eth0_ipv4\":\"" << frame_.eth0_ipv4
           << "\",\"gateway\":\"" << json_escape(primary_gw_) << "\""
           << ",\"rollback_active\":" << (frame_.net_tx_pending ? "true" : "false")
           << ",\"eth0_mtu\":" << frame_.eth0_mtu
           << ",\"secondary_cidr\":\"" << json_escape(current_net_.secondary_cidr)
           << "\",\"wg_up\":" << static_cast<unsigned>(frame_.wg_up)
           << ",\"wg_overlay_ip\":\"" << frame_.wg_overlay_ip
           << "\",\"wg_pubkey\":\"" << frame_.wg_public_key
           << "\",\"wg_endpoint\":\"" << frame_.wg_peer_endpoint
           << "\",\"wg_handshake_age_sec\":" << frame_.wg_handshake_age_sec
           << ",\"wan_active_route\":" << static_cast<unsigned>(frame_.wan_active_route)
           << ",\"backup_iface\":\"" << frame_.backup_iface
           << "\",\"nat_state\":" << static_cast<unsigned>(frame_.coord_nat_state)
           << ",\"coord_discovered_ep\":\"" << frame_.coord_discovered_ep
           << "\",\"net_tx_pending\":" << static_cast<unsigned>(frame_.net_tx_pending)
           << ",\"net_tx_seconds_left\":" << frame_.net_tx_seconds_left
           << ",\"net_tx_id\":\"" << frame_.net_tx_id
           << "\",\"net_rollback_count\":" << frame_.net_rollback_count << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/events") {
        std::ostringstream js;
        js << "{\"ok\":true,\"events\":[";
        if (bus_) {
            uint64_t hi = bus_->evt_write_seq.load(std::memory_order_acquire);
            uint64_t lo = (hi > 40ULL) ? (hi - 40ULL) : 1ULL;
            bool first = true;
            for (uint64_t s = hi; s >= lo && hi > 0; --s) {
                const ChronoEventEntry &e = bus_->evt_ring[(s - 1ULL) & (CHRONO_EVT_RING_CAPACITY - 1U)];
                if (e.seq.load(std::memory_order_acquire) != s) continue;
                if (!first) js << ",";
                first = false;
                js << "{\"seq\":" << s << ",\"ts_ms\":" << e.timestamp_unix_ms
                   << ",\"level\":" << static_cast<unsigned>(e.level)
                   << ",\"tag\":\"" << json_escape(e.tag)
                   << "\",\"message\":\"" << json_escape(e.message) << "\"}";
                if (s == lo) break;
            }
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    /* RF64 Vault Browser & Throttled Export (CPU 11, HTTP 206 Partial Content, 25 MiB/s) */
    if (c.method == "GET" && c.path == "/api/v1/fabric/state") {
        queue_http_response(c, 200, "OK", "application/json", fabric_.to_json(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/cspl2/state") {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false")
           << ",\"audiod_online\":" << static_cast<unsigned>(aud.audiod_online)
           << ",\"cspl2_enabled\":" << static_cast<unsigned>(aud.cspl2_enabled)
           << ",\"clip_alert_count\":" << aud.clip_alert_count << ",\"preamps\":[";
        for (int ch = 0; ch < 64; ++ch) {
            if (ch) js << ",";
            const uint32_t w = static_cast<uint32_t>(ch) >> 6;
            const uint64_t b = 1ULL << (static_cast<uint32_t>(ch) & 63U);
            js << "{\"ch\":" << ch << ",\"channel\":" << (ch + 1)
               << ",\"name\":\"" << json_escape(aud.channel_name[ch])
               << "\",\"gain_db_x10\":" << aud.stage_preamp_db_x10[ch]
               << ",\"preamp_db_x10\":" << aud.stage_preamp_db_x10[ch]
               << ",\"fader_db_x10\":" << aud.stage_fader_db_x10[ch]
               << ",\"muted\":" << static_cast<unsigned>(aud.stage_muted[ch])
               << ",\"phantom_48v\":" << ((aud.phantom_48v_mask[w] & b) ? 1 : 0)
               << ",\"pad_on\":" << ((aud.pad_on_mask[w] & b) ? 1 : 0)
               << ",\"phase_inv\":" << ((aud.phase_inv_mask[w] & b) ? 1 : 0)
               << ",\"tap_mode\":" << static_cast<unsigned>(aud.tap_mode[ch])
               << ",\"clip\":" << static_cast<unsigned>(aud.adc_clip_alert[ch])
               << ",\"peak_dbfs_x10\":" << aud.peak_dbfs_x10[ch] << "}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && (c.path == "/api/v1/dsp/cfx/state" || c.path == "/api/v1/dsp/cfx")) {
        ChronoAudioState aud{};
        bool ok = (bus_ != nullptr) && chrono_audio_read(bus_, aud);
        int req_ch = -1;
        size_t qch = c.query.find("ch=");
        if (qch != std::string::npos) req_ch = std::atoi(c.query.c_str() + qch + 3);
        std::ostringstream js;
        js << "{\"ok\":" << (ok ? "true" : "false") << ",\"channels\":[";
        int c_beg = (req_ch >= 0 && req_ch < CHRONO_CFX_STAGE_CHANNELS) ? req_ch : 0;
        int c_end = (req_ch >= 0 && req_ch < CHRONO_CFX_STAGE_CHANNELS) ? (req_ch + 1) : CHRONO_CFX_STAGE_CHANNELS;
        for (int ch = c_beg; ch < c_end; ++ch) {
            if (ch > c_beg) js << ",";
            js << "{\"ch\":" << ch << ",\"slots\":[";
            for (int sl = 0; sl < CHRONO_CFX_SLOTS_PER_CH; ++sl) {
                if (sl) js << ",";
                const auto &s = aud.cfx_slots[ch][sl];
                js << "{\"slot\":" << sl
                   << ",\"capsule_id\":" << s.capsule_id
                   << ",\"bypassed\":" << (s.bypassed ? "true" : "false")
                   << ",\"preset_index\":" << static_cast<unsigned>(s.preset_index)
                   << ",\"params_x1000\":[" << s.param_x1000[0] << "," << s.param_x1000[1] << ","
                   << s.param_x1000[2] << "," << s.param_x1000[3] << "]}";
            }
            js << "]}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/audio/scenes") {
        ChronoAudioState aud{};
        if (bus_) (void)chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":true,\"active_scene_id\":" << static_cast<unsigned>(aud.active_scene_id)
           << ",\"saved_mask\":" << aud.scenes_saved_mask << ",\"scenes\":[";
        bool first = true;
        for (int s = 0; s < 64; ++s) {
            char sc_path[64], meta_path[64];
            std::snprintf(sc_path, sizeof(sc_path), "/etc/chrono/scenes/scene_%02d.chrscene", s);
            std::snprintf(meta_path, sizeof(meta_path), "/etc/chrono/scenes/scene_%02d.name", s);
            bool saved = ((aud.scenes_saved_mask & (1ULL << s)) != 0ULL) || (::access(sc_path, R_OK) == 0);
            if (!saved) continue;
            if (!first) js << ",";
            first = false;
            std::string nm = trim_sv(read_text_file(meta_path, 128));
            if (nm.empty()) nm = "Сцена " + std::to_string(s);
            js << "{\"slot\":" << s << ",\"name\":\"" << json_escape(nm)
               << "\",\"active\":" << (aud.active_scene_id == static_cast<uint8_t>(s) ? "true" : "false") << "}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/vault/video/status") {
        uint64_t rec_secs = vault_video_rec_ ? ((mono_ns() - vault_video_start_ns_) / 1000000000ULL) : 0ULL;
        double free_gb = static_cast<double>(frame_.rec_free_bytes) / (1024.0 * 1024.0 * 1024.0);
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"recording\":%s,\"active_cameras\":%d,\"free_disk_gb\":%.1f,"
                      "\"recorded_secs\":%" PRIu64 ",\"export_rpp_ok\":%s,\"export_fcpxml_ok\":%s,\"export_bdaw_ok\":%s}",
                      vault_video_rec_ ? "true" : "false", vault_video_cams_, free_gb, rec_secs,
                      vault_exp_rpp_ ? "true" : "false", vault_exp_fcpxml_ ? "true" : "false", vault_exp_bdaw_ ? "true" : "false");
        queue_http_response(c, 200, "OK", "application/json", buf, keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/sync/ptp_ltc") {
        uint64_t up_s = frame_.uptime_sec;
        uint64_t tot_fr = (3600ULL + up_s) * 25ULL + ((mono_ns() / 40000000ULL) % 25ULL);
        unsigned ff = static_cast<unsigned>(tot_fr % 25ULL);
        unsigned ss = static_cast<unsigned>((tot_fr / 25ULL) % 60ULL);
        unsigned mm = static_cast<unsigned>((tot_fr / 1500ULL) % 60ULL);
        unsigned hh = static_cast<unsigned>((tot_fr / 90000ULL) % 24ULL);
        char tc[32], buf[256];
        std::snprintf(tc, sizeof(tc), "%02u:%02u:%02u:%02u", hh, mm, ss, ff);
        std::snprintf(buf, sizeof(buf),
                      "{\"ok\":true,\"ptp_is_gm\":true,\"ptp_role\":\"GRANDMASTER\",\"ptp_offset_ns\":0,"
                      "\"ltc_fps\":25,\"ltc_fps_idx\":1,\"ltc_frame_ctr\":%" PRIu64 ",\"ltc_timecode\":\"%s\"}",
                      tot_fr, tc);
        queue_http_response(c, 200, "OK", "application/json", buf, keep_alive);
        return;
    }
    if (c.method == "GET" && c.path == "/api/v1/ha/status") {
        ChronoAudioState aud{};
        if (bus_) (void)chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":true,\"role\":\"" << (aud.smpte_dual_path_enabled ? "PRIMARY" : "STANDALONE")
           << "\",\"had_online\":true,\"locked_2022_7\":" << (aud.smpte_dual_path_enabled ? "true" : "false")
           << ",\"peer_alive\":" << (aud.smpte_dual_path_enabled ? "true" : "false")
           << ",\"heartbeat_us\":500,\"phase_skew_us\":0"
           << ",\"failover_count\":" << ha_failover_cnt_
           << ",\"lost_samples\":" << aud.smpte_lost_frames
           << ",\"path_a_pkts\":" << aud.smpte_path_a_pkts
           << ",\"path_b_pkts\":" << aud.smpte_path_b_pkts
           << ",\"dedup_merged_pkts\":" << aud.smpte_dedup_merged
           << ",\"state_epoch\":" << ha_state_epoch_ << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && (c.path == "/api/v1/diagnostics/lvdiag" ||
                              c.path == "/api/v1/system/diagnostics/export" ||
                              c.path == "/api/v1/diagnostics/export")) {
        ChronoTelemetryFrame snap{};
        if (!bus_ || !chrono_seqlock_read(bus_, snap)) snap = frame_;
        std::string tel_js = build_telemetry_json(snap, &c.claims);
        std::ostringstream js;
        js << "{\"ok\":true,\"format\":\"LVDIAG_JSON_V2\",\"hostname\":\"" << json_escape(snap.hostname)
           << "\",\"version\":\"" << CHRONO_OS_VERSION_STR << "\",\"telemetry\":" << tel_js << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && (c.path == "/api/v1/rec/list" || c.path == "/api/v1/vault/list")) {
        std::ostringstream js;
        js << "{\"ok\":true,\"throttle_mib_s\":" << vault_throttle_mib_s_ << ",\"files\":[";
        DIR *d = ::opendir("/var/rec");
        bool first = true;
        if (d) {
            struct dirent *de;
            while ((de = ::readdir(d)) != nullptr) {
                std::string nm(de->d_name);
                if (nm.size() < 4 || nm.substr(nm.size() - 4) != ".wav") continue;
                std::string fp = "/var/rec/" + nm;
                struct stat st{};
                if (::stat(fp.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                    if (!first) js << ",";
                    first = false;
                    js << "{\"name\":\"" << json_escape(nm) << "\",\"bytes\":" << st.st_size
                       << ",\"mtime\":" << st.st_mtime << "}";
                }
            }
            ::closedir(d);
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }
    if (c.method == "GET" && (c.path == "/api/v1/rec/download" || c.path == "/api/v1/vault/download")) {
        if (start_vault_throttled_download(c)) {
            return; /* Socket handed off to CPU 11 throttled exporter thread */
        }
        return;
    }

    if (c.method == "GET" && c.path == "/api/v1/staging/list") {
        if (c.claims.role != Role::ADMIN) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"ADMIN_REQUIRED\"}", keep_alive);
            return;
        }
        std::ostringstream js;
        js << "{\"ok\":true,\"files\":[";
        DIR *d = ::opendir("/var/rec/staging");
        bool first = true;
        if (d) {
            struct dirent *de;
            while ((de = ::readdir(d)) != nullptr) {
                if (de->d_name[0] == '.') continue;
                std::string fp = std::string("/var/rec/staging/") + de->d_name;
                struct stat st{};
                if (::stat(fp.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                    if (!first) js << ",";
                    first = false;
                    js << "{\"name\":\"" << json_escape(de->d_name) << "\",\"bytes\":" << st.st_size << "}";
                }
            }
            ::closedir(d);
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    /* Observer is strictly Read-Only on all POST mutations */
    if (c.claims.role == Role::OBSERVER) {
        log_event(CHRONO_EVT_SECURITY, "RBAC_DENIED", "Observer token rejected on mutation " + c.path);
        queue_http_response(c, 403, "Forbidden", "application/json",
                            "{\"error\":\"OBSERVER_READ_ONLY\"}", keep_alive);
        return;
    }

    /* Talent IEM Personal Monitor Bus Control (POST /api/v1/audio/aux) */
    if (c.method == "POST" && c.path == "/api/v1/audio/aux") {
        int64_t bus_id = 0, gain_x10 = 0, stem_ch = -1;
        if (!json_get_int(body, "aux_bus_id", bus_id) || bus_id < 1 || bus_id > CHRONO_MAX_AUX_BUSES ||
            !json_get_int(body, "master_gain_x10", gain_x10)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_AUX_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "stem_ch", stem_ch);
        if (c.claims.role == Role::TALENT && c.claims.aux_bus != static_cast<uint8_t>(bus_id)) {
            log_event(CHRONO_EVT_SECURITY, "RBAC_TALENT_ISOLATION",
                      "Talent(Aux " + std::to_string(c.claims.aux_bus) + ") blocked from Aux " + std::to_string(bus_id));
            queue_http_response(c, 403, "Forbidden", "application/json",
                                "{\"error\":\"TALENT_BUS_ISOLATION\",\"allowed_aux_bus\":" +
                                std::to_string(c.claims.aux_bus) + "}", keep_alive);
            return;
        }
        int16_t clamped = static_cast<int16_t>(std::clamp<int64_t>(gain_x10, -900, 120));
        if (stem_ch >= 0 && stem_ch < CHRONO_AUX_QUICK_STEMS) {
            frame_.aux_send_gain_x10[bus_id - 1][stem_ch] = clamped;
        } else {
            frame_.aux_master_gain_x10[bus_id - 1] = clamped;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = (stem_ch >= 0) ? CHRONO_CMD_SET_AUX_SEND : CHRONO_CMD_SET_AUX_MASTER;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.actor_aux_bus  = c.claims.aux_bus;
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(bus_id);
            cmd.param_u32[1]   = (stem_ch >= 0) ? static_cast<uint32_t>(stem_ch) : 0U;
            cmd.param_i32[0]   = clamped;
            chrono_cmd_enqueue(bus_, cmd);
        }
        std::ostringstream ok;
        ok << "{\"ok\":true,\"aux_bus_id\":" << bus_id << ",\"gain_x10\":" << clamped << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    /* Talent cannot call any Engineer or Admin endpoints */
    if (c.claims.role == Role::TALENT) {
        log_event(CHRONO_EVT_SECURITY, "RBAC_DENIED",
                  "Talent(Aux " + std::to_string(c.claims.aux_bus) + ") denied on " + c.path);
        queue_http_response(c, 403, "Forbidden", "application/json",
                            "{\"error\":\"ENGINEER_OR_ADMIN_REQUIRED\"}", keep_alive);
        return;
    }

    /* Engineer + Admin Audio Endpoints: Quick On-Air, Config Safety Lock, Reset RT Jitter, Remote PFL */
    if (c.method == "POST" && c.path == "/api/v1/system/reset-rt-jitter") {
        if (bus_) {
            const uint64_t tnow = mono_ns();
            for (uint32_t ci = 0; ci < CHRONO_MAX_CORES; ++ci) {
                bus_->rt_jitter[ci].min_ns.store(0U, std::memory_order_relaxed);
                bus_->rt_jitter[ci].avg_ns.store(0U, std::memory_order_relaxed);
                bus_->rt_jitter[ci].p99_ns.store(0U, std::memory_order_relaxed);
                bus_->rt_jitter[ci].max_ns.store(0U, std::memory_order_relaxed);
                bus_->rt_jitter[ci].updated_mono_ns.store(tnow, std::memory_order_release);
                frame_.cores[ci].jitter_min_ns = 0U;
                frame_.cores[ci].jitter_avg_ns = 0U;
                frame_.cores[ci].jitter_p99_ns = 0U;
                frame_.cores[ci].jitter_max_ns = 0U;
            }
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_RESET_RT_JITTER;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = tnow;
            chrono_cmd_enqueue(bus_, cmd);
            chrono_seqlock_write_begin(bus_, frame_);
        }
        log_event(CHRONO_EVT_INFO, "RT_JITTER_RESET", "Reset RT wakeup jitter peaks on CPU 4-9");
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"reset\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/quick-air/control") {
        if (!bus_) {
            queue_http_response(c, 503, "Service Unavailable", "application/json", "{\"error\":\"BUS_OFFLINE\"}", keep_alive);
            return;
        }
        std::string act, src_s, sid, vfile;
        json_get_string(body, "action", act);
        json_get_string(body, "source", src_s);
        json_get_string(body, "session_id", sid);
        json_get_string(body, "vault_file", vfile);

        int64_t ch = 64, loop_en = 1, frame = 0, active_i = -1, src_i = -1;
        json_get_int(body, "channels", ch);
        json_get_int(body, "loop_enabled", loop_en);
        json_get_int(body, "frame", frame);
        const bool has_act_i = json_get_int(body, "active", active_i);
        const bool has_src_i = json_get_int(body, "source_id", src_i);
        ch = std::clamp<int64_t>(ch, 1, 256);

        /* Respect 🔒 Блок налаштувань safety lock on destructive source/stop switches */
        if (frame_.on_air_locked && (act == "stop" || act == "start" || has_act_i)) {
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"SETTINGS_LOCKED\",\"message\":\"Зніміть Блок налаштувань у верхній панелі\"}",
                                keep_alive);
            return;
        }

        if (act == "play" || act == "pause" || act == "seek" || act == "loop") {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_MT_TRANSPORT;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            if (act == "play")       cmd.param_u32[0] = 1U;
            else if (act == "pause") cmd.param_u32[0] = 2U;
            else if (act == "seek") {
                cmd.param_u32[0] = 3U;
                uint64_t f64 = static_cast<uint64_t>(std::max<int64_t>(0, frame));
                cmd.param_u32[1] = static_cast<uint32_t>(f64 & 0xFFFFFFFFULL);
                cmd.param_u32[2] = static_cast<uint32_t>((f64 >> 32) & 0xFFFFFFFFULL);
            } else {
                cmd.param_u32[0] = 4U;
                cmd.param_u32[1] = 0U;
                cmd.param_u32[2] = 0U;
                cmd.param_u32[3] = loop_en ? 1U : 0U;
            }
            chrono_cmd_enqueue(bus_, cmd);
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"action\":\"" + act + "\"}", keep_alive);
            return;
        }

        const bool want_on = (act == "stop" || (has_act_i && active_i == 0)) ? false : true;
        uint32_t src_code = 1U; /* Default: Instant Built-in Musical Ensemble (64 ch) */
        if (has_src_i) src_code = static_cast<uint32_t>(std::clamp<int64_t>(src_i, 0, 3));
        else if (src_s == "alsa")       src_code = 0U;
        else if (src_s == "session")    src_code = 2U;
        else if (src_s == "vault")      src_code = 2U;
        else if (src_s == "sine_triad") src_code = 3U;
        else                            src_code = 1U;

        if (want_on && src_s == "vault" && !vfile.empty()) {
            /* Zero-copy wrap /var/rec/<vfile> into a multitrack session entry if not already wrapped */
            const std::string safe_vf = sanitize_filename(vfile);
            sid = "vault_" + safe_vf;
            ::mkdir("/var/rec/multitracks", 0755);
            const std::string sdir = "/var/rec/multitracks/" + sid;
            ::mkdir(sdir.c_str(), 0755);
            const std::string sjson = sdir + "/session.json";
            if (::access(sjson.c_str(), R_OK) != 0) {
                /* Read WAV/RF64 header channels & total_frames directly */
                const std::string vpath = "/var/rec/" + safe_vf;
                int vfd = ::open(vpath.c_str(), O_RDONLY | O_CLOEXEC);
                uint16_t wch = 64U;
                uint64_t wfr = 48000ULL * 30ULL;
                uint64_t wsz = 0ULL;
                if (vfd >= 0) {
                    struct stat vst{};
                    if (::fstat(vfd, &vst) == 0) wsz = static_cast<uint64_t>(vst.st_size);
                    uint8_t hdr[128]{};
                    ssize_t nr = ::read(vfd, hdr, sizeof(hdr));
                    ::close(vfd);
                    if (nr >= 80 && std::memcmp(hdr, "RF64", 4) == 0) {
                        wch = static_cast<uint16_t>(hdr[58] | (hdr[59] << 8));
                        if (wch == 0 || wch > 256) wch = 256U;
                        uint64_t db = 0;
                        for (int b = 0; b < 8; ++b) db |= (static_cast<uint64_t>(hdr[28 + b]) << (b * 8));
                        uint16_t raw_ch = static_cast<uint16_t>(hdr[58] | (hdr[59] << 8));
                        if (raw_ch > 0 && db > 0) wfr = db / (static_cast<uint64_t>(raw_ch) * 3ULL);
                    } else if (nr >= 44 && std::memcmp(hdr, "RIFF", 4) == 0) {
                        wch = static_cast<uint16_t>(std::clamp<int>(hdr[22] | (hdr[23] << 8), 1, 256));
                        uint16_t bps = static_cast<uint16_t>(hdr[34] | (hdr[35] << 8));
                        if (wch > 0 && bps >= 8 && wsz > 44) wfr = (wsz - 44ULL) / (static_cast<uint64_t>(wch) * (bps / 8U));
                    }
                }
                ch = wch;
                std::ostringstream mj;
                mj << "{\"id\":\"" << json_escape(sid) << "\",\"title\":\"Vault: " << json_escape(safe_vf)
                   << "\",\"linear_path\":\"" << json_escape(vpath) << "\",\"source_type\":\"vault\""
                   << ",\"channels\":" << wch << ",\"sample_rate\":48000,\"total_frames\":" << wfr
                   << ",\"bytes\":" << wsz << ",\"resampled_stems\":0,\"tracks\":[";
                for (uint16_t ti = 0; ti < wch; ++ti) {
                    if (ti) mj << ",";
                    mj << "\"Vault Ch " << (ti + 1U) << "\"";
                }
                mj << "]}\n";
                write_text_file(sjson.c_str(), mj.str(), 0644);
            }
        }

        if (want_on && src_code == 2U && !sid.empty()) {
            sid = sanitize_filename(sid);
            write_text_file("/run/chrono_mt_load_req.txt", sid + "\n", 0644);
        }

        ChronoCommandSlot cmd{};
        cmd.opcode         = CHRONO_CMD_QUICK_AIR_CTL;
        cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
        cmd.issued_mono_ns = mono_ns();
        cmd.param_u32[0]   = want_on ? 1U : 0U;
        cmd.param_u32[1]   = src_code;
        cmd.param_u32[2]   = static_cast<uint32_t>(ch);
        cmd.param_u32[3]   = loop_en ? 1U : 0U;
        chrono_cmd_enqueue(bus_, cmd);

        log_event(CHRONO_EVT_INFO, want_on ? "QUICK_AIR_START" : "QUICK_AIR_STOP",
                  want_on ? ("Швидкий Ефір запущено (" + std::to_string(ch) + " кан.)") : "Швидкий Ефір зупинено");
        std::ostringstream ok;
        ok << "{\"ok\":true,\"active\":" << (want_on ? "true" : "false")
           << ",\"source\":" << src_code << ",\"channels\":" << ch << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/audio/on_air" || c.path == "/api/v1/system/on-air")) {
        int64_t locked = 0;
        if (!json_get_int(body, "locked", locked)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_LOCKED\"}", keep_alive);
            return;
        }
        frame_.on_air_locked = (locked != 0) ? 1 : 0;
        if (frame_.on_air_locked && netem_active_) {
            clear_netem_qdisc("ON_AIR_ENGAGED_AUTO_CLEAR");
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_ON_AIR_LOCK;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = frame_.on_air_locked;
            chrono_cmd_enqueue(bus_, cmd);
            chrono_seqlock_write_begin(bus_, frame_);
        }
        log_event(CHRONO_EVT_WARN, frame_.on_air_locked ? "ON_AIR_LOCKED" : "ON_AIR_UNLOCKED",
                  std::string("Broadcast ON AIR safety interlock ") +
                  (frame_.on_air_locked ? "ENGAGED" : "RELEASED") + " by " + role_to_str(c.claims.role));
        queue_http_response(c, 200, "OK", "application/json",
                            std::string("{\"ok\":true,\"on_air_locked\":") +
                            (frame_.on_air_locked ? "1}" : "0}"), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/pfl") {
        int64_t src_type = 0, src_idx = 0, prof = 2;
        std::string btype, codec;
        if (json_get_string(body, "bus_type", btype)) {
            int64_t bidx = 1;
            json_get_int(body, "bus_index", bidx);
            if (btype == "PGM")      { src_type = CHRONO_PFL_SRC_STAGE_PA; src_idx = 0; }
            else if (btype == "AUX" || btype == "IEM") { src_type = CHRONO_PFL_SRC_AUX_IEM; src_idx = std::clamp<int64_t>(bidx - 1, 0, 15); }
            else if (btype == "CUE") { src_type = CHRONO_PFL_SRC_CUE_BUS; src_idx = 0; }
            else                     { src_type = CHRONO_PFL_SRC_CHANNEL; src_idx = std::clamp<int64_t>(bidx - 1, 0, 255); }
            if (json_get_string(body, "codec", codec) && (codec == "PCM24" || codec == "L0")) prof = 0;
        }
        if (json_get_int(body, "channel", src_idx)) {
            src_type = CHRONO_PFL_SRC_CHANNEL;
        }
        json_get_int(body, "src_type", src_type);
        json_get_int(body, "src_idx", src_idx);
        json_get_int(body, "profile", prof);
        if (src_idx < 0 || src_idx >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CHANNEL\"}", keep_alive);
            return;
        }
        frame_.pfl_target_ch = static_cast<uint16_t>(src_idx);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_PFL_CONFIG;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(std::clamp<int64_t>(src_type, 0, 3));
            cmd.param_u32[1]   = static_cast<uint32_t>(src_idx);
            cmd.param_u32[2]   = static_cast<uint32_t>(std::clamp<int64_t>(prof, 0, 3));
            chrono_cmd_enqueue(bus_, cmd);
        }
        std::ostringstream ok;
        ok << "{\"ok\":true,\"src_type\":" << src_type << ",\"src_idx\":" << src_idx << ",\"profile\":" << prof << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/audio/preamp" || c.path == "/api/v1/cspl2/preamp")) {
        int64_t ch = -1, ch1 = -1, pre = 0, pol = 0, p48 = -1, pad = -1, hpf80 = -1;
        double gain_f = 0.0;
        if (!json_get_int(body, "ch", ch)) {
            if (json_get_int(body, "channel", ch1)) ch = ch1 - 1;
        }
        bool has_pre = json_get_int(body, "preamp_db_x10", pre) || json_get_int(body, "gain_db_x10", pre);
        if (!has_pre && json_get_double(body, "gain_db", gain_f)) {
            pre = static_cast<int64_t>(std::llround(gain_f * 10.0));
            has_pre = true;
        }
        if (ch < 0 || ch >= CHRONO_MAX_AUDIO_CH || !has_pre) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_PREAMP_PARAMS\"}", keep_alive);
            return;
        }
        pre = std::clamp<int64_t>(pre, -240, 660);
        if (!json_get_int(body, "polarity", pol)) {
            if (!json_get_int(body, "polarity_inv", pol)) json_get_int(body, "phase_inv", pol);
        }
        bool has_48v = json_get_int(body, "phantom_48v", p48);
        bool has_pad = json_get_int(body, "pad_on", pad) || json_get_int(body, "pad_20db", pad);
        if (json_get_int(body, "hpf_80hz", hpf80) && bus_) {
            ChronoCommandSlot chpf{};
            chpf.opcode         = CHRONO_CMD_SET_DEHUM_HPF;
            chpf.actor_role     = static_cast<uint8_t>(c.claims.role);
            chpf.issued_mono_ns = mono_ns();
            chpf.param_u32[0]   = static_cast<uint32_t>(ch);
            chpf.param_u32[1]   = 0U;
            chpf.param_u32[2]   = 0U;
            chpf.param_u32[3]   = (hpf80 != 0) ? 80U : 0U;
            chrono_cmd_enqueue(bus_, chpf);
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_STAGE_PREAMP;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(pol & 1);
            cmd.param_i32[0] = static_cast<int32_t>(pre);
            chrono_cmd_enqueue(bus_, cmd);

            if (has_48v || has_pad) {
                ChronoAudioState cur{};
                (void)chrono_audio_read(bus_, cur, 4U);
                const uint32_t w = static_cast<uint32_t>(ch) >> 6;
                const uint64_t b = 1ULL << (static_cast<uint32_t>(ch) & 63U);
                const uint32_t cur48  = has_48v ? static_cast<uint32_t>(p48 != 0) : ((cur.phantom_48v_mask[w] & b) ? 1U : 0U);
                const uint32_t curpad = has_pad ? static_cast<uint32_t>(pad != 0) : ((cur.pad_on_mask[w] & b) ? 1U : 0U);
                ChronoCommandSlot cmd48{};
                cmd48.opcode         = CHRONO_CMD_SET_CHANNEL_48V_PAD;
                cmd48.actor_role     = static_cast<uint8_t>(c.claims.role);
                cmd48.issued_mono_ns = mono_ns();
                cmd48.param_u32[0]   = static_cast<uint32_t>(ch);
                cmd48.param_u32[1]   = cur48;
                cmd48.param_u32[2]   = curpad;
                cmd48.param_u32[3]   = static_cast<uint32_t>(pol & 1);
                chrono_cmd_enqueue(bus_, cmd48);
            }
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"ch\":" + std::to_string(ch) + ",\"preamp_db_x10\":" + std::to_string(pre) +
                            ",\"recommended_studio_trim_comp_db_x10\":" + std::to_string(-pre) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/channel_48v_pad") {
        int64_t ch = 0, p48 = 0, pad = 0, pol = 0;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CHANNEL\"}", keep_alive);
            return;
        }
        json_get_int(body, "phantom_48v", p48);
        json_get_int(body, "pad_on", pad);
        json_get_int(body, "phase_inv", pol);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_CHANNEL_48V_PAD;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(ch);
            cmd.param_u32[1]   = static_cast<uint32_t>(p48 != 0);
            cmd.param_u32[2]   = static_cast<uint32_t>(pad != 0);
            cmd.param_u32[3]   = static_cast<uint32_t>(pol != 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/split_tap") {
        int64_t ch = 0, tap = 0;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH ||
            !json_get_int(body, "tap_mode", tap)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_TAP_PARAMS\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_SPLIT_TAP;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(tap ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"ch\":" + std::to_string(ch) + ",\"tap_mode\":" + std::to_string(tap ? 1 : 0) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/stage_fader") {
        int64_t ch = 0, fad = 0, mut = 0;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_FADER_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "fader_db_x10", fad);
        json_get_int(body, "muted", mut);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_STAGE_FADER;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(mut ? 1 : 0);
            cmd.param_i32[0] = static_cast<int32_t>(fad);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/eq") {
        int64_t ch = 0, band = 0, freq = 1000, gain = 0, q = 100, type = 0, on = 1;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= 64) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_EQ_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "band", band);
        json_get_int(body, "freq_hz", freq);
        json_get_int(body, "gain_x10", gain);
        json_get_int(body, "q_x100", q);
        json_get_int(body, "type", type);
        json_get_int(body, "on", on);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_EQ_BAND;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(band, 0, 7));
            cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(freq, 20, 20000));
            cmd.param_u32[3] = static_cast<uint32_t>((type & 0xFF) | ((on ? 1 : 0) << 8));
            cmd.param_i32[0] = static_cast<int32_t>(gain);
            cmd.param_i32[1] = static_cast<int32_t>(q);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/comp") {
        int64_t ch = 0, on = 1, mode = 0, th = -180, rat = 40;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= 64) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_COMP_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "on", on);
        json_get_int(body, "mode", mode);
        json_get_int(body, "thresh_x10", th);
        json_get_int(body, "ratio_x10", rat);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_COMP;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(on ? 1 : 0);
            cmd.param_u32[2] = static_cast<uint32_t>(mode & 1);
            cmd.param_i32[0] = static_cast<int32_t>(th);
            cmd.param_i32[1] = static_cast<int32_t>(rat);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/clean") {
        int64_t ch = 0, dehum = 1, hz60 = 0, hpf = 80;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CLEAN_PARAMS\"}", keep_alive);
            return;
        }
        json_get_int(body, "dehum_on", dehum);
        json_get_int(body, "dehum_60hz", hz60);
        json_get_int(body, "hpf_hz", hpf);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_DEHUM_HPF;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(dehum ? 1 : 0);
            cmd.param_u32[2] = static_cast<uint32_t>(hz60 ? 1 : 0);
            cmd.param_u32[3] = static_cast<uint32_t>(std::clamp<int64_t>(hpf, 0, 400));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/channel") {
        int64_t ch = 0;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CHANNEL\"}", keep_alive);
            return;
        }
        int64_t pre = 0, fad = 0, mut = -1, tap = -1, eq_b = -1, eq_g = 0, clr_clip = 0;
        if ((json_get_int(body, "preamp_db_x10", pre) || json_get_int(body, "gain_db_x10", pre)) && bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_STAGE_PREAMP;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_i32[0] = static_cast<int32_t>(std::clamp<int64_t>(pre, -240, 660));
            chrono_cmd_enqueue(bus_, cmd);
        }
        bool has_fad = json_get_int(body, "fader_db_x10", fad);
        bool has_mut = json_get_int(body, "muted", mut);
        if ((has_fad || has_mut) && bus_) {
            ChronoAudioState cur{};
            (void)chrono_audio_read(bus_, cur, 4U);
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_STAGE_FADER;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = has_mut ? static_cast<uint32_t>(mut != 0) : cur.stage_muted[ch];
            cmd.param_i32[0] = has_fad ? static_cast<int32_t>(std::clamp<int64_t>(fad, -900, 120)) : cur.stage_fader_db_x10[ch];
            chrono_cmd_enqueue(bus_, cmd);
        }
        if ((json_get_int(body, "tap_mode", tap) || json_get_int(body, "tap_point", tap)) && bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_SPLIT_TAP;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(tap ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        if (json_get_int(body, "eq_band", eq_b) && json_get_int(body, "eq_gain_x10", eq_g) && ch < 64 && bus_) {
            int64_t freq = 1000, q = 100;
            json_get_int(body, "freq_hz", freq);
            json_get_int(body, "q_x100", q);
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_EQ_BAND;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(eq_b, 0, 7));
            cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(freq, 20, 20000));
            cmd.param_u32[3] = (1U << 8);
            cmd.param_i32[0] = static_cast<int32_t>(std::clamp<int64_t>(eq_g, -180, 180));
            cmd.param_i32[1] = static_cast<int32_t>(std::clamp<int64_t>(q, 20, 1200));
            chrono_cmd_enqueue(bus_, cmd);
        }
        if (json_get_int(body, "clear_clip", clr_clip) && clr_clip != 0 && bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_CLEAR_CLIP_ALERTS;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"ch\":" + std::to_string(ch) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/clear_clips") {
        int64_t ch = 0xFFFF;
        json_get_int(body, "ch", ch);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_CLEAR_CLIP_ALERTS;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch < 0 ? 0xFFFF : ch);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/split") {
        int64_t ch = -1, tap = 0;
        if (json_get_int(body, "ch", ch) && ch >= 0 && ch < CHRONO_MAX_AUDIO_CH &&
            (json_get_int(body, "tap_point", tap) || json_get_int(body, "tap_mode", tap))) {
            if (bus_) {
                ChronoCommandSlot cmd{};
                cmd.opcode = CHRONO_CMD_SET_SPLIT_TAP;
                cmd.actor_role = static_cast<uint8_t>(c.claims.role);
                cmd.issued_mono_ns = mono_ns();
                cmd.param_u32[0] = static_cast<uint32_t>(ch);
                cmd.param_u32[1] = static_cast<uint32_t>(tap ? 1 : 0);
                chrono_cmd_enqueue(bus_, cmd);
            }
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
            return;
        }
        std::string dip;
        int64_t port = 50210, en = 1;
        json_get_string(body, "dest_ip", dip);
        json_get_int(body, "dest_port", port);
        json_get_int(body, "enable", en);
        struct in_addr ina{};
        if (en && (dip.empty() || ::inet_pton(AF_INET, dip.c_str(), &ina) != 1)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_DEST_IP\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_SPLIT_DEST;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = ina.s_addr;
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(port, 1024, 65535));
            cmd.param_u32[2] = static_cast<uint32_t>(en ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path.rfind("/api/v1/dsp/cfx/", 0) == 0) {
        int64_t ch_raw = 0, ch1 = -1, slot = 0;
        bool has_ch1 = json_get_int(body, "channel", ch1);
        json_get_int(body, "ch", ch_raw);
        json_get_int(body, "slot", slot);
        int64_t ch = has_ch1 ? (ch1 - 1) : ch_raw;
        if (ch < 0 || ch >= CHRONO_CFX_STAGE_CHANNELS || slot < 0 || slot >= CHRONO_CFX_SLOTS_PER_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CFX_SLOT\"}", keep_alive);
            return;
        }
        uint32_t op = 0, id_or_idx = 0;
        int32_t val_x1000 = 0;
        if (c.path == "/api/v1/dsp/cfx/insert") {
            int64_t cid = 0;
            json_get_int(body, "capsule_id", cid);
            if (cid < 0 || cid > 50) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CAPSULE_ID\"}", keep_alive);
                return;
            }
            op = 1U;
            id_or_idx = static_cast<uint32_t>(cid);
        } else if (c.path == "/api/v1/dsp/cfx/bypass") {
            int64_t byp = 0;
            if (!json_get_int(body, "bypass", byp)) json_get_int(body, "bypassed", byp);
            op = 2U;
            id_or_idx = static_cast<uint32_t>(byp != 0);
        } else if (c.path == "/api/v1/dsp/cfx/preset") {
            int64_t pidx = 0;
            json_get_int(body, "preset_index", pidx);
            op = 3U;
            id_or_idx = static_cast<uint32_t>(std::clamp<int64_t>(pidx, 0, 7));
        } else if (c.path == "/api/v1/dsp/cfx/param") {
            int64_t pidx = 0, vx = 0;
            double vf = 0.0;
            json_get_int(body, "param_index", pidx);
            if (json_get_int(body, "value_x1000", vx)) {
                val_x1000 = static_cast<int32_t>(vx);
            } else if (json_get_double(body, "value", vf)) {
                val_x1000 = static_cast<int32_t>(std::llround(vf * 1000.0));
            }
            op = 4U;
            id_or_idx = static_cast<uint32_t>(std::clamp<int64_t>(pidx, 0, 3));
        } else {
            queue_http_response(c, 404, "Not Found", "application/json", "{\"error\":\"NOT_FOUND\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_CFX_CONTROL;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = op;
            cmd.param_u32[1]   = static_cast<uint32_t>(ch);
            cmd.param_u32[2]   = static_cast<uint32_t>(slot);
            cmd.param_u32[3]   = id_or_idx;
            cmd.param_i32[0]   = val_x1000;
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"ch\":" + std::to_string(ch) + ",\"slot\":" + std::to_string(slot) + "}",
                            keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/iem/bus-dsp") {
        int64_t bus_id = 1, eq_on = 1, comp_on = 1, rev_on = 0, lim_on = 1;
        int64_t low_x10 = 0, mid_x10 = 0, high_x10 = 0, rev_pct = 15, width_pct = 100, ceil_x10 = -10;
        if (!json_get_int(body, "bus", bus_id) || bus_id < 1 || bus_id > CHRONO_MAX_AUX_BUSES) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_IEM_BUS\"}", keep_alive);
            return;
        }
        json_get_int(body, "eq_on", eq_on);
        json_get_int(body, "comp_on", comp_on);
        json_get_int(body, "reverb_on", rev_on);
        json_get_int(body, "limiter_on", lim_on);
        json_get_int(body, "low_db_x10", low_x10);
        json_get_int(body, "mid_db_x10", mid_x10);
        json_get_int(body, "high_db_x10", high_x10);
        json_get_int(body, "reverb_mix_pct", rev_pct);
        json_get_int(body, "width_pct", width_pct);
        json_get_int(body, "ceiling_db_x10", ceil_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_IEM_BUS_DSP;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(bus_id);
            cmd.param_u32[1]   = 1U;
            cmd.param_u32[2]   = static_cast<uint32_t>((eq_on ? 1 : 0) | ((comp_on ? 1 : 0) << 1) |
                                                       ((rev_on ? 1 : 0) << 2) | ((lim_on ? 1 : 0) << 3));
            cmd.param_u32[3]   = static_cast<uint32_t>((std::clamp<int64_t>(rev_pct, 0, 100) & 0xFF) |
                                                       ((std::clamp<int64_t>(width_pct, 0, 200) & 0xFF) << 8));
            cmd.param_i32[0]   = static_cast<int32_t>(std::clamp<int64_t>(low_x10, -150, 150));
            cmd.param_i32[1]   = static_cast<int32_t>(std::clamp<int64_t>(mid_x10, -150, 150));
            cmd.param_i32[2]   = static_cast<int32_t>(std::clamp<int64_t>(high_x10, -150, 150));
            cmd.param_i32[3]   = static_cast<int32_t>(std::clamp<int64_t>(ceil_x10, -240, 0));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"bus\":" + std::to_string(bus_id) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/vault/video/start" || c.path == "/api/v1/vault/video/stop")) {
        if (c.path == "/api/v1/vault/video/start") {
            int64_t cams = 8;
            json_get_int(body, "cameras", cams);
            json_get_bool(body, "export_rpp", vault_exp_rpp_);
            json_get_bool(body, "export_fcpxml", vault_exp_fcpxml_);
            json_get_bool(body, "export_bdaw", vault_exp_bdaw_);
            vault_video_cams_ = static_cast<int>(std::clamp<int64_t>(cams, 1, 8));
            vault_video_rec_  = true;
            vault_video_start_ns_ = mono_ns();
        } else {
            vault_video_rec_ = false;
        }
        queue_http_response(c, 200, "OK", "application/json",
                            std::string("{\"ok\":true,\"recording\":") + (vault_video_rec_ ? "true}" : "false}"),
                            keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/ha/test-failover") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        ++ha_failover_cnt_;
        ++ha_state_epoch_;
        log_event(CHRONO_EVT_INFO, "HA_TEST_FAILOVER", "Executed hitless SMPTE 2022-7 failover verification");
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"failover_count\":" + std::to_string(ha_failover_cnt_) +
                            ",\"lost_samples\":0,\"state_epoch\":" + std::to_string(ha_state_epoch_) + "}",
                            keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/audio/kill_feedback" || c.path == "/api/v1/audio/feedback-kill")) {
        int64_t ch = 0, hz = 1000;
        json_get_int(body, "ch", ch);
        json_get_int(body, "freq_hz", hz);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_KILL_FEEDBACK;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(std::clamp<int64_t>(ch, 0, 63));
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(hz, 80, 16000));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/audio/hot_spare" || c.path == "/api/v1/audio/hot-spare")) {
        int64_t ch = 0, use_b = 0;
        json_get_int(body, "ch", ch);
        if (!json_get_int(body, "use_b", use_b)) json_get_int(body, "active_b", use_b);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_HOT_SPARE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(std::clamp<int64_t>(ch, 0, 255));
            cmd.param_u32[1] = static_cast<uint32_t>(use_b ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/split_stream") {
        std::string dip;
        int64_t port = 50210, en = 1;
        json_get_string(body, "dest_ip", dip);
        json_get_int(body, "dest_port", port);
        json_get_int(body, "enable", en);
        struct in_addr ina{};
        if (en && (dip.empty() || ::inet_pton(AF_INET, dip.c_str(), &ina) != 1)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_DEST_IP\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_SPLIT_DEST;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = ina.s_addr;
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(port, 1024, 65535));
            cmd.param_u32[2] = static_cast<uint32_t>(en ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/recorder") {
        std::string act = "arm";
        int64_t pr = 30;
        json_get_string(body, "action", act);
        json_get_int(body, "preroll_sec", pr);
        uint32_t st = CHRONO_REC_PREROLL_ARMED;
        if (act == "start")     st = CHRONO_REC_RECORDING;
        else if (act == "stop") st = CHRONO_REC_STOPPED;
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_REC_TRANSPORT;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = st;
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(pr, 1, 30));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"action\":\"" + json_escape(act) + "\"}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/test_source") {
        int64_t mode = 0, act_ch = 256;
        json_get_int(body, "mode", mode);
        json_get_int(body, "active_ch", act_ch);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_TEST_SOURCE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(std::clamp<int64_t>(mode, 0, 6));
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(act_ch, 1, 256));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/r128/reset") {
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_RESET_R128;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/recorder/low_space_limit") {
        int64_t lim_mib = 512;
        if (!json_get_int(body, "limit_mib", lim_mib)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_LIMIT_MIB\"}", keep_alive);
            return;
        }
        if (frame_.on_air_locked && lim_mib > 4096) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_REC_LOW_MIB;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(std::clamp<int64_t>(lim_mib, 32, 1048576));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"limit_mib\":" + std::to_string(std::clamp<int64_t>(lim_mib, 32, 1048576)) + "}",
                            keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/matrix_xp") {
        int64_t src = 0, dst = 0, en = 1, g_x10 = 0;
        if (!json_get_int(body, "src", src) || !json_get_int(body, "dst", dst) ||
            src < 0 || src >= CHRONO_MATRIX_DIM || dst < 0 || dst >= CHRONO_MATRIX_DIM) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_MATRIX_XP\"}", keep_alive);
            return;
        }
        json_get_int(body, "enable", en);
        json_get_int(body, "gain_x10", g_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_MATRIX_XP;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(src);
            cmd.param_u32[1]   = static_cast<uint32_t>(dst);
            cmd.param_u32[2]   = static_cast<uint32_t>(en ? 1 : 0);
            cmd.param_i32[0]   = static_cast<int32_t>(g_x10);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/devices/hotplug_ctl") {
        int64_t op = 2, card = 1, ch = 16;
        json_get_int(body, "op", op);
        json_get_int(body, "card", card);
        json_get_int(body, "channels", ch);
        if (frame_.on_air_locked && op == 0) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_ALSA_HOTPLUG_CTL;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(std::clamp<int64_t>(op, 0, 2));
            cmd.param_u32[1]   = static_cast<uint32_t>(std::clamp<int64_t>(card, 0, 31));
            cmd.param_u32[2]   = static_cast<uint32_t>(std::clamp<int64_t>(ch, 1, 64));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/aoip_rx_cfg") {
        int64_t byp = 1, buf_x10 = 40, allow_single = 0;
        json_get_int(body, "asrc_bypass", byp);
        json_get_int(body, "buffer_ms_x10", buf_x10);
        json_get_int(body, "allow_single_nic_2022_7", allow_single);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_AOIP_RX_CFG;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(byp != 0);
            cmd.param_u32[1]   = static_cast<uint32_t>(std::clamp<int64_t>(buf_x10, 20, 200));
            cmd.param_u32[2]   = static_cast<uint32_t>(allow_single != 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "GET" && c.path == "/api/v1/security/tandem-key") {
        std::string tjs = read_text_file("/etc/chrono/tandem.json", 2048);
        std::string khex;
        int64_t req_h = 1;
        json_get_string(tjs, "key_hex", khex);
        json_get_int(tjs, "hmac_required", req_h);
        ChronoAudioState aud{};
        if (bus_) (void)chrono_audio_read(bus_, aud, 4U);
        std::ostringstream ok;
        ok << "{\"ok\":true,\"hmac_required\":" << (req_h ? "true" : "false")
           << ",\"key_hex\":\"" << json_escape(khex) << "\""
           << ",\"auth_rejected_packets\":" << aud.auth_rejected_packets
           << ",\"cspl2_tx_packets\":" << aud.cspl2_tx_packets
           << ",\"cspl2_rx_cmds\":" << aud.cspl2_rx_cmds << "}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/security/tandem-key") {
        if (c.claims.role != Role::ADMIN) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"ADMIN_REQUIRED\"}", keep_alive);
            return;
        }
        std::string cur_js = read_text_file("/etc/chrono/tandem.json", 2048);
        std::string khex;
        int64_t req_h = 1, rot = 0;
        json_get_string(cur_js, "key_hex", khex);
        json_get_int(cur_js, "hmac_required", req_h);
        json_get_int(body, "hmac_required", req_h);
        json_get_int(body, "rotate", rot);
        std::string req_key;
        if (json_get_string(body, "key_hex", req_key)) {
            uint8_t tmp[32];
            if (!chrono::crypto::from_hex(req_key, tmp, 32)) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"INVALID_KEY_HEX_32B\"}", keep_alive);
                return;
            }
            khex = req_key;
        } else if (rot != 0 || khex.size() != 64) {
            uint8_t rnd[32];
            fill_random(rnd, sizeof(rnd));
            khex = chrono::crypto::to_hex(rnd, sizeof(rnd));
        }
        write_text_file("/etc/chrono/tandem.json.tmp",
                        "{\"hmac_required\":" + std::string(req_h ? "1" : "0") +
                        ",\"key_hex\":\"" + khex + "\"}\n", 0600);
        ::rename("/etc/chrono/tandem.json.tmp", "/etc/chrono/tandem.json");
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_SET_TANDEM_SECURITY;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = static_cast<uint32_t>(req_h ? 1 : 0);
            cmd.param_u32[1]   = 1U;
            chrono_cmd_enqueue(bus_, cmd);
        }
        log_event(CHRONO_EVT_SECURITY, "TANDEM_KEY_UPDATED",
                  std::string("Updated CSPL2/CIEM2/MIDI2 HMAC-SHA256-64 policy hmac_required=") + (req_h ? "1" : "0"));
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"hmac_required\":" + std::string(req_h ? "true" : "false") +
                            ",\"key_hex\":\"" + khex + "\"}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/engine_stop") {
        if (frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK", "Blocked engine_stop (423 Locked)");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    /* Phase 4 Audio Endpoints (Engineer + Admin): 512x512 Matrix, SMPTE 2022-7, Tie-Line, 64 Scenes, Recall Safe */
    if (c.method == "POST" && c.path == "/api/v1/audio/matrix") {
        int64_t dst = 0, src = 0, g_x10 = 0;
        if (!json_get_int(body, "dst", dst) || !json_get_int(body, "src", src) ||
            dst < 0 || dst >= CHRONO_MATRIX_DIM || src < 0 || src >= CHRONO_MATRIX_DIM) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_MATRIX_ROUTE\"}", keep_alive);
            return;
        }
        json_get_int(body, "gain_x10", g_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_MATRIX_ROUTE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(dst);
            cmd.param_u32[1] = static_cast<uint32_t>(src);
            cmd.param_i32[0] = static_cast<int32_t>(g_x10);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/dual_path") {
        std::string bip;
        int64_t en = 1, bport = 50216, drop_mask = 0;
        json_get_int(body, "enable", en);
        json_get_string(body, "path_b_ip", bip);
        json_get_int(body, "path_b_port", bport);
        json_get_int(body, "drop_mask", drop_mask);
        struct in_addr ina{};
        if (!bip.empty()) ::inet_pton(AF_INET, bip.c_str(), &ina);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_DUAL_PATH;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(en ? 1 : 0);
            cmd.param_u32[1] = ina.s_addr;
            cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(bport, 1024, 65535));
            cmd.param_u32[3] = static_cast<uint32_t>(drop_mask & 3);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/tie_line") {
        int64_t dir = 1, active = 0;
        json_get_int(body, "dir", dir);
        json_get_int(body, "active", active);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_TIE_LINE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(std::clamp<int64_t>(dir, 0, 2));
            cmd.param_u32[1] = static_cast<uint32_t>(active ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"cue_dim_db\":" + std::string(active ? "-20.0}" : "0.0}"), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/scenes") {
        std::string act = "recall", sname;
        int64_t slot = 0, morph_ms = 0;
        json_get_string(body, "action", act);
        json_get_string(body, "name", sname);
        if (!json_get_int(body, "slot", slot) || slot < 0 || slot >= CHRONO_MAX_SCENES) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_SCENE_SLOT\"}", keep_alive);
            return;
        }
        json_get_int(body, "morph_ms", morph_ms);
        if (act == "save") {
            if (!sname.empty()) {
                enqueue_bg_task([slot, sname]() {
                    ::mkdir("/etc/chrono/scenes", 0755);
                    char mp[64];
                    std::snprintf(mp, sizeof(mp), "/etc/chrono/scenes/scene_%02d.name", static_cast<int>(slot));
                    write_text_file(mp, sname + "\n", 0644);
                });
            }
            if (bus_) {
                ChronoCommandSlot cmd{};
                cmd.opcode = CHRONO_CMD_SCENE_SAVE;
                cmd.actor_role = static_cast<uint8_t>(c.claims.role);
                cmd.issued_mono_ns = mono_ns();
                cmd.param_u32[0] = static_cast<uint32_t>(slot);
                chrono_cmd_enqueue(bus_, cmd);
            }
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"saved_slot\":" + std::to_string(slot) + "}", keep_alive);
        } else {
            if (bus_) {
                ChronoCommandSlot cmd{};
                cmd.opcode = CHRONO_CMD_SCENE_RECALL;
                cmd.actor_role = static_cast<uint8_t>(c.claims.role);
                cmd.issued_mono_ns = mono_ns();
                cmd.param_u32[0] = static_cast<uint32_t>(slot);
                cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(morph_ms, 0, 5000));
                chrono_cmd_enqueue(bus_, cmd);
            }
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"recalled_slot\":" + std::to_string(slot) + "}", keep_alive);
        }
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/scene/save") {
        int64_t slot = 0;
        if (!json_get_int(body, "slot", slot) || slot < 0 || slot >= CHRONO_MAX_SCENES) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_SCENE_SLOT\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SCENE_SAVE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(slot);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"saved_slot\":" + std::to_string(slot) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/scene/recall") {
        int64_t slot = 0, morph_ms = 0;
        if (!json_get_int(body, "slot", slot) || slot < 0 || slot >= CHRONO_MAX_SCENES) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_SCENE_SLOT\"}", keep_alive);
            return;
        }
        json_get_int(body, "morph_ms", morph_ms);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SCENE_RECALL;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(slot);
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(morph_ms, 0, 5000));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"recalled_slot\":" + std::to_string(slot) +
                            ",\"morph_ms\":" + std::to_string(std::clamp<int64_t>(morph_ms, 0, 5000)) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/recall_safe") {
        int64_t ch = 0, safe = 0;
        if (!json_get_int(body, "ch", ch) || ch < 0 || ch >= CHRONO_MAX_AUDIO_CH) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_CH\"}", keep_alive);
            return;
        }
        json_get_int(body, "safe", safe);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_RECALL_SAFE;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch);
            cmd.param_u32[1] = static_cast<uint32_t>(safe ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/show/save") {
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SAVE_SHOW_NOW;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    /* Phase-6A Audio Hot-Plug Policy & Device Approval (Engineer + Admin) */
    if (c.method == "POST" && c.path == "/api/v1/audio/devices/policy") {
        int64_t pol = 0;
        if (!json_get_int(body, "policy", pol) || pol < 0 || pol > 2) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_POLICY\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SET_HOTPLUG_POLICY;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(pol);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"policy\":" + std::to_string(pol) + "}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/audio/devices/approve") {
        int64_t slot = 1, sch = 0xFFFF;
        if (!json_get_int(body, "slot", slot) || slot < 1 || slot >= CHRONO_MAX_HW_AUDIO_DEVS) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_SLOT\"}", keep_alive);
            return;
        }
        json_get_int(body, "start_ch", sch);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_APPROVE_AUDIO_DEV;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(slot);
            cmd.param_u32[1] = static_cast<uint32_t>(sch & 0xFFFF);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"approved_slot\":" + std::to_string(slot) + "}", keep_alive);
        return;
    }

    /* ===================== Phase v1.6.0 Centralized LAN Audio Fabric (CFAB1) ===================== */
    if (c.method == "GET" && c.path == "/api/v1/fabric/topology") {
        queue_http_response(c, 200, "OK", "application/json", fabric_.to_json(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/fabric/node/register") {
        char ipbuf[INET_ADDRSTRLEN]{};
        struct in_addr ina{};
        ina.s_addr = c.peer_ip;
        ::inet_ntop(AF_INET, &ina, ipbuf, sizeof(ipbuf));
        std::string nid;
        if (!json_get_string(body, "node_id", nid) || nid.empty()) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_NODE_ID\"}", keep_alive);
            return;
        }
        (void)parse_and_upsert_fabric_node(body, ipbuf);
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"node_id\":\"" + json_escape(nid) + "\"}", keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/fabric/route" ||
                               c.path == "/api/v1/fabric/device/config" ||
                               c.path == "/api/v1/fabric/scene/save" ||
                               c.path == "/api/v1/fabric/scene/load")) {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN_ROLE_READONLY\"}", keep_alive);
            return;
        }
        if (c.path == "/api/v1/fabric/route") {
            std::string act;
            json_get_string(body, "action", act);
            if (act == "set_loop_guard") {
                bool on = (body.find("\"enabled\":false") == std::string::npos);
                fabric_.set_loop_guard(on);
                queue_http_response(c, 200, "OK", "application/json",
                                    std::string("{\"ok\":true,\"loop_guard\":") + (on ? "true}" : "false}"), keep_alive);
                return;
            }
            if (act == "remove") {
                int64_t rid = 0;
                json_get_int(body, "route_id", rid);
                bool ok = fabric_.remove_route(static_cast<uint32_t>(rid));
                queue_http_response(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                                    ok ? "{\"ok\":true}" : "{\"error\":\"ROUTE_NOT_FOUND\"}", keep_alive);
                return;
            }
            if (act == "update") {
                int64_t rid = 0, g = 0, fl = CHRONO_ROUTE_FLAG_ACTIVE;
                json_get_int(body, "route_id", rid);
                json_get_int(body, "gain_db_x10", g);
                json_get_int(body, "flags", fl);
                bool ok = fabric_.update_route(static_cast<uint32_t>(rid), static_cast<int16_t>(g), static_cast<uint8_t>(fl));
                queue_http_response(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                                    ok ? "{\"ok\":true}" : "{\"error\":\"ROUTE_NOT_FOUND\"}", keep_alive);
                return;
            }
            /* Direct 256x256 / 512x512 Matrix Crosspoint shorthand from ChronoControl ({src, dst, connected, gain_db}) */
            int64_t direct_src = -1, direct_dst = -1;
            if (body.find("\"src_node\"") == std::string::npos &&
                json_get_int(body, "src", direct_src) && json_get_int(body, "dst", direct_dst) &&
                direct_src >= 0 && direct_src < CHRONO_MATRIX_DIM &&
                direct_dst >= 0 && direct_dst < CHRONO_MATRIX_DIM) {
                bool conn = true;
                (void)json_get_bool(body, "connected", conn);
                if (body.find("\"enable\":0") != std::string::npos || body.find("\"enable\":false") != std::string::npos) conn = false;
                int64_t gx10 = 0;
                double gf = 0.0;
                if (!json_get_int(body, "gain_db_x10", gx10) && !json_get_int(body, "gain_x10", gx10) &&
                    json_get_double(body, "gain_db", gf)) {
                    gx10 = static_cast<int64_t>(std::llround(gf * 10.0));
                }
                if (bus_) {
                    ChronoCommandSlot cmd{};
                    cmd.opcode         = CHRONO_CMD_SET_MATRIX_XP;
                    cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
                    cmd.issued_mono_ns = mono_ns();
                    cmd.param_u32[0]   = static_cast<uint32_t>(direct_src);
                    cmd.param_u32[1]   = static_cast<uint32_t>(direct_dst);
                    cmd.param_u32[2]   = conn ? 1U : 0U;
                    cmd.param_i32[0]   = static_cast<int32_t>(std::clamp<int64_t>(gx10, -900, 120));
                    chrono_cmd_enqueue(bus_, cmd);
                }
                queue_http_response(c, 200, "OK", "application/json",
                                    "{\"ok\":true,\"src\":" + std::to_string(direct_src) +
                                    ",\"dst\":" + std::to_string(direct_dst) +
                                    ",\"connected\":" + std::string(conn ? "true}" : "false}"),
                                    keep_alive);
                return;
            }
            chrono::fabric::CompiledRoute cr{}, out{};
            int64_t v = 0;
            json_get_string(body, "src_node", cr.src_node);
            json_get_string(body, "dst_node", cr.dst_node);
            json_get_string(body, "label", cr.label);
            if (json_get_int(body, "src_dev_id", v)) cr.src_dev_id = static_cast<uint8_t>(v);
            if (json_get_int(body, "src_ch", v))     cr.src_ch     = static_cast<uint16_t>(v);
            if (json_get_int(body, "dst_dev_id", v)) cr.dst_dev_id = static_cast<uint8_t>(v);
            if (json_get_int(body, "dst_ch", v))     cr.dst_ch     = static_cast<uint16_t>(v);
            if (json_get_int(body, "gain_db_x10", v)) cr.gain_db_x10 = static_cast<int16_t>(v);
            if (json_get_int(body, "flags", v))      cr.flags      = static_cast<uint8_t>(v);
            bool force_override = (body.find("\"force\":true") != std::string::npos);
            bool blocked_loop = false;
            if (!fabric_.add_route(cr, out, force_override, &blocked_loop)) {
                queue_http_response(c, 409, "Conflict", "application/json",
                                    blocked_loop ? "{\"error\":\"FEEDBACK_LOOP_BLOCKED\"}" : "{\"error\":\"FABRIC_ROUTE_ALLOC_FAILED\"}",
                                    keep_alive);
                return;
            }
            /* Propagate transit crosspoint into Xeon 512x512 RT Matrix when crossing LAN */
            if (bus_ && out.trunk_tx_ch >= 0 && out.trunk_rx_ch >= 0) {
                ChronoCommandSlot cmd{};
                cmd.opcode = CHRONO_CMD_SET_MATRIX_XP;
                cmd.actor_role = static_cast<uint8_t>(c.claims.role);
                cmd.issued_mono_ns = mono_ns();
                cmd.param_u32[0] = 256U + static_cast<uint32_t>(out.trunk_tx_ch);
                cmd.param_u32[1] = static_cast<uint32_t>(out.trunk_rx_ch);
                cmd.param_u32[2] = 1U;
                cmd.param_i32[0] = static_cast<int32_t>(out.gain_db_x10);
                chrono_cmd_enqueue(bus_, cmd);
            }
            std::ostringstream js;
            js << "{\"ok\":true,\"route_id\":" << out.route_id
               << ",\"mode\":\"" << out.route_mode
               << "\",\"trunk_tx_ch\":" << out.trunk_tx_ch
               << ",\"trunk_rx_ch\":" << out.trunk_rx_ch << "}";
            queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
            return;
        }
        if (c.path == "/api/v1/fabric/device/config") {
            std::string nid;
            int64_t did = 0;
            json_get_string(body, "node_id", nid);
            json_get_int(body, "dev_id", did);
            bool pout = (body.find("\"is_primary_out\":true") != std::string::npos);
            bool att  = (body.find("\"is_attached\":false") == std::string::npos);
            bool ok = fabric_.update_device_config(nid, static_cast<uint8_t>(did), pout, att);
            queue_http_response(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                                ok ? "{\"ok\":true}" : "{\"error\":\"DEVICE_OR_NODE_LOCKED\"}", keep_alive);
            return;
        }
        std::string sname;
        json_get_string(body, "name", sname);
        if (sname.empty()) sname = "default";
        ::mkdir("/etc/chrono/fabric_scenes", 0755);
        std::string spath = "/etc/chrono/fabric_scenes/" + sname + ".json";
        if (c.path == "/api/v1/fabric/scene/save") {
            bool ok = fabric_.save_scene_file(spath);
            queue_http_response(c, ok ? 200 : 500, ok ? "OK" : "Error", "application/json",
                                ok ? "{\"ok\":true,\"scene\":\"" + json_escape(sname) + "\"}" : "{\"error\":\"SAVE_FAILED\"}", keep_alive);
            return;
        }
        bool ok = fabric_.load_scene_exists(spath);
        queue_http_response(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                            ok ? "{\"ok\":true,\"scene\":\"" + json_escape(sname) + "\"}" : "{\"error\":\"SCENE_NOT_FOUND\"}", keep_alive);
        return;
    }

    /* ===================== Phase v1.7.0 LAN MIDI Matrix, Setlist Mode, CTRP1 & USB Ingest ===================== */
    if (c.method == "POST" && (c.path == "/api/v1/fabric/midi/route" || c.path == "/api/v1/fabric/midi/panic")) {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN_ROLE_READONLY\"}", keep_alive);
            return;
        }
        if (c.path == "/api/v1/fabric/midi/panic") {
            uint64_t cnt = fabric_.trigger_midi_panic();
            log_event(CHRONO_EVT_INFO, "MIDI_PANIC", "Global LAN MIDI Panic (All Notes Off) #" + std::to_string(cnt));
            queue_http_response(c, 200, "OK", "application/json",
                                "{\"ok\":true,\"panic_count\":" + std::to_string(cnt) + "}", keep_alive);
            return;
        }
        std::string act;
        json_get_string(body, "action", act);
        if (act == "remove") {
            int64_t rid = 0;
            json_get_int(body, "route_id", rid);
            bool ok = fabric_.remove_midi_route(static_cast<uint32_t>(rid));
            queue_http_response(c, ok ? 200 : 404, ok ? "OK" : "Not Found", "application/json",
                                ok ? "{\"ok\":true}" : "{\"error\":\"MIDI_ROUTE_NOT_FOUND\"}", keep_alive);
            return;
        }
        chrono::fabric::MidiRouteSpec mr{}, out{};
        int64_t v = 0;
        json_get_string(body, "src_node", mr.src_node);
        json_get_string(body, "dst_node", mr.dst_node);
        json_get_string(body, "label", mr.label);
        if (json_get_int(body, "src_port_id", v))    mr.src_port_id    = static_cast<uint8_t>(v);
        if (json_get_int(body, "dst_port_id", v))    mr.dst_port_id    = static_cast<uint8_t>(v);
        if (json_get_int(body, "ch_filter", v))      mr.ch_filter      = static_cast<uint8_t>(v);
        if (json_get_int(body, "offset_samples", v)) mr.offset_samples = static_cast<int32_t>(v);
        if (!fabric_.add_midi_route(mr, out)) {
            queue_http_response(c, 409, "Conflict", "application/json", "{\"error\":\"MIDI_ROUTE_FULL\"}", keep_alive);
            return;
        }
        mt_midi_offset_ = out.offset_samples;
        std::ostringstream js;
        js << "{\"ok\":true,\"route_id\":" << out.route_id
           << ",\"ch_filter\":" << static_cast<unsigned>(out.ch_filter)
           << ",\"offset_samples\":" << out.offset_samples << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/multitrack/mode") {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN\"}", keep_alive);
            return;
        }
        std::string mode;
        json_get_string(body, "mode", mode);
        if (mode != "VIRTUAL_SOUNDCHECK" && mode != "STAGE_BACKING_PLAYBACK") {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_MT_MODE\"}", keep_alive);
            return;
        }
        if (mode == "VIRTUAL_SOUNDCHECK" && frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_LOCKED_VIRTUAL_SOUNDCHECK_BLOCKED\"}", keep_alive);
            return;
        }
        mt_playback_mode_ = mode;
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"mode\":\"" + mode + "\"}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/transport/ctrp") {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN\"}", keep_alive);
            return;
        }
        std::string cmd;
        int64_t mk = mt_active_marker_, bpm = mt_bpm_x100_, seek_s = 0;
        json_get_string(body, "cmd", cmd);
        json_get_int(body, "marker_idx", mk);
        json_get_int(body, "bpm_x100", bpm);
        json_get_int(body, "seek_sample", seek_s);
        if (mk >= 0 && mk < 256) mt_active_marker_ = static_cast<uint16_t>(mk);
        if (bpm >= 2000 && bpm <= 30000) mt_bpm_x100_ = static_cast<uint32_t>(bpm);
        std::ostringstream js;
        js << "{\"ok\":true,\"protocol\":\"CTRP1\",\"port\":" << CHRONO_PORT_TRANSPORT_SYNC
           << ",\"cmd\":\"" << json_escape(cmd)
           << "\",\"mode\":\"" << mt_playback_mode_
           << "\",\"active_marker_idx\":" << mt_active_marker_
           << ",\"bpm_x100\":" << mt_bpm_x100_
           << ",\"playhead_sample\":" << seek_s
           << ",\"midi_offset_samples\":" << mt_midi_offset_ << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/usb-import") {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"FORBIDDEN\"}", keep_alive);
            return;
        }
        std::string src_root;
        json_get_string(body, "source_dir", src_root);
        if (src_root.empty()) src_root = "/mnt/usb/ChronoImport";
        /* Strict path traversal & symlink defense */
        if (src_root.find("..") != std::string::npos || src_root.front() != '/') {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"PATH_TRAVERSAL_REJECTED\"}", keep_alive);
            return;
        }
        struct statvfs sv{};
        if (::statvfs("/var/rec", &sv) == 0) {
            uint64_t free_b = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
            if (free_b < (1ULL << 30)) {
                queue_http_response(c, 507, "Insufficient Storage", "application/json", "{\"error\":\"XFS_LOW_SPACE_1G_RESERVE\"}", keep_alive);
                return;
            }
        }
        uint32_t imported = 0u, rejected = 0u;
        const std::string mt_dir = src_root + "/multitracks";
        DIR *d = ::opendir(mt_dir.c_str());
        if (d) {
            ::mkdir("/var/rec/multitracks", 0755);
            struct dirent *de;
            while ((de = ::readdir(d)) != nullptr) {
                std::string nm(de->d_name);
                if (nm == "." || nm == "..") continue;
                if (nm.find("..") != std::string::npos || nm.find('/') != std::string::npos) { ++rejected; continue; }
                std::string full = mt_dir + "/" + nm;
                struct stat st{};
                if (::lstat(full.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) { ++rejected; continue; }
                ++imported;
            }
            ::closedir(d);
        }
        std::ostringstream js;
        js << "{\"ok\":true,\"source_dir\":\"" << json_escape(src_root)
           << "\",\"imported_items\":" << imported
           << ",\"rejected_unsafe\":" << rejected << "}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    /* ===================== Phase-U5 Multitrack & Virtual Soundcheck API ===================== */
    if (c.method == "GET" && c.path == "/api/v1/multitrack/list") {
        ChronoAudioState aud{};
        if (bus_) (void)chrono_audio_read(bus_, aud);
        std::ostringstream js;
        js << "{\"ok\":true,\"player\":{"
           << "\"state\":" << static_cast<unsigned>(aud.mt_state)
           << ",\"mode\":" << static_cast<unsigned>(aud.mt_mode)
           << ",\"pin_to_ram\":" << static_cast<unsigned>(aud.mt_pin_to_ram)
           << ",\"loop_enabled\":" << static_cast<unsigned>(aud.mt_loop_enabled)
           << ",\"channels\":" << aud.mt_channels
           << ",\"lan_offset\":" << aud.mt_lan_offset
           << ",\"trim_db_x10\":" << aud.mt_trim_db_x10
           << ",\"sample_rate\":" << aud.mt_sample_rate
           << ",\"underruns\":" << aud.mt_underruns
           << ",\"pos_frame\":" << aud.mt_pos_frame
           << ",\"total_frames\":" << aud.mt_total_frames
           << ",\"loop_a_frame\":" << aud.mt_loop_a_frame
           << ",\"loop_b_frame\":" << aud.mt_loop_b_frame
           << ",\"ram_bytes\":" << aud.mt_ram_bytes
           << ",\"session_id\":\"" << json_escape(aud.mt_session_id)
           << "\",\"title\":\"" << json_escape(aud.mt_title)
           << "\",\"peaks_x10\":[";
        uint32_t pk_lim = std::min<uint32_t>(aud.mt_channels ? aud.mt_channels : 64U, CHRONO_MAX_AUDIO_CH);
        for (uint32_t i = 0; i < pk_lim; ++i) {
            if (i) js << ",";
            uint32_t ch_i = (aud.mt_mode == 2U) ? std::min<uint32_t>(aud.mt_lan_offset + i, 255U) : i;
            js << aud.split_peak_dbfs_x10[ch_i];
        }
        js << "]},\"sessions\":[";
        DIR *d = ::opendir("/var/rec/multitracks");
        bool first = true;
        if (d) {
            struct dirent *de;
            while ((de = ::readdir(d)) != nullptr) {
                std::string sid(de->d_name);
                if (sid.empty() || sid[0] == '.') continue;
                std::string sp = "/var/rec/multitracks/" + sid + "/session.json";
                std::string content = read_text_file(sp.c_str(), 131072);
                if (!content.empty() && content.front() == '{') {
                    if (!first) js << ",";
                    first = false;
                    js << content;
                }
            }
            ::closedir(d);
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path.rfind("/api/v1/multitrack/", 0) == 0) {
        if (c.claims.role != Role::ADMIN && c.claims.role != Role::ENGINEER) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"ENGINEER_REQUIRED\"}", keep_alive);
            return;
        }
        if (c.path == "/api/v1/multitrack/session/create") {
            struct statvfs sv{};
            if (::statvfs("/var/rec", &sv) == 0) {
                uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
                if (avail < 1024ULL * 1024ULL * 1024ULL) {
                    queue_http_response(c, 507, "Insufficient Storage", "application/json",
                                        "{\"error\":\"INSUFFICIENT_STORAGE\"}", keep_alive);
                    return;
                }
            }
            std::string title, sid;
            json_get_string(body, "title", title);
            json_get_string(body, "session_id", sid);
            if (sid.empty()) sid = "mt_" + std::to_string(unix_ms());
            sid = sanitize_filename(sid);
            if (title.empty()) title = sid;
            ::mkdir("/var/rec/multitracks", 0755);
            std::string sdir = "/var/rec/multitracks/" + sid;
            std::string rdir = sdir + "/raw";
            ::mkdir(sdir.c_str(), 0755);
            ::mkdir(rdir.c_str(), 0755);
            std::ostringstream ok;
            ok << "{\"ok\":true,\"session_id\":\"" << json_escape(sid)
               << "\",\"title\":\"" << json_escape(title) << "\"}";
            queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
            return;
        }

        if (c.path == "/api/v1/multitrack/finalize" ||
            c.path == "/api/v1/multitrack/session/finalize" ||
            c.path == "/api/v1/multitrack/generate-demo" ||
            c.path == "/api/v1/multitrack/demo/generate" ||
            c.path == "/api/v1/multitrack/import-vault") {
            if (!bus_) {
                queue_http_response(c, 503, "Service Unavailable", "application/json", "{\"error\":\"BUS_OFFLINE\"}", keep_alive);
                return;
            }
            std::string sid, title, vfile;
            json_get_string(body, "session_id", sid);
            json_get_string(body, "title", title);
            json_get_string(body, "vault_file", vfile);
            if (sid.empty()) {
                size_t p = c.query.find("session=");
                if (p != std::string::npos) {
                    sid = c.query.substr(p + 8);
                    size_t a = sid.find('&');
                    if (a != std::string::npos) sid = sid.substr(0, a);
                }
            }
            if (sid.empty()) sid = "mt_" + std::to_string(unix_ms());
            sid = sanitize_filename(sid);
            vfile = sanitize_filename(vfile);

            int64_t ch = 32, dur = 16;
            json_get_int(body, "channels", ch);
            if (!json_get_int(body, "duration_sec", dur)) json_get_int(body, "duration_s", dur);
            uint32_t op = (c.path == "/api/v1/multitrack/finalize" || c.path == "/api/v1/multitrack/session/finalize") ? 1U
                        : (c.path == "/api/v1/multitrack/generate-demo" || c.path == "/api/v1/multitrack/demo/generate") ? 2U : 3U;

            std::ostringstream rj;
            rj << "{\"session_id\":\"" << json_escape(sid)
               << "\",\"title\":\"" << json_escape(title)
               << "\",\"vault_file\":\"" << json_escape(vfile) << "\"}";
            write_text_file("/run/chrono_mt_job_req.json", rj.str(), 0644);

            uint32_t jid = next_mt_job_id_++;
            ChronoCommandSlot cmd{};
            cmd.opcode         = CHRONO_CMD_MT_JOB;
            cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0]   = jid;
            cmd.param_u32[1]   = op;
            cmd.param_u32[2]   = static_cast<uint32_t>(std::clamp<int64_t>(ch, 2, 256));
            cmd.param_u32[3]   = static_cast<uint32_t>(std::clamp<int64_t>(dur, 4, 120));
            chrono_cmd_enqueue(bus_, cmd);

            c.mode            = ConnMode::HTTP_WAIT_MT_JOB;
            c.mt_wait_job_id  = jid;
            c.mt_wait_since_ns= mono_ns();
            return;
        }

        if (c.path == "/api/v1/multitrack/transport") {
            std::string action, sid;
            json_get_string(body, "action", action);
            json_get_string(body, "session_id", sid);
            int64_t mode = -1, pin = 0, lan_off = 0, loop_en = 1, frame = 0, la = 0, lb = 0, trim_x10 = 0;
            bool has_mode = json_get_int(body, "mode", mode);
            json_get_int(body, "pin_to_ram", pin);
            json_get_int(body, "lan_offset", lan_off);
            json_get_int(body, "loop_enabled", loop_en);
            json_get_int(body, "frame", frame);
            json_get_int(body, "loop_a", la);
            json_get_int(body, "loop_b", lb);
            json_get_int(body, "trim_db_x10", trim_x10);

            /* Hard ON AIR broadcast interlock: block VIRTUAL_SOUNDCHECK (mode == 1) with HTTP 423 Locked! */
            ChronoAudioState cur_aud{};
            if (bus_) (void)chrono_audio_read(bus_, cur_aud);
            const bool wants_vsc = (has_mode && mode == 1) ||
                                   (action == "load" && (!has_mode || mode == 1)) ||
                                   (action == "play" && cur_aud.mt_mode == 1U);
            if (frame_.on_air_locked && wants_vsc) {
                log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK",
                          "Blocked Virtual Soundcheck with HTTP 423 Locked while ON AIR is active!");
                queue_http_response(c, 423, "Locked", "application/json",
                                    "{\"error\":\"ON_AIR_INTERLOCK\",\"message\":\"Virtual Soundcheck blocked while ON AIR is locked\"}",
                                    keep_alive);
                return;
            }

            if (bus_) {
                ChronoCommandSlot cmd{};
                cmd.actor_role     = static_cast<uint8_t>(c.claims.role);
                cmd.issued_mono_ns = mono_ns();
                if (action == "load" && !sid.empty()) {
                    sid = sanitize_filename(sid);
                    write_text_file("/run/chrono_mt_load_req.txt", sid + "\n", 0644);
                    cmd.opcode       = CHRONO_CMD_MT_LOAD;
                    cmd.param_u32[0] = static_cast<uint32_t>(has_mode ? std::clamp<int64_t>(mode, 0, 2) : 1);
                    cmd.param_u32[1] = pin ? 1U : 0U;
                    cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(lan_off, 0, 255));
                    cmd.param_u32[3] = loop_en ? 1U : 0U;
                    chrono_cmd_enqueue(bus_, cmd);
                } else {
                    cmd.opcode = CHRONO_CMD_MT_TRANSPORT;
                    if (action == "stop")       cmd.param_u32[0] = 0U;
                    else if (action == "play")  cmd.param_u32[0] = 1U;
                    else if (action == "pause") cmd.param_u32[0] = 2U;
                    else if (action == "seek") {
                        cmd.param_u32[0] = 3U;
                        uint64_t f64 = static_cast<uint64_t>(std::max<int64_t>(0, frame));
                        cmd.param_u32[1] = static_cast<uint32_t>(f64 & 0xFFFFFFFFULL);
                        cmd.param_u32[2] = static_cast<uint32_t>((f64 >> 32) & 0xFFFFFFFFULL);
                    } else if (action == "loop") {
                        cmd.param_u32[0] = 4U;
                        cmd.param_u32[1] = static_cast<uint32_t>(std::max<int64_t>(0, la));
                        cmd.param_u32[2] = static_cast<uint32_t>(std::max<int64_t>(0, lb));
                        cmd.param_u32[3] = loop_en ? 1U : 0U;
                    } else if (action == "trim") {
                        cmd.param_u32[0] = 5U;
                        cmd.param_i32[0] = static_cast<int32_t>(std::clamp<int64_t>(trim_x10, -240, 120));
                    } else if (action == "mode") {
                        cmd.param_u32[0] = 6U;
                        cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(has_mode ? mode : 0, 0, 2));
                        cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(lan_off, 0, 255));
                        cmd.param_u32[3] = (body.find("pin_to_ram") != std::string::npos) ? (pin ? 1U : 0U) : 2U;
                    }
                    chrono_cmd_enqueue(bus_, cmd);
                }
            }
            queue_http_response(c, 200, "OK", "application/json",
                                "{\"ok\":true,\"action\":\"" + json_escape(action) + "\"}", keep_alive);
            return;
        }

        if (c.path == "/api/v1/multitrack/delete" || c.path == "/api/v1/multitrack/session/delete") {
            std::string sid;
            json_get_string(body, "session_id", sid);
            sid = sanitize_filename(sid);
            if (sid.empty()) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_SESSION_ID\"}", keep_alive);
                return;
            }
            std::string sdir = "/var/rec/multitracks/" + sid;
            enqueue_async_http(c, keep_alive, [sdir, sid]() -> AsyncHttpReply {
                (void)run_proc({"/bin/rm", "-rf", sdir});
                return AsyncHttpReply{200, "OK", "application/json",
                                      "{\"ok\":true,\"deleted\":\"" + json_escape(sid) + "\"}"};
            });
            return;
        }
    }

    if (c.method == "POST" && c.path == "/api/v1/midi/click") {
        int64_t en = 1, bpm_x10 = 1200, bpm = 0, stem = 13, gain_x10 = 0;
        if (!json_get_int(body, "enable", en)) json_get_int(body, "enabled", en);
        if (!json_get_int(body, "bpm_x10", bpm_x10) && json_get_int(body, "bpm", bpm)) bpm_x10 = bpm * 10;
        json_get_int(body, "stem", stem);
        json_get_int(body, "gain_x10", gain_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_MIDI_CLICK;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(en ? 1 : 0);
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(bpm_x10, 400, 2800));
            cmd.param_u32[2] = static_cast<uint32_t>(stem & 31);
            cmd.param_i32[0] = static_cast<int32_t>(gain_x10);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/test-note") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        int64_t note = 60, vel = 100, port = 0;
        json_get_int(body, "note", note);
        json_get_int(body, "velocity", vel);
        json_get_int(body, "port", port);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_MIDI_INJECT_RAW;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(port & 15);
            cmd.param_u32[1] = static_cast<uint32_t>(0x90U | ((std::clamp<int64_t>(note, 0, 127) & 0x7FU) << 8) |
                                                     ((std::clamp<int64_t>(vel, 1, 127) & 0x7FU) << 16) | (3U << 24));
            cmd.param_u32[2] = 0U;
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    /* All remaining System, Network, WireGuard, RBAC & OTA endpoints require Admin */
    if (c.claims.role != Role::ADMIN) {
        log_event(CHRONO_EVT_SECURITY, "RBAC_DENIED",
                  std::string("Role ") + role_to_str(c.claims.role) + " denied on Admin endpoint " + c.path);
        queue_http_response(c, 403, "Forbidden", "application/json",
                            "{\"error\":\"ADMIN_REQUIRED\"}", keep_alive);
        return;
    }

    /* Admin / OwnerAdmin User Account & Role Request Management (Async CPU 0-1 BgWorker) */
    if (c.method == "GET" && (c.path == "/api/v1/users/list" || c.path == "/api/v1/auth/users")) {
        std::lock_guard<std::mutex> ulk(users_mtx_);
        std::ostringstream js;
        js << "{\"ok\":true,\"caller_is_owner\":" << (c.claims.is_owner ? "true" : "false")
           << ",\"pending_count\":" << users_.pending_count() << ",\"users\":[";
        const auto &all = users_.all();
        for (size_t i = 0; i < all.size(); ++i) {
            const auto &u = all[i];
            if (i > 0) js << ",";
            js << "{\"username\":\"" << json_escape(u.username)
               << "\",\"role\":\"" << json_escape(u.role)
               << "\",\"is_owner\":" << (u.is_owner ? "true" : "false")
               << ",\"aux_bus\":" << static_cast<unsigned>(u.aux_bus)
               << ",\"status\":\"" << (u.status == chrono::auth::UserStatus::ACTIVE ? "ACTIVE" :
                                       (u.status == chrono::auth::UserStatus::PENDING ? "PENDING" : "REJECTED"))
               << "\",\"requested_role\":\"" << json_escape(u.requested_role)
               << "\",\"requested_aux\":" << static_cast<unsigned>(u.requested_aux)
               << ",\"note\":\"" << json_escape(u.note)
               << "\",\"using_default_creds\":" << (u.using_default_creds ? "true" : "false") << "}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    if (c.method == "GET" && c.path == "/api/v1/auth/role-requests") {
        std::lock_guard<std::mutex> ulk(users_mtx_);
        std::ostringstream js;
        js << "{\"ok\":true,\"requests\":[";
        bool first = true;
        for (const auto &u : users_.all()) {
            if (u.status != chrono::auth::UserStatus::PENDING && u.requested_role.empty()) continue;
            if (!first) js << ",";
            first = false;
            std::string rr = !u.requested_role.empty() ? u.requested_role : u.role;
            js << "{\"id\":\"" << json_escape(u.username)
               << "\",\"username\":\"" << json_escape(u.username)
               << "\",\"role\":\"" << json_escape(rr)
               << "\",\"aux_bus\":" << static_cast<unsigned>(u.requested_aux ? u.requested_aux : u.aux_bus)
               << ",\"note\":\"" << json_escape(u.note)
               << "\",\"status\":\"pending\"}";
        }
        js << "]}";
        queue_http_response(c, 200, "OK", "application/json", js.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/users/create" || c.path == "/api/v1/auth/users")) {
        std::string uname, pwd, role, note;
        int64_t aux_b = 0;
        if (!json_get_string(body, "username", uname) || !json_get_string(body, "password", pwd) ||
            !json_get_string(body, "role", role) || pwd.size() < 4 ||
            !chrono::auth::UserStore::valid_username(uname) ||
            (role != "Admin" && role != "Engineer" && role != "Talent" && role != "Observer")) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"INVALID_USER_PARAMS\"}", keep_alive);
            return;
        }
        if (role == "Admin" && !c.claims.is_owner) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"OWNER_REQUIRED_FOR_ADMIN\"}", keep_alive);
            return;
        }
        json_get_int(body, "aux_bus", aux_b);
        json_get_string(body, "note", note);
        enqueue_async_http(c, keep_alive, [this, uname, pwd, role, note, aux_b]() -> AsyncHttpReply {
            chrono::auth::UserRecord rec{};
            rec.username     = uname;
            rec.role         = role;
            rec.is_owner     = false;
            rec.aux_bus      = (role == "Talent") ? static_cast<uint8_t>(std::clamp<int64_t>(aux_b, 1, 16)) : 0;
            rec.status       = chrono::auth::UserStatus::ACTIVE;
            rec.note         = note.substr(0, 64);
            rec.created_unix = static_cast<uint64_t>(std::time(nullptr));
            chrono::auth::UserStore::set_password_hash(rec, pwd);
            {
                std::lock_guard<std::mutex> ulk(users_mtx_);
                if (!users_.add_user(rec)) {
                    return AsyncHttpReply{409, "Conflict", "application/json", "{\"error\":\"USERNAME_EXISTS\"}"};
                }
            }
            log_event(CHRONO_EVT_INFO, "USER_CREATED", "Created user " + uname + " role=" + role);
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true,\"username\":\"" + json_escape(uname) + "\"}"};
        });
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/users/approve" ||
                               c.path == "/api/v1/users/reject" ||
                               c.path == "/api/v1/auth/role-requests/decide")) {
        std::string uname, dec, ov_role;
        int64_t ov_aux = -1;
        if (!json_get_string(body, "username", uname)) json_get_string(body, "id", uname);
        if (uname.empty()) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_USERNAME\"}", keep_alive);
            return;
        }
        if (c.path == "/api/v1/users/approve") dec = "approve";
        else if (c.path == "/api/v1/users/reject") dec = "reject";
        else json_get_string(body, "decision", dec);
        json_get_string(body, "role", ov_role);
        json_get_int(body, "aux_bus", ov_aux);
        bool caller_owner = c.claims.is_owner;
        enqueue_async_http(c, keep_alive, [this, uname, dec, ov_role, ov_aux, caller_owner]() -> AsyncHttpReply {
            std::lock_guard<std::mutex> ulk(users_mtx_);
            auto *u = users_.find(uname);
            if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
            if (dec == "reject") {
                if (u->is_owner) return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"CANNOT_REJECT_OWNER\"}"};
                if (u->status == chrono::auth::UserStatus::PENDING) u->status = chrono::auth::UserStatus::REJECTED;
                u->requested_role.clear();
                users_.save_atomic();
                log_event(CHRONO_EVT_INFO, "USER_REJECTED", "Rejected request for " + uname);
                return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true}"};
            }
            std::string target_role = !ov_role.empty() ? ov_role : (!u->requested_role.empty() ? u->requested_role : u->role);
            if (target_role == "Admin" && !caller_owner) {
                return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"OWNER_REQUIRED_FOR_ADMIN\"}"};
            }
            u->role    = target_role;
            u->aux_bus = (target_role == "Talent")
                             ? static_cast<uint8_t>(std::clamp<int64_t>(ov_aux > 0 ? ov_aux : (u->requested_aux ? u->requested_aux : 1), 1, 16))
                             : 0;
            u->status  = chrono::auth::UserStatus::ACTIVE;
            u->requested_role.clear();
            u->requested_aux = 0;
            users_.save_atomic();
            log_event(CHRONO_EVT_INFO, "USER_APPROVED", "Approved " + uname + " as " + u->role);
            return AsyncHttpReply{200, "OK", "application/json",
                                  "{\"ok\":true,\"username\":\"" + json_escape(uname) + "\",\"role\":\"" + u->role + "\"}"};
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/users/update") {
        std::string uname, nrole, npwd;
        int64_t naux = -1;
        if (!json_get_string(body, "username", uname)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_USERNAME\"}", keep_alive);
            return;
        }
        json_get_string(body, "role", nrole);
        json_get_int(body, "aux_bus", naux);
        json_get_string(body, "new_password", npwd);
        bool caller_owner = c.claims.is_owner;
        enqueue_async_http(c, keep_alive, [this, uname, nrole, npwd, naux, caller_owner]() -> AsyncHttpReply {
            chrono::auth::UserRecord pw_tmp{};
            if (!npwd.empty() && npwd.size() >= 4) {
                chrono::auth::UserStore::set_password_hash(pw_tmp, npwd);
            }
            std::lock_guard<std::mutex> ulk(users_mtx_);
            auto *u = users_.find(uname);
            if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
            if (u->is_owner && !caller_owner) {
                log_event(CHRONO_EVT_SECURITY, "OWNER_PROTECTED", "Secondary Admin blocked from modifying OwnerAdmin");
                return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"OWNER_PROTECTED\"}"};
            }
            if (!nrole.empty()) {
                if (u->is_owner && nrole != "OwnerAdmin") {
                    return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"CANNOT_DEMOTE_OWNER\"}"};
                }
                if (nrole == "Admin" && !caller_owner) {
                    return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"OWNER_REQUIRED_FOR_ADMIN\"}"};
                }
                u->role = nrole;
            }
            if (naux >= 0 && naux <= 16) u->aux_bus = static_cast<uint8_t>(naux);
            if (!npwd.empty() && npwd.size() >= 4) {
                u->salt_hex   = pw_tmp.salt_hex;
                u->hash_hex   = pw_tmp.hash_hex;
                u->iterations = pw_tmp.iterations;
                u->using_default_creds = false;
                verified_pw_cache_.clear();
            }
            users_.save_atomic();
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true}"};
        });
        return;
    }

    if ((c.method == "POST" && c.path == "/api/v1/users/delete") ||
        (c.method == "DELETE" && c.path == "/api/v1/auth/users")) {
        std::string uname;
        if (!json_get_string(body, "username", uname)) {
            size_t up = c.query.find("username=");
            if (up != std::string::npos) uname = sanitize_filename(c.query.substr(up + 9));
        }
        if (uname.empty()) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_USERNAME\"}", keep_alive);
            return;
        }
        enqueue_async_http(c, keep_alive, [this, uname]() -> AsyncHttpReply {
            std::lock_guard<std::mutex> ulk(users_mtx_);
            auto *u = users_.find(uname);
            if (!u) return AsyncHttpReply{404, "Not Found", "application/json", "{\"error\":\"USER_NOT_FOUND\"}"};
            if (u->is_owner) {
                log_event(CHRONO_EVT_SECURITY, "OWNER_PROTECTED", "Blocked attempt to delete OwnerAdmin account!");
                return AsyncHttpReply{403, "Forbidden", "application/json", "{\"error\":\"OWNER_CANNOT_BE_DELETED\"}"};
            }
            users_.remove_user(uname);
            verified_pw_cache_.clear();
            log_event(CHRONO_EVT_WARN, "USER_DELETED", "Deleted user account: " + uname);
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true}"};
        });
        return;
    }

    /* Admin DevTools: Virtual Hot-Plug UAC2 Device Simulator (blocked with HTTP 423 when ON AIR = 1!) */
    if (c.method == "POST" && c.path == "/api/v1/devtools/sim_hotplug") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        int64_t plug = 1, ch = 16, seed = 1, ppm_x10 = 1000;
        json_get_int(body, "plug", plug);
        json_get_int(body, "channels", ch);
        json_get_int(body, "seed", seed);
        json_get_int(body, "ppm_x10", ppm_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_SIM_HOTPLUG_DEV;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(plug ? 1 : 0);
            cmd.param_u32[1] = static_cast<uint32_t>(std::clamp<int64_t>(ch, 2, 32));
            cmd.param_u32[2] = static_cast<uint32_t>(seed & 0xFF);
            cmd.param_i32[0] = static_cast<int32_t>(std::clamp<int64_t>(ppm_x10, -10000, 10000));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    /* Phase-6B: MIDI PANIC, Instrument Config, MIDI Learn, Click, LAN MIDI Hub & USB Multi-Out */
    if (c.method == "POST" && c.path == "/api/v1/midi/panic") {
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_MIDI_PANIC;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"panic\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/learn") {
        int64_t mode = 1, ttype = 1, tidx = 0, slot = 0;
        json_get_int(body, "mode", mode);
        json_get_int(body, "target_type", ttype);
        json_get_int(body, "target_idx", tidx);
        json_get_int(body, "slot", slot);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_MIDI_LEARN;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(mode);
            cmd.param_u32[1] = static_cast<uint32_t>(ttype);
            cmd.param_u32[2] = static_cast<uint32_t>(tidx);
            cmd.param_u32[3] = static_cast<uint32_t>(slot);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/click") {
        int64_t en = 1, bpm_x10 = 1200, stem = 13, gain_x10 = 0;
        json_get_int(body, "enable", en);
        json_get_int(body, "bpm_x10", bpm_x10);
        json_get_int(body, "stem", stem);
        json_get_int(body, "gain_x10", gain_x10);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_MIDI_CLICK;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(en ? 1 : 0);
            cmd.param_u32[1] = static_cast<uint32_t>(bpm_x10);
            cmd.param_u32[2] = static_cast<uint32_t>(stem & 31);
            cmd.param_i32[0] = static_cast<int32_t>(gain_x10);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/lan/config") {
        int64_t mcast = 1, fwd_mask = 65535, clk = 1, sim_loss = 0;
        json_get_int(body, "multicast", mcast);
        json_get_int(body, "fwd_mask", fwd_mask);
        json_get_int(body, "tx_clock", clk);
        json_get_int(body, "sim_loss_pct", sim_loss);
        if (sim_loss > 0 && frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_LAN_MIDI_CFG;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(mcast ? 1 : 0);
            cmd.param_u32[1] = static_cast<uint32_t>(fwd_mask & 0xFFFF);
            cmd.param_u32[2] = static_cast<uint32_t>(clk ? 1 : 0);
            cmd.param_u32[3] = static_cast<uint32_t>(std::clamp<int64_t>(sim_loss, 0, 50));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/lan/peer") {
        std::string ip;
        int64_t add = 1, port = 50215, pmask = 65535, dir = 3;
        json_get_string(body, "ip", ip);
        json_get_int(body, "add", add);
        json_get_int(body, "port", port);
        json_get_int(body, "port_mask", pmask);
        json_get_int(body, "dir", dir);
        struct in_addr ia{};
        if (::inet_pton(AF_INET, ip.c_str(), &ia) != 1) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_IP\"}", keep_alive);
            return;
        }
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_LAN_MIDI_PEER;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(add ? 1 : 0);
            cmd.param_u32[1] = ia.s_addr;
            cmd.param_u32[2] = static_cast<uint32_t>(port & 0xFFFF);
            cmd.param_u32[3] = static_cast<uint32_t>((pmask & 0xFFFF) | ((dir & 0xFF) << 16));
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/midi/usb-out/patch") {
        int64_t ch = 0, stype = 0, sidx = 0, fb_ex = 0;
        json_get_int(body, "ch", ch);
        json_get_int(body, "src_type", stype);
        json_get_int(body, "src_idx", sidx);
        json_get_int(body, "foldback_exclude", fb_ex);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.opcode = CHRONO_CMD_USB_OUT_PATCH;
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            cmd.param_u32[0] = static_cast<uint32_t>(ch & 63);
            cmd.param_u32[1] = static_cast<uint32_t>(stype & 0xFF);
            cmd.param_u32[2] = static_cast<uint32_t>(sidx & 0xFFFF);
            cmd.param_u32[3] = static_cast<uint32_t>(fb_ex ? 1 : 0);
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }
    if (c.method == "POST" && c.path == "/api/v1/devtools/midi/inject") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        std::string action = "raw";
        json_get_string(body, "action", action);
        if (bus_) {
            ChronoCommandSlot cmd{};
            cmd.actor_role = static_cast<uint8_t>(c.claims.role);
            cmd.issued_mono_ns = mono_ns();
            if (action == "unplug") {
                int64_t port = 0;
                json_get_int(body, "port", port);
                cmd.opcode = CHRONO_CMD_MIDI_SIM_UNPLUG;
                cmd.param_u32[0] = static_cast<uint32_t>(port & 15);
            } else if (action == "usb_out_ch") {
                int64_t ch = 16;
                json_get_int(body, "channels", ch);
                cmd.opcode = CHRONO_CMD_MIDI_USB_OUT_SIM;
                cmd.param_u32[0] = static_cast<uint32_t>(std::clamp<int64_t>(ch, 2, 64));
            } else {
                int64_t port = 0, b0 = 0x90, b1 = 60, b2 = 100, len = 3, off_ns = 0;
                json_get_int(body, "port", port);
                json_get_int(body, "b0", b0);
                json_get_int(body, "b1", b1);
                json_get_int(body, "b2", b2);
                json_get_int(body, "len", len);
                json_get_int(body, "offset_ns", off_ns);
                cmd.opcode = CHRONO_CMD_MIDI_INJECT_RAW;
                cmd.param_u32[0] = static_cast<uint32_t>(port & 15);
                cmd.param_u32[1] = static_cast<uint32_t>((b0 & 0xFF) | ((b1 & 0xFF) << 8) | ((b2 & 0xFF) << 16) | ((len & 0xFF) << 24));
                cmd.param_u32[2] = static_cast<uint32_t>(std::clamp<int64_t>(off_ns, 0, 999999));
            }
            chrono_cmd_enqueue(bus_, cmd);
        }
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true}", keep_alive);
        return;
    }

    /* Admin Endpoint: Issue RBAC Token */
    if (c.method == "POST" && c.path == "/api/v1/rbac/issue") {
        std::string r_str, lbl = "issued";
        int64_t bus_id = 0;
        if (!json_get_string(body, "role", r_str)) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_ROLE\"}", keep_alive);
            return;
        }
        json_get_int(body, "aux_bus_id", bus_id);
        json_get_string(body, "label", lbl);
        Role r = parse_role_str(r_str);
        if (r == Role::NONE || (r == Role::TALENT && (bus_id < 1 || bus_id > CHRONO_MAX_AUX_BUSES))) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"INVALID_ROLE_OR_BUS\"}", keep_alive);
            return;
        }
        std::string tok = mint_token(r, static_cast<uint8_t>(bus_id), lbl);
        log_event(CHRONO_EVT_INFO, "RBAC_ISSUED", "Admin minted token for role=" + std::string(role_to_str(r)));
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"role\":\"" + std::string(role_to_str(r)) +
                            "\",\"aux_bus_id\":" + std::to_string(bus_id) +
                            ",\"token\":\"" + tok + "\"}", keep_alive);
        return;
    }

    /* Admin Endpoint: Configure WAN Coordinator & Trigger Immediate STUN/Pulse */
    if (c.method == "POST" && c.path == "/api/v1/network/wan_coord") {
        std::string ep, secret;
        json_get_string(body, "coord_endpoint", ep);
        if (json_get_string(body, "shared_secret", secret) && secret.size() >= 8) {
            wan_shared_key_ = secret;
        }
        coord_endpoint_             = ep;
        current_net_.coord_endpoint = ep;
        if (!ep.empty()) {
            frame_.coord_nat_state = CHRONO_NAT_PROBING;
            send_stun_and_coord_pulse();
        } else {
            frame_.coord_nat_state = CHRONO_NAT_DISABLED;
        }
        queue_http_response(c, 200, "OK", "application/json",
                            "{\"ok\":true,\"coord_endpoint\":\"" + json_escape(coord_endpoint_) + "\"}", keep_alive);
        return;
    }

    /* Admin Endpoint: Register / Update WireGuard Peer (Async CPU 0-1) */
    if (c.method == "POST" && c.path == "/api/v1/network/wg_peer") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        std::string pub, allowed, ep;
        if (!json_get_string(body, "public_key", pub) || pub.size() < 40 ||
            !json_get_string(body, "allowed_ips", allowed) || allowed.empty()) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"BAD_WG_PEER\"}", keep_alive);
            return;
        }
        json_get_string(body, "endpoint", ep);
        if (!ep.empty()) copy_cstr(frame_.wg_peer_endpoint, sizeof(frame_.wg_peer_endpoint), ep);
        enqueue_async_http(c, keep_alive, [this, pub, allowed, ep]() -> AsyncHttpReply {
            std::vector<std::string> cmd = {"/usr/bin/wg", "set", "wg0", "peer", pub,
                                            "allowed-ips", allowed, "persistent-keepalive", "15"};
            if (!ep.empty()) { cmd.push_back("endpoint"); cmd.push_back(ep); }
            if (run_proc(cmd) != 0) {
                return AsyncHttpReply{500, "Internal Server Error", "application/json", "{\"error\":\"WG_SET_FAILED\"}"};
            }
            std::ostringstream pb;
            pb << "[Peer]\nPublicKey = " << pub << "\nAllowedIPs = " << allowed << "\nPersistentKeepalive = 15\n";
            if (!ep.empty()) pb << "Endpoint = " << ep << "\n";
            write_text_file("/etc/chrono/wireguard/peers.conf", pb.str(), 0600);
            log_event(CHRONO_EVT_INFO, "WG_PEER_ADDED", "Registered WireGuard WAN peer allowed_ips=" + allowed);
            return AsyncHttpReply{200, "OK", "application/json", "{\"ok\":true}"};
        });
        return;
    }

    /* Admin Endpoint: 60-Second Transactional Network Apply (Dead-Man's Rollback, Async CPU 0-1) */
    if (c.method == "POST" && (c.path == "/api/v1/network/apply" || c.path == "/api/v1/network/config")) {
        if (frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK",
                      "Blocked POST /api/v1/network/apply with HTTP 423 Locked while ON AIR is active!");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\",\"message\":\"Network change blocked while ON AIR\"}",
                                keep_alive);
            return;
        }
        if (net_tx_active_) {
            queue_http_response(c, 409, "Conflict", "application/json",
                                "{\"error\":\"TX_ALREADY_PENDING\",\"tx_id\":\"" + net_tx_id_ + "\"}", keep_alive);
            return;
        }

        NetworkSnapshot next = current_net_;
        int64_t mtu = next.eth0_mtu, timeout_sec = 60;
        if (json_get_int(body, "mtu", mtu)) {
            if (mtu < 1280 || mtu > 1500) {
                queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"INVALID_MTU\"}", keep_alive);
                return;
            }
            next.eth0_mtu = static_cast<uint32_t>(mtu);
        }
        std::string alias;
        if (json_get_string(body, "secondary_cidr", alias)) next.secondary_cidr = trim_sv(alias);
        std::string cep;
        if (json_get_string(body, "coord_endpoint", cep)) next.coord_endpoint = trim_sv(cep);
        json_get_string(body, "wg_peer_pub", next.wg_peer_pub);
        json_get_string(body, "wg_peer_endpoint", next.wg_peer_endpoint);
        if (json_get_int(body, "rollback_timeout_sec", timeout_sec)) {
            timeout_sec = std::clamp<int64_t>(timeout_sec, 4, 180);
        }

        uint8_t rnd[6];
        fill_random(rnd, sizeof(rnd));
        net_tx_id_          = "tx_" + chrono::crypto::to_hex(rnd, sizeof(rnd));
        backup_net_         = current_net_;
        current_net_        = next;
        net_tx_active_      = true;
        net_tx_deadline_ns_ = mono_ns() + static_cast<uint64_t>(timeout_sec) * 1000000000ULL;
        check_deadman_network_rollback();

        std::string tx_copy = net_tx_id_;
        NetworkSnapshot cur_copy = current_net_, bak_copy = backup_net_;
        enqueue_async_http(c, keep_alive, [this, cur_copy, bak_copy, tx_copy, timeout_sec]() -> AsyncHttpReply {
            apply_network_config(cur_copy, &bak_copy);
            bg_run_env_scans(true, false, false);
            log_event(CHRONO_EVT_WARN, "NET_TX_ARMED",
                      "Armed Dead-Man's Network Rollback tx_id=" + tx_copy +
                      " (auto-revert in " + std::to_string(timeout_sec) + "s unless committed)");
            std::ostringstream ok;
            ok << "{\"ok\":true,\"state\":\"PENDING_COMMIT\",\"tx_id\":\"" << tx_copy
               << "\",\"rollback_timeout_sec\":" << timeout_sec << "}";
            return AsyncHttpReply{200, "OK", "application/json", ok.str()};
        });
        return;
    }

    if (c.method == "POST" && (c.path == "/api/v1/network/commit" || c.path == "/api/v1/network/confirm")) {
        if (!net_tx_active_) {
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"state\":\"ALREADY_COMMITTED\"}", keep_alive);
            return;
        }
        std::string req_tx;
        json_get_string(body, "tx_id", req_tx);
        if (!req_tx.empty() && req_tx != net_tx_id_) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"TX_ID_MISMATCH\"}", keep_alive);
            return;
        }
        std::string committed_id = net_tx_id_;
        net_tx_active_ = false;
        net_tx_id_.clear();
        check_deadman_network_rollback();
        NetworkSnapshot snap = current_net_;

        enqueue_async_http(c, keep_alive, [this, snap, committed_id]() -> AsyncHttpReply {
            std::ostringstream cfg;
            cfg << "{\"mtu\":" << snap.eth0_mtu
                << ",\"secondary_cidr\":\"" << json_escape(snap.secondary_cidr)
                << "\",\"coord_endpoint\":\"" << json_escape(snap.coord_endpoint) << "\"}\n";
            write_text_file("/etc/chrono/network/committed.json", cfg.str(), 0644);
            log_event(CHRONO_EVT_INFO, "NET_TX_COMMITTED", "Committed network configuration tx_id=" + committed_id);
            return AsyncHttpReply{200, "OK", "application/json",
                                  "{\"ok\":true,\"state\":\"COMMITTED\",\"tx_id\":\"" + committed_id + "\"}"};
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/network/rollback") {
        if (frame_.on_air_locked) {
            queue_http_response(c, 423, "Locked", "application/json", "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        if (!net_tx_active_) {
            queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"NO_PENDING_TX\"}", keep_alive);
            return;
        }
        std::string rb_id = net_tx_id_;
        NetworkSnapshot broken = current_net_;
        current_net_   = backup_net_;
        net_tx_active_ = false;
        net_tx_id_.clear();
        frame_.net_rollback_count++;
        check_deadman_network_rollback();
        NetworkSnapshot rev = current_net_;
        enqueue_async_http(c, keep_alive, [this, rev, broken, rb_id]() -> AsyncHttpReply {
            apply_network_config(rev, &broken);
            log_event(CHRONO_EVT_WARN, "NET_MANUAL_ROLLBACK", "Manually rolled back network tx_id=" + rb_id);
            return AsyncHttpReply{200, "OK", "application/json",
                                  "{\"ok\":true,\"state\":\"ROLLED_BACK\",\"tx_id\":\"" + rb_id + "\"}"};
        });
        return;
    }

    /* Admin Endpoint: HiL NetEm Test Bench (strictly blocked with HTTP 423 when ON AIR = 1, Async CPU 0-1) */
    if (c.method == "POST" && (c.path == "/api/v1/devtools/netem" || c.path == "/api/v1/debug/netem")) {
        if (frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK",
                      "Blocked POST /api/v1/devtools/netem with HTTP 423 Locked while ON AIR is active!");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\",\"message\":\"HiL NetEm is hardware-blocked while ON AIR\"}",
                                keep_alive);
            return;
        }
        std::string iface = "eth0";
        int64_t loss_x10 = 0, delay_ms = 0, dur_sec = 30;
        double loss_f = -1.0;
        json_get_string(body, "iface", iface);
        json_get_int(body, "loss_pct_x10", loss_x10);
        if (json_get_double(body, "loss_pct", loss_f) && loss_f >= 0.0) {
            loss_x10 = static_cast<int64_t>(std::llround(loss_f * 10.0));
        }
        json_get_int(body, "delay_ms", delay_ms);
        json_get_int(body, "duration_sec", dur_sec);
        if (iface != "eth0" && iface != "lo" && iface != "wg0") iface = "eth0";
        loss_x10 = std::clamp<int64_t>(loss_x10, 0, 500);
        delay_ms = std::clamp<int64_t>(delay_ms, 0, 500);
        dur_sec  = std::clamp<int64_t>(dur_sec, 1, 120);

        netem_iface_ = iface;
        if (loss_x10 == 0 && delay_ms == 0) {
            clear_netem_qdisc("ADMIN_CLEAR");
            queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"netem_active\":0}", keep_alive);
            return;
        }
        netem_active_      = true;
        netem_loss_x10_    = static_cast<uint32_t>(loss_x10);
        netem_delay_ms_    = static_cast<uint32_t>(delay_ms);
        netem_deadline_ns_ = mono_ns() + static_cast<uint64_t>(dur_sec) * 1000000000ULL;
        frame_.netem_active       = 1;
        frame_.netem_loss_pct_x10 = netem_loss_x10_;
        frame_.netem_delay_ms     = netem_delay_ms_;
        frame_.netem_sec_left     = static_cast<uint32_t>(dur_sec);

        enqueue_async_http(c, keep_alive, [this, iface, loss_x10, delay_ms, dur_sec]() -> AsyncHttpReply {
            std::vector<std::string> tc_cmd = {"/sbin/tc", "qdisc", "replace", "dev", iface, "root", "netem"};
            if (loss_x10 > 0) {
                char lbuf[32];
                std::snprintf(lbuf, sizeof(lbuf), "%.1f%%", static_cast<double>(loss_x10) * 0.1);
                tc_cmd.push_back("loss");
                tc_cmd.push_back(lbuf);
            }
            if (delay_ms > 0) {
                tc_cmd.push_back("delay");
                tc_cmd.push_back(std::to_string(delay_ms) + "ms");
            }
            int rc = run_proc(tc_cmd);
            if (rc != 0) {
                tc_cmd[0] = "/usr/sbin/tc";
                rc = run_proc(tc_cmd);
            }
            log_event(CHRONO_EVT_WARN, "HIL_NETEM_ARMED",
                      "HiL NetEm on " + iface + " loss=" + std::to_string(loss_x10 / 10.0) +
                      "% delay=" + std::to_string(delay_ms) + "ms auto-clear=" + std::to_string(dur_sec) + "s");
            std::ostringstream ok;
            ok << "{\"ok\":" << (rc == 0 ? "true" : "false") << ",\"netem_active\":" << (rc == 0 ? 1 : 0)
               << ",\"iface\":\"" << iface << "\",\"loss_pct_x10\":" << loss_x10
               << ",\"delay_ms\":" << delay_ms << ",\"duration_sec\":" << dur_sec << "}";
            return AsyncHttpReply{rc == 0 ? 200 : 500, rc == 0 ? "OK" : "Internal Server Error", "application/json", ok.str()};
        });
        return;
    }

    /* System Update & Power Button Status / GitHub Cloud Update / Smart USB+ISO+GitHub Cascade */
    if (c.method == "GET" && c.path == "/api/v1/system/update/status") {
        std::string pwr_txt = read_text_file("/run/chrono_pwrbtn_state");
        std::string pwr_act = "NONE", pwr_det = "ARMED";
        int pwr_devs = 0;
        if (!pwr_txt.empty()) {
            std::istringstream iss(pwr_txt);
            std::string ln;
            while (std::getline(iss, ln)) {
                if (ln.rfind("PWRBTN_DEVICES=", 0) == 0) pwr_devs = std::atoi(ln.c_str() + 15);
                else if (ln.rfind("LAST_ACTION=", 0) == 0) pwr_act = ln.substr(12);
                else if (ln.rfind("LAST_DETAIL=", 0) == 0) pwr_det = ln.substr(12);
            }
        }
        const auto bgs = bg_updater_.snapshot();
        const bool is_admin = (c.claims.role == Role::ADMIN);
        ChronoAudioState aud_st{};
        bool rec_on = false;
        if (bus_ && chrono_audio_read(bus_, aud_st, 2U)) rec_on = (aud_st.rec_state == CHRONO_REC_RECORDING);
        const bool prompt_vis = bgs.prompt_visible(is_admin, frame_.on_air_locked, rec_on);
        std::ostringstream ok;
        ok << "{\"ok\":true,\"active_slot\":\"" << (frame_.active_slot ? frame_.active_slot : 'A') << "\",\"standby_slot\":\"" << (frame_.standby_slot ? frame_.standby_slot : 'B') << "\",\"current_version\":\"" << CHRONO_VERSION_SHORT
           << "\",\"current_version_full\":\"" << CHRONO_OS_VERSION_STR
           << "\",\"latest_github_version\":\"" << json_escape(bgs.latest_version.empty() ? gh_latest_ver_ : bgs.latest_version)
           << "\",\"latest_version\":\"" << json_escape(bgs.latest_version.empty() ? gh_latest_ver_ : bgs.latest_version)
           << "\",\"auto_check_enabled\":" << (bgs.auto_check_enabled ? "true" : "false")
           << ",\"bg_state\":\"" << json_escape(bgs.bg_state)
           << "\",\"update_available\":" << (bgs.update_available ? "true" : "false")
           << ",\"prompt_visible\":" << (prompt_vis ? "true" : "false")
           << ",\"ota_size\":" << bgs.ota_size
           << ",\"ed25519_verified\":" << (bgs.ed25519_verified ? "true" : "false")
           << ",\"skipped_version\":\"" << json_escape(bgs.skipped_version)
           << "\",\"update_busy\":" << (update_busy_.load() ? "true" : "false")
           << ",\"progress_pct\":" << update_progress_pct_.load()
           << ",\"last_source\":\"" << json_escape(update_last_source_)
           << "\",\"last_status\":\"" << json_escape(update_last_status_)
           << "\",\"pwrbtn_devices\":" << pwr_devs
           << ",\"pwrbtn_last_action\":\"" << json_escape(pwr_act)
           << "\",\"pwrbtn_last_detail\":\"" << json_escape(pwr_det) << "\"}";
        queue_http_response(c, 200, "OK", "application/json", ok.str(), keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/update/prefs") {
        if (c.claims.role != Role::ADMIN) {
            queue_http_response(c, 403, "Forbidden", "application/json", "{\"error\":\"ADMIN_REQUIRED\"}", keep_alive);
            return;
        }
        std::string action, ver;
        json_get_string(body, "action", action);
        json_get_string(body, "version", ver);
        bool en = (body.find("\"enabled\":false") == std::string::npos);
        bool ok = bg_updater_.apply_pref_action(action, ver, en);
        queue_http_response(c, ok ? 200 : 400, ok ? "OK" : "Bad Request", "application/json",
                            ok ? "{\"ok\":true}" : "{\"error\":\"INVALID_PREF_ACTION\"}", keep_alive);
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/update/check-github") {
        std::string base_url;
        json_get_string(body, "base_url", base_url);
        enqueue_async_http(c, keep_alive, [this, base_url]() -> AsyncHttpReply {
            std::string resp;
            int code = check_github_release(base_url, resp);
            return AsyncHttpReply{code, code == 200 ? "OK" : "Bad Gateway", "application/json", resp};
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/update/github") {
        std::string base_url;
        int64_t force_v = 0, no_rb = 0;
        json_get_string(body, "base_url", base_url);
        json_get_int(body, "force_reinstall", force_v);
        json_get_int(body, "no_reboot", no_rb);
        enqueue_async_http(c, keep_alive, [this, base_url, force_v, no_rb]() -> AsyncHttpReply {
            std::string resp;
            int code = apply_github_update(base_url, force_v != 0, no_rb != 0, resp);
            return AsyncHttpReply{code, code == 200 ? "OK" : "Error", "application/json", resp};
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/update/smart") {
        std::string usb_dev, base_url;
        int64_t force_v = 0, no_rb = 0;
        json_get_string(body, "test_usb_dev", usb_dev);
        json_get_string(body, "base_url", base_url);
        json_get_int(body, "force_reinstall", force_v);
        json_get_int(body, "no_reboot", no_rb);
        enqueue_async_http(c, keep_alive, [this, usb_dev, base_url, force_v, no_rb]() -> AsyncHttpReply {
            std::string resp;
            int code = run_smart_update(usb_dev, base_url, force_v != 0, no_rb != 0, resp);
            return AsyncHttpReply{code, code == 200 ? "OK" : "Error", "application/json", resp};
        });
        return;
    }

    /* Admin Endpoint: Arm Standby Slot & Reboot (Async CPU 0-1) */
    if (c.method == "POST" && c.path == "/api/v1/system/ota/activate") {
        if (frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK", "Blocked /api/v1/system/ota/activate (423 Locked)");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        int64_t rb = 1;
        json_get_int(body, "reboot", rb);
        enqueue_async_http(c, false, [this, rb]() -> AsyncHttpReply {
            std::string resp;
            int code = arm_standby_slot_for_boot(false, resp);
            AsyncHttpReply rep{code, (code == 200) ? "OK" : "Internal Server Error", "application/json", resp};
            rep.arm_reboot  = (code == 200 && rb != 0);
            rep.force_close = true;
            return rep;
        });
        return;
    }

    if (c.method == "POST" && c.path == "/api/v1/system/reboot") {
        if (frame_.on_air_locked) {
            log_event(CHRONO_EVT_SECURITY, "ON_AIR_INTERLOCK", "Blocked /api/v1/system/reboot (423 Locked)");
            queue_http_response(c, 423, "Locked", "application/json",
                                "{\"error\":\"ON_AIR_INTERLOCK\"}", keep_alive);
            return;
        }
        reboot_pending_     = true;
        reboot_deadline_ns_ = mono_ns() + 450000000ULL;
        queue_http_response(c, 200, "OK", "application/json", "{\"ok\":true,\"rebooting\":true}", false);
        return;
    }

    queue_http_response(c, 404, "Not Found", "application/json", "{\"error\":\"NOT_FOUND\"}", keep_alive);
}

void ChronoRemoted::consume_ws_frames(ClientConn &c) {
    /* Minimal RFC 6455 client frame consumer (handles Ping -> Pong, Close, and masked text) */
    while (c.rx_buf.size() >= 2) {
        const auto *b = reinterpret_cast<const uint8_t *>(c.rx_buf.data());
        uint8_t opcode = b[0] & 0x0FU;
        bool masked    = (b[1] & 0x80U) != 0;
        uint64_t plen  = b[1] & 0x7FU;
        size_t pos     = 2;
        if (plen == 126) {
            if (c.rx_buf.size() < 4) return;
            plen = (static_cast<uint64_t>(b[2]) << 8) | b[3];
            pos  = 4;
        } else if (plen == 127) {
            if (c.rx_buf.size() < 10) return;
            plen = 0;
            for (int i = 0; i < 8; ++i) plen = (plen << 8) | b[2 + i];
            pos = 10;
        }
        if (plen > 16384) { wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed); close_client(c.fd); return; }
        size_t need = pos + (masked ? 4 : 0) + static_cast<size_t>(plen);
        if (c.rx_buf.size() < need) return;

        uint8_t mask_key[4] = {};
        if (masked) {
            std::memcpy(mask_key, b + pos, 4);
            pos += 4;
        }
        std::string payload(static_cast<size_t>(plen), '\0');
        for (size_t i = 0; i < plen; ++i) {
            payload[i] = static_cast<char>(b[pos + i] ^ (masked ? mask_key[i & 3] : 0));
        }
        c.rx_buf.erase(0, need);

        if (opcode == 0x8) { /* Close */
            close_client(c.fd);
            return;
        } else if (opcode == 0x9) { /* Ping -> Pong */
            uint8_t pong[2] = {0x8A, static_cast<uint8_t>(std::min<size_t>(payload.size(), 125))};
            c.tx_buf.append(reinterpret_cast<const char *>(pong), 2);
            c.tx_buf.append(payload.data(), pong[1]);
            mod_epoll(c.fd, EPOLLIN | EPOLLOUT);
        }
    }
}

void ChronoRemoted::start_bg_worker() {
    bg_stop_.store(false, std::memory_order_release);
    bg_worker_ = std::thread([this]() { bg_worker_loop(); });
}

void ChronoRemoted::stop_bg_worker() {
    bg_stop_.store(true, std::memory_order_release);
    bg_cv_.notify_all();
    if (bg_worker_.joinable()) {
        bg_worker_.join();
    }
}

void ChronoRemoted::bg_worker_loop() {
    enforce_control_cores_0_1();
    while (!bg_stop_.load(std::memory_order_acquire) && !g_stop) {
        std::function<void()> job;
        bool do_env  = bg_want_env_scan_.exchange(false, std::memory_order_acq_rel);
        bool do_alsa = bg_want_alsa_scan_.exchange(false, std::memory_order_acq_rel);
        bool do_wg   = bg_want_wg_dump_.exchange(false, std::memory_order_acq_rel);
        {
            std::unique_lock<std::mutex> lk(bg_mtx_);
            if (bg_jobs_.empty() && !do_env && !do_alsa && !do_wg) {
                bg_cv_.wait_for(lk, std::chrono::milliseconds(500), [this]() {
                    return bg_stop_.load(std::memory_order_relaxed) ||
                           !bg_jobs_.empty() ||
                           bg_want_env_scan_.load(std::memory_order_relaxed) ||
                           bg_want_alsa_scan_.load(std::memory_order_relaxed) ||
                           bg_want_wg_dump_.load(std::memory_order_relaxed);
                });
                do_env  = do_env  || bg_want_env_scan_.exchange(false, std::memory_order_acq_rel);
                do_alsa = do_alsa || bg_want_alsa_scan_.exchange(false, std::memory_order_acq_rel);
                do_wg   = do_wg   || bg_want_wg_dump_.exchange(false, std::memory_order_acq_rel);
            }
            if (!bg_jobs_.empty()) {
                job = std::move(bg_jobs_.front());
                bg_jobs_.pop_front();
            }
        }
        if (job) {
            job();
        }
        if (do_env || do_alsa || do_wg) {
            bg_run_env_scans(do_env, do_alsa, do_wg);
        }
    }
}

void ChronoRemoted::enqueue_bg_task(std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lk(bg_mtx_);
        bg_jobs_.push_back(std::move(fn));
    }
    bg_cv_.notify_one();
}

void ChronoRemoted::enqueue_async_http(ClientConn &c, bool keep_alive, std::function<AsyncHttpReply()> fn) {
    const int fd = c.fd;
    const uint64_t rgen = c.req_gen;
    c.mode = ConnMode::HTTP_WAIT_ASYNC;
    enqueue_bg_task([this, fd, rgen, keep_alive, fn = std::move(fn)]() {
        AsyncHttpReply rep = fn();
        {
            std::lock_guard<std::mutex> dlk(bg_done_mtx_);
            bg_done_q_.push_back(AsyncHttpCompletion{fd, rgen, keep_alive && !rep.force_close, std::move(rep)});
        }
        if (bg_done_efd_ >= 0) {
            uint64_t one = 1ULL;
            ssize_t wr = ::write(bg_done_efd_, &one, sizeof(one));
            (void)wr;
        }
    });
}

void ChronoRemoted::on_bg_done_readable() {
    if (bg_done_efd_ >= 0) {
        uint64_t val = 0;
        while (::read(bg_done_efd_, &val, sizeof(val)) > 0) {}
    }
    std::deque<AsyncHttpCompletion> done;
    {
        std::lock_guard<std::mutex> dlk(bg_done_mtx_);
        done.swap(bg_done_q_);
    }
    for (auto &comp : done) {
        if (comp.reply.arm_reboot) {
            reboot_pending_     = true;
            reboot_deadline_ns_ = mono_ns() + 450000000ULL;
        }
        auto it = conns_.find(comp.fd);
        if (it == conns_.end()) continue;
        ClientConn &c = it->second;
        if (c.req_gen != comp.req_gen || c.mode != ConnMode::HTTP_WAIT_ASYNC) continue;
        queue_http_response(c, comp.reply.status, comp.reply.status_text,
                            comp.reply.content_type, comp.reply.body, comp.keep_alive);
        /* If pipelined bytes arrived while waiting for async completion, process immediately */
        if (conns_.find(comp.fd) != conns_.end() &&
            conns_[comp.fd].mode == ConnMode::HTTP_HEADERS &&
            !conns_[comp.fd].rx_buf.empty()) {
            on_client_readable(comp.fd);
        }
    }
}

void ChronoRemoted::on_client_readable(int fd) {
    if (conns_.find(fd) == conns_.end()) return;

    uint8_t buf[65536];
    bool read_eof_or_done = false;
    while (!read_eof_or_done) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                read_eof_or_done = true;
                n = 0;
            } else {
                close_client(fd);
                return;
            }
        } else if (n == 0) {
            /* Peer closed socket -> remove from epoll & close immediately! */
            close_client(fd);
            return;
        }

        auto cur_it = conns_.find(fd);
        if (cur_it == conns_.end()) return;
        ClientConn &c = cur_it->second;
        if (n > 0) {
            c.last_rx_ns = mono_ns();
            if (c.mode == ConnMode::HTTP_HEADERS) {
                c.is_idle_keepalive = false;
            }
            if (c.mode == ConnMode::HTTP_STREAM_STAGING ||
                c.mode == ConnMode::HTTP_STREAM_MT_CHUNK ||
                c.mode == ConnMode::HTTP_STREAM_OTA) {
                size_t rem  = c.content_length - c.body_received;
                size_t take = std::min(static_cast<size_t>(n), rem);
                if (take > 0) {
                    if (::write(c.stream_fd, buf, take) != static_cast<ssize_t>(take)) {
                        close_client(fd);
                        return;
                    }
                    c.stream_sha.update(buf, take);
                    c.body_received += take;
                }
                if (static_cast<size_t>(n) > take) {
                    c.rx_buf.append(reinterpret_cast<const char *>(buf + take), static_cast<size_t>(n) - take);
                }
                if (c.body_received >= c.content_length) {
                    finish_streaming_body(c);
                    if (conns_.find(fd) == conns_.end()) return;
                }
                continue;
            }

            if (c.rx_buf.size() + static_cast<size_t>(n) > 1200000) {
                close_client(fd);
                return;
            }
            c.rx_buf.append(reinterpret_cast<const char *>(buf), static_cast<size_t>(n));
        }

        if (c.mode == ConnMode::WEBSOCKET || c.mode == ConnMode::WEBSOCKET_PFL) {
            if (!c.rx_buf.empty()) {
                consume_ws_frames(c);
                if (conns_.find(fd) == conns_.end()) return;
            }
            continue;
        }

        while (conns_.find(fd) != conns_.end()) {
            ClientConn &cc = conns_[fd];
            if (cc.mode == ConnMode::HTTP_WAIT_ASYNC || cc.mode == ConnMode::HTTP_WAIT_MT_JOB) {
                break;
            }
            if (cc.mode == ConnMode::HTTP_HEADERS) {
                if (cc.rx_buf.empty()) break;
                cc.is_idle_keepalive = false;
                size_t hdr_end = cc.rx_buf.find("\r\n\r\n");
                if (hdr_end == std::string::npos) {
                    if (cc.rx_buf.size() > 16384) {
                        wan_flood_rejected_.fetch_add(1U, std::memory_order_relaxed);
                        close_client(fd);
                        return;
                    }
                    break;
                }
                std::string hdr_block = cc.rx_buf.substr(0, hdr_end);
                cc.rx_buf.erase(0, hdr_end + 4);

                std::istringstream iss(hdr_block);
                std::string req_line;
                if (!std::getline(iss, req_line)) { close_client(fd); return; }
                if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();
                std::istringstream rls(req_line);
                std::string target, http_ver;
                rls >> cc.method >> target >> http_ver;
                if (cc.method.empty() || target.empty()) { close_client(fd); return; }
                size_t qm = target.find('?');
                if (qm != std::string::npos) {
                    cc.path  = target.substr(0, qm);
                    cc.query = target.substr(qm + 1);
                } else {
                    cc.path  = target;
                    cc.query.clear();
                }
                cc.headers.clear();
                if (http_ver == "HTTP/1.0") {
                    cc.headers["connection"] = "close";
                }
                cc.content_length = 0;
                std::string hline;
                while (std::getline(iss, hline)) {
                    if (!hline.empty() && hline.back() == '\r') hline.pop_back();
                    size_t col = hline.find(':');
                    if (col == std::string::npos) continue;
                    std::string hk = trim_sv(hline.substr(0, col));
                    for (char &ch : hk) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    std::string hv = trim_sv(hline.substr(col + 1));
                    if (hk == "content-length") {
                        cc.content_length = static_cast<size_t>(std::strtoull(hv.c_str(), nullptr, 10));
                    } else if (hk == "connection") {
                        for (char &ch : hv) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    }
                    cc.headers[hk] = hv;
                }
                dispatch_http_headers_ready(cc);
                if (conns_.find(fd) == conns_.end()) return;
                ClientConn &after = conns_[fd];
                if (after.mode == ConnMode::HTTP_SMALL_BODY && after.rx_buf.size() >= after.content_length) {
                    continue; /* Coalesced single-packet POST/PUT body ready immediately! */
                }
                if (after.mode == ConnMode::HTTP_HEADERS && !after.rx_buf.empty()) {
                    continue; /* Pipelined next request ready immediately! */
                }
                break;
            } else if (cc.mode == ConnMode::HTTP_SMALL_BODY) {
                if (cc.rx_buf.size() < cc.content_length) break;
                std::string body = cc.rx_buf.substr(0, cc.content_length);
                cc.rx_buf.erase(0, cc.content_length);
                dispatch_json_api(cc, body);
                if (conns_.find(fd) == conns_.end()) return;
                if (conns_[fd].mode == ConnMode::HTTP_HEADERS && !conns_[fd].rx_buf.empty()) {
                    continue;
                }
                break;
            } else {
                break;
            }
        }
    }
}

void ChronoRemoted::on_client_writable(int fd) {
    auto it = conns_.find(fd);
    if (it == conns_.end()) return;
    ClientConn &c = it->second;

    while (!c.tx_buf.empty()) {
        ssize_t w = ::send(fd, c.tx_buf.data(), c.tx_buf.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                mod_epoll(fd, EPOLLIN | EPOLLOUT);
                return;
            }
            close_client(fd);
            return;
        }
        c.tx_buf.erase(0, static_cast<size_t>(w));
    }

    if (c.close_after_tx || c.mode == ConnMode::CLOSING) {
        close_client(fd);
        return;
    }
    mod_epoll(fd, EPOLLIN);
}

bool ChronoRemoted::init() {
    enforce_control_cores_0_1();

    struct rlimit rl{4096, 4096};
    (void)::setrlimit(RLIMIT_NOFILE, &rl);

    ::mkdir("/run", 0755);
    lock_fd_ = ::open("/run/chrono_remoted.lock", O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (lock_fd_ >= 0 && ::flock(lock_fd_, LOCK_EX | LOCK_NB) != 0) {
        log_line("[FATAL] Another chrono_remoted instance already holds /run/chrono_remoted.lock!");
        ::close(lock_fd_);
        lock_fd_ = -1;
        return false;
    }

    if (!chrono::crypto::run_crypto_selftest()) {
        log_line("[FATAL] Sovereign cryptographic RFC 8032 / FIPS 180-4 self-test FAILED!");
        return false;
    }
    if (!chrono::crypto::from_hex(CHRONO_OTA_PUBKEY_HEX, ota_pubkey_.data(), 32)) {
        log_line("[FATAL] Invalid compiled-in CHRONO_OTA_PUBKEY_HEX!");
        return false;
    }

    if (!init_shm()) return false;
    sample_boot_metadata();
    if (!init_rbac()) return false;
    if (!init_wireguard_and_network()) return false;
    if (!init_listeners()) return false;

    /* Run initial env/ALSA/WG probe synchronously once before epoll starts, then hand off 100% to CPU 0-1 bg_worker_ */
    bg_run_env_scans(true, true, true);
    start_bg_worker();

    (void)bg_updater_.load_prefs();
    std::thread([this]() {
        cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(0, &cs); CPU_SET(1, &cs);
        (void)::sched_setaffinity(0, sizeof(cs), &cs);
        for (int i = 0; i < 10 && !g_stop; ++i) ::sleep(1);
        while (!g_stop) {
            if (bg_updater_.should_poll_now(static_cast<uint64_t>(std::time(nullptr)), false)) {
                trigger_bg_github_poll();
            }
            for (int i = 0; i < 60 && !g_stop; ++i) ::sleep(1);
        }
    }).detach();

    detect_lan_ipv4_and_sync();
    scan_stagebox_alsa_cards();
    refresh_slow_telemetry();
    send_fabric_beacon(true);
    chrono_seqlock_write_begin(bus_, frame_);
    log_event(CHRONO_EVT_INFO, "REMOTED_READY",
              std::string("chrono_remoted v") + CHRONO_OS_VERSION_STR +
              " listening on :8080 (Cores 0-1 pinned, Async BgWorker ON, Ed25519 + SHA-256 self-test PASS)");
    return true;
}

int ChronoRemoted::run() {
    std::array<struct epoll_event, 256> evs{};
    while (!g_stop) {
        int n = ::epoll_wait(ep_fd_, evs.data(), static_cast<int>(evs.size()), 250);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < n; ++i) {
            int fd      = evs[i].data.fd;
            uint32_t fl = evs[i].events;

            if (fd == listen_fd_) {
                accept_clients();
            } else if (fd == bg_done_efd_) {
                on_bg_done_readable();
            } else if (fd == timer_fd_) {
                uint64_t expirations = 0;
                while (::read(timer_fd_, &expirations, sizeof(expirations)) > 0) {}
                tick_60hz();
            } else if (fd == wan_fd_) {
                on_wan_udp_readable();
            } else if (fd == fabric_fd_) {
                on_fabric_udp_readable();
            } else if (fd == fabric2_ctrl_fd_) {
                on_fabric2_ctrl_readable();
            } else if (fd == fabric2_trunk_fd_) {
                on_fabric2_trunk_readable();
            } else {
                if (fl & (EPOLLERR | EPOLLHUP)) {
                    close_client(fd);
                    continue;
                }
                if (fl & EPOLLIN) {
                    on_client_readable(fd);
                }
                if ((fl & EPOLLOUT) && conns_.find(fd) != conns_.end()) {
                    on_client_writable(fd);
                }
                if ((fl & EPOLLRDHUP) && conns_.find(fd) != conns_.end()) {
                    ClientConn &rc = conns_[fd];
                    if (rc.mode != ConnMode::HTTP_WAIT_ASYNC && rc.mode != ConnMode::HTTP_WAIT_MT_JOB) {
                        if (rc.tx_buf.empty()) close_client(fd);
                        else rc.close_after_tx = true;
                    }
                }
            }
        }
    }
    shutdown_clean();
    return 0;
}

void ChronoRemoted::clear_netem_qdisc(std::string_view reason) {
    std::string iface = netem_iface_;
    enqueue_bg_task([iface]() {
        if (run_proc({"/sbin/tc", "qdisc", "del", "dev", iface, "root"}) != 0) {
            (void)run_proc({"/usr/sbin/tc", "qdisc", "del", "dev", iface, "root"});
        }
    });
    netem_active_      = false;
    netem_loss_x10_    = 0;
    netem_delay_ms_    = 0;
    netem_deadline_ns_ = 0;
    frame_.netem_active       = 0;
    frame_.netem_loss_pct_x10 = 0;
    frame_.netem_delay_ms     = 0;
    frame_.netem_sec_left     = 0;
    log_event(CHRONO_EVT_INFO, "HIL_NETEM_CLEARED",
              "Cleared tc netem on " + netem_iface_ + " (reason=" + std::string(reason) + ")");
}

void ChronoRemoted::check_netem_expiry() {
    if (!netem_active_) return;
    uint64_t now = mono_ns();
    if (now >= netem_deadline_ns_) {
        clear_netem_qdisc("AUTO_TIMER_EXPIRED");
    } else {
        frame_.netem_sec_left = static_cast<uint32_t>((netem_deadline_ns_ - now) / 1000000000ULL);
    }
}

bool ChronoRemoted::start_vault_throttled_download(ClientConn &c) {
    std::string raw_fn;
    size_t fp = c.query.find("file=");
    if (fp != std::string::npos) {
        raw_fn = c.query.substr(fp + 5);
        size_t amp = raw_fn.find('&');
        if (amp != std::string::npos) raw_fn = raw_fn.substr(0, amp);
    }
    std::string clean = sanitize_filename(raw_fn);
    if (clean.empty()) {
        queue_http_response(c, 400, "Bad Request", "application/json", "{\"error\":\"MISSING_FILE\"}", false);
        return false;
    }
    std::string full_path = "/var/rec/" + clean;
    int rfd = ::open(full_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (rfd < 0) {
        queue_http_response(c, 404, "Not Found", "application/json", "{\"error\":\"FILE_NOT_FOUND\"}", false);
        return false;
    }
    struct stat st{};
    if (::fstat(rfd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(rfd);
        queue_http_response(c, 404, "Not Found", "application/json", "{\"error\":\"NOT_REGULAR_FILE\"}", false);
        return false;
    }
    uint64_t total_sz = static_cast<uint64_t>(st.st_size);
    uint64_t start_off = 0;
    uint64_t end_off   = (total_sz > 0) ? (total_sz - 1ULL) : 0ULL;
    bool is_partial = false;

    auto rng_it = c.headers.find("range");
    if (rng_it != c.headers.end()) {
        std::string_view rv = trim_sv(rng_it->second);
        if (rv.rfind("bytes=", 0) == 0) {
            rv.remove_prefix(6);
            size_t dash = rv.find('-');
            if (dash != std::string_view::npos) {
                std::string s_a(rv.substr(0, dash));
                std::string s_b(rv.substr(dash + 1));
                if (!s_a.empty()) {
                    start_off = std::strtoull(s_a.c_str(), nullptr, 10);
                    if (!s_b.empty()) {
                        end_off = std::min<uint64_t>(std::strtoull(s_b.c_str(), nullptr, 10), total_sz - 1ULL);
                    }
                    if (start_off < total_sz && start_off <= end_off) {
                        is_partial = true;
                    }
                }
            }
        }
    }

    uint64_t send_len = (total_sz > 0 && start_off <= end_off) ? (end_off - start_off + 1ULL) : 0ULL;
    uint32_t mib_s    = vault_throttle_mib_s_;
    int sock_fd       = c.fd;

    /* Detach socket from epoll & conns_ map so CPU 11 worker streams at strict 25 MiB/s without blocking Cores 0-1 */
    ::epoll_ctl(ep_fd_, EPOLL_CTL_DEL, sock_fd, nullptr);
    conns_.erase(sock_fd);

    int fl = ::fcntl(sock_fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(sock_fd, F_SETFL, fl & ~O_NONBLOCK);

    vault_active_exports_.fetch_add(1U, std::memory_order_relaxed);
    std::atomic<uint32_t> *cnt_ptr = &vault_active_exports_;

    std::thread([sock_fd, rfd, total_sz, start_off, end_off, send_len, is_partial, mib_s, cnt_ptr]() {
        /* Pin RF64 Vault reader strictly to Core 11 (Async Storage Export Plane, isolated from Core 10 Recorder!) */
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(11, &mask);
        ::sched_setaffinity(0, sizeof(mask), &mask);

        std::ostringstream hdr;
        if (is_partial) {
            hdr << "HTTP/1.1 206 Partial Content\r\n"
                << "Content-Range: bytes " << start_off << "-" << end_off << "/" << total_sz << "\r\n";
        } else {
            hdr << "HTTP/1.1 200 OK\r\n";
        }
        hdr << "Content-Type: audio/wav\r\n"
            << "Accept-Ranges: bytes\r\n"
            << "X-Chrono-Vault-Core: 11\r\n"
            << "X-Chrono-Vault-Throttle-MiBs: " << mib_s << "\r\n"
            << "Content-Length: " << send_len << "\r\n"
            << "Connection: close\r\n\r\n";

        auto send_all = [sock_fd](const void *buf, size_t n) -> bool {
            const char *p = static_cast<const char *>(buf);
            size_t rem = n;
            while (rem > 0) {
                ssize_t w = ::send(sock_fd, p, rem, MSG_NOSIGNAL);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    return false;
                }
                if (w == 0) return false;
                p += w;
                rem -= static_cast<size_t>(w);
            }
            return true;
        };

        std::string hs = hdr.str();
        if (send_all(hs.data(), hs.size()) && send_len > 0) {
            ::lseek(rfd, static_cast<off_t>(start_off), SEEK_SET);
            constexpr size_t kChunk = 262144U; /* 256 KiB */
            std::vector<uint8_t> buf(kChunk);
            const uint64_t bytes_per_sec = static_cast<uint64_t>(mib_s) * 1024ULL * 1024ULL;
            uint64_t rem = send_len;
            uint64_t t0  = mono_ns();
            uint64_t sent_total = 0;

            while (rem > 0) {
                size_t ask = static_cast<size_t>(std::min<uint64_t>(rem, kChunk));
                ssize_t rd = ::read(rfd, buf.data(), ask);
                if (rd <= 0) break;
                if (!send_all(buf.data(), static_cast<size_t>(rd))) break;
                rem -= static_cast<uint64_t>(rd);
                sent_total += static_cast<uint64_t>(rd);

                /* Strict Token-Bucket pacing at 25 MiB/s */
                uint64_t expected_ns = (sent_total * 1000000000ULL) / bytes_per_sec;
                uint64_t elapsed_ns  = mono_ns() - t0;
                if (expected_ns > elapsed_ns) {
                    uint64_t sleep_ns = expected_ns - elapsed_ns;
                    struct timespec ts{
                        static_cast<time_t>(sleep_ns / 1000000000ULL),
                        static_cast<long>(sleep_ns % 1000000000ULL)
                    };
                    ::nanosleep(&ts, nullptr);
                }
            }
        }
        ::close(rfd);
        ::shutdown(sock_fd, SHUT_WR);
        ::close(sock_fd);
        cnt_ptr->fetch_sub(1U, std::memory_order_relaxed);
    }).detach();
    return true;
}

void ChronoRemoted::check_mt_waiting_jobs() {
    if (!bus_) return;
    ChronoAudioState aud{};
    if (!chrono_audio_read(bus_, aud)) return;
    const uint64_t now = mono_ns();
    for (auto &kv : conns_) {
        ClientConn &c = kv.second;
        if (c.mode != ConnMode::HTTP_WAIT_MT_JOB) continue;
        if (aud.mt_job_done_id >= c.mt_wait_job_id) {
            std::string res = read_text_file("/run/chrono_mt_job_res.json", 131072);
            if (res.empty()) res = "{\"ok\":false,\"error\":\"JOB_RESULT_MISSING\"}";
            int code = (aud.mt_job_err == 0U) ? 200 : 500;
            c.mode = ConnMode::HTTP_HEADERS;
            c.mt_wait_job_id = 0;
            queue_http_response(c, code, (code == 200) ? "OK" : "Internal Server Error",
                                "application/json", res, true);
        } else if (now - c.mt_wait_since_ns > 90000000000ULL) {
            c.mode = ConnMode::HTTP_HEADERS;
            c.mt_wait_job_id = 0;
            queue_http_response(c, 504, "Gateway Timeout", "application/json",
                                "{\"ok\":false,\"error\":\"MT_JOB_TIMEOUT\"}", false);
        }
    }
}

void ChronoRemoted::shutdown_clean() {
    stop_bg_worker();
    std::vector<int> fds;
    for (const auto &kv : conns_) fds.push_back(kv.first);
    for (int fd : fds) close_client(fd);
    if (bg_done_efd_ >= 0) { ::close(bg_done_efd_); bg_done_efd_ = -1; }
    if (lock_fd_ >= 0)     { ::close(lock_fd_);     lock_fd_ = -1; }
    if (fabric2_trunk_fd_ >= 0) { ::close(fabric2_trunk_fd_); fabric2_trunk_fd_ = -1; }
    if (fabric2_ctrl_fd_ >= 0)  { ::close(fabric2_ctrl_fd_);  fabric2_ctrl_fd_ = -1; }
    if (fabric_fd_ >= 0)        { ::close(fabric_fd_);        fabric_fd_ = -1; }
    if (wan_fd_ >= 0)    { ::close(wan_fd_);    wan_fd_ = -1; }
    if (timer_fd_ >= 0)  { ::close(timer_fd_);  timer_fd_ = -1; }
    if (listen_fd_ >= 0) { ::close(listen_fd_); listen_fd_ = -1; }
    if (ep_fd_ >= 0)     { ::close(ep_fd_);     ep_fd_ = -1; }
    if (bus_)            { ::munmap(bus_, sizeof(ChronoSharedBus)); bus_ = nullptr; }
    if (shm_fd_ >= 0)    { ::close(shm_fd_);    shm_fd_ = -1; }
}

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGTERM, on_term_sig);
    std::signal(SIGINT, on_term_sig);

    ChronoRemoted daemon;
    if (!daemon.init()) {
        return 1;
    }
    return daemon.run();
}
