#include "speech_clean.hpp"

#include "core/daw_core.hpp"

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

float one_pole_coef(double fs, double ms) {
    return static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, fs * ms * 0.001)));
}

void set_svf(ZdfSvf &s, double g, double k, double m0, double m1, double m2) {
    s.a1 = 1.0 / (1.0 + g * (g + k));
    s.a2 = g * s.a1;
    s.a3 = g * s.a2;
    s.m0 = m0;
    s.m1 = m1;
    s.m2 = m2;
}

void set_svf_f(ZdfSvfF &s, double g, double k, double m0, double m1, double m2) {
    const double a1 = 1.0 / (1.0 + g * (g + k));
    const double a2 = g * a1;
    const double a3 = g * a2;
    s.a1 = static_cast<float>(a1);
    s.a2 = static_cast<float>(a2);
    s.a3 = static_cast<float>(a3);
    s.m0 = static_cast<float>(m0);
    s.m1 = static_cast<float>(m1);
    s.m2 = static_cast<float>(m2);
}

/* Precomputed half-size real-FFT twiddles exp(-j * 2*pi * k / N) for N = 64 and N = 128 (0 runtime trig calls) */
struct RealFftTwiddles {
    float c64[33], s64[33];
    float c128[65], s128[65];
};

const RealFftTwiddles &real_fft_twiddles() {
    static const RealFftTwiddles T = []() {
        RealFftTwiddles out{};
        for (uint32_t k = 0; k <= 32u; ++k) {
            const double a = 2.0 * kPi * static_cast<double>(k) / 64.0;
            out.c64[k] = static_cast<float>(std::cos(a));
            out.s64[k] = static_cast<float>(std::sin(a));
        }
        for (uint32_t k = 0; k <= 64u; ++k) {
            const double a = 2.0 * kPi * static_cast<double>(k) / 128.0;
            out.c128[k] = static_cast<float>(std::cos(a));
            out.s128[k] = static_cast<float>(std::sin(a));
        }
        return out;
    }();
    return T;
}

/* Precomputed twiddle steps for small power-of-two radix-2 FFT (N <= 256, 0 runtime trig calls) */
struct SmallFftLut {
    float cos_step[9];
    float sin_step[9];
};

const SmallFftLut &small_fft_lut() {
    static const SmallFftLut L = []() {
        SmallFftLut out{};
        for (uint32_t s = 1u; s <= 8u; ++s) {
            const uint32_t len = 1u << s;
            const double ang = 2.0 * kPi / static_cast<double>(len);
            out.cos_step[s] = static_cast<float>(std::cos(ang));
            out.sin_step[s] = static_cast<float>(std::sin(ang));
        }
        return out;
    }();
    return L;
}

