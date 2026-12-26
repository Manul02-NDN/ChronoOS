/*
 * ChronoIEM v2.0 — 16-Bus 256-Channel Matrix Mixer, 0-Sample Personal DSP Chain,
 * Windows QoS2 (WMM AC_VO DSCP 46) / POSIX UDP TX & HMAC-SHA256-64 RBAC Control Server.
 * 100% Sovereign MIT C++20. Zero external libraries. Strictly rt_alloc == 0 in process_rt().
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_IEM_SERVER_HPP
#define CHRONO_IEM_SERVER_HPP

#include "chrono_iem/cmon2_protocol.h"
#include "iem_codecs.hpp"
#include "iem_crypto.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace chrono::iem {

/* 0-Sample Personal Bus DSP: ZDF HPF + 4-Band ZDF SVF EQ + Comp + 4x4 Hadamard Room + 2nd-Order ADAA Limiter */
struct alignas(64) PersonalBusDsp {
    Cmon2PersonalDspPayload cfg{};
    uint32_t sr = 48000u;

    /* ZDF SVF state: [0]=HPF, [1..4]=4 EQ bands, x2 stereo channels */
    float ic1eq[5][2]{};
    float ic2eq[5][2]{};

    /* Compressor state */
    float comp_env = 0.0f;
    float last_gr_db = 0.0f;

    /* 4x4 Hadamard Early-Reflection Comfort Room (0-smp dry latency, preallocated short taps) */
    static constexpr uint32_t kRoomMaxDelay = 512u;
    float room_buf[4][kRoomMaxDelay]{};
    uint32_t room_pos[4]{};

    /* 2nd-Order ADAA Limiter history */
    float adaa_x1[2]{};
    float adaa_x2[2]{};
    float adaa_f1[2]{};
    float adaa_f2[2]{};

    /* Talkback auto-duck envelope (smooth -12 dB) */
    float duck_env = 1.0f;

    void init(uint32_t sample_rate) noexcept;
    void set_config(const Cmon2PersonalDspPayload &p) noexcept { cfg = p; }
    void process_rt(float *l, float *r, uint32_t frames,
                    const float *talkback_mono, bool talkback_active) noexcept;
};

struct BusNetworkPeer {
    bool     registered       = false;
    uint32_t ipv4_net         = 0u;
    uint16_t audio_port_host  = CMON2_PORT_AUDIO_DEFAULT;
    uint16_t ctrl_port_host   = CMON2_PORT_CTRL_DEFAULT;
    uint8_t  key[16]{};
    uint64_t last_nonce       = 0u;
    uint64_t last_hb_ns       = 0u;
    uint8_t  headphone_status = CMON2_HP_UNKNOWN;
    bool     bluetooth_warn   = false;
    uint32_t rtt_us           = 0u;
};

struct QosStatusInfo {
    bool qos2_handle_ok = false;
    bool qos2_flow_ok   = false;
    bool dscp_tos_ok    = false;
    std::string backend_name;
};

class ChronoIemServer {
public:
    explicit ChronoIemServer(uint32_t sample_rate = 48000u, uint32_t frame_samples = 48u);
    ~ChronoIemServer();

    /* Non-RT configuration & RBAC token provisioning */
    void set_codec(Cmon2CodecId c) noexcept { codec_.store(c, std::memory_order_release); }
    void set_micro_dup_enabled(bool on) noexcept { micro_dup_.store(on, std::memory_order_release); }
    void set_xor_fec_enabled(bool on) noexcept { xor_fec_.store(on, std::memory_order_release); }
    void set_twin_tail_enabled(bool on) noexcept { twin_tail_.store(on, std::memory_order_release); }
    void set_bus_key(uint8_t bus_id, const uint8_t key[16]) noexcept;
    void set_channel_group(uint16_t ch, uint8_t group0_7) noexcept;

    /* Mix & DSP control (can also be triggered by authenticated UDP :50221 commands) */
    void set_channel_mix(uint8_t bus_id, const Cmon2ChannelMixPayload &m) noexcept;
    void set_more_me(uint8_t bus_id, const Cmon2MoreMePayload &m) noexcept;
    void set_personal_dsp(uint8_t bus_id, const Cmon2PersonalDspPayload &p) noexcept;
    void set_talkback(uint16_t bus_mask, bool active) noexcept;

    /* Authenticated control packet handler (HMAC-SHA256-64 + Anti-Replay + RBAC bus_id lock) */
    bool handle_control_packet(const uint8_t *data, size_t len,
                               uint32_t src_ipv4_net, uint16_t src_port_host,
                               uint64_t now_ns,
                               std::vector<uint8_t> *reply_out = nullptr);

    /*
     * Hard-RT 256-Ch -> 16-Bus Matrix + 0-Sample Personal DSP (STRICTLY rt_alloc == 0, 0 mutexes!):
     *   in_channels[0..num_channels-1]: mono input tracks (up to 256)
     *   out_bus_l[0..15], out_bus_r[0..15]: stereo outputs for all 16 musician buses
     */
    void process_matrix_and_dsp_rt(const float *const *in_channels, uint32_t num_channels,
                                   float *const *out_bus_l, float *const *out_bus_r,
                                   uint32_t frames,
                                   const float *talkback_mono = nullptr) noexcept;

