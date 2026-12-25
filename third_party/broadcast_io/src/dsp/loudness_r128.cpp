#include "dsp/loudness_r128.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__AVX2__)
#include <immintrin.h>
#endif

namespace daw::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846264338327950288;
constexpr double kEnergyFloor = 1e-13; /* < -130 LUFS */

double bessel_i0(double x) {
    double sum = 1.0, term = 1.0;
    const double quarter_x2 = 0.25 * x * x;
    for (int k = 1; k <= 28; ++k) {
        term *= quarter_x2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-16 * sum) break;
    }
    return sum;
}

inline float energy_to_lufs(double z) {
    if (!(z > kEnergyFloor)) return -120.0f;
    return static_cast<float>(std::max(-120.0, -0.691 + 10.0 * std::log10(z)));
}

inline float lin_to_dbtp(float a) {
    if (!(a > 1e-6f)) return -120.0f;
    return 20.0f * std::log10(a);
}

inline uint32_t lufs_to_bin(double lufs) {
    const double scaled = (lufs + 70.0) * 100.0;
    if (scaled <= 0.0) return 0u;
    const uint32_t b = static_cast<uint32_t>(scaled);
    return b < LoudnessMeterR128::kHistBins ? b : (LoudnessMeterR128::kHistBins - 1u);
}

inline double bin_to_lufs(uint32_t b) {
    return -70.0 + (static_cast<double>(b) + 0.5) * 0.01;
}
} /* namespace */

void loudness_preset_targets(LoudnessPreset p, float &target_lufs, float &ceiling_dbtp) {
    switch (p) {
    case LoudnessPreset::Stream:  target_lufs = -14.0f; ceiling_dbtp = -1.0f; break;
    case LoudnessPreset::EbuTv:   target_lufs = -23.0f; ceiling_dbtp = -1.0f; break;
    case LoudnessPreset::AtscUs:  target_lufs = -24.0f; ceiling_dbtp = -2.0f; break;
    case LoudnessPreset::Podcast: target_lufs = -16.0f; ceiling_dbtp = -1.0f; break;
    default:                      target_lufs = -14.0f; ceiling_dbtp = -1.0f; break;
    }
}

const char *loudness_preset_name(LoudnessPreset p) {
    switch (p) {
    case LoudnessPreset::Stream:  return "Stream (-14 / -1 TP)";
    case LoudnessPreset::EbuTv:   return "EBU TV (-23 / -1 TP)";
    case LoudnessPreset::AtscUs:  return "ATSC US (-24 / -2 TP)";
    case LoudnessPreset::Podcast: return "Podcast (-16 / -1 TP)";
    default:                      return "Stream (-14 / -1 TP)";
    }
}

namespace {
PolyphaseTpTable build_true_peak_4x_table() noexcept {
    PolyphaseTpTable out{};
    constexpr double kBeta = 7.0;
    const double inv_i0 = 1.0 / bessel_i0(kBeta);
    for (uint32_t p = 0u; p < PolyphaseTpTable::kPhases; ++p) {
        if (p == 0u) {
            for (uint32_t k = 0u; k < PolyphaseTpTable::kTaps; ++k) out.h[0][k] = 0.0f;
            out.h[0][PolyphaseTpTable::kCenterTap] = 1.0f;
            continue;
        }
        const double center = static_cast<double>(PolyphaseTpTable::kCenterTap) + static_cast<double>(p) * 0.25;
        const double half = static_cast<double>(PolyphaseTpTable::kTaps) * 0.5;
        double row[PolyphaseTpTable::kTaps]{};
        double row_sum = 0.0;
        for (uint32_t k = 0u; k < PolyphaseTpTable::kTaps; ++k) {
            const double d = static_cast<double>(k) - center;
            const double sinc = (std::fabs(d) < 1e-12) ? 1.0 : (std::sin(kPi * d) / (kPi * d));
            const double u = d / half;
            const double win = (std::fabs(u) <= 1.0) ? (bessel_i0(kBeta * std::sqrt(std::max(0.0, 1.0 - u * u))) * inv_i0) : 0.0;
            row[k] = sinc * win;
            row_sum += row[k];
        }
        for (uint32_t k = 0u; k < PolyphaseTpTable::kTaps; ++k)
            out.h[p][k] = static_cast<float>(row[k] / row_sum);
    }
    return out;
}

/* Pre-initialized at module load before main() — zero _Init_thread_header / __cxa_guard_acquire mutex in RT! */
const PolyphaseTpTable kTruePeak4xTable = build_true_peak_4x_table();
} /* namespace */

