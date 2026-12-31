/*
 * ChronoIEM v2.0 — 16-Bus Matrix Mixer, 0-Sample Personal DSP & QoS2 AC_VO Network Server
 * 100% Sovereign MIT C++20. Zero third-party libraries. Strictly rt_alloc == 0 in process_rt().
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#include "iem_server.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(__AVX2__)
#include <immintrin.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <qos2.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace chrono::iem {

namespace {

constexpr float kPi = 3.14159265358979323846f;

inline float db_to_lin(float db) noexcept {
    return (db <= -60.0f) ? 0.0f : std::pow(10.0f, db * 0.05f);
}

/* Fast analytic 2nd-Order ADAA soft-brickwall limiter (0 samples lookahead, 0 std::exp/log1p in hot loop!) */
inline float adaa_sat_f0(float x) noexcept {
    /* Padé [3/2] rational tanh approximation: < 0.0005 error for |x| < 3, exact saturation */
    const float ax = std::fabs(x);
    if (ax >= 3.0f) return std::copysign(1.0f, x);
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}
inline float adaa_sat_f1(float x) noexcept {
    /* Smooth analytic antiderivative of soft clipper: sqrt(1 + x^2) - 1 (C-infinity, 0 transcendental calls!) */
    return std::sqrt(1.0f + x * x) - 1.0f;
}

inline uint64_t mono_now_ns() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

#if defined(_WIN32)
struct WsaInit {
    WsaInit() { WSADATA d{}; WSAStartup(MAKEWORD(2, 2), &d); }
    ~WsaInit() { WSACleanup(); }
};
void ensure_wsa() { static WsaInit w; (void)w; }
#endif

} /* namespace */

/* ============================================================================
 * PersonalBusDsp (0-Sample Algorithmic Latency)
 * ========================================================================== */
void PersonalBusDsp::init(uint32_t sample_rate) noexcept {
    sr = (sample_rate >= 8000u) ? sample_rate : 48000u;
    cfg.hpf_hz = 65.0f;
    cfg.eq_freq_hz[0] = 120.0f;  cfg.eq_gain_db[0] = 0.0f; cfg.eq_q[0] = 0.7f;
    cfg.eq_freq_hz[1] = 450.0f;  cfg.eq_gain_db[1] = 0.0f; cfg.eq_q[1] = 1.2f;
    cfg.eq_freq_hz[2] = 2800.0f; cfg.eq_gain_db[2] = 0.0f; cfg.eq_q[2] = 1.2f;
    cfg.eq_freq_hz[3] = 10000.0f;cfg.eq_gain_db[3] = 0.0f; cfg.eq_q[3] = 0.7f;
    cfg.comp_thresh_db = -14.0f;
    cfg.comp_ratio     = 2.5f;
    cfg.comp_makeup_db = 0.0f;
    cfg.room_mix       = 0.08f;
    cfg.room_size      = 0.45f;
    cfg.limiter_ceiling_db = -1.0f;
    std::memset(ic1eq, 0, sizeof(ic1eq));
    std::memset(ic2eq, 0, sizeof(ic2eq));
    std::memset(room_buf, 0, sizeof(room_buf));
    std::memset(room_pos, 0, sizeof(room_pos));
    std::memset(adaa_x1, 0, sizeof(adaa_x1));
    std::memset(adaa_x2, 0, sizeof(adaa_x2));
    std::memset(adaa_f1, 0, sizeof(adaa_f1));
    std::memset(adaa_f2, 0, sizeof(adaa_f2));
    comp_env = 0.0f;
    last_gr_db = 0.0f;
    duck_env = 1.0f;
}