/* In-place power-of-two radix-2 complex FFT (N <= 128, 0 allocations, 0 trig calls) */
void small_fft(float *re, float *im, uint32_t N, bool inverse) {
    uint32_t j = 0u;
    for (uint32_t i = 1u; i < N; ++i) {
        uint32_t bit = N >> 1u;
        while ((j & bit) != 0u) { j ^= bit; bit >>= 1u; }
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    const SmallFftLut &lut = small_fft_lut();
    const float sgn = inverse ? 1.0f : -1.0f;
    for (uint32_t stage = 1u, len = 2u; len <= N; ++stage, len <<= 1u) {
        const float wr_step = lut.cos_step[stage];
        const float wi_step = sgn * lut.sin_step[stage];
        const uint32_t half = len >> 1u;
        for (uint32_t i = 0u; i < N; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (uint32_t k = 0u; k < half; ++k) {
                const uint32_t u = i + k, v = u + half;
                const float tr = re[v] * wr - im[v] * wi;
                const float ti = re[v] * wi + im[v] * wr;
                re[v] = re[u] - tr;
                im[v] = im[u] - ti;
                re[u] += tr;
                im[u] += ti;
                const float nwr = wr * wr_step - wi * wi_step;
                wi = wr * wi_step + wi * wr_step;
                wr = nwr;
            }
        }
    }
    if (inverse) {
        const float inv = 1.0f / static_cast<float>(N);
        for (uint32_t i = 0u; i < N; ++i) { re[i] *= inv; im[i] *= inv; }
    }
}

/* Fast zero-padded N_fft-point real forward & inverse FFT on W_win active samples using (N_fft/2)-pt complex FFT */
void real_fft_forward(const float *time_in, const float *win, float *out_re, float *out_im,
                      float *work_re, float *work_im, uint32_t W_win, uint32_t N_fft) {
    const uint32_t M = N_fft >> 1u;
    const uint32_t M_win = W_win >> 1u;
    for (uint32_t i = 0; i < M_win; ++i) {
        work_re[i] = time_in[2u * i] * win[2u * i];
        work_im[i] = time_in[2u * i + 1u] * win[2u * i + 1u];
    }
    for (uint32_t i = M_win; i < M; ++i) {
        work_re[i] = 0.0f;
        work_im[i] = 0.0f;
    }
    small_fft(work_re, work_im, M, false);
    const RealFftTwiddles &tw = real_fft_twiddles();
    const float *tc = (N_fft == 128u) ? tw.c128 : tw.c64;
    const float *ts = (N_fft == 128u) ? tw.s128 : tw.s64;

    out_re[0] = work_re[0] + work_im[0];
    out_im[0] = 0.0f;
    out_re[M] = work_re[0] - work_im[0];
    out_im[M] = 0.0f;

    for (uint32_t k = 1u; k < M; ++k) {
        const uint32_t nk = M - k;
        const float er = 0.5f * (work_re[k] + work_re[nk]);
        const float ei = 0.5f * (work_im[k] - work_im[nk]);
        const float or_ = 0.5f * (work_im[k] + work_im[nk]);
        const float oi  = 0.5f * (work_re[nk] - work_re[k]);
        const float c = tc[k], s = ts[k];
        out_re[k] = er + (or_ * c + oi * s);
        out_im[k] = ei + (oi * c - or_ * s);
    }
}

void real_fft_inverse_ola(const float *in_re, const float *in_im, const float *win, float *ola_out,
                          float *work_re, float *work_im, uint32_t W_win, uint32_t N_fft) {
    const uint32_t M = N_fft >> 1u;
    const uint32_t M_win = W_win >> 1u;
    const RealFftTwiddles &tw = real_fft_twiddles();
    const float *tc = (N_fft == 128u) ? tw.c128 : tw.c64;
    const float *ts = (N_fft == 128u) ? tw.s128 : tw.s64;

    work_re[0] = 0.5f * (in_re[0] + in_re[M]);
    work_im[0] = 0.5f * (in_re[0] - in_re[M]);

    for (uint32_t k = 1u; k < M; ++k) {
        const uint32_t nk = M - k;
        const float xr1 = in_re[k], xi1 = in_im[k];
        const float xr2 = in_re[nk], xi2 = -in_im[nk];
        const float er = 0.5f * (xr1 + xr2);
        const float ei = 0.5f * (xi1 + xi2);
        const float dr = 0.5f * (xr1 - xr2);
        const float di = 0.5f * (xi1 - xi2);
        const float c = tc[k], s = ts[k];
        const float or_ = dr * c - di * s;
        const float oi  = dr * s + di * c;
        work_re[k] = er - oi;
        work_im[k] = ei + or_;
    }
    small_fft(work_re, work_im, M, true);
    for (uint32_t i = 0; i < M_win; ++i) {
        ola_out[2u * i]      += work_re[i] * win[2u * i];
        ola_out[2u * i + 1u] += work_im[i] * win[2u * i + 1u];
    }
}
} /* namespace */

/* ============================================= AdaptiveDeHum ============================================= */

void AdaptiveDeHum::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    reset();
}

void AdaptiveDeHum::reset() {
    tracked_hz_ = cur_60_ ? 60.0f : 50.0f;
    cur_harm_ = 0u;
    freq_locked_ = false;
    for (int i = 0; i < 3; ++i) {
        osc_r_[i] = 1.0;
        osc_i_[i] = 0.0;
        acc_i_[i] = acc_q_[i] = 0.0;
    }
    probe_cnt_ = 0u;
    for (auto &s : notches_) s.reset_state();
}

void AdaptiveDeHum::update_notches(double f0, uint32_t harm) {
    harm = std::clamp(harm, 1u, kMaxHarm);
    constexpr double kNotchQ = 16.0;
    const double k = 1.0 / kNotchQ;
    for (uint32_t m = 0; m < harm; ++m) {
        const double fm = f0 * static_cast<double>(m + 1u);
        if (fm >= 0.48 * fs_) {
            notches_[m].set_identity();
            continue;
        }
        const double s1 = notches_[m].ic1eq, s2 = notches_[m].ic2eq;
        const double g = std::tan(kPi * fm / fs_);
        set_svf(notches_[m], g, k, 1.0, -k, 0.0);
        notches_[m].ic1eq = s1;
        notches_[m].ic2eq = s2;
    }
    cur_harm_ = harm;
}