const PolyphaseTpTable &true_peak_4x_table() {
    return kTruePeak4xTable;
}

void TruePeakDetector4x::reset() {
    std::memset(hist_, 0, sizeof(hist_));
    pos_ = 15u;
}

float TruePeakDetector4x::process_sample(float x) {
    const PolyphaseTpTable &T = true_peak_4x_table();
    hist_[pos_] = x;
    hist_[pos_ + 16u] = x;
    const float *v = &hist_[pos_];
    pos_ = (pos_ == 0u) ? 15u : (pos_ - 1u);

    float pk = std::fabs(v[PolyphaseTpTable::kCenterTap]);
#if defined(__ARM_NEON)
    const float32x4_t v0 = vld1q_f32(v + 0);
    const float32x4_t v1 = vld1q_f32(v + 4);
    const float32x4_t v2 = vld1q_f32(v + 8);
    const float32x4_t v3 = vld1q_f32(v + 12);
    for (uint32_t p = 1u; p < 4u; ++p) {
        const float *h = T.h[p];
        float32x4_t acc = vmulq_f32(v0, vld1q_f32(h + 0));
        acc = vmlaq_f32(acc, v1, vld1q_f32(h + 4));
        acc = vmlaq_f32(acc, v2, vld1q_f32(h + 8));
        acc = vmlaq_f32(acc, v3, vld1q_f32(h + 12));
        const float y = std::fabs(vaddvq_f32(acc));
        if (y > pk) pk = y;
    }
#elif defined(__AVX2__)
    const __m256 v0 = _mm256_loadu_ps(v + 0);
    const __m256 v1 = _mm256_loadu_ps(v + 8);
    for (uint32_t p = 1u; p < 4u; ++p) {
        const float *h = T.h[p];
        __m256 acc = _mm256_add_ps(_mm256_mul_ps(v0, _mm256_load_ps(h + 0)),
                                   _mm256_mul_ps(v1, _mm256_load_ps(h + 8)));
        const __m128 hi = _mm256_extractf128_ps(acc, 1);
        __m128 s = _mm_add_ps(_mm256_castps256_ps128(acc), hi);
        s = _mm_add_ps(s, _mm_movehl_ps(s, s));
        s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
        const float y = std::fabs(_mm_cvtss_f32(s));
        if (y > pk) pk = y;
    }
#else
    for (uint32_t p = 1u; p < 4u; ++p) {
        const float *h = T.h[p];
        float s = 0.0f;
        for (uint32_t k = 0u; k < 16u; ++k) s += v[k] * h[k];
        const float y = std::fabs(s);
        if (y > pk) pk = y;
    }
#endif
    return pk;
}

float TruePeakDetector4x::process_block(const float *x, uint32_t n) {
    float blk_max = 0.0f;
    for (uint32_t i = 0u; i < n; ++i) {
        const float pk = process_sample(x[i]);
        if (pk > blk_max) blk_max = pk;
    }
    return blk_max;
}

LoudnessMeterR128::LoudnessMeterR128()
    : hist_i_cnt_(kHistBins, 0u),
      hist_i_sum_(kHistBins, 0.0),
      hist_lra_cnt_(kHistBins, 0u) {}

