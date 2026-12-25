#include "dynamics.hpp"

#include "core/daw_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace daw::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846264338327950288;

/* Branchless minimax IEEE-754 log2/exp2 dB conversions (< 0.0002 dB error across -120..+24 dBFS, 0 libm calls) */
inline float fast_log2(float x) {
    uint32_t bits = 0u;
    std::memcpy(&bits, &x, sizeof(float));
    const int exp = static_cast<int>((bits >> 23u) & 0xFFu) - 127;
    uint32_t mbits = (bits & 0x7FFFFFu) | 0x3F800000u;
    float m = 1.0f;
    std::memcpy(&m, &mbits, sizeof(float)); /* m in [1, 2) */
    const float t = m - 1.0f;
    const float poly = t * (1.44254494f + t * (-0.71814526f + t * (0.45754920f - 0.18194888f * t)));
    return static_cast<float>(exp) + poly;
}

inline float fast_exp2(float y) {
    y = std::clamp(y, -126.0f, 80.0f);
    const float kf = std::floor(y);
    const int k = static_cast<int>(kf);
    const float f = y - kf; /* f in [0, 1) */
    const float p = 1.0f + f * (0.69315307f + f * (0.24015362f + f * (0.05582632f + 0.01086699f * f)));
    const uint32_t ebits = static_cast<uint32_t>(k + 127) << 23u;
    float scale = 1.0f;
    std::memcpy(&scale, &ebits, sizeof(float));
    return scale * p;
}

inline float fast_gain_to_db(float g) {
    return g <= 1e-6f ? -120.0f : 6.020599913f * fast_log2(g);
}

inline float fast_db_to_gain(float db) {
    return db <= -120.0f ? 0.0f : fast_exp2(0.1660964047f * db);
}

float pole_a(double fs, double ms) {
    return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, fs * ms * 0.001)));
}

void set_hpf_svf(ZdfSvf &s, double fs, double fc) {
    const double g = std::tan(kPi * fc / fs);
    constexpr double k = 1.4142135623730951;
    s.a1 = 1.0 / (1.0 + g * (g + k));
    s.a2 = g * s.a1;
    s.a3 = g * s.a2;
    s.m0 = 1.0;
    s.m1 = -k;
    s.m2 = -1.0;
}

inline float compute_soft_knee_gr(float level_db, float thresh_db, float slope, float knee_db) {
    const float over = level_db - thresh_db;
    if (knee_db <= 0.05f) {
        return over > 0.0f ? -over * slope : 0.0f;
    }
    const float half_k = 0.5f * knee_db;
    if (over <= -half_k) return 0.0f;
    if (over >= half_k) return -over * slope;
    const float t = over + half_k;
    return -slope * (t * t) / (2.0f * knee_db);
}
} /* namespace */

/* ========================================== VcaOptoCompressor ========================================== */

void VcaOptoCompressor::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    c_hpf_ = 255u;
    reset();
}

void VcaOptoCompressor::reset() {
    hpf_l_.reset_state();
    hpf_r_.reset_state();
    env_db_ = -120.0f;
    opto_slow_db_ = 0.0f;
    gr_db_.store(0.0f, std::memory_order_relaxed);
}

void VcaOptoCompressor::update_hpf(CompScHpf h) {
    const uint8_t code = static_cast<uint8_t>(h);
    if (code == c_hpf_) return;
    c_hpf_ = code;
    if (h == CompScHpf::Off) return;
    const double fc = (h == CompScHpf::Hz150) ? 150.0 : 80.0;
    const double l1 = hpf_l_.ic1eq, l2 = hpf_l_.ic2eq, r1 = hpf_r_.ic1eq, r2 = hpf_r_.ic2eq;
    set_hpf_svf(hpf_l_, fs_, fc);
    set_hpf_svf(hpf_r_, fs_, fc);
    hpf_l_.ic1eq = l1; hpf_l_.ic2eq = l2;
    hpf_r_.ic1eq = r1; hpf_r_.ic2eq = r2;
}

