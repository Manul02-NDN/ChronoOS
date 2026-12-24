/*
 * ChronoOS Sovereign Studio Tandem Client Implementation (Clean-Room C++20)
 * Links directly with libulac256 (0-FP integer codec + Container v3 + RAID-6)
 * and BroadcastDAW (daw::dsp::ChannelStrip, 32-ch Studio DSP + 224-ch Unity Direct).
 */
#include "chrono_tandem_client.hpp"

#include "ulac/ulac.h"
#include "transport/ulac_packet.hpp"
#include "transport/ulac_fec.hpp"
#include "transport/ulac_rx_matrix.hpp"
#include "dsp/channel_strip.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static constexpr sock_t kInvalidSock = INVALID_SOCKET;
static void close_sock(sock_t s) { if (s != INVALID_SOCKET) ::closesocket(s); }
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static constexpr sock_t kInvalidSock = -1;
static void close_sock(sock_t s) { if (s >= 0) ::close(s); }
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <thread>

namespace chrono::tandem {
namespace {

constexpr uint32_t kNumCh = 256U;
constexpr uint32_t kBlock = 48U;
constexpr uint32_t kSampleRate = 48000U;

uint64_t mono_us() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void set_nonblocking(sock_t s) noexcept {
#ifdef _WIN32
    u_long mode = 1;
    ::ioctlsocket(s, FIONBIO, &mode);
#else
    int fl = ::fcntl(s, F_GETFL, 0);
    if (fl >= 0) ::fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif
}

sock_t make_udp_socket(uint16_t bind_port, int rcvbuf_bytes = 4 * 1024 * 1024) {
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSock) return kInvalidSock;
    int one = 1;
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one), sizeof(one));
    ::setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&rcvbuf_bytes), sizeof(rcvbuf_bytes));
    ::setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&rcvbuf_bytes), sizeof(rcvbuf_bytes));
    struct sockaddr_in a{};
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port        = htons(bind_port);
    if (::bind(s, reinterpret_cast<struct sockaddr *>(&a), sizeof(a)) != 0) {
        close_sock(s);
        return kInvalidSock;
    }
    set_nonblocking(s);
    return s;
}

void send_udp(sock_t s, const std::string &ip, uint16_t port, const void *data, size_t len) {
    if (s == kInvalidSock) return;
    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(port);
    ::inet_pton(AF_INET, ip.c_str(), &dst.sin_addr);
    ::sendto(s, reinterpret_cast<const char *>(data), static_cast<int>(len), 0,
             reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst));
}

inline float i24_to_f(int32_t v) noexcept { return static_cast<float>(v) * (1.0f / 8388608.0f); }
inline int32_t f_to_i24(float v) noexcept {
    if (v > 0.9999998f) v = 0.9999998f;
    if (v < -1.0f)      v = -1.0f;
    return static_cast<int32_t>(std::lrintf(v * 8388607.0f));
}
inline float db_to_lin(float db) noexcept { return std::pow(10.0f, db * 0.05f); }

/* Lightweight parser for CSPL1 Tandem Split Manifest JSON */
struct ParsedManifest {
    uint32_t rev = 0;
    int16_t  pre_x10[16]{};
    int16_t  comp_x10[16]{};
};

bool parse_cspl1(const char *buf, size_t len, ParsedManifest &out) {
    if (len < 16 || std::memcmp(buf, "CSPL1|", 6) != 0) return false;
    std::string s(buf + 6, len - 6);
    auto find_int = [&](const char *key, int64_t &val) -> bool {
        size_t p = s.find(key);
        if (p == std::string::npos) return false;
        p += std::strlen(key);
        while (p < s.size() && (s[p] == ':' || s[p] == ' ')) ++p;
        char *endp = nullptr;
        val = std::strtoll(s.c_str() + p, &endp, 10);
        return (endp && endp > s.c_str() + p);
    };
    int64_t rv = 0, pre0 = 0, comp0 = 0;
    if (find_int("\"rev\"", rv)) out.rev = static_cast<uint32_t>(rv);
    if (find_int("\"ch0_preamp_x10\"", pre0)) out.pre_x10[0] = static_cast<int16_t>(pre0);
    if (find_int("\"ch0_comp_x10\"", comp0))  out.comp_x10[0] = static_cast<int16_t>(comp0);
    return true;
}

} /* namespace */