void LoudnessMeterR128::prepare(double sample_rate) {
    fs_ = sample_rate > 1000.0 ? sample_rate : 48000.0;
    hop_100ms_ = std::max<uint32_t>(1u, static_cast<uint32_t>(std::llround(fs_ * 0.100)));
    corr_a_ = 1.0 - std::exp(-1.0 / std::max(1.0, fs_ * 0.300));

    /* Analytic ITU-R BS.1770-4 K-weighting synthesis in float64 (reproduces 48 kHz Table 1 & 2 to 1e-14) */
    constexpr double kF0_1 = 1681.974450955533;
    constexpr double kG_1  = 3.999843853973347;
    constexpr double kQ_1  = 0.7071752369554196;
    const double K1 = std::tan(kPi * kF0_1 / fs_);
    const double Vh = std::pow(10.0, kG_1 / 20.0);
    const double Vb = std::pow(Vh, 0.4996667741545416);
    const double a0_1 = 1.0 + K1 / kQ_1 + K1 * K1;

    Biquad64 s1{};
    s1.b0 = (Vh + Vb * K1 / kQ_1 + K1 * K1) / a0_1;
    s1.b1 = 2.0 * (K1 * K1 - Vh) / a0_1;
    s1.b2 = (Vh - Vb * K1 / kQ_1 + K1 * K1) / a0_1;
    s1.a1 = 2.0 * (K1 * K1 - 1.0) / a0_1;
    s1.a2 = (1.0 - K1 / kQ_1 + K1 * K1) / a0_1;

    constexpr double kF0_2 = 38.13547087602444;
    constexpr double kQ_2  = 0.5003270373238773;
    const double K2 = std::tan(kPi * kF0_2 / fs_);
    const double a0_2 = 1.0 + K2 / kQ_2 + K2 * K2;
    const double K2_48 = std::tan(kPi * kF0_2 / 48000.0);
    const double hf_itu = 1.0 + K2_48 / kQ_2 + K2_48 * K2_48;

    Biquad64 s2{};
    s2.b0 =  hf_itu / a0_2;
    s2.b1 = -2.0 * hf_itu / a0_2;
    s2.b2 =  hf_itu / a0_2;
    s2.a1 =  2.0 * (K2 * K2 - 1.0) / a0_2;
    s2.a2 =  (1.0 - K2 / kQ_2 + K2 * K2) / a0_2;

    kw_s1_l_ = s1; kw_s1_r_ = s1;
    kw_s2_l_ = s2; kw_s2_r_ = s2;
    reset();
}

void LoudnessMeterR128::reset() {
    hop_acc_cnt_ = 0u;
    hop_energy_acc_ = 0.0;
    kw_s1_l_.reset_state(); kw_s2_l_.reset_state();
    kw_s1_r_.reset_state(); kw_s2_r_.reset_state();
    tp_l_.reset(); tp_r_.reset();
    tp_decay_lin_ = 0.0f;
    tp_max_lin_ = 0.0f;
    corr_ll_ = 0.0; corr_rr_ = 0.0; corr_lr_ = 0.0;

    sub_100ms_.fill(0.0);
    sub_w_ = 0u;
    sub_total_ = 0u;

    std::fill(hist_i_cnt_.begin(), hist_i_cnt_.end(), 0u);
    std::fill(hist_i_sum_.begin(), hist_i_sum_.end(), 0.0);
    i_abs_sum_ = 0.0;
    i_abs_cnt_ = 0u;
    i_max_bin_ = 0u;

    std::fill(hist_lra_cnt_.begin(), hist_lra_cnt_.end(), 0u);
    lra_abs_sum_ = 0.0;
    lra_abs_cnt_ = 0u;
    lra_max_bin_ = 0u;

    sec_tick_ = 0u;
    for (auto &h : history_s_) h.store(-120.0f, std::memory_order_relaxed);
    history_total_.store(0u, std::memory_order_release);

    pub_m_.store(-120.0f, std::memory_order_relaxed);
    pub_s_.store(-120.0f, std::memory_order_relaxed);
    pub_i_.store(-120.0f, std::memory_order_relaxed);
    pub_lra_.store(0.0f, std::memory_order_relaxed);
    pub_tp_.store(-120.0f, std::memory_order_relaxed);
    pub_tp_max_.store(-120.0f, std::memory_order_relaxed);
    pub_corr_.store(0.0f, std::memory_order_relaxed);
    pub_gated_cnt_.store(0u, std::memory_order_relaxed);
}