    /* Encode one bus frame into CMON2 UDP packet + optional 3+1 XOR-FEC parity (rt_alloc == 0) */
    size_t encode_bus_packet_rt(uint8_t bus_id, const float *l, const float *r,
                                uint32_t frames, uint64_t tx_mono_ns,
                                uint8_t *out_pkt, size_t out_cap,
                                uint8_t *out_fec_pkt = nullptr, size_t *out_fec_len = nullptr) noexcept;

    /* Real OS UDP Sockets + Windows QoS2 (WMM Voice AC_VO) server lifecycle */
    bool start_network(uint16_t audio_port = CMON2_PORT_AUDIO_DEFAULT,
                       uint16_t ctrl_port  = CMON2_PORT_CTRL_DEFAULT);
    void stop_network();
    bool punch_ctrl_peer(const char *ipv4_str, uint16_t ctrl_port = CMON2_PORT_CTRL_DEFAULT);
    bool send_bus_packet_udp(uint8_t bus_id, const uint8_t *pkt, size_t len);

    QosStatusInfo qos_status() const noexcept { return qos_info_; }
    const BusNetworkPeer &peer(uint8_t bus_id) const noexcept { return peers_[bus_id & 15u]; }
    const PersonalBusDsp &bus_dsp(uint8_t bus_id) const noexcept { return bus_dsp_[bus_id & 15u]; }
    uint32_t auth_rejected_count() const noexcept { return auth_rejected_.load(std::memory_order_relaxed); }
    uint32_t rbac_rejected_count() const noexcept { return rbac_rejected_.load(std::memory_order_relaxed); }
    uint32_t heartbeats_received() const noexcept { return heartbeats_rx_.load(std::memory_order_relaxed); }

private:
    void ctrl_thread_main();

    uint32_t sr_ = 48000u;
    uint32_t frame_smp_ = 48u;
    std::atomic<Cmon2CodecId> codec_{CMON2_CODEC_PCM16};
    std::atomic<bool> micro_dup_{true};
    std::atomic<bool> xor_fec_{true};
    std::atomic<bool> twin_tail_{false};

    /* 64B-aligned 256 -> 16 gain matrix (linear 5 ms ramp -> snaps cleanly to steady AVX2 FMA path!) */
    alignas(64) std::array<std::array<float, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> tgt_gain_l_{};
    alignas(64) std::array<std::array<float, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> tgt_gain_r_{};
    alignas(64) std::array<std::array<float, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> cur_gain_l_{};
    alignas(64) std::array<std::array<float, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> cur_gain_r_{};
    alignas(64) std::array<std::array<uint8_t, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> ch_mute_{};
    alignas(64) std::array<std::array<uint8_t, CMON2_MAX_CHANNELS>, CMON2_MAX_BUSES> ch_solo_{};
    alignas(64) std::array<std::array<uint64_t, 4u>, CMON2_MAX_BUSES> active_mask_{}; /* 256-bit active mask */
    alignas(64) std::array<std::array<uint64_t, 4u>, CMON2_MAX_BUSES> ramp_mask_{};   /* 256-bit actively ramping mask */
    std::array<uint8_t, CMON2_MAX_CHANNELS> ch_group_{};

    std::array<PersonalBusDsp, CMON2_MAX_BUSES> bus_dsp_{};
    std::array<BusNetworkPeer, CMON2_MAX_BUSES> peers_{};

    /* Per-bus TX sequence, RNG, Twin-Tail (T-1, T-2) ADPCM history & 3+1 XOR-FEC accumulator */
    std::array<uint32_t, CMON2_MAX_BUSES> tx_seq_{};
    std::array<uint64_t, CMON2_MAX_BUSES> tx_sample_pos_{};
    std::array<uint32_t, CMON2_MAX_BUSES> tx_rng_{};
    std::array<std::array<uint8_t, 64u>, CMON2_MAX_BUSES> tail_m1_{};
    std::array<std::array<uint8_t, 64u>, CMON2_MAX_BUSES> tail_m2_{};
    std::array<uint16_t, CMON2_MAX_BUSES> tail_len_{};
    std::array<std::array<uint8_t, CMON2_MAX_AUDIO_PAYLOAD>, CMON2_MAX_BUSES> fec_xor_{};
    std::array<uint8_t, CMON2_MAX_BUSES> fec_cnt_{};

    std::atomic<uint16_t> talkback_mask_{0u};
    std::atomic<bool>     talkback_active_{false};
    std::atomic<uint32_t> auth_rejected_{0u};
    std::atomic<uint32_t> rbac_rejected_{0u};
    std::atomic<uint32_t> heartbeats_rx_{0u};

    /* OS socket handles & QoS2 state */
    intptr_t audio_sock_ = -1;
    intptr_t ctrl_sock_  = -1;
    void    *qos_handle_ = nullptr;
    QosStatusInfo qos_info_{};
    std::atomic<bool> net_running_{false};
    std::thread ctrl_thread_;
};

} /* namespace chrono::iem */

#endif /* CHRONO_IEM_SERVER_HPP */
