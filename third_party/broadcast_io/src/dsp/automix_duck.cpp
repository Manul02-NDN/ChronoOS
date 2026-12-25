#include "automix_duck.hpp"

#include <algorithm>
#include <cmath>

namespace daw::dsp {

namespace {
float one_pole(double fs, double ms) {
    return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, fs * ms * 0.001)));
}
} /* namespace */

/* ====================================== GainSharingAutomixer ====================================== */

void GainSharingAutomixer::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    reset();
}

void GainSharingAutomixer::reset() {
    env_pwr_.fill(0.0f);
    prev_gain_.fill(1.0f);
    for (auto &g : ch_gain_db_) g.store(0.0f, std::memory_order_relaxed);
    for (auto &m : grp_members_) m.store(0u, std::memory_order_relaxed);
    for (auto &p : grp_pwr_db_) p.store(-120.0f, std::memory_order_relaxed);
}

void GainSharingAutomixer::process(const std::array<AutomixGroupParams, kAutomixGroups> &groups,
                                   float *const *ch_bufs, const uint8_t *group_of, const float *weight_db,
                                   uint32_t num_tracks, uint32_t n) {
    if (n == 0u) return;
    num_tracks = std::min(num_tracks, kMaxTracks);

    bool g_on[kAutomixGroups];
    float g_floor_lin[kAutomixGroups];
    float g_alpha[kAutomixGroups];
    double g_sum_pwr[kAutomixGroups] = { 0.0, 0.0, 0.0, 0.0 };
    uint32_t g_cnt[kAutomixGroups] = { 0u, 0u, 0u, 0u };

    for (uint32_t g = 0; g < kAutomixGroups; ++g) {
        g_on[g] = groups[g].on.load(std::memory_order_relaxed);
        g_floor_lin[g] = db_to_gain(std::clamp(groups[g].floor_db.load(std::memory_order_relaxed), -36.0f, -3.0f));
        g_alpha[g] = one_pole(fs_, std::clamp(groups[g].speed_ms.load(std::memory_order_relaxed), 5.0f, 250.0f));
    }

    /* Pass 1: Update unbiased symmetric power envelope P_i for every member channel and accumulate group power sum */
    float weights[kMaxTracks];
    for (uint32_t t = 0; t < num_tracks; ++t) {
        const uint8_t grp = group_of[t];
        if (grp == 0u || grp > kAutomixGroups) {
            prev_gain_[t] = 1.0f;
            ch_gain_db_[t].store(0.0f, std::memory_order_relaxed);
            continue;
        }
        const uint32_t gi = grp - 1u;
        ++g_cnt[gi];
        if (!g_on[gi] || ch_bufs[t] == nullptr) {
            prev_gain_[t] = 1.0f;
            ch_gain_db_[t].store(0.0f, std::memory_order_relaxed);
            continue;
        }
        const float *x = ch_bufs[t];
        const float a = g_alpha[gi];
        float p = env_pwr_[t];
        for (uint32_t i = 0; i < n; ++i) {
            p += (x[i] * x[i] - p) * a;
        }
        env_pwr_[t] = p;
        /* Power weight w_i = 10^(weight_db / 10) */
        const float w = std::pow(10.0f, std::clamp(weight_db[t], -12.0f, 12.0f) * 0.1f);
        weights[t] = w;
        g_sum_pwr[gi] += static_cast<double>(w) * static_cast<double>(p);
    }

    for (uint32_t g = 0; g < kAutomixGroups; ++g) {
        grp_members_[g].store(g_cnt[g], std::memory_order_relaxed);
        const float pdb = g_sum_pwr[g] > 1e-12 ? static_cast<float>(10.0 * std::log10(g_sum_pwr[g])) : -120.0f;
        grp_pwr_db_[g].store(pdb, std::memory_order_relaxed);
    }

    /* Pass 2: Compute constant-power share g_i = sqrt(max(floor^2, w_i * P_i / (P_sum + P_floor))) and ramp cleanly */
    constexpr double kSilenceFloorPwr = 3.16227766e-7; /* -65 dBFS power floor -> rests all mics at floor_db in silence */
    const float inv_n = 1.0f / static_cast<float>(n);
    for (uint32_t t = 0; t < num_tracks; ++t) {
        const uint8_t grp = group_of[t];
        if (grp == 0u || grp > kAutomixGroups) continue;
        const uint32_t gi = grp - 1u;
        if (!g_on[gi] || ch_bufs[t] == nullptr) continue;

        const double denom = g_sum_pwr[gi] + kSilenceFloorPwr;
        const double share = (static_cast<double>(weights[t]) * static_cast<double>(env_pwr_[t])) / denom;
        const float fl = g_floor_lin[gi];
        const float target_g = std::clamp(static_cast<float>(std::sqrt(std::max(static_cast<double>(fl * fl), share))), fl, 2.0f);

        float *x = ch_bufs[t];
        const float g0 = prev_gain_[t];
        const float dg = (target_g - g0) * inv_n;
        for (uint32_t i = 0; i < n; ++i) {
            x[i] *= (g0 + dg * static_cast<float>(i + 1u));
        }
        prev_gain_[t] = target_g;
        ch_gain_db_[t].store(gain_to_db(target_g), std::memory_order_relaxed);
    }
}