void AdaptiveDeHum::process(float *x, uint32_t n, bool base_60hz, uint32_t harmonics) {
    const double base = base_60hz ? 60.0 : 50.0;
    const uint32_t harm = std::clamp(harmonics, 1u, kMaxHarm);
    /* Fine +-1.5 Hz Hann-windowed mains frequency discriminator over 200 ms windows (0 trig calls/sample) */
    const uint32_t win_samples = static_cast<uint32_t>(fs_ * 0.20);
    if (base_60hz != cur_60_ || cur_harm_ == 0u) {
        cur_60_ = base_60hz;
        freq_locked_ = false;
        tracked_hz_ = static_cast<float>(base);
        update_notches(base, harm);
        const double f_probes[3] = { base - 1.25, base, base + 1.25 };
        for (int i = 0; i < 3; ++i) {
            const double dph = 2.0 * kPi * f_probes[i] / fs_;
            step_r_[i] = std::cos(dph);
            step_i_[i] = std::sin(dph);
            osc_r_[i] = 1.0;
            osc_i_[i] = 0.0;
            acc_i_[i] = acc_q_[i] = 0.0;
        }
        const double w_dph = 2.0 * kPi / static_cast<double>(win_samples);
        win_sr_ = std::cos(w_dph);
        win_si_ = std::sin(w_dph);
        win_r_ = 1.0;
        win_i_ = 0.0;
        probe_cnt_ = 0u;
    } else if (harm != cur_harm_) {
        update_notches(tracked_hz_, harm);
    }

    for (uint32_t i = 0; i < n; ++i) {
        const double s = x[i];
        const double hw = 0.5 - 0.5 * win_r_; /* exact Hann window weight 0.5 - 0.5*cos(2*pi*n/N) */
        const double sw = s * hw;
        const double nwr = win_r_ * win_sr_ - win_i_ * win_si_;
        win_i_ = win_r_ * win_si_ + win_i_ * win_sr_;
        win_r_ = nwr;

        for (int p = 0; p < 3; ++p) {
            acc_i_[p] += sw * osc_r_[p];
            acc_q_[p] += sw * osc_i_[p];
            const double nr = osc_r_[p] * step_r_[p] - osc_i_[p] * step_i_[p];
            osc_i_[p] = osc_r_[p] * step_i_[p] + osc_i_[p] * step_r_[p];
            osc_r_[p] = nr;
        }
        if (++probe_cnt_ >= win_samples) {
            const double e0 = acc_i_[0] * acc_i_[0] + acc_q_[0] * acc_q_[0];
            const double e1 = acc_i_[1] * acc_i_[1] + acc_q_[1] * acc_q_[1];
            const double e2 = acc_i_[2] * acc_i_[2] + acc_q_[2] * acc_q_[2];
            const double max_e = std::max({ e0, e1, e2 });
            if (max_e > 1e-9 * static_cast<double>(win_samples) * static_cast<double>(win_samples)) {
                const double l0 = std::log(e0 + 1e-18), l1 = std::log(e1 + 1e-18), l2 = std::log(e2 + 1e-18);
                const double den = l0 - 2.0 * l1 + l2;
                double delta = 0.0;
                if (den < -1e-6) delta = std::clamp(1.25 * 0.5 * (l0 - l2) / den, -1.6, 1.6);
                else if (e0 > e1 && e0 > e2) delta = -1.25;
                else if (e2 > e1 && e2 > e0) delta = +1.25;
                const float est = static_cast<float>(base + delta);
                if (!freq_locked_) {
                    tracked_hz_ = est;
                    freq_locked_ = true;
                    update_notches(tracked_hz_, cur_harm_);
                } else {
                    const float next_hz = 0.75f * tracked_hz_ + 0.25f * est;
                    if (std::fabs(next_hz - tracked_hz_) > 0.025f) {
                        tracked_hz_ = next_hz;
                        update_notches(tracked_hz_, cur_harm_);
                    }
                }
            }
            for (int p = 0; p < 3; ++p) {
                const double norm = 1.0 / std::sqrt(std::max(1e-18, osc_r_[p] * osc_r_[p] + osc_i_[p] * osc_i_[p]));
                osc_r_[p] *= norm;
                osc_i_[p] *= norm;
                acc_i_[p] = acc_q_[p] = 0.0;
            }
            win_r_ = 1.0;
            win_i_ = 0.0;
            probe_cnt_ = 0u;
        }

        double v = s;
        for (uint32_t m = 0; m < cur_harm_; ++m) v = notches_[m].tick(v);
        x[i] = static_cast<float>(v);
    }
}