void LoudnessMeterR128::process_stereo(const float *l, const float *r, uint32_t n, uint32_t reset_gen) {
    if (reset_gen != last_reset_gen_) {
        last_reset_gen_ = reset_gen;
        /* Reset Integrated, LRA, History, Max True-Peak Hold & block window accumulators so zero
           pre-reset audio leaks into the new program's 400 ms Integrated or 3.0 s LRA blocks */
        hop_acc_cnt_ = 0u;
        hop_energy_acc_ = 0.0;
        kw_s1_l_.reset_state(); kw_s2_l_.reset_state();
        kw_s1_r_.reset_state(); kw_s2_r_.reset_state();
        tp_l_.reset(); tp_r_.reset();
        tp_decay_lin_ = 0.0f;
        sub_100ms_.fill(0.0);
        sub_w_ = 0u;
        sub_total_ = 0u;
        std::fill(hist_i_cnt_.begin(), hist_i_cnt_.end(), 0u);
        std::fill(hist_i_sum_.begin(), hist_i_sum_.end(), 0.0);
        i_abs_sum_ = 0.0;
        i_abs_cnt_ = 0u;
        i_max_bin_ = 0u;
        std::fill(hist_lra_cnt_.begin(), hist_lra_cnt_.end(), 0u);
        lra_abs_sum_ = 0.0;
        lra_abs_cnt_ = 0u;
        lra_max_bin_ = 0u;
        tp_max_lin_ = 0.0f;
        sec_tick_ = 0u;
        for (auto &h : history_s_) h.store(-120.0f, std::memory_order_relaxed);
        history_total_.store(0u, std::memory_order_release);
        pub_i_.store(-120.0f, std::memory_order_relaxed);
        pub_lra_.store(0.0f, std::memory_order_relaxed);
        pub_tp_max_.store(-120.0f, std::memory_order_relaxed);
        pub_gated_cnt_.store(0u, std::memory_order_relaxed);
    }
    if (n == 0u) return;

    /* 1. 4x Oversampled True-Peak detection */
    const float pk_l = tp_l_.process_block(l, n);
    const float pk_r = tp_r_.process_block(r, n);
    const float blk_tp = std::max(pk_l, pk_r);
    const float decay = static_cast<float>(std::exp(-static_cast<double>(n) / (fs_ * 0.45)));
    tp_decay_lin_ = std::max(blk_tp, tp_decay_lin_ * decay);
    if (blk_tp > tp_max_lin_) tp_max_lin_ = blk_tp;
    pub_tp_.store(lin_to_dbtp(tp_decay_lin_), std::memory_order_relaxed);
    pub_tp_max_.store(lin_to_dbtp(tp_max_lin_), std::memory_order_relaxed);

    /* 2. K-weighting + 100 ms energy gating accumulator + stereo phase correlation */
    Biquad64 s1l = kw_s1_l_, s2l = kw_s2_l_;
    Biquad64 s1r = kw_s1_r_, s2r = kw_s2_r_;
    const double ca = corr_a_, cb = 1.0 - corr_a_;
    double cll = corr_ll_, crr = corr_rr_, clr = corr_lr_;
    uint32_t cnt = hop_acc_cnt_;
    const uint32_t hop = hop_100ms_;
    double e_acc = hop_energy_acc_;

    for (uint32_t i = 0u; i < n; ++i) {
        const double xl = static_cast<double>(l[i]);
        const double xr = static_cast<double>(r[i]);
        cll = cb * cll + ca * (xl * xl);
        crr = cb * crr + ca * (xr * xr);
        clr = cb * clr + ca * (xl * xr);

        const double yl = s2l.tick(s1l.tick(xl));
        const double yr = s2r.tick(s1r.tick(xr));
        e_acc += yl * yl + yr * yr;
        if (++cnt >= hop) {
            step_100ms(e_acc / static_cast<double>(hop));
            e_acc = 0.0;
            cnt = 0u;
        }
    }

    kw_s1_l_ = s1l; kw_s2_l_ = s2l;
    kw_s1_r_ = s1r; kw_s2_r_ = s2r;
    corr_ll_ = cll; corr_rr_ = crr; corr_lr_ = clr;
    hop_acc_cnt_ = cnt;
    hop_energy_acc_ = e_acc;

    const double denom = std::sqrt(cll * crr);
    const float corr_val = (denom > 1e-12) ? static_cast<float>(std::clamp(clr / denom, -1.0, 1.0)) : 0.0f;
    pub_corr_.store(corr_val, std::memory_order_relaxed);
}