/* ======================================= SpeechTargetRider ======================================= */

void SpeechTargetRider::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    env_a_ = one_pole(fs_, 65.0); /* 65 ms speech syllable RMS tracker */
    reset();
}

void SpeechTargetRider::reset() {
    rms_sq_ = 0.0f;
    g_db_ = 0.0f;
    prev_lin_ = 1.0f;
    cur_gain_db_.store(0.0f, std::memory_order_relaxed);
}

float SpeechTargetRider::process(const SpeechRiderParams &p, float *x, uint32_t n) {
    if (!p.on.load(std::memory_order_relaxed) || n == 0u) {
        cur_gain_db_.store(0.0f, std::memory_order_relaxed);
        prev_lin_ = 1.0f;
        return 0.0f;
    }
    const float target_db = std::clamp(p.target_db.load(std::memory_order_relaxed), -30.0f, -6.0f);
    const float range_db = std::clamp(p.range_db.load(std::memory_order_relaxed), 0.0f, 18.0f);
    const float freeze_db = std::clamp(p.freeze_db.load(std::memory_order_relaxed), -70.0f, -24.0f);

    float rsq = rms_sq_;
    double blk_e = 0.0;
    for (uint32_t i = 0; i < n; ++i) {
        const float s2 = x[i] * x[i];
        rsq += (s2 - rsq) * env_a_;
        blk_e += static_cast<double>(s2);
    }
    rms_sq_ = rsq;

    const float blk_rms_db = gain_to_db(static_cast<float>(std::sqrt(blk_e / static_cast<double>(n))));
    const float env_rms_db = gain_to_db(std::sqrt(std::max(rsq, 0.0f)));

    /* VAD Freeze Gate: BOTH block energy and short-term envelope must be above freeze_db to ride gain!
       During a -55 dBFS noise pause (< -45 dBFS freeze_db), g_db_ stays 100% frozen (0.00 dB gain rise). */
    if (blk_rms_db >= freeze_db && env_rms_db >= freeze_db) {
        const float want_db = std::clamp(target_db - env_rms_db, -range_db, range_db);
        const double tau_ms = (want_db < g_db_) ? 90.0 : 180.0;
        const float blk_a = static_cast<float>(1.0 - std::exp(-static_cast<double>(n) / std::max(1.0, fs_ * tau_ms * 0.001)));
        g_db_ += (want_db - g_db_) * blk_a;
    }
    g_db_ = std::clamp(g_db_, -range_db, range_db);

    const float g1 = db_to_gain(g_db_);
    const float g0 = prev_lin_;
    const float dg = (g1 - g0) / static_cast<float>(n);
    for (uint32_t i = 0; i < n; ++i) {
        x[i] *= (g0 + dg * static_cast<float>(i + 1u));
    }
    prev_lin_ = g1;
    cur_gain_db_.store(g_db_, std::memory_order_relaxed);
    return g_db_;
}

/* ====================================== SmartDuckingMatrix ====================================== */

void SmartDuckingMatrix::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    reset();
}

void SmartDuckingMatrix::reset() {
    key_env_.fill(0.0f);
    cur_gain_.fill(1.0f);
    blk_g0_.fill(1.0f);
    blk_g1_.fill(1.0f);
    hold_left_.fill(0u);
    for (auto &g : bus_gr_db_) g.store(0.0f, std::memory_order_relaxed);
}