/* ========================================== BarkSpeechDenoiser ========================================== */

void BarkSpeechDenoiser::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    if (fs_ >= 88200.0) {
        win_size_ = 128u; /* 1.333 ms @ 96 kHz (<= 2.0 ms) */
        hop_size_ = 64u;
        fft_size_ = 128u;
    } else {
        win_size_ = 64u;  /* 1.333 ms @ 48 kHz (<= 2.0 ms) */
        hop_size_ = 32u;
        fft_size_ = 64u;
    }
    bins_ = fft_size_ / 2u + 1u;
    win_.fill(0.0f);

    /* Sqrt-Hann window: w^2[n] + w^2[n + hop_size_] == 1.000000 (exact 0.00 dB unity COLA reconstruction!) */
    for (uint32_t i = 0; i < win_size_; ++i)
        win_[i] = static_cast<float>(std::sin(kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(win_size_)));

    /* Non-empty 16-band perceptual Bark partition (every band has >= 1 bin; single-bin resolution on low speech harmonics) */
    static constexpr uint8_t kBarkMap33[33] = {
        0, 1, 2, 3, 4, 5, 6,
        7, 7,  8, 8,  9, 9,
        10, 10, 11, 11, 12, 12,
        13, 13, 13, 14, 14, 14, 14,
        15, 15, 15, 15, 15, 15, 15
    };
    if (bins_ == 33u) {
        for (uint32_t k = 0; k < 33u; ++k) bin_band_[k] = kBarkMap33[k];
    } else {
        for (uint32_t k = 0; k < bins_; ++k) bin_band_[k] = kBarkMap33[std::min<uint32_t>(32u, k / 2u)];
    }
    reset();
}

void BarkSpeechDenoiser::reset() {
    pos_ = 0u;
    hop_cnt_ = 0u;
    learn_hops_left_ = 0u;
    min_tick_ = 0u;
    noise_seeded_ = false;
    in_fifo_.fill(0.0f);
    out_ola_.fill(0.0f);
    out_fifo_.fill(0.0f);
    noise_psd_.fill(1e-9f);
    smooth_pwr_.fill(0.0f);
    min_cand_.fill(1e9f);
    prev_post_snr_.fill(1.0f);
    prev_gain_.fill(1.0f);
    smooth_gain_.fill(1.0f);
}

void BarkSpeechDenoiser::process(float *x, uint32_t n, float max_red_db, uint32_t learn_gen) {
    if (learn_gen != last_learn_gen_) {
        last_learn_gen_ = learn_gen;
        learn_hops_left_ = 48u; /* ~32 ms unbiased room-noise profile capture window */
    }
    if (max_red_db <= 0.05f && learn_hops_left_ == 0u) return;

    uint32_t i = 0u;
    while (i < n) {
        const uint32_t k = std::min(n - i, hop_size_ - hop_cnt_);
        /* Copy input chunk into in_fifo_ before writing out_fifo_ into x in place */
        std::memcpy(in_fifo_.data() + hop_size_ + hop_cnt_, x + i, k * sizeof(float));
        std::memcpy(x + i, out_fifo_.data() + hop_cnt_, k * sizeof(float));
        hop_cnt_ += k;
        i += k;
        if (hop_cnt_ >= hop_size_) {
            hop_cnt_ = 0u;
            const bool force_learn = learn_hops_left_ > 0u;
            if (force_learn) --learn_hops_left_;
            process_hop(max_red_db, force_learn);
            std::memmove(in_fifo_.data(), in_fifo_.data() + hop_size_, hop_size_ * sizeof(float));
            std::memcpy(out_fifo_.data(), out_ola_.data(), hop_size_ * sizeof(float));
            std::memmove(out_ola_.data(), out_ola_.data() + hop_size_, hop_size_ * sizeof(float));
            std::memset(out_ola_.data() + hop_size_, 0, (win_size_ - hop_size_) * sizeof(float));
        }
    }
}

