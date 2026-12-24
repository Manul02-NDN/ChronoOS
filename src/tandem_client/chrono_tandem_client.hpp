/*
 * ChronoOS Sovereign Studio Tandem Client (ChronoTandemLink)
 * Clean-Room C++20 (0 GPL/LGPL). Compiles on Windows (MSVC 14.50 AVX2) & Linux (musl).
 *
 * Connects native BroadcastDAW (Studio Broadcast Room) to ChronoOS Xeon Appliance (Stage):
 *   - Full-duplex 256-ch ULAC-256 Container v3 + RAID-6 (34,32) Split RX & Studio Return TX
 *   - SMPTE 2022-7 Dual-Path Hitless Deduplication (Path A :50210 + Path B :50216)
 *   - 60 Hz CSPL1 Tandem Split Manifest receiver with 2-ms smooth Studio Auto-Trim Compensation
 *   - Bidirectional Engineer Tie-Line (Studio <-> Stage Cue with auto -20 dB Cue Dim)
 *   - 0.50 ms (N=24) ULAC-IEM Mobile Stream Receiver with 1+1 Twin-Tail Wi-Fi Resilience
 */
#pragma once

#include "../../include/chrono/chrono_tandem.h"

#include <cstdint>
#include <string>
#include <vector>

namespace chrono::tandem {

struct TandemConfig {
    std::string server_ip       = "127.0.0.1";
    std::string local_ip        = "127.0.0.1";
    uint16_t    http_port       = 8080;
    std::string bearer_token;
    uint32_t    duration_ms     = 3000;
    uint32_t    studio_dsp_ch   = 32;     /* 32 BroadcastDAW DSP channels + 224 Unity Direct */
    bool        dual_path       = false;
    bool        enable_tie_line = false;
    bool        verify_comp     = false;  /* Measure preamp auto-compensation accuracy on ch 0 */
    uint32_t    iem_aux_bus     = 5;
    uint32_t    iem_frame_n     = 24;     /* 24 samples = 0.50 ms */
    uint32_t    iem_profile     = 2;      /* L2 */
    double      sim_loss_pct    = 5.0;    /* Simulated Wi-Fi loss % for IEM Twin-Tail test */
};

struct TandemReport {
    bool     ok                     = false;
    uint64_t rx_packets_a           = 0;
    uint64_t rx_packets_b           = 0;
    uint64_t rx_dedup_dropped       = 0;
    uint64_t rx_frames              = 0;
    uint64_t tx_return_frames       = 0;
    uint64_t tx_return_packets      = 0;
    uint64_t manifest_packets       = 0;
    uint32_t manifest_last_rev      = 0;
    int32_t  unity_max_err          = 0;
    uint64_t lost_frames            = 0;
    uint64_t xruns                  = 0;
    double   comp_rms_min_db        = 0.0;
    double   comp_rms_max_db        = 0.0;
    double   comp_delta_db          = 0.0;
    double   last_preamp_db         = 0.0;
    double   last_comp_db           = 0.0;
    uint64_t iem_rx_packets         = 0;
    uint64_t iem_sim_dropped        = 0;
    uint64_t iem_twintail_recovered = 0;
    uint64_t iem_unrecovered_gaps   = 0;
    uint64_t iem_decoded_samples    = 0;
    bool     link_lost_seen         = false;
    bool     link_relocked          = false;
    double   link_downtime_sec      = 0.0;
    uint64_t post_relock_frames     = 0;
    int32_t  post_relock_max_err    = 0;
    std::string note;
};

class ChronoTandemClient {
public:
    ChronoTandemClient();
    ~ChronoTandemClient();

    /* Control Plane REST helper (LAN or WireGuard WAN) */
    int http_post_json(const std::string &ip, uint16_t port, const std::string &path,
                       const std::string &token, const std::string &json_body,
                       std::string &resp_out) const;

    /* Run full-duplex 256-ch Studio BroadcastDAW <-> Xeon Stage Tandem session */
    TandemReport run_tandem_session(const TandemConfig &cfg);

    /* Run SMPTE 2022-7 Dual-Path Hitless Failover verification session */
    TandemReport run_smpte_session(const TandemConfig &cfg);

    /* Run 0.50 ms ULAC-IEM Mobile Client + 1+1 Twin-Tail Wi-Fi Loss Resilience test */
    TandemReport run_iem_session(const TandemConfig &cfg);

    /* Run Persistent Link-Wait session across a cold hardware reboot of Xeon */
    TandemReport run_linkwait_session(const TandemConfig &cfg);
};

} /* namespace chrono::tandem */