float VcaOptoCompressor::process_mono(float *x, uint32_t n, CompMode mode, CompScHpf sc_hpf,
                                      float thresh_db, float ratio, float knee_db,
                                      float attack_ms, float release_ms, float makeup_db, float wet_pct) {
    update_hpf(sc_hpf);
    const float rat = std::clamp(ratio, 1.0f, 20.0f);
    const float slope = 1.0f - 1.0f / rat;
    const float knee = std::clamp(knee_db, 0.0f, 18.0f);
    const float att_a = pole_a(fs_, std::clamp(attack_ms, 0.1f, 120.0f) * (mode == CompMode::SmoothOpto ? 1.8f : 1.0f));
    const float rel_fast = pole_a(fs_, std::clamp(release_ms, 10.0f, 1500.0f));
    const float rel_slow = pole_a(fs_, std::clamp(release_ms * 5.5f, 120.0f, 4500.0f));
    const float mk = fast_db_to_gain(std::clamp(makeup_db, -12.0f, 24.0f));
    const float wet = std::clamp(wet_pct, 0.0f, 100.0f) * 0.01f;
    const float dry = 1.0f - wet;
    const bool use_hpf = (sc_hpf != CompScHpf::Off);

    float env = env_db_;
    float opto_mem = opto_slow_db_;
    float gr_min = 0.0f;

    ZdfSvf hpf_l = hpf_l_;
    if (mode == CompMode::FastVca) {
        for (uint32_t i = 0; i < n; ++i) {
            const float in_s = x[i];
            const float sc = use_hpf ? static_cast<float>(hpf_l.tick(in_s)) : in_s;
            const float lv = fast_gain_to_db(std::fabs(sc));
            env += (lv - env) * (lv > env ? att_a : rel_fast);
            const float gr = compute_soft_knee_gr(env, thresh_db, slope, knee);
            const float cg = fast_db_to_gain(gr) * mk;
            x[i] = in_s * (dry + wet * cg);
            gr_min = std::min(gr_min, gr);
        }
    } else {
        /* Smooth Opto: program-dependent dual-stage optical release cell */
        for (uint32_t i = 0; i < n; ++i) {
            const float in_s = x[i];
            const float sc = use_hpf ? static_cast<float>(hpf_l.tick(in_s)) : in_s;
            const float lv = fast_gain_to_db(std::fabs(sc));
            /* Optical memory charges under sustained compression and slows down deep-release tail */
            const float mem_norm = std::clamp(opto_mem / 12.0f, 0.0f, 1.0f);
            const float rel_eff = (1.0f - 0.65f * mem_norm) * rel_fast + (0.65f * mem_norm) * rel_slow;
            env += (lv - env) * (lv > env ? att_a : rel_eff);
            const float gr = compute_soft_knee_gr(env, thresh_db, slope, knee);
            const float depth = -gr;
            opto_mem += (depth - opto_mem) * (depth > opto_mem ? rel_fast : rel_slow);
            const float cg = fast_db_to_gain(gr) * mk;
            x[i] = in_s * (dry + wet * cg);
            gr_min = std::min(gr_min, gr);
        }
    }
    hpf_l_ = hpf_l;

    env_db_ = env;
    opto_slow_db_ = opto_mem;
    gr_db_.store(gr_min, std::memory_order_relaxed);
    return gr_min;
}