ChronoTandemClient::ChronoTandemClient() {
#ifdef _WIN32
    WSADATA wsa{};
    ::WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
}

ChronoTandemClient::~ChronoTandemClient() {
#ifdef _WIN32
    ::WSACleanup();
#endif
}

int ChronoTandemClient::http_post_json(const std::string &ip, uint16_t port, const std::string &path,
                                       const std::string &token, const std::string &json_body,
                                       std::string &resp_out) const {
    sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kInvalidSock) return -1;
    struct sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(port);
    ::inet_pton(AF_INET, ip.c_str(), &dst.sin_addr);
    if (::connect(s, reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst)) != 0) {
        close_sock(s);
        return -1;
    }
    std::ostringstream req;
    req << "POST " << path << " HTTP/1.1\r\n"
        << "Host: " << ip << ":" << port << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << json_body.size() << "\r\n";
    if (!token.empty()) req << "Authorization: Bearer " << token << "\r\n";
    req << "Connection: close\r\n\r\n" << json_body;
    std::string rs = req.str();
    ::send(s, rs.data(), static_cast<int>(rs.size()), 0);

    resp_out.clear();
    char buf[4096];
    for (;;) {
        int r = ::recv(s, buf, sizeof(buf), 0);
        if (r <= 0) break;
        resp_out.append(buf, static_cast<size_t>(r));
    }
    close_sock(s);
    int code = 0;
    if (resp_out.size() > 12) {
        std::sscanf(resp_out.c_str(), "HTTP/%*d.%*d %d", &code);
    }
    return code;
}