void BarkSpeechDenoiser::process_hop(float max_red_db, bool force_learn) {
    std::array<float, kMaxBins> spec_re{}, spec_im{};
    real_fft_forward(in_fifo_.data(), win_.data(), spec_re.data(), spec_im.data(), re_.data(), im_.data(), win_size_, fft_size_);

    /* Accumulate Bark-band power spectrum */
    std::array<float, kBarkBands> band_pwr{};
    std::array<uint32_t, kBarkBands> band_cnt{};
    float total_pwr = 0.0f;
    for (uint32_t k = 0; k < bins_; ++k) {
        const float p = spec_re[k] * spec_re[k] + spec_im[k] * spec_im[k];
        const uint8_t b = bin_band_[k];
        band_pwr[b] += p;
        ++band_cnt[b];
        total_pwr += p;
    }
    /* ~6-hop (4 ms) smoothed Bark power collapses single-bin exponential variance 10x without smearing syllables */
    for (uint32_t b = 0; b < kBarkBands; ++b) {
        if (band_cnt[b] > 0u) band_pwr[b] /= static_cast<float>(band_cnt[b]);
        smooth_pwr_[b] = noise_seeded_ ? (0.82f * smooth_pwr_[b] + 0.18f * band_pwr[b]) : band_pwr[b];
    }

    /* Unbiased stationary noise PSD tracker:
       - Exact running arithmetic mean on learn frames (zero downward percentile bias on 1-bin bands);
       - Frozen during active speech frames (voice_ratio >= 4.5), with smoothed-power minimum-statistics fallback. */
    if (!noise_seeded_) {
        for (uint32_t b = 0; b < kBarkBands; ++b) {
            const float p = std::max(band_pwr[b], 1e-11f);
            noise_psd_[b] = p;
            min_cand_[b] = p;
        }
        noise_seeded_ = true;
    } else if (force_learn) {
        /* Hop 1 (learn_hops_left_ == 46 after pre-decrement) is the first full 64-sample window */
        if (learn_hops_left_ == 46u) {
            for (uint32_t b = 0; b < kBarkBands; ++b) {
                const float p = std::max(band_pwr[b], 1e-11f);
                noise_psd_[b] = p;
                smooth_pwr_[b] = p;
                min_cand_[b] = 1e9f;
            }
        } else {
            const float inv_k = 1.0f / static_cast<float>(47u - learn_hops_left_);
            for (uint32_t b = 0; b < kBarkBands; ++b)
                noise_psd_[b] += (std::max(band_pwr[b], 1e-11f) - noise_psd_[b]) * inv_k;
        }
        min_tick_ = 0u;
    } else {
        float noise_sum = 0.0f, voice_ratio = 0.0f;
        for (uint32_t b = 0; b < kBarkBands; ++b) {
            noise_sum += noise_psd_[b] * static_cast<float>(std::max(1u, band_cnt[b]));
            if (b >= 1u && band_cnt[b] > 0u) {
                const float n_ref = std::max(noise_psd_[b], 1e-12f);
                const float r = std::max(smooth_pwr_[b], 0.45f * band_pwr[b]) / n_ref;
                voice_ratio = std::max(voice_ratio, r);
            }
        }
        const bool likely_pause = (total_pwr < 1.85f * noise_sum + 1e-9f) && (voice_ratio < 3.5f);
        for (uint32_t b = 0; b < kBarkBands; ++b) {
            const float p = std::max(band_pwr[b], 1e-11f);
            min_cand_[b] = std::min(min_cand_[b], std::max(smooth_pwr_[b], 1e-11f));
            if (likely_pause && smooth_pwr_[b] < 2.2f * noise_psd_[b]) {
                const float p_capped = std::min(p, 2.5f * noise_psd_[b]);
                noise_psd_[b] = 0.97f * noise_psd_[b] + 0.03f * p_capped;
            }
        }
        if (++min_tick_ >= 512u) {
            for (uint32_t b = 0; b < kBarkBands; ++b) {
                if (min_cand_[b] < 1e8f)
                    noise_psd_[b] = std::min(noise_psd_[b], 2.25f * min_cand_[b]);
                min_cand_[b] = std::max(smooth_pwr_[b], 1e-11f);
            }
            min_tick_ = 0u;
        }
    }

    /* Decision-directed Parametric Wiener estimator + 3-tap Bark smoothing */
    const float red_clamped = std::clamp(max_red_db, 0.0f, 18.0f);
    const float g_floor = db_to_gain(-red_clamped);
    const float over_sub = 1.0f + 0.12f * red_clamped;
    std::array<float, kBarkBands> raw_g{};
    for (uint32_t b = 0; b < kBarkBands; ++b) {
        if (band_cnt[b] == 0u) {
            raw_g[b] = (b > 0u) ? raw_g[b - 1u] : 1.0f;
            continue;
        }
        const float n_psd = std::max(noise_psd_[b], 1e-12f);
        const float gamma_true = band_pwr[b] / n_psd;
        const float smooth_snr = smooth_pwr_[b] / n_psd;
        const bool speech_band = (smooth_snr > 3.4f) || (gamma_true > 6.5f && prev_post_snr_[b] > 4.5f);
        const float post_drive = speech_band ? std::max(0.0f, gamma_true - 1.0f)
                                             : std::max(0.0f, (gamma_true / over_sub) - 1.0f);
        const float xi = 0.84f * (prev_gain_[b] * prev_gain_[b] * prev_post_snr_[b]) + 0.16f * post_drive;
        const float g_w = (speech_band || xi > 1.6f) ? (xi / (xi + 0.18f)) : (xi / (xi + 1.40f));
        raw_g[b] = std::clamp(g_w, g_floor, 1.0f);
        prev_post_snr_[b] = std::min(gamma_true, 100.0f);
        prev_gain_[b] = raw_g[b];
    }
    for (uint32_t b = 0; b < kBarkBands; ++b) {
        const float gl = raw_g[b > 0u ? b - 1u : 0u];
        const float gc = raw_g[b];
        const float gr = raw_g[b + 1u < kBarkBands ? b + 1u : b];
        const float gs = (gc > 0.72f) ? gc : (0.04f * gl + 0.92f * gc + 0.04f * gr);
        const float alpha = (gs > smooth_gain_[b]) ? 0.90f : 0.38f;
        smooth_gain_[b] += alpha * (gs - smooth_gain_[b]);
    }

    for (uint32_t k = 0; k < bins_; ++k) {
        const float g = smooth_gain_[bin_band_[k]];
        spec_re[k] *= g;
        spec_im[k] *= g;
    }
    real_fft_inverse_ola(spec_re.data(), spec_im.data(), win_.data(), out_ola_.data(), re_.data(), im_.data(), win_size_, fft_size_);
}