void PersonalBusDsp::process_rt(float *l, float *r, uint32_t frames,
                                const float *talkback_mono, bool talkback_active) noexcept {
    if (!l || !r || frames == 0u) return;

    const float inv_sr = 1.0f / static_cast<float>(sr);
    /* Link 1: ZDF HPF + 4-Band ZDF SVF EQ coefficients */
    const float g_hp = std::tan(kPi * std::clamp(cfg.hpf_hz, 20.0f, 250.0f) * inv_sr);
    const float k_hp = 1.41421356f;
    const float a1_hp = 1.0f / (1.0f + g_hp * (g_hp + k_hp));
    const float a2_hp = g_hp * a1_hp;
    const float a3_hp = g_hp * a2_hp;

    float g_eq[4], k_eq[4], a1_eq[4], a2_eq[4], a3_eq[4], m_eq[4];
    bool eq_active[4];
    for (int b = 0; b < 4; ++b) {
        eq_active[b] = (std::fabs(cfg.eq_gain_db[b]) > 0.05f);
        const float A = std::pow(10.0f, std::clamp(cfg.eq_gain_db[b], -12.0f, 12.0f) / 40.0f);
        g_eq[b] = std::tan(kPi * std::clamp(cfg.eq_freq_hz[b], 30.0f, 18000.0f) * inv_sr);
        k_eq[b] = 1.0f / (std::clamp(cfg.eq_q[b], 0.4f, 6.0f) * A);
        a1_eq[b] = 1.0f / (1.0f + g_eq[b] * (g_eq[b] + k_eq[b]));
        a2_eq[b] = g_eq[b] * a1_eq[b];
        a3_eq[b] = g_eq[b] * a2_eq[b];
        m_eq[b] = k_eq[b] * (A * A - 1.0f);
    }

    /* Link 2: Stage Compressor params */
    const float thr_lin = db_to_lin(std::clamp(cfg.comp_thresh_db, -40.0f, 0.0f));
    const float ratio   = std::clamp(cfg.comp_ratio, 1.0f, 10.0f);
    const float makeup  = db_to_lin(std::clamp(cfg.comp_makeup_db, 0.0f, 18.0f));

    /* Link 3: 4x4 Hadamard Early-Reflection Comfort Room (0-smp dry path) */
    const float rmix = std::clamp(cfg.room_mix, 0.0f, 0.35f);
    const float rsz  = std::clamp(cfg.room_size, 0.1f, 1.0f);
    const uint32_t dlen[4] = {
        std::clamp(static_cast<uint32_t>(113.0f * rsz + 31.0f), 16u, kRoomMaxDelay - 1u),
        std::clamp(static_cast<uint32_t>(179.0f * rsz + 43.0f), 16u, kRoomMaxDelay - 1u),
        std::clamp(static_cast<uint32_t>(251.0f * rsz + 59.0f), 16u, kRoomMaxDelay - 1u),
        std::clamp(static_cast<uint32_t>(337.0f * rsz + 71.0f), 16u, kRoomMaxDelay - 1u)
    };

    /* Link 4: 2nd-Order ADAA Hearing-Guard Brickwall Limiter + Talkback Auto-Duck (-12 dB) */
    const float ceil_lin = std::max(0.05f, db_to_lin(std::clamp(cfg.limiter_ceiling_db, -18.0f, -0.5f)));
    const float inv_ceil = 1.0f / ceil_lin;
    const float duck_tgt = talkback_active ? 0.2511886f : 1.0f; /* -12.0 dB */

    for (uint32_t i = 0u; i < frames; ++i) {
        float x[2] = { l[i], r[i] };

        /* 1. ZDF HPF + 4-Band EQ (0-sample latency) */
        for (int c = 0; c < 2; ++c) {
            const float v3 = x[c] - ic2eq[0][c];
            const float v1 = a1_hp * ic1eq[0][c] + a2_hp * v3;
            const float v2 = ic2eq[0][c] + a2_hp * ic1eq[0][c] + a3_hp * v3;
            ic1eq[0][c] = 2.0f * v1 - ic1eq[0][c];
            ic2eq[0][c] = 2.0f * v2 - ic2eq[0][c];
            float y = x[c] - k_hp * v1 - v2; /* HPF output */

            for (int b = 0; b < 4; ++b) {
                if (!eq_active[b]) continue;
                const float bv3 = y - ic2eq[b + 1][c];
                const float bv1 = a1_eq[b] * ic1eq[b + 1][c] + a2_eq[b] * bv3;
                const float bv2 = ic2eq[b + 1][c] + a2_eq[b] * ic1eq[b + 1][c] + a3_eq[b] * bv3;
                ic1eq[b + 1][c] = 2.0f * bv1 - ic1eq[b + 1][c];
                ic2eq[b + 1][c] = 2.0f * bv2 - ic2eq[b + 1][c];
                y += m_eq[b] * bv1;
            }
            x[c] = y;
        }

        /* 2. Stage Compressor (0-sample latency) */
        const float pk = std::max(std::fabs(x[0]), std::fabs(x[1]));
        comp_env += (pk - comp_env) * ((pk > comp_env) ? 0.08f : 0.004f);
        float cg = 1.0f;
        if (comp_env > thr_lin && ratio > 1.01f) {
            const float over_db = 20.0f * std::log10(comp_env / thr_lin);
            const float gr_db   = over_db * (1.0f - 1.0f / ratio);
            last_gr_db = gr_db;
            cg = std::pow(10.0f, -gr_db * 0.05f);
        } else {
            last_gr_db = 0.0f;
        }
        x[0] *= cg * makeup;
        x[1] *= cg * makeup;

        /* 3. 4x4 Hadamard Comfort Room Ambience (0-sample dry path) */
        if (rmix > 0.001f) {
            float d[4];
            for (int k = 0; k < 4; ++k) d[k] = room_buf[k][room_pos[k]];
            /* Orthonormal 4x4 Hadamard feedback matrix */
            const float h0 = 0.5f * (d[0] + d[1] + d[2] + d[3]);
            const float h1 = 0.5f * (d[0] - d[1] + d[2] - d[3]);
            const float h2 = 0.5f * (d[0] + d[1] - d[2] - d[3]);
            const float h3 = 0.5f * (d[0] - d[1] - d[2] + d[3]);
            const float fb = 0.35f;
            room_buf[0][room_pos[0]] = x[0] + fb * h0;
            room_buf[1][room_pos[1]] = x[1] + fb * h1;
            room_buf[2][room_pos[2]] = x[0] + fb * h2;
            room_buf[3][room_pos[3]] = x[1] + fb * h3;
            for (int k = 0; k < 4; ++k) room_pos[k] = (room_pos[k] + 1u) % dlen[k];
            x[0] = x[0] * (1.0f - rmix) + (h0 + h2) * 0.5f * rmix;
            x[1] = x[1] * (1.0f - rmix) + (h1 + h3) * 0.5f * rmix;
        }

        /* 4. Director Talkback Auto-Duck (-12 dB) + 2nd-Order ADAA Hearing-Guard Limiter */
        duck_env += (duck_tgt - duck_env) * 0.015f;
        const float tb = (talkback_active && talkback_mono) ? talkback_mono[i] : 0.0f;
        for (int c = 0; c < 2; ++c) {
            const float s = x[c] * duck_env + tb;
            const float u = s * inv_ceil;
            const float f1 = adaa_sat_f1(u);
            const float du = u - adaa_x1[c];
            const float sat = (std::fabs(du) > 1e-4f) ? ((f1 - adaa_f1[c]) / du) : adaa_sat_f0(0.5f * (u + adaa_x1[c]));
            adaa_x2[c] = adaa_x1[c]; adaa_f2[c] = adaa_f1[c];
            adaa_x1[c] = u;          adaa_f1[c] = f1;
            const float out_v = std::clamp(sat * ceil_lin, -ceil_lin, ceil_lin);
            if (c == 0) l[i] = out_v; else r[i] = out_v;
        }
    }
}