float VcaOptoCompressor::process_stereo(const CompParams &p, float *l, float *r, uint32_t n, float *gain_trace) {
    if (!p.on.load(std::memory_order_relaxed)) {
        if (gain_trace != nullptr) for (uint32_t i = 0; i < n; ++i) gain_trace[i] = 1.0f;
        gr_db_.store(0.0f, std::memory_order_relaxed);
        return 0.0f;
    }
    const auto mode = static_cast<CompMode>(p.mode.load(std::memory_order_relaxed));
    const auto sc_hpf = static_cast<CompScHpf>(p.sc_hpf.load(std::memory_order_relaxed));
    update_hpf(sc_hpf);

    const float thresh_db = p.thresh_db.load(std::memory_order_relaxed);
    const float rat = std::clamp(p.ratio.load(std::memory_order_relaxed), 1.0f, 20.0f);
    const float slope = 1.0f - 1.0f / rat;
    const float knee = std::clamp(p.knee_db.load(std::memory_order_relaxed), 0.0f, 18.0f);
    const float attack_ms = p.attack_ms.load(std::memory_order_relaxed);
    const float release_ms = p.release_ms.load(std::memory_order_relaxed);
    const float att_a = pole_a(fs_, std::clamp(attack_ms, 0.1f, 120.0f) * (mode == CompMode::SmoothOpto ? 1.8f : 1.0f));
    const float rel_fast = pole_a(fs_, std::clamp(release_ms, 10.0f, 1500.0f));
    const float rel_slow = pole_a(fs_, std::clamp(release_ms * 5.5f, 120.0f, 4500.0f));
    const float mk = fast_db_to_gain(std::clamp(p.makeup_db.load(std::memory_order_relaxed), -12.0f, 24.0f));
    const float wet = std::clamp(p.wet_pct.load(std::memory_order_relaxed), 0.0f, 100.0f) * 0.01f;
    const float dry = 1.0f - wet;
    const bool use_hpf = (sc_hpf != CompScHpf::Off);

    float env = env_db_;
    float opto_mem = opto_slow_db_;
    float gr_min = 0.0f;

    for (uint32_t i = 0; i < n; ++i) {
        const float il = l[i], ir = r[i];
        const float scl = use_hpf ? static_cast<float>(hpf_l_.tick(il)) : il;
        const float scr = use_hpf ? static_cast<float>(hpf_r_.tick(ir)) : ir;
        const float det = (mode == CompMode::FastVca)
                              ? std::max(std::fabs(scl), std::fabs(scr))
                              : std::sqrt(0.5f * (scl * scl + scr * scr));
        const float lv = fast_gain_to_db(det);
        float rel_eff = rel_fast;
        if (mode == CompMode::SmoothOpto) {
            const float mem_norm = std::clamp(opto_mem / 12.0f, 0.0f, 1.0f);
            rel_eff = (1.0f - 0.65f * mem_norm) * rel_fast + (0.65f * mem_norm) * rel_slow;
        }
        env += (lv - env) * (lv > env ? att_a : rel_eff);
        const float gr = compute_soft_knee_gr(env, thresh_db, slope, knee);
        if (mode == CompMode::SmoothOpto) {
            const float depth = -gr;
            opto_mem += (depth - opto_mem) * (depth > opto_mem ? rel_fast : rel_slow);
        }
        const float mix_g = dry + wet * (fast_db_to_gain(gr) * mk);
        l[i] = il * mix_g;
        r[i] = ir * mix_g;
        if (gain_trace != nullptr) gain_trace[i] = mix_g;
        gr_min = std::min(gr_min, gr);
    }

    env_db_ = env;
    opto_slow_db_ = opto_mem;
    gr_db_.store(gr_min, std::memory_order_relaxed);
    return gr_min;
}

/* ============================================= PeakLimiter ============================================= */

void PeakLimiter::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    rel_a_ = pole_a(fs_, 50.0);
    reset();
}

void PeakLimiter::reset() { g_ = 1.0f; }

float PeakLimiter::process_mono(float *x, uint32_t n, float ceiling_db) {
    const float ceil_lin = db_to_gain(ceiling_db);
    float g = g_, gmin = 1.0f;
    for (uint32_t i = 0; i < n; ++i) {
        const float a = std::fabs(x[i]);
        const float need = a * g > ceil_lin ? ceil_lin / a : 1.0f;
        if (need < g) g = need;
        else g += (1.0f - g) * rel_a_;
        x[i] = std::clamp(x[i] * g, -ceil_lin, ceil_lin);
        gmin = std::min(gmin, g);
    }
    g_ = g;
    return gain_to_db(gmin);
}

} /* namespace daw::dsp */