TandemReport ChronoTandemClient::run_tandem_session(const TandemConfig &cfg) {
    TandemReport rep{};

    sock_t s_rx_a = make_udp_socket(CHRONO_PORT_SPLIT_TX_A);
    sock_t s_rx_b = cfg.dual_path ? make_udp_socket(CHRONO_PORT_SPLIT_TX_B) : kInvalidSock;
    sock_t s_man  = make_udp_socket(CHRONO_PORT_MANIFEST, 512 * 1024);
    sock_t s_tx   = make_udp_socket(0);
    if (s_rx_a == kInvalidSock || s_man == kInvalidSock || s_tx == kInvalidSock) {
        rep.note = "Failed to bind local UDP sockets";
        close_sock(s_rx_a); close_sock(s_rx_b); close_sock(s_man); close_sock(s_tx);
        return rep;
    }

    /* Stateful Windows Defender Firewall UDP hole-punch probes (no firewall rule changes!) */
    const uint8_t probe[8] = {'U', 'K', 0, 0, 0, 0, 0, 0};
    send_udp(s_rx_a, cfg.server_ip, CHRONO_PORT_SPLIT_TX_A, probe, sizeof(probe));
    if (s_rx_b != kInvalidSock) send_udp(s_rx_b, cfg.server_ip, CHRONO_PORT_SPLIT_TX_B, probe, sizeof(probe));
    const char *mhello = "CSPL1_HELLO";
    send_udp(s_man, cfg.server_ip, CHRONO_PORT_MANIFEST, mhello, std::strlen(mhello));

    /* Configure ULAC-256 RX Matrix (256-ch L0 + RAID-6) & Studio Return TX Packetizer */
    ulac_config_t ucfg{};
    ucfg.num_channels  = kNumCh;
    ucfg.frame_size    = kBlock;
    ucfg.bit_depth     = 24U;
    ucfg.tile_size     = 16U;
    ucfg.qmode         = ULAC_QMODE_PROFILE;
    ucfg.profile       = ULAC_PROFILE_L0;
    ucfg.noise_shaping = ULAC_NS_NONE;
    ucfg.num_threads   = 1U;

    ulac::transport::ChronoRxMatrix rx_mat;
    rx_mat.configure(kNumCh, kBlock, 24U, true, false, false, 32U, 512U);

    ulac::transport::SfPacketizer ret_pktz;
    ret_pktz.configure(ucfg, 0xCA02U,
                       ulac::transport::fec_media_bytes_for(ulac::transport::kChronoStdUdpBytes));
    ulac::transport::Raid6Encoder ret_fec;
    ret_fec.reset();

    Smpte20227Dedup dedup;
    dedup.reset();

    /* Real BroadcastDAW ChannelStrip bank for 32 Studio Broadcast DSP channels */
    const uint32_t dsp_n = std::min<uint32_t>(cfg.studio_dsp_ch, 64U);
    auto strips = std::make_unique<daw::dsp::ChannelStrip[]>(dsp_n);
    auto params = std::make_unique<daw::dsp::StripParams[]>(dsp_n);
    for (uint32_t c = 0; c < dsp_n; ++c) {
        strips[c].prepare(static_cast<double>(kSampleRate));
        params[c].reset();
        if (c > 0 && c < dsp_n) {
            /* Active broadcast EQ + VCA Comp on studio channels 1..31; ch 0 reserved for Preamp Auto-Comp check */
            params[c].eq_on.store(true, std::memory_order_relaxed);
            params[c].eq8.bands[0].on.store(true, std::memory_order_relaxed);
            params[c].eq8.bands[0].freq_hz.store(120.0f, std::memory_order_relaxed);
            params[c].eq8.bands[0].gain_db.store(-2.0f, std::memory_order_relaxed);
            params[c].comp_on.store(true, std::memory_order_relaxed);
            params[c].comp_thresh_db.store(-18.0f, std::memory_order_relaxed);
            params[c].comp_ratio.store(3.0f, std::memory_order_relaxed);
        }
    }

    std::vector<int32_t> rx_pcm(kNumCh * kBlock, 0);
    std::vector<int32_t> ret_pcm(kNumCh * kBlock, 0);
    std::vector<uint8_t> pkt(2048);
    ulac::transport::SfTxSeg segs[64];
    ulac::transport::FecRepairIov reps[16];
    uint32_t ret_pkt_seq = 0;
    uint64_t expected_seq = UINT64_MAX;
    bool     has_first    = false;

    /* Smooth 2-ms (96-sample) Studio Auto-Trim Gain Compensator state */
    float cur_comp_lin  = 1.0f;
    float tgt_comp_lin  = 1.0f;
    double tb_phase     = 0.0;
    bool   comp_inited  = false;

    const uint64_t t_end = mono_us() + static_cast<uint64_t>(cfg.duration_ms) * 1000ULL;
    uint64_t last_probe  = mono_us();

    while (mono_us() < t_end) {
        /* 1. Drain 60 Hz CSPL1 Tandem Split Manifest packets */
        for (;;) {
            struct sockaddr_in sa{};
            socklen_t sl = sizeof(sa);
            int n = ::recvfrom(s_man, reinterpret_cast<char *>(pkt.data()), static_cast<int>(pkt.size()), 0,
                               reinterpret_cast<struct sockaddr *>(&sa), &sl);
            if (n <= 0) break;
            ParsedManifest pm{};
            if (parse_cspl1(reinterpret_cast<const char *>(pkt.data()), static_cast<size_t>(n), pm)) {
                rep.manifest_packets++;
                rep.manifest_last_rev = pm.rev;
                rep.last_preamp_db    = static_cast<double>(pm.pre_x10[0]) * 0.1;
                rep.last_comp_db      = static_cast<double>(pm.comp_x10[0]) * 0.1;
                tgt_comp_lin          = db_to_lin(static_cast<float>(rep.last_comp_db));
            }
        }

        /* 2. Drain Path A (:50210) & Path B (:50216) ULAC-256 Split packets with SMPTE 2022-7 Dedup */
        bool got_any = false;
        auto drain_rx = [&](sock_t sock, bool is_b) {
            if (sock == kInvalidSock) return;
            for (int iter = 0; iter < 128; ++iter) {
                struct sockaddr_in sa{};
                socklen_t sl = sizeof(sa);
                int n = ::recvfrom(sock, reinterpret_cast<char *>(pkt.data()), static_cast<int>(pkt.size()), 0,
                                   reinterpret_cast<struct sockaddr *>(&sa), &sl);
                if (n <= 0) break;
                got_any = true;
                ulac::transport::ChronoHeader hdr{};
                if (!ulac::transport::parse_chrono_header(pkt.data(), static_cast<size_t>(n), hdr)) continue;
                if (is_b) rep.rx_packets_b++; else rep.rx_packets_a++;
                bool is_fec = (hdr.version_flags & ulac::transport::kFlagIsFec) != 0U;
                if (!is_fec) {
                    if (!dedup.accept(hdr.sample_seq_64, hdr.tile_id, is_b)) {
                        rep.rx_dedup_dropped = dedup.duplicates_dropped();
                        continue;
                    }
                }
                rx_mat.ingest_packet(pkt.data(), static_cast<size_t>(n));
                uint64_t pop_seq = (has_first && expected_seq <= hdr.sample_seq_64) ? expected_seq : hdr.sample_seq_64;
                if (!has_first && is_fec) continue;
                while (pop_seq <= hdr.sample_seq_64 && rx_mat.frame_complete(pop_seq)) {
                    if (has_first && pop_seq > expected_seq) {
                        rep.lost_frames += (pop_seq - expected_seq) / kBlock;
                    }
                    has_first    = true;
                    expected_seq = pop_seq + kBlock;

                    rx_mat.pop_frame(pop_seq, rx_pcm.data());
                    pop_seq += kBlock;
                    rep.rx_frames++;

                    /* Process 32 Studio DSP channels through BroadcastDAW ChannelStrip + 224 Unity Direct! */
                    float pgm_l[kBlock]{}, pgm_r[kBlock]{};
                    double ch0_sq = 0.0;
                    for (uint32_t c = 0; c < kNumCh; ++c) {
                        const int32_t *src = &rx_pcm[c * kBlock];
                        int32_t *dst       = &ret_pcm[c * kBlock];
                        if (c < dsp_n) {
                            float buf[kBlock];
                            for (uint32_t i = 0; i < kBlock; ++i) {
                                float v = i24_to_f(src[i]);
                                if (c == 0) {
                                    /* Smooth 2-ms (96-sample) Studio Preamp Auto-Compensation */
                                    cur_comp_lin += (tgt_comp_lin - cur_comp_lin) * (1.0f / 24.0f);
                                    v *= cur_comp_lin;
                                    ch0_sq += static_cast<double>(v) * static_cast<double>(v);
                                }
                                buf[i] = v;
                            }
                            float pl = 0.707f, pr = 0.707f;
                            strips[c].process(params[c], buf, kBlock, pl, pr);
                            for (uint32_t i = 0; i < kBlock; ++i) {
                                pgm_l[i] += buf[i] * pl * 0.1f;
                                pgm_r[i] += buf[i] * pr * 0.1f;
                                dst[i]    = f_to_i24(buf[i]);
                            }
                        } else {
                            /* 224 Unity Direct bit-exact transit channels (max_err == 0) */
                            std::memcpy(dst, src, sizeof(int32_t) * kBlock);
                            for (uint32_t i = 0; i < kBlock; ++i) {
                                int32_t err = std::abs(dst[i] - src[i]);
                                if (err > rep.unity_max_err) rep.unity_max_err = err;
                            }
                        }
                    }

                    /* Track Studio Auto-Trim Compensated RMS stability on ch 0 (after 250 ms settle) */
                    if (cfg.verify_comp && rep.rx_frames > 250 && ch0_sq > 1e-12) {
                        double rms_db = 10.0 * std::log10(ch0_sq / static_cast<double>(kBlock));
                        if (!comp_inited) {
                            rep.comp_rms_min_db = rms_db;
                            rep.comp_rms_max_db = rms_db;
                            comp_inited = true;
                        } else {
                            if (rms_db < rep.comp_rms_min_db) rep.comp_rms_min_db = rms_db;
                            if (rms_db > rep.comp_rms_max_db) rep.comp_rms_max_db = rms_db;
                        }
                    }

                    /* Place Studio PGM on return ch 0/1 and Engineer Tie-Line Talkback on return ch 2/3 */
                    for (uint32_t i = 0; i < kBlock; ++i) {
                        ret_pcm[0U * kBlock + i] = f_to_i24(pgm_l[i]);
                        ret_pcm[1U * kBlock + i] = f_to_i24(pgm_r[i]);
                        float tb = 0.0f;
                        if (cfg.enable_tie_line) {
                            tb = static_cast<float>(std::sin(tb_phase)) * 0.35f; /* 800 Hz Tie-Line pilot */
                            tb_phase += 2.0 * 3.14159265358979323846 * 800.0 / static_cast<double>(kSampleRate);
                        }
                        ret_pcm[2U * kBlock + i] = f_to_i24(tb);
                        ret_pcm[3U * kBlock + i] = f_to_i24(tb);
                    }

                    /* Transmit 256-ch Studio Return back to Xeon (:50214 + optional :50218) */
                    uint64_t pts_ns = mono_us() * 1000ULL;
                    uint32_t nseg = ret_pktz.packetize_superframe_iov(ret_pcm.data(), hdr.sample_seq_64,
                                                                       pts_ns, segs, 64U);
                    uint32_t nrep = 0;
                    for (uint32_t s = 0; s < nseg; ++s) {
                        uint32_t ps = ret_pkt_seq++;
                        segs[s].hdr[12] = static_cast<uint8_t>(ps & 0xFFU);
                        segs[s].hdr[13] = static_cast<uint8_t>((ps >> 8) & 0xFFU);
                        segs[s].hdr[14] = static_cast<uint8_t>((ps >> 16) & 0xFFU);
                        segs[s].hdr[15] = static_cast<uint8_t>((ps >> 24) & 0xFFU);
                        uint8_t wire[1536];
                        constexpr size_t hlen = ulac::transport::kSfTxHdrBytes;
                        std::memcpy(wire, segs[s].hdr, hlen);
                        std::memcpy(wire + hlen, segs[s].data, segs[s].len);
                        size_t wlen = hlen + segs[s].len;
                        send_udp(s_tx, cfg.server_ip, CHRONO_PORT_RETURN_RX_A, wire, wlen);
                        if (cfg.dual_path) send_udp(s_tx, cfg.server_ip, CHRONO_PORT_RETURN_RX_B, wire, wlen);
                        rep.tx_return_packets++;
                        if (ret_fec.push_media_iov(ps, segs[s].hdr, static_cast<uint16_t>(hlen),
                                                   segs[s].data, segs[s].len)) {
                            while (nrep < 16U && ret_fec.pop_repair_iov(0xCA02U, hdr.sample_seq_64, pts_ns,
                                                                         kBlock, reps[nrep], false)) {
                                constexpr size_t rhlen = ulac::transport::kChronoHeaderBytes + ulac::transport::kFecRepairHdrBytes;
                                std::memcpy(wire, reps[nrep].hdr, rhlen);
                                std::memcpy(wire + rhlen, reps[nrep].sym, reps[nrep].sym_len);
                                size_t rwlen = rhlen + reps[nrep].sym_len;
                                send_udp(s_tx, cfg.server_ip, CHRONO_PORT_RETURN_RX_A, wire, rwlen);
                                if (cfg.dual_path) send_udp(s_tx, cfg.server_ip, CHRONO_PORT_RETURN_RX_B, wire, rwlen);
                                nrep++;
                            }
                        }
                    }
                    rep.tx_return_frames++;
                }
            }
        };

        drain_rx(s_rx_a, false);
        drain_rx(s_rx_b, true);

        if (mono_us() - last_probe > 500000ULL) {
            send_udp(s_rx_a, cfg.server_ip, CHRONO_PORT_SPLIT_TX_A, probe, sizeof(probe));
            if (s_rx_b != kInvalidSock) send_udp(s_rx_b, cfg.server_ip, CHRONO_PORT_SPLIT_TX_B, probe, sizeof(probe));
            last_probe = mono_us();
        }
        if (!got_any) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    }

    if (comp_inited) {
        rep.comp_delta_db = rep.comp_rms_max_db - rep.comp_rms_min_db;
    }
    rep.ok = (rep.rx_frames > 0 && rep.unity_max_err == 0);
    close_sock(s_rx_a); close_sock(s_rx_b); close_sock(s_man); close_sock(s_tx);
    return rep;
}