void LoudnessMeterR128::step_100ms(double mean_energy_100ms) {
    sub_100ms_[sub_w_] = mean_energy_100ms;
    const uint32_t newest = sub_w_;
    sub_w_ = (sub_w_ + 1u) % 30u;
    ++sub_total_;

    /* Momentary Loudness (M: 400 ms = 4 x 100 ms blocks) */
    const uint32_t n_m = static_cast<uint32_t>(std::min<uint64_t>(4u, sub_total_));
    double sum_m = 0.0;
    for (uint32_t k = 0u; k < n_m; ++k) sum_m += sub_100ms_[(newest + 30u - k) % 30u];
    const double z_m = sum_m / static_cast<double>(n_m);
    const float lufs_m = energy_to_lufs(z_m);
    pub_m_.store(lufs_m, std::memory_order_relaxed);

    /* Short-Term Loudness (S: 3.0 s = 30 x 100 ms blocks) */
    const uint32_t n_s = static_cast<uint32_t>(std::min<uint64_t>(30u, sub_total_));
    double sum_s = 0.0;
    for (uint32_t k = 0u; k < n_s; ++k) sum_s += sub_100ms_[(newest + 30u - k) % 30u];
    const double z_s = sum_s / static_cast<double>(n_s);
    const float lufs_s = energy_to_lufs(z_s);
    pub_s_.store(lufs_s, std::memory_order_relaxed);

    /* 5-minute Short-Term history (1 point every 10 x 100 ms = 1.0 s) */
    if (++sec_tick_ >= 10u) {
        sec_tick_ = 0u;
        const uint64_t idx = history_total_.load(std::memory_order_relaxed);
        history_s_[idx % kHistoryPoints].store(lufs_s, std::memory_order_relaxed);
        history_total_.store(idx + 1u, std::memory_order_release);
    }

    /* Integrated Loudness (I): EBU R128 400 ms gating blocks (75% overlap => every 100 ms once sub_total_ >= 4) */
    if (sub_total_ >= 4u) {
        const double l_g = -0.691 + 10.0 * std::log10(std::max(z_m, 1e-20));
        if (l_g > -70.0) {
            const uint32_t bin = lufs_to_bin(l_g);
            hist_i_cnt_[bin] += 1u;
            hist_i_sum_[bin] += z_m;
            i_abs_sum_ += z_m;
            i_abs_cnt_ += 1u;
            if (bin > i_max_bin_) i_max_bin_ = bin;

            const double gamma_a = -0.691 + 10.0 * std::log10(i_abs_sum_ / static_cast<double>(i_abs_cnt_));
            const double gamma_r = gamma_a - 10.0;
            const uint32_t b_rel = (gamma_r <= -70.0) ? 0u : lufs_to_bin(gamma_r);
            double rel_sum = 0.0;
            uint64_t rel_cnt = 0u;
            for (uint32_t b = b_rel; b <= i_max_bin_; ++b) {
                rel_cnt += hist_i_cnt_[b];
                rel_sum += hist_i_sum_[b];
            }
            if (rel_cnt > 0u) {
                pub_i_.store(energy_to_lufs(rel_sum / static_cast<double>(rel_cnt)), std::memory_order_relaxed);
                pub_gated_cnt_.store(rel_cnt, std::memory_order_relaxed);
            }
        }
    }

    /* Loudness Range (LRA, EBU Tech 3342): 3.0 s blocks every 100 ms once sub_total_ >= 30 (-70 LUFS & -20 LU gates) */
    if (sub_total_ >= 30u) {
        const double l_s = -0.691 + 10.0 * std::log10(std::max(z_s, 1e-20));
        if (l_s >= -70.0) {
            const uint32_t bin = lufs_to_bin(l_s);
            hist_lra_cnt_[bin] += 1u;
            lra_abs_sum_ += z_s;
            lra_abs_cnt_ += 1u;
            if (bin > lra_max_bin_) lra_max_bin_ = bin;

            const double lra_gamma_a = -0.691 + 10.0 * std::log10(lra_abs_sum_ / static_cast<double>(lra_abs_cnt_));
            const double lra_gamma_r = lra_gamma_a - 20.0;
            const uint32_t b_rel = (lra_gamma_r <= -70.0) ? 0u : lufs_to_bin(lra_gamma_r);
            uint64_t rel_cnt = 0u;
            for (uint32_t b = b_rel; b <= lra_max_bin_; ++b) rel_cnt += hist_lra_cnt_[b];
            if (rel_cnt >= 2u) {
                const double rank10 = 0.10 * static_cast<double>(rel_cnt);
                const double rank95 = 0.95 * static_cast<double>(rel_cnt);
                uint64_t cum = 0u;
                double p10 = bin_to_lufs(b_rel), p95 = bin_to_lufs(lra_max_bin_);
                bool got10 = false;
                for (uint32_t b = b_rel; b <= lra_max_bin_; ++b) {
                    cum += hist_lra_cnt_[b];
                    if (!got10 && static_cast<double>(cum) >= rank10) {
                        p10 = bin_to_lufs(b);
                        got10 = true;
                    }
                    if (static_cast<double>(cum) >= rank95) {
                        p95 = bin_to_lufs(b);
                        break;
                    }
                }
                pub_lra_.store(static_cast<float>(std::max(0.0, p95 - p10)), std::memory_order_relaxed);
            }
        }
    }
}