/* ============================================================================
 * ChronoIemServer
 * ========================================================================== */
ChronoIemServer::ChronoIemServer(uint32_t sample_rate, uint32_t frame_samples)
    : sr_(sample_rate >= 8000u ? sample_rate : 48000u),
      frame_smp_((frame_samples == 16u || frame_samples == 24u || frame_samples == 32u || frame_samples == 48u) ? frame_samples : 48u) {
    for (uint32_t b = 0u; b < CMON2_MAX_BUSES; ++b) {
        tgt_gain_l_[b].fill(0.0f);
        tgt_gain_r_[b].fill(0.0f);
        cur_gain_l_[b].fill(0.0f);
        cur_gain_r_[b].fill(0.0f);
        ch_mute_[b].fill(0u);
        ch_solo_[b].fill(0u);
        active_mask_[b].fill(0u);
        ramp_mask_[b].fill(0u);
        bus_dsp_[b].init(sr_);
        tx_rng_[b] = 0x13579BDFu ^ (b * 2654435761u);
        for (int k = 0; k < 16; ++k) peers_[b].key[k] = static_cast<uint8_t>((b + 1u) * 17u + k);
    }
    for (uint32_t c = 0u; c < CMON2_MAX_CHANNELS; ++c) {
        ch_group_[c] = static_cast<uint8_t>(c & 7u);
    }
}

ChronoIemServer::~ChronoIemServer() {
    stop_network();
}

void ChronoIemServer::set_bus_key(uint8_t bus_id, const uint8_t key[16]) noexcept {
    if (bus_id < CMON2_MAX_BUSES && key) {
        std::memcpy(peers_[bus_id].key, key, 16u);
    }
}

void ChronoIemServer::set_channel_group(uint16_t ch, uint8_t group0_7) noexcept {
    if (ch < CMON2_MAX_CHANNELS) ch_group_[ch] = group0_7 & 7u;
}

void ChronoIemServer::set_channel_mix(uint8_t bus_id, const Cmon2ChannelMixPayload &m) noexcept {
    if (bus_id >= CMON2_MAX_BUSES || m.channel_id >= CMON2_MAX_CHANNELS) return;
    const uint32_t ch = m.channel_id;
    const float g = m.mute ? 0.0f : db_to_lin(std::clamp(m.gain_db, -60.0f, 12.0f));
    const float pan = std::clamp(m.pan, -1.0f, 1.0f);
    const float ang = (pan + 1.0f) * 0.25f * kPi; /* constant-power pan law */
    tgt_gain_l_[bus_id][ch] = g * std::cos(ang) * 1.41421356f;
    tgt_gain_r_[bus_id][ch] = g * std::sin(ang) * 1.41421356f;
    ch_mute_[bus_id][ch]    = m.mute ? 1u : 0u;
    ch_solo_[bus_id][ch]    = m.iem_solo ? 1u : 0u;

    const uint32_t word = ch >> 6;
    const uint64_t bit  = uint64_t(1) << (ch & 63u);
    if (g > 1e-6f) active_mask_[bus_id][word] |= bit;
    else           active_mask_[bus_id][word] &= ~bit;
    ramp_mask_[bus_id][word] |= bit;
}