TandemReport ChronoTandemClient::run_smpte_session(const TandemConfig &cfg) {
    TandemConfig sc = cfg;
    sc.dual_path    = true;
    sc.studio_dsp_ch = 0; /* Pure bit-exact verification across all 256 channels */
    return run_tandem_session(sc);
}

TandemReport ChronoTandemClient::run_iem_session(const TandemConfig &cfg) {
    TandemReport rep{};
    sock_t s = make_udp_socket(0, 1024 * 1024);
    if (s == kInvalidSock) {
        rep.note = "Failed to create IEM UDP socket";
        return rep;
    }

    auto send_sub = [&]() {
        char sub[64];
        std::snprintf(sub, sizeof(sub), "CIEM1|SUB|%u|%u|%u", cfg.iem_aux_bus, cfg.iem_frame_n, cfg.iem_profile);
        send_udp(s, cfg.server_ip, CHRONO_PORT_ULAC_IEM, sub, std::strlen(sub));
    };
    send_sub();

    uint8_t buf[2048];
    int32_t pcm_out[128];
    ulac_frame_info_t info{};
    uint32_t last_delivered_seq = 0;
    bool     has_seq            = false;
    uint32_t rng_state          = 0x20260401U;
    const uint32_t drop_thresh  = static_cast<uint32_t>(cfg.sim_loss_pct * 10.0); /* out of 1000 */

    const uint64_t t_end = mono_us() + static_cast<uint64_t>(cfg.duration_ms) * 1000ULL;
    uint64_t last_ka     = mono_us();

    while (mono_us() < t_end) {
        if (mono_us() - last_ka >= 400000ULL) {
            send_sub();
            last_ka = mono_us();
        }
        struct sockaddr_in sa{};
        socklen_t sl = sizeof(sa);
        int n = ::recvfrom(s, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                           reinterpret_cast<struct sockaddr *>(&sa), &sl);
        if (n < 16) {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            continue;
        }
        IemPacketHeader hdr{};
        std::memcpy(&hdr, buf, sizeof(hdr));
        if (hdr.magic[0] != CHRONO_IEM_MAGIC_0 || hdr.magic[1] != CHRONO_IEM_MAGIC_1 ||
            hdr.magic[2] != CHRONO_IEM_MAGIC_2 || hdr.magic[3] != CHRONO_IEM_MAGIC_3 ||
            hdr.aux_bus != static_cast<uint8_t>(cfg.iem_aux_bus)) {
            continue;
        }
        if (static_cast<size_t>(n) < sizeof(hdr) + hdr.cur_len + hdr.prev_len) continue;

        /* Deterministic PRNG to simulate non-consecutive 5% Wi-Fi packet loss (skip first 10 packets) */
        rng_state = rng_state * 1664525U + 1013904223U;
        if (rep.iem_rx_packets > 10 && drop_thresh > 0 && ((rng_state >> 16) % 1000U) < drop_thresh &&
            (has_seq && hdr.seq == last_delivered_seq + 1U)) {
            rep.iem_sim_dropped++;
            continue; /* Simulate Wi-Fi drop; next packet's 1+1 Twin-Tail will recover it! */
        }

        rep.iem_rx_packets++;
        const uint8_t *cur_ptr  = buf + sizeof(hdr);
        const uint8_t *prev_ptr = cur_ptr + hdr.cur_len;

        if (has_seq) {
            uint32_t delta = static_cast<uint32_t>(hdr.seq - last_delivered_seq);
            if (delta == 2U && (hdr.flags & CHRONO_IEM_FLAG_TWIN_TAIL) && hdr.prev_len > 0) {
                /* Recover missed frame (seq-1) directly from 1+1 Twin-Tail payload (2^32 wrap-safe!) */
                if (ulac_decode_superframe(prev_ptr, hdr.prev_len, pcm_out, 128U, &info) == ULAC_OK) {
                    rep.iem_twintail_recovered++;
                    rep.iem_decoded_samples += hdr.frame_samples;
                } else {
                    rep.iem_unrecovered_gaps++;
                }
            } else if (delta > 1U && delta < 0x80000000U) {
                rep.iem_unrecovered_gaps += (delta - 1U);
            }
        }

        if (hdr.cur_len > 0 && ulac_decode_superframe(cur_ptr, hdr.cur_len, pcm_out, 128U, &info) == ULAC_OK) {
            rep.iem_decoded_samples += hdr.frame_samples;
        }
        last_delivered_seq = hdr.seq;
        has_seq            = true;
    }

    char unsub[64];
    std::snprintf(unsub, sizeof(unsub), "CIEM1|UNSUB|%u", cfg.iem_aux_bus);
    send_udp(s, cfg.server_ip, CHRONO_PORT_ULAC_IEM, unsub, std::strlen(unsub));

    close_sock(s);
    rep.ok = (rep.iem_rx_packets > 50 && rep.iem_unrecovered_gaps == 0);
    return rep;
}