/* ============================================= DeBleedGate ============================================= */

void DeBleedGate::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    att_a_ = one_pole_coef(fs_, 0.8);
    rel_a_ = one_pole_coef(fs_, 90.0);
    reset();
}

void DeBleedGate::reset() {
    hpf_.reset_state();
    lpf_.reset_state();
    c_hpf_ = -1.0f;
    c_lpf_ = -1.0f;
    env_ = 0.0f;
    gain_ = 1.0f;
    hold_left_ = 0u;
    open_state_ = false;
}

float DeBleedGate::process(float *x, uint32_t n, float open_thresh_db, float range_db, float hyst_db,
                           float hold_ms, float sc_hpf_hz, float sc_lpf_hz) {
    const float hpf_hz = std::clamp(sc_hpf_hz, 20.0f, 600.0f);
    const float lpf_hz = std::clamp(sc_lpf_hz, 1000.0f, static_cast<float>(0.48 * fs_));
    if (hpf_hz != c_hpf_) {
        const float s1 = hpf_.ic1eq, s2 = hpf_.ic2eq;
        const double g = std::tan(kPi * hpf_hz / fs_);
        set_svf_f(hpf_, g, 1.41421356, 1.0, -1.41421356, -1.0); /* 12 dB/oct Butterworth HP */
        hpf_.ic1eq = s1; hpf_.ic2eq = s2;
        c_hpf_ = hpf_hz;
    }
    if (lpf_hz != c_lpf_) {
        const float s1 = lpf_.ic1eq, s2 = lpf_.ic2eq;
        const double g = std::tan(kPi * lpf_hz / fs_);
        set_svf_f(lpf_, g, 1.41421356, 0.0, 0.0, 1.0); /* 12 dB/oct Butterworth LP */
        lpf_.ic1eq = s1; lpf_.ic2eq = s2;
        c_lpf_ = lpf_hz;
    }

    const float open_t = db_to_gain(open_thresh_db);
    const float close_t = db_to_gain(open_thresh_db - std::clamp(hyst_db, 0.5f, 15.0f));
    const float floor_g = std::max(1e-4f, db_to_gain(-std::fabs(range_db)));
    const uint32_t hold_samples = static_cast<uint32_t>(std::clamp(hold_ms, 0.0f, 300.0f) * 0.001 * fs_);

    float env = env_, g = gain_, gmin = 1.0f;
    const float att_a = att_a_, rel_a = rel_a_;
    uint32_t hold = hold_left_;
    bool is_open = open_state_;
    ZdfSvfF hpf = hpf_, lpf = lpf_;

    for (uint32_t i = 0; i < n; ++i) {
        const float sc = lpf.tick(hpf.tick(x[i]));
        const float a = std::fabs(sc);
        env = a > env ? (env + (a - env) * 0.35f) : (env + (a - env) * rel_a);

        if (env >= open_t) {
            is_open = true;
            hold = hold_samples;
        } else if (is_open && env < close_t) {
            if (hold > 0u) --hold;
            else is_open = false;
        }

        const float target = is_open ? 1.0f : floor_g;
        g += (target - g) * (target > g ? att_a : rel_a);
        x[i] *= g;
        gmin = std::min(gmin, g);
    }

    hpf_ = hpf;
    lpf_ = lpf;
    env_ = env;
    gain_ = g;
    hold_left_ = hold;
    open_state_ = is_open;
    return gain_to_db(gmin);
}