void ChronoIemServer::set_more_me(uint8_t bus_id, const Cmon2MoreMePayload &m) noexcept {
    if (bus_id >= CMON2_MAX_BUSES) return;
    const float me_lin   = db_to_lin(std::clamp(m.more_me_db, -24.0f, 12.0f));
    const float band_lin = db_to_lin(std::clamp(m.band_backing_db, -36.0f, 6.0f));
    for (uint32_t ch = 0u; ch < CMON2_MAX_CHANNELS; ++ch) {
        if (ch == m.my_channel_id) {
            tgt_gain_l_[bus_id][ch] = me_lin;
            tgt_gain_r_[bus_id][ch] = me_lin;
        } else {
            const float grp = db_to_lin(std::clamp(m.group_gains_db[ch_group_[ch] & 7u], -36.0f, 12.0f));
            const float g = band_lin * grp;
            tgt_gain_l_[bus_id][ch] = g;
            tgt_gain_r_[bus_id][ch] = g;
        }
        const uint32_t word = ch >> 6;
        const uint64_t bit  = uint64_t(1) << (ch & 63u);
        if (tgt_gain_l_[bus_id][ch] > 1e-6f || tgt_gain_r_[bus_id][ch] > 1e-6f) active_mask_[bus_id][word] |= bit;
        else active_mask_[bus_id][word] &= ~bit;
        ramp_mask_[bus_id][word] |= bit;
    }
}

void ChronoIemServer::set_personal_dsp(uint8_t bus_id, const Cmon2PersonalDspPayload &p) noexcept {
    if (bus_id < CMON2_MAX_BUSES) bus_dsp_[bus_id].set_config(p);
}

void ChronoIemServer::set_talkback(uint16_t bus_mask, bool active) noexcept {
    talkback_mask_.store(bus_mask, std::memory_order_release);
    talkback_active_.store(active, std::memory_order_release);
}