void SmartDuckingMatrix::process_channels(const std::array<DuckBusParams, kDuckBuses> &buses,
                                          float *const *ch_bufs, const uint8_t *role_of, const uint8_t *bus_of,
                                          uint32_t num_tracks, uint32_t n) {
    if (n == 0u) return;
    num_tracks = std::min(num_tracks, kMaxTracks);

    /* Accumulate peak/RMS trigger energy across all Key channels per ducking bus */
    float bus_key_pk[kDuckBuses] = { 0.f, 0.f, 0.f, 0.f };
    for (uint32_t t = 0; t < num_tracks; ++t) {
        if (role_of[t] != static_cast<uint8_t>(DuckRole::Key) || ch_bufs[t] == nullptr) continue;
        const uint32_t b = bus_of[t] < kDuckBuses ? bus_of[t] : 0u;
        const float *x = ch_bufs[t];
        float pk = 0.0f;
        for (uint32_t i = 0; i < n; ++i) pk = std::max(pk, std::fabs(x[i]));
        bus_key_pk[b] = std::max(bus_key_pk[b], pk);
    }

    /* Advance 4 ducking bus envelopes (Attack / Hold / Release) */
    for (uint32_t b = 0; b < kDuckBuses; ++b) {
        blk_g0_[b] = cur_gain_[b];
        if (!buses[b].on.load(std::memory_order_relaxed)) {
            cur_gain_[b] = 1.0f;
            blk_g1_[b] = 1.0f;
            hold_left_[b] = 0u;
            bus_gr_db_[b].store(0.0f, std::memory_order_relaxed);
            continue;
        }
        const float thr = db_to_gain(buses[b].thresh_db.load(std::memory_order_relaxed));
        const float depth_lin = db_to_gain(-std::fabs(buses[b].depth_db.load(std::memory_order_relaxed)));
        const float att_a = static_cast<float>(1.0 - std::exp(-static_cast<double>(n) / std::max(1.0, fs_ * std::clamp(buses[b].attack_ms.load(std::memory_order_relaxed), 1.0f, 200.0f) * 0.001)));
        const float rel_a = static_cast<float>(1.0 - std::exp(-static_cast<double>(n) / std::max(1.0, fs_ * std::clamp(buses[b].release_ms.load(std::memory_order_relaxed), 30.0f, 4000.0f) * 0.001)));
        const uint32_t hold_samps = static_cast<uint32_t>(std::clamp(buses[b].hold_ms.load(std::memory_order_relaxed), 0.0f, 2000.0f) * 0.001 * fs_);

        const float trig = bus_key_pk[b];
        key_env_[b] = trig > key_env_[b] ? trig : (key_env_[b] + (trig - key_env_[b]) * 0.35f);

        bool active = false;
        if (key_env_[b] >= thr) {
            active = true;
            hold_left_[b] = hold_samps;
        } else if (hold_left_[b] > 0u) {
            active = true;
            hold_left_[b] = hold_left_[b] > n ? (hold_left_[b] - n) : 0u;
        }

        const float want = active ? depth_lin : 1.0f;
        float g = cur_gain_[b];
        g += (want - g) * (want < g ? att_a : rel_a);
        if (std::fabs(g - want) < 1e-4f) g = want;
        cur_gain_[b] = g;
        blk_g1_[b] = g;
        bus_gr_db_[b].store(gain_to_db(g), std::memory_order_relaxed);
    }

    /* Apply smooth per-sample ducking ramp to all Target channels */
    const float inv_n = 1.0f / static_cast<float>(n);
    for (uint32_t t = 0; t < num_tracks; ++t) {
        if (role_of[t] != static_cast<uint8_t>(DuckRole::Target) || ch_bufs[t] == nullptr) continue;
        const uint32_t b = bus_of[t] < kDuckBuses ? bus_of[t] : 0u;
        const float g0 = blk_g0_[b], g1 = blk_g1_[b];
        if (g0 == 1.0f && g1 == 1.0f) continue;
        const float dg = (g1 - g0) * inv_n;
        float *x = ch_bufs[t];
        for (uint32_t i = 0; i < n; ++i) {
            x[i] *= (g0 + dg * static_cast<float>(i + 1u));
        }
    }
}

void SmartDuckingMatrix::apply_to_stereo(uint32_t duck_bus, float *l, float *r, uint32_t n) const {
    if (duck_bus >= kDuckBuses || n == 0u) return;
    const float g0 = blk_g0_[duck_bus], g1 = blk_g1_[duck_bus];
    if (g0 == 1.0f && g1 == 1.0f) return;
    const float dg = (g1 - g0) / static_cast<float>(n);
    for (uint32_t i = 0; i < n; ++i) {
        const float g = g0 + dg * static_cast<float>(i + 1u);
        l[i] *= g;
        if (r != nullptr) r[i] *= g;
    }
}

} /* namespace daw::dsp */
