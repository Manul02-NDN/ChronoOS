/*
 * BroadcastDAW 4.2 Live Broadcast Automation:
 *   1. 64-Channel Gain-Sharing Automixer (4 independent groups AMX A/B/C/D):
 *      Constant total bus power sharing g_i = sqrt(max(g_floor^2, w_i * P_i / (sum_k w_k * P_k + P_floor)))
 *      with per-channel speaker priority Weight (-12..+12 dB) and off-attenuation floor (-24..-6 dB), keeping
 *      total bus gain & ambient noise floor constant (+-0.05 dB) across 1..64+ open microphones.
 *   2. Speech Target Rider (AGC):
 *      Slow pre-compressor dialogue leveler (Target -24..-14 dBFS, range +-12 dB) with VAD Freeze Gate during
 *      pauses so room noise is never pulled up.
 *   3. Smart Ducking Matrix (4 trigger buses DUCK 1..4):
 *      Any channel or speaker group acts as Key (Trigger); any channel or stereo stem (Ambience, Music, Original
 *      Track under translation) acts as Target (Ducked) with Depth (0..-30 dB), Attack, Hold, and smooth Release.
 */
#ifndef DAW_AUTOMIX_DUCK_HPP
#define DAW_AUTOMIX_DUCK_HPP

#include "core/daw_core.hpp"

#include <array>
#include <atomic>
#include <cstdint>

namespace daw::dsp {

constexpr uint32_t kAutomixGroups = 4u; /* AMX A, B, C, D */
constexpr uint32_t kDuckBuses = 4u;     /* DUCK 1, 2, 3, 4 */

enum class DuckRole : uint8_t {
    Off = 0,
    Key = 1,
    Target = 2
};

/* ---------------- 1. 64+ Channel Gain-Sharing Automixer ---------------- */

struct AutomixGroupParams {
    std::atomic<bool>  on{true};
    std::atomic<float> floor_db{-20.0f}; /* -24 .. -6 dB off-attenuation limit */
    std::atomic<float> speed_ms{20.0f};  /* 5 .. 200 ms time constant */

    void reset() {
        on = true;
        floor_db = -20.0f;
        speed_ms = 20.0f;
    }
};

class GainSharingAutomixer {
public:
    void prepare(double sample_rate);
    void reset();

    /* Process all active member channels across groups 1..4 in place (0 RT allocations).
       ch_bufs[t] != nullptr for active non-unity tracks; group_of[t] in 0..4 (0 = unassigned); weight_db[t] in dB. */
    void process(const std::array<AutomixGroupParams, kAutomixGroups> &groups,
                 float *const *ch_bufs, const uint8_t *group_of, const float *weight_db,
                 uint32_t num_tracks, uint32_t n);

    float channel_gain_db(uint32_t t) const { return t < kMaxTracks ? ch_gain_db_[t].load(std::memory_order_relaxed) : 0.0f; }
    uint32_t group_member_count(uint32_t g) const { return g < kAutomixGroups ? grp_members_[g].load(std::memory_order_relaxed) : 0u; }
    float group_power_db(uint32_t g) const { return g < kAutomixGroups ? grp_pwr_db_[g].load(std::memory_order_relaxed) : -120.0f; }

private:
    double fs_ = 48000.0;
    std::array<float, kMaxTracks> env_pwr_{};
    std::array<float, kMaxTracks> prev_gain_{};
    std::array<std::atomic<float>, kMaxTracks> ch_gain_db_{};
    std::array<std::atomic<uint32_t>, kAutomixGroups> grp_members_{};
    std::array<std::atomic<float>, kAutomixGroups> grp_pwr_db_{};
};

/* ---------------- 2. Speech Target Rider (AGC) ---------------- */

struct SpeechRiderParams {
    std::atomic<bool>  on{false};
    std::atomic<float> target_db{-18.0f}; /* -24 .. -14 dBFS */
    std::atomic<float> range_db{12.0f};   /* 0 .. 12 dB (+-range_db) */
    std::atomic<float> freeze_db{-45.0f}; /* -65 .. -30 dBFS VAD freeze gate */

    void reset() {
        on = false;
        target_db = -18.0f;
        range_db = 12.0f;
        freeze_db = -45.0f;
    }
};

class SpeechTargetRider {
public:
    void prepare(double sample_rate);
    void reset();
    /* Processes x[0..n) in place; returns current rider gain in dB (-range..+range). */
    float process(const SpeechRiderParams &p, float *x, uint32_t n);
    float gain_db() const { return cur_gain_db_.load(std::memory_order_relaxed); }

private:
    double fs_ = 48000.0;
    float rms_sq_ = 0.0f;
    float g_db_ = 0.0f;
    float prev_lin_ = 1.0f;
    float env_a_ = 0.001f;
    std::atomic<float> cur_gain_db_{0.0f};
};

/* ---------------- 3. Smart Ducking Matrix ---------------- */

struct DuckBusParams {
    std::atomic<bool>  on{true};
    std::atomic<float> thresh_db{-32.0f};  /* -60 .. 0 dBFS */
    std::atomic<float> depth_db{-15.0f};   /* -30 .. 0 dB */
    std::atomic<float> attack_ms{8.0f};    /* 1 .. 100 ms */
    std::atomic<float> hold_ms{120.0f};    /* 0 .. 1000 ms */
    std::atomic<float> release_ms{350.0f}; /* 50 .. 3000 ms */

    void reset() {
        on = true;
        thresh_db = -32.0f;
        depth_db = -15.0f;
        attack_ms = 8.0f;
        hold_ms = 120.0f;
        release_ms = 350.0f;
    }
};

class SmartDuckingMatrix {
public:
    void prepare(double sample_rate);
    void reset();

    /* Step 1: Update all 4 ducking trigger buses from Key channels, and attenuate Target channels in place */
    void process_channels(const std::array<DuckBusParams, kDuckBuses> &buses,
                          float *const *ch_bufs, const uint8_t *role_of, const uint8_t *bus_of,
                          uint32_t num_tracks, uint32_t n);

    /* Step 2: Apply ducking envelope of `duck_bus` to a stereo Stem (e.g. Ambience, Playback) */
    void apply_to_stereo(uint32_t duck_bus, float *l, float *r, uint32_t n) const;

    float bus_gr_db(uint32_t b) const { return b < kDuckBuses ? bus_gr_db_[b].load(std::memory_order_relaxed) : 0.0f; }

private:
    double fs_ = 48000.0;
    std::array<float, kDuckBuses> key_env_{};
    std::array<float, kDuckBuses> cur_gain_{ 1.f, 1.f, 1.f, 1.f };
    std::array<float, kDuckBuses> blk_g0_{ 1.f, 1.f, 1.f, 1.f };
    std::array<float, kDuckBuses> blk_g1_{ 1.f, 1.f, 1.f, 1.f };
    std::array<uint32_t, kDuckBuses> hold_left_{};
    std::array<std::atomic<float>, kDuckBuses> bus_gr_db_{};
};

} /* namespace daw::dsp */
#endif