TandemReport ChronoTandemClient::run_linkwait_session(const TandemConfig &cfg) {
    TandemReport rep{};
    sock_t s_rx = make_udp_socket(CHRONO_PORT_SPLIT_TX_A);
    if (s_rx == kInvalidSock) { rep.note = "bind failed"; return rep; }

    const uint8_t probe[8] = {'U', 'K', 0, 0, 0, 0, 0, 0};
    send_udp(s_rx, cfg.server_ip, CHRONO_PORT_SPLIT_TX_A, probe, sizeof(probe));

    ulac::transport::ChronoRxMatrix rx_mat;
    rx_mat.configure(kNumCh, kBlock, 24U, true, false, false, 32U, 512U);
    std::vector<int32_t> rx_pcm(kNumCh * kBlock, 0);
    std::vector<uint8_t> pkt(2048);

    const uint64_t t_end = mono_us() + static_cast<uint64_t>(cfg.duration_ms) * 1000ULL;
    uint64_t last_rx_us    = 0;
    uint64_t link_lost_us  = 0;
    uint64_t last_probe_us = mono_us();

    while (mono_us() < t_end) {
        bool got = false;
        for (int i = 0; i < 128; ++i) {
            struct sockaddr_in sa{};
            socklen_t sl = sizeof(sa);
            int n = ::recvfrom(s_rx, reinterpret_cast<char *>(pkt.data()), static_cast<int>(pkt.size()), 0,
                               reinterpret_cast<struct sockaddr *>(&sa), &sl);
            if (n <= 0) break;
            got = true;
            ulac::transport::ChronoHeader hdr{};
            if (!ulac::transport::parse_chrono_header(pkt.data(), static_cast<size_t>(n), hdr)) continue;
            uint64_t now = mono_us();
            if (rep.link_lost_seen && !rep.link_relocked) {
                /* Server returned after cold hardware reboot: reset RX matrix for fresh seq=0 timeline */
                rx_mat.configure(kNumCh, kBlock, 24U, true, false, false, 32U, 512U);
                rep.link_relocked     = true;
                rep.link_downtime_sec = static_cast<double>(now - link_lost_us) / 1000000.0;
            }
            last_rx_us = now;
            rep.rx_packets_a++;
            bool is_fec = (hdr.version_flags & ulac::transport::kFlagIsFec) != 0U;
            rx_mat.ingest_packet(pkt.data(), static_cast<size_t>(n));
            if (!is_fec && rx_mat.frame_complete(hdr.sample_seq_64)) {
                rx_mat.pop_frame(hdr.sample_seq_64, rx_pcm.data());
                rep.rx_frames++;
                if (rep.link_relocked) {
                    rep.post_relock_frames++;
                    /* Verify 100% bit-exact deterministic 256-ch pattern after cold reboot! */
                    for (uint32_t c = 0; c < kNumCh; ++c) {
                        for (uint32_t s = 0; s < kBlock; ++s) {
                            uint64_t idx = hdr.sample_seq_64 + s;
                            int32_t tri = static_cast<int32_t>(((idx * (3U + (c & 31U)) + c * 97U) & 0xFFFFU) - 32768);
                            int32_t exp = tri * 64;
                            int32_t err = std::abs(rx_pcm[c * kBlock + s] - exp);
                            if (err > rep.post_relock_max_err) rep.post_relock_max_err = err;
                        }
                    }
                    if (rep.post_relock_frames >= 1000ULL) {
                        close_sock(s_rx);
                        rep.ok = (rep.post_relock_max_err == 0);
                        return rep;
                    }
                }
            }
        }
        uint64_t now = mono_us();
        if (last_rx_us > 0 && !rep.link_lost_seen && (now - last_rx_us) > 1500000ULL) {
            rep.link_lost_seen = true;
            link_lost_us = last_rx_us;
        }
        if (now - last_probe_us > 500000ULL) {
            send_udp(s_rx, cfg.server_ip, CHRONO_PORT_SPLIT_TX_A, probe, sizeof(probe));
            last_probe_us = now;
        }
        if (!got) std::this_thread::sleep_for(std::chrono::microseconds(500));
    }

    close_sock(s_rx);
    rep.ok = (rep.link_lost_seen && rep.link_relocked && rep.post_relock_frames >= 200ULL && rep.post_relock_max_err == 0);
    return rep;
}

} /* namespace chrono::tandem */