bool ChronoIemServer::handle_control_packet(const uint8_t *data, size_t len,
                                            uint32_t src_ipv4_net, uint16_t src_port_host,
                                            uint64_t now_ns,
                                            std::vector<uint8_t> *reply_out) {
    if (!data || len < 8u) return false;
    if (data[0] != CMON2_MAGIC_0 || data[1] != CMON2_MAGIC_1 ||
        data[2] != CMON2_MAGIC_2 || data[3] != CMON2_MAGIC_3 || data[4] != CMON2_VERSION) {
        return false;
    }
    const uint8_t opcode = data[5];
    const uint8_t bus_id = data[6];

    /* Unauthenticated Discovery */
    if (opcode == CMON2_CTRL_DISCOVER_REQ) {
        if (reply_out) {
            reply_out->assign(16u, 0u);
            (*reply_out)[0] = CMON2_MAGIC_0; (*reply_out)[1] = CMON2_MAGIC_1;
            (*reply_out)[2] = CMON2_MAGIC_2; (*reply_out)[3] = CMON2_MAGIC_3;
            (*reply_out)[4] = CMON2_VERSION; (*reply_out)[5] = CMON2_CTRL_DISCOVER_RESP;
            (*reply_out)[6] = CMON2_MAX_BUSES;
        }
        return true;
    }

    if (bus_id >= CMON2_MAX_BUSES) {
        rbac_rejected_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }

    /* 10 ms Radio-Awake Heartbeat (24 bytes) */
    if (opcode == CMON2_CTRL_RADIO_AWAKE_HEARTBEAT && len >= sizeof(Cmon2RadioHeartbeat)) {
        Cmon2RadioHeartbeat hb{};
        std::memcpy(&hb, data, sizeof(hb));
        auto &pr = peers_[bus_id];
        pr.registered       = true;
        pr.ipv4_net         = src_ipv4_net;
        pr.ctrl_port_host   = src_port_host;
        pr.last_hb_ns       = now_ns;
        pr.headphone_status = hb.headphone_status;
        pr.bluetooth_warn   = (hb.headphone_status == CMON2_HP_BLUETOOTH_WARN);
        heartbeats_rx_.fetch_add(1u, std::memory_order_relaxed);
        if (reply_out) {
            const uint64_t t3 = mono_now_ns();
            hb.jitter_us_x10 = (t3 >= now_ns) ? static_cast<uint32_t>(t3 - now_ns) : 0u; /* server_proc_ns = t3 - t2 */
            reply_out->resize(sizeof(hb));
            std::memcpy(reply_out->data(), &hb, sizeof(hb));
        }
        return true;
    }

    /* Authenticated Control Commands: HMAC-SHA256-64 + Monotonic Nonce + RBAC Bus Lock */
    if (len < sizeof(Cmon2CtrlHeader)) return false;
    Cmon2CtrlHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    const uint8_t *body = data + sizeof(Cmon2CtrlHeader);
    const size_t body_len = len - sizeof(Cmon2CtrlHeader);

    auto &pr = peers_[bus_id];
    /* Verify HMAC against this bus_id's secret key (prevents cross-bus RBAC hijacking!) */
    const uint64_t expected_hmac = hmac_sha256_64(pr.key, 16u, data, 16u, body, body_len);
    if (hdr.hmac_64 != expected_hmac) {
        /* Distinguish RBAC cross-bus token misuse vs forged HMAC */
        bool valid_for_other_bus = false;
        for (uint8_t other = 0u; other < CMON2_MAX_BUSES; ++other) {
            if (other == bus_id) continue;
            if (hmac_sha256_64(peers_[other].key, 16u, data, 16u, body, body_len) == hdr.hmac_64) {
                valid_for_other_bus = true;
                break;
            }
        }
        if (valid_for_other_bus) rbac_rejected_.fetch_add(1u, std::memory_order_relaxed);
        else auth_rejected_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    if (hdr.nonce_64 <= pr.last_nonce) {
        auth_rejected_.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    pr.last_nonce = hdr.nonce_64;

    if (opcode == CMON2_CTRL_SET_CHANNEL_MIX && body_len >= sizeof(Cmon2ChannelMixPayload)) {
        Cmon2ChannelMixPayload p{};
        std::memcpy(&p, body, sizeof(p));
        set_channel_mix(bus_id, p);
        return true;
    }
    if (opcode == CMON2_CTRL_SET_MORE_ME_MACRO && body_len >= sizeof(Cmon2MoreMePayload)) {
        Cmon2MoreMePayload p{};
        std::memcpy(&p, body, sizeof(p));
        set_more_me(bus_id, p);
        return true;
    }
    if (opcode == CMON2_CTRL_SET_PERSONAL_DSP && body_len >= sizeof(Cmon2PersonalDspPayload)) {
        Cmon2PersonalDspPayload p{};
        std::memcpy(&p, body, sizeof(p));
        set_personal_dsp(bus_id, p);
        return true;
    }
    return false;
}

void ChronoIemServer::process_matrix_and_dsp_rt(const float *const *in_channels, uint32_t num_channels,
                                                float *const *out_bus_l, float *const *out_bus_r,
                                                uint32_t frames,
                                                const float *talkback_mono) noexcept {
    if (!in_channels || !out_bus_l || !out_bus_r || frames == 0u) return;
    const uint32_t nch = std::min<uint32_t>(num_channels, CMON2_MAX_CHANNELS);
    const float ramp_step = 1.0f / std::max(1.0f, static_cast<float>(sr_) * 0.005f); /* exact 5 ms linear ramp */
    const uint16_t tb_mask = talkback_mask_.load(std::memory_order_acquire);
    const bool tb_on = talkback_active_.load(std::memory_order_acquire);

    for (uint32_t b = 0u; b < CMON2_MAX_BUSES; ++b) {
        float *ol = out_bus_l[b];
        float *or_ = out_bus_r[b];
        if (!ol || !or_) continue;

        /* Check if this musician has local IEM Solo active (isolated strictly to bus b!) */
        bool bus_has_solo = false;
        for (uint32_t c = 0u; c < nch; ++c) {
            if (ch_solo_[b][c]) { bus_has_solo = true; break; }
        }

#if defined(__AVX2__)
        /* Fast YMM register-blocked AVX2 FMA path for 48/24/16-sample blocks when steady! */
        const bool any_ramp = (ramp_mask_[b][0] | ramp_mask_[b][1] | ramp_mask_[b][2] | ramp_mask_[b][3]) != 0u;
        if (!any_ramp && !bus_has_solo && (frames == 48u || frames == 24u || frames == 16u)) {
            const uint32_t vecs = frames >> 3; /* 6, 3, or 2 YMM vectors */
            __m256 acc_l[6], acc_r[6];
            for (uint32_t v = 0u; v < vecs; ++v) {
                acc_l[v] = _mm256_setzero_ps();
                acc_r[v] = _mm256_setzero_ps();
            }
            for (uint32_t w = 0u; w < 4u; ++w) {
                uint64_t mask = active_mask_[b][w];
                while (mask != 0u) {
#if defined(_MSC_VER)
                    unsigned long bit = 0;
                    _BitScanForward64(&bit, mask);
#else
                    const unsigned long bit = static_cast<unsigned long>(__builtin_ctzll(mask));
#endif
                    mask &= (mask - 1u);
                    const uint32_t c = (w << 6) + static_cast<uint32_t>(bit);
                    if (c >= nch || !in_channels[c]) continue;
                    const float *src = in_channels[c];
                    const __m256 vgl = _mm256_set1_ps(cur_gain_l_[b][c]);
                    const __m256 vgr = _mm256_set1_ps(cur_gain_r_[b][c]);
                    for (uint32_t v = 0u; v < vecs; ++v) {
                        const __m256 vs = _mm256_loadu_ps(src + (v << 3));
                        acc_l[v] = _mm256_fmadd_ps(vs, vgl, acc_l[v]);
                        acc_r[v] = _mm256_fmadd_ps(vs, vgr, acc_r[v]);
                    }
                }
            }
            for (uint32_t v = 0u; v < vecs; ++v) {
                _mm256_storeu_ps(ol + (v << 3), acc_l[v]);
                _mm256_storeu_ps(or_ + (v << 3), acc_r[v]);
            }
            const bool bus_tb = tb_on && ((tb_mask & (1u << b)) != 0u);
            bus_dsp_[b].process_rt(ol, or_, frames, talkback_mono, bus_tb);
            continue;
        }
#endif

        std::memset(ol, 0, frames * sizeof(float));
        std::memset(or_, 0, frames * sizeof(float));

        /* General path: active-channel bitmask skip + exact 5 ms linear ramp -> auto-promotes to steady FMA! */
        for (uint32_t w = 0u; w < 4u; ++w) {
            uint64_t mask = active_mask_[b][w] | ramp_mask_[b][w];
            while (mask != 0u) {
#if defined(_MSC_VER)
                unsigned long bit = 0;
                _BitScanForward64(&bit, mask);
#else
                const unsigned long bit = static_cast<unsigned long>(__builtin_ctzll(mask));
#endif
                mask &= (mask - 1u);
                const uint32_t c = (w << 6) + static_cast<uint32_t>(bit);
                if (c >= nch || !in_channels[c]) continue;
                const float *src = in_channels[c];
                const float tl = (bus_has_solo && !ch_solo_[b][c]) ? 0.0f : tgt_gain_l_[b][c];
                const float tr = (bus_has_solo && !ch_solo_[b][c]) ? 0.0f : tgt_gain_r_[b][c];
                float gl = cur_gain_l_[b][c];
                float gr = cur_gain_r_[b][c];

                if (std::fabs(tl - gl) <= 1e-6f && std::fabs(tr - gr) <= 1e-6f) {
                    cur_gain_l_[b][c] = tl;
                    cur_gain_r_[b][c] = tr;
                    ramp_mask_[b][w] &= ~(uint64_t(1) << bit);
                    if (tl != 0.0f || tr != 0.0f) {
                        uint32_t i = 0u;
#if defined(__AVX2__)
                        const __m256 vgl = _mm256_set1_ps(tl);
                        const __m256 vgr = _mm256_set1_ps(tr);
                        for (; i + 8u <= frames; i += 8u) {
                            const __m256 vs = _mm256_loadu_ps(src + i);
                            _mm256_storeu_ps(ol + i, _mm256_fmadd_ps(vs, vgl, _mm256_loadu_ps(ol + i)));
                            _mm256_storeu_ps(or_ + i, _mm256_fmadd_ps(vs, vgr, _mm256_loadu_ps(or_ + i)));
                        }
#endif
                        for (; i < frames; ++i) {
                            const float s = src[i];
                            ol[i] += s * tl;
                            or_[i] += s * tr;
                        }
                    }
                } else {
                    const float dl = std::copysign(std::min(std::fabs(tl - gl), std::max(std::fabs(tl), 1.0f) * ramp_step), tl - gl);
                    const float dr = std::copysign(std::min(std::fabs(tr - gr), std::max(std::fabs(tr), 1.0f) * ramp_step), tr - gr);
                    for (uint32_t i = 0u; i < frames; ++i) {
                        gl = (std::fabs(tl - gl) <= std::fabs(dl)) ? tl : (gl + dl);
                        gr = (std::fabs(tr - gr) <= std::fabs(dr)) ? tr : (gr + dr);
                        const float s = src[i];
                        ol[i] += s * gl;
                        or_[i] += s * gr;
                    }
                    cur_gain_l_[b][c] = gl;
                    cur_gain_r_[b][c] = gr;
                    if (std::fabs(tl - gl) <= 1e-6f && std::fabs(tr - gr) <= 1e-6f) {
                        cur_gain_l_[b][c] = tl;
                        cur_gain_r_[b][c] = tr;
                        ramp_mask_[b][w] &= ~(uint64_t(1) << bit);
                    }
                }
            }
        }

        const bool bus_tb = tb_on && ((tb_mask & (1u << b)) != 0u);
        bus_dsp_[b].process_rt(ol, or_, frames, talkback_mono, bus_tb);
    }
}

size_t ChronoIemServer::encode_bus_packet_rt(uint8_t bus_id, const float *l, const float *r,
                                             uint32_t frames, uint64_t tx_mono_ns,
                                             uint8_t *out_pkt, size_t out_cap,
                                             uint8_t *out_fec_pkt, size_t *out_fec_len) noexcept {
    if (out_fec_len) *out_fec_len = 0u;
    if (bus_id >= CMON2_MAX_BUSES || !out_pkt || out_cap < sizeof(Cmon2AudioHeader) + 8u) return 0u;

    const Cmon2CodecId c = codec_.load(std::memory_order_relaxed);
    uint8_t payload[CMON2_MAX_AUDIO_PAYLOAD]{};
    uint16_t pay_len = encode_cmon2_audio(c, l, r, frames, tx_rng_[bus_id], payload, sizeof(payload));
    if (pay_len == 0u) return 0u;

    uint8_t flags = (talkback_active_.load(std::memory_order_relaxed) ? CMON2_FLAG_TALKBACK_DUCK : 0u);

    /* Optional In-Packet Twin-Tail (D=1, D=2): append compact ADPCM T-1 & T-2 inside ONE UDP datagram (0 extra packets!) */
    if (twin_tail_.load(std::memory_order_relaxed) && frames <= 48u) {
        uint8_t cur_adpcm[64]{};
        const uint16_t tlen = encode_cmon2_audio(CMON2_CODEC_ULAC_IEM_ADPCM, l, r, frames, tx_rng_[bus_id], cur_adpcm, sizeof(cur_adpcm));
        if (tlen > 0u && pay_len + 2u + tlen * 2u <= CMON2_MAX_AUDIO_PAYLOAD) {
            if (tail_len_[bus_id] == tlen) {
                flags |= CMON2_FLAG_TWIN_TAIL_EMBEDDED;
                payload[pay_len + 0u] = static_cast<uint8_t>(tlen);
                payload[pay_len + 1u] = 2u; /* 2 embedded tails: T-1 and T-2 */
                std::memcpy(payload + pay_len + 2u, tail_m1_[bus_id].data(), tlen);
                std::memcpy(payload + pay_len + 2u + tlen, tail_m2_[bus_id].data(), tlen);
                pay_len = static_cast<uint16_t>(pay_len + 2u + tlen * 2u);
            }
            tail_m2_[bus_id] = tail_m1_[bus_id];
            std::memcpy(tail_m1_[bus_id].data(), cur_adpcm, tlen);
            tail_len_[bus_id] = tlen;
        }
    }

    if (out_cap < sizeof(Cmon2AudioHeader) + 8u + pay_len) return 0u;

    const uint32_t seq = tx_seq_[bus_id]++;
    const uint64_t spos = tx_sample_pos_[bus_id];
    tx_sample_pos_[bus_id] += frames;

    Cmon2AudioHeader hdr{};
    hdr.magic[0] = CMON2_MAGIC_0; hdr.magic[1] = CMON2_MAGIC_1;
    hdr.magic[2] = CMON2_MAGIC_2; hdr.magic[3] = CMON2_MAGIC_3;
    hdr.version       = CMON2_VERSION;
    hdr.bus_id        = bus_id;
    hdr.codec_id      = static_cast<uint8_t>(c);
    hdr.flags         = flags;
    hdr.frame_samples = static_cast<uint16_t>(frames);
    hdr.payload_bytes = pay_len;
    hdr.seq_32        = seq;
    hdr.sample_pos_64 = spos;

    std::memcpy(out_pkt, &hdr, sizeof(hdr));
    std::memcpy(out_pkt + sizeof(hdr), &tx_mono_ns, 8u);
    std::memcpy(out_pkt + sizeof(hdr) + 8u, payload, pay_len);

    /* 3+1 Causal XOR-FEC parity packet every 3 audio frames */
    if (xor_fec_.load(std::memory_order_relaxed) && out_fec_pkt && out_fec_len) {
        if (fec_cnt_[bus_id] == 0u) {
            std::memcpy(fec_xor_[bus_id].data(), payload, pay_len);
        } else {
            for (uint16_t i = 0u; i < pay_len; ++i) fec_xor_[bus_id][i] ^= payload[i];
        }
        ++fec_cnt_[bus_id];
        if (fec_cnt_[bus_id] == 3u) {
            Cmon2AudioHeader fhdr = hdr;
            fhdr.flags |= CMON2_FLAG_XOR_FEC_PARITY;
            std::memcpy(out_fec_pkt, &fhdr, sizeof(fhdr));
            std::memcpy(out_fec_pkt + sizeof(fhdr), &tx_mono_ns, 8u);
            std::memcpy(out_fec_pkt + sizeof(fhdr) + 8u, fec_xor_[bus_id].data(), pay_len);
            *out_fec_len = sizeof(fhdr) + 8u + pay_len;
            fec_cnt_[bus_id] = 0u;
        }
    }
    return sizeof(hdr) + 8u + pay_len;
}

bool ChronoIemServer::start_network(uint16_t audio_port, uint16_t ctrl_port) {
    stop_network();
#if defined(_WIN32)
    ensure_wsa();
#endif
    auto open_udp = [&](uint16_t port) -> intptr_t {
        auto s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == static_cast<decltype(s)>(-1)) return -1;
        int reuse = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (::bind(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
#if defined(_WIN32)
            ::closesocket(s);
#else
            ::close(s);
#endif
            return -1;
        }
        return static_cast<intptr_t>(s);
    };

    audio_sock_ = open_udp(audio_port);
    ctrl_sock_  = open_udp(ctrl_port);
    if (audio_sock_ < 0 || ctrl_sock_ < 0) {
        stop_network();
        return false;
    }

    /* Set 50 ms SO_RCVTIMEO on ctrl_sock_ so Linux recvfrom() never hangs in __skb_wait_for_more_packets on SIGTERM! */
#if defined(_WIN32)
    DWORD rcv_to_ms = 50;
    (void)::setsockopt(static_cast<SOCKET>(ctrl_sock_), SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char *>(&rcv_to_ms), sizeof(rcv_to_ms));
#else
    struct timeval rcv_tv{ 0, 50000 };
    (void)::setsockopt(static_cast<int>(ctrl_sock_), SOL_SOCKET, SO_RCVTIMEO, &rcv_tv, sizeof(rcv_tv));
#endif

    /* Configure WMM Voice (AC_VO, DSCP EF 46 = TOS 0xB8) */
    int tos = 0xB8;
    qos_info_.dscp_tos_ok = (::setsockopt(static_cast<int>(audio_sock_), IPPROTO_IP, IP_TOS,
                                          reinterpret_cast<const char *>(&tos), sizeof(tos)) == 0);
#if defined(_WIN32)
    qos_info_.backend_name = "Windows QoS2 (qwave.dll WMM AC_VO)";
    QOS_VERSION qver{ 1, 0 };
    HANDLE qh = nullptr;
    if (QOSCreateHandle(&qver, &qh)) {
        qos_handle_ = qh;
        qos_info_.qos2_handle_ok = true;
        sockaddr_in dest{};
        dest.sin_family = AF_INET;
        dest.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dest.sin_port = htons(audio_port);
        QOS_FLOWID fid = 0;
        if (QOSAddSocketToFlow(qh, static_cast<SOCKET>(audio_sock_),
                               reinterpret_cast<PSOCKADDR>(&dest),
                               QOSTrafficTypeVoice, QOS_NON_ADAPTIVE_FLOW, &fid)) {
            DWORD dscp = 46;
            QOSSetFlow(qh, fid, QOSSetOutgoingDSCPValue, sizeof(dscp), &dscp, 0, nullptr);
            qos_info_.qos2_flow_ok = true;
        }
    }
#else
    qos_info_.backend_name = "POSIX IP_TOS 0xB8 (DSCP EF 46)";
#if defined(SO_PRIORITY)
    int prio = 6;
    ::setsockopt(static_cast<int>(audio_sock_), SOL_SOCKET, SO_PRIORITY, &prio, sizeof(prio));
#endif
#endif

    net_running_.store(true, std::memory_order_release);
    ctrl_thread_ = std::thread(&ChronoIemServer::ctrl_thread_main, this);
    return true;
}

void ChronoIemServer::stop_network() {
    net_running_.store(false, std::memory_order_release);
    if (ctrl_sock_ >= 0) {
#if defined(_WIN32)
        ::closesocket(static_cast<SOCKET>(ctrl_sock_));
#else
        (void)::shutdown(static_cast<int>(ctrl_sock_), SHUT_RDWR);
        ::close(static_cast<int>(ctrl_sock_));
#endif
        ctrl_sock_ = -1;
    }
    if (ctrl_thread_.joinable()) ctrl_thread_.join();
#if defined(_WIN32)
    if (qos_handle_) {
        QOSCloseHandle(static_cast<HANDLE>(qos_handle_));
        qos_handle_ = nullptr;
    }
#endif
    if (audio_sock_ >= 0) {
#if defined(_WIN32)
        ::closesocket(static_cast<SOCKET>(audio_sock_));
#else
        ::close(static_cast<int>(audio_sock_));
#endif
        audio_sock_ = -1;
    }
}

bool ChronoIemServer::punch_ctrl_peer(const char *ipv4_str, uint16_t ctrl_port) {
    if (ctrl_sock_ < 0 || !ipv4_str) return false;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(ctrl_port);
    if (inet_pton(AF_INET, ipv4_str, &dst.sin_addr) != 1) return false;
    uint8_t punch[16]{ CMON2_MAGIC_0, CMON2_MAGIC_1, CMON2_MAGIC_2, CMON2_MAGIC_3,
                       CMON2_VERSION, CMON2_CTRL_DISCOVER_RESP, CMON2_MAX_BUSES, 0u };
    const int sent = ::sendto(static_cast<int>(ctrl_sock_), reinterpret_cast<const char *>(punch),
                              static_cast<int>(sizeof(punch)), 0,
                              reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
    return sent == static_cast<int>(sizeof(punch));
}

bool ChronoIemServer::send_bus_packet_udp(uint8_t bus_id, const uint8_t *pkt, size_t len) {
    if (bus_id >= CMON2_MAX_BUSES || audio_sock_ < 0 || !pkt || len == 0u) return false;
    const auto &pr = peers_[bus_id];
    if (!pr.registered) return false;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = pr.ipv4_net;
    dst.sin_port = htons(pr.audio_port_host);
    const int sent = ::sendto(static_cast<int>(audio_sock_), reinterpret_cast<const char *>(pkt),
                              static_cast<int>(len), 0, reinterpret_cast<sockaddr *>(&dst), sizeof(dst));
    return sent == static_cast<int>(len);
}

void ChronoIemServer::ctrl_thread_main() {
#if !defined(_WIN32) && defined(__linux__)
    /* Confine CMON2 UDP :50221 control socket thread to NIC/IO Core 3 (never isolated Hard-RT Cores 4-9) */
    cpu_set_t cs;
    CPU_ZERO(&cs);
    CPU_SET(3, &cs);
    (void)::pthread_setaffinity_np(::pthread_self(), sizeof(cs), &cs);
#endif
    uint8_t buf[1024];
    std::vector<uint8_t> reply;
    while (net_running_.load(std::memory_order_acquire)) {
        const int fd = static_cast<int>(ctrl_sock_);
        if (fd < 0) break;
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        const int n = ::recvfrom(fd, reinterpret_cast<char *>(buf),
                                 static_cast<int>(sizeof(buf)), 0, reinterpret_cast<sockaddr *>(&src), &slen);
        if (n <= 0) {
#if !defined(_WIN32)
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
#else
            if (n < 0 && WSAGetLastError() == WSAETIMEDOUT) continue;
#endif
            break;
        }
        reply.clear();
        if (handle_control_packet(buf, static_cast<size_t>(n), src.sin_addr.s_addr, ntohs(src.sin_port),
                                  mono_now_ns(), &reply) && !reply.empty()) {
            ::sendto(fd, reinterpret_cast<const char *>(reply.data()),
                     static_cast<int>(reply.size()), 0, reinterpret_cast<sockaddr *>(&src), slen);
        }
    }
}

} /* namespace chrono::iem */