LoudnessSnapshot LoudnessMeterR128::snapshot() const {
    LoudnessSnapshot s;
    s.momentary_lufs = pub_m_.load(std::memory_order_relaxed);
    s.short_term_lufs = pub_s_.load(std::memory_order_relaxed);
    s.integrated_lufs = pub_i_.load(std::memory_order_relaxed);
    s.lra_lu = pub_lra_.load(std::memory_order_relaxed);
    s.true_peak_dbtp = pub_tp_.load(std::memory_order_relaxed);
    s.max_true_peak_dbtp = pub_tp_max_.load(std::memory_order_relaxed);
    s.corr_lr = pub_corr_.load(std::memory_order_relaxed);
    s.gated_blocks = pub_gated_cnt_.load(std::memory_order_relaxed);
    return s;
}

uint32_t LoudnessMeterR128::copy_history(float *dst, uint32_t max_pts) const {
    if (dst == nullptr || max_pts == 0u) return 0u;
    const uint64_t total = history_total_.load(std::memory_order_acquire);
    const uint32_t avail = static_cast<uint32_t>(std::min<uint64_t>(total, kHistoryPoints));
    const uint32_t count = std::min(avail, max_pts);
    const uint64_t start = total - count;
    for (uint32_t i = 0u; i < count; ++i)
        dst[i] = history_s_[(start + i) % kHistoryPoints].load(std::memory_order_relaxed);
    return count;
}

} /* namespace daw::dsp */