/* ========================================== SplitBandDeEsser ========================================== */

void SplitBandDeEsser::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    att_a_ = one_pole_coef(fs_, 0.6);
    rel_a_ = one_pole_coef(fs_, 35.0);
    reset();
}

void SplitBandDeEsser::reset() {
    xover_.reset_state();
    c_freq_ = -1.0f;
    sib_env_ = 0.0f;
    full_env_ = 0.0f;
    gain_ = 1.0f;
}

float SplitBandDeEsser::process(float *x, uint32_t n, float freq_hz, float thresh_db, float max_red_db,
                                bool wideband, float *sib_out) {
    const float fc = std::clamp(freq_hz, 3500.0f, static_cast<float>(0.46 * fs_));
    if (fc != c_freq_) {
        const float s1 = xover_.ic1eq, s2 = xover_.ic2eq;
        const double g = std::tan(kPi * fc / fs_);
        set_svf_f(xover_, g, 2.0, 0.0, 0.0, 1.0);
        xover_.ic1eq = s1;
        xover_.ic2eq = s2;
        c_freq_ = fc;
    }

    const float thr_lin = db_to_gain(thresh_db);
    const float thr_sq = thr_lin * thr_lin;
    const float min_g = db_to_gain(-std::clamp(max_red_db, 0.0f, 18.0f));
    float s_env = sib_env_, f_env = full_env_, g = gain_, gmin = 1.0f;
    const float att_a = att_a_, rel_a = rel_a_;
    ZdfSvfF xover = xover_;

    for (uint32_t i = 0; i < n; ++i) {
        const float v0 = x[i];
        const float lp = xover.tick(v0);
        const float hi = v0 - lp; /* exact complementary high-band (lp + hi == v0!) */
        if (sib_out != nullptr) sib_out[i] = hi;

        const float hi_sq = hi * hi;
        const float full_sq = v0 * v0;
        s_env += (hi_sq - s_env) * (hi_sq > s_env ? att_a : rel_a);
        f_env += (full_sq - f_env) * rel_a;

        float target = 1.0f;
        if (s_env > thr_sq && s_env > 0.18f * (f_env + 1e-10f)) {
            const float hi_rms = std::sqrt(s_env);
            const float over = thr_lin / std::max(hi_rms, 1e-7f);
            target = std::clamp(std::sqrt(over * std::sqrt(over)), min_g, 1.0f);
        }
        g += (target - g) * (target < g ? att_a : rel_a);
        if (wideband) x[i] = v0 * g;
        else          x[i] = lp + hi * g;
        gmin = std::min(gmin, g);
    }

    xover_ = xover;
    sib_env_ = s_env;
    full_env_ = f_env;
    gain_ = g;
    return gain_to_db(gmin);
}

} /* namespace daw::dsp */
