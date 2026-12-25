#include "broadcast_eq.hpp"

#include "core/daw_core.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace daw::dsp {

namespace {
constexpr double kPi = 3.14159265358979323846264338327950288;
constexpr double kSqrt2 = 1.41421356237309504880168872420969808;

/* ---------------- Analytical 10th-Order (N=10, 5-Stage) Cauer / Elliptic Prototype ----------------
 * Passband ripple Rp = 0.05 dB, Stopband attenuation As = 95.0 dB (>= 90 dB equiripple stopband!).
 * Computed in float64 using Arithmetic-Geometric Mean (AGM) & Landen descending transformation. */
struct EllipticStageProto {
    double wp; /* normalized analog pole frequency (rad/s, passband edge = 1.0) */
    double qp; /* pole Q */
    double wz; /* normalized analog transmission zero frequency (> 1/k) */
};

struct Elliptic10Proto {
    std::array<EllipticStageProto, 5> s{};
    double dc_corr = 1.0; /* 1 / sqrt(1 + ep^2) even-order passband ripple normalization */
};

/* Complete elliptic integral K(k) via AGM (accurate to ~1e-16 in 7 steps) */
double ellip_K(double k) {
    k = std::clamp(k, 0.0, 0.999999999999999);
    double a = 1.0;
    double b = std::sqrt(std::max(1e-30, (1.0 - k) * (1.0 + k)));
    for (int i = 0; i < 8; ++i) {
        const double an = 0.5 * (a + b);
        b = std::sqrt(a * b);
        a = an;
    }
    return kPi / (2.0 * a);
}

/* Jacobi elliptic sn(v * K(k), k) for complex normalized argument v, via exact Gauss-Landen ascending recurrence,
   and cd(u * K(k), k) == sn((1 - u) * K(k), k) identically across the complex plane. */
std::complex<double> ellip_sne(std::complex<double> v, double k) {
    constexpr int M = 7;
    double ks[M + 1];
    ks[0] = std::clamp(k, 1e-15, 0.999999999999999);
    for (int n = 0; n < M; ++n) {
        const double kp = std::sqrt(std::max(1e-30, (1.0 - ks[n]) * (1.0 + ks[n])));
        ks[n + 1] = (1.0 - kp) / (1.0 + kp);
    }
    std::complex<double> s = std::sin((kPi * 0.5) * v);
    for (int n = M - 1; n >= 0; --n) {
        const double kn1 = ks[n + 1];
        s = ((1.0 + kn1) * s) / (1.0 + kn1 * s * s);
    }
    return s;
}

std::complex<double> ellip_cde(std::complex<double> u, double k) {
    return ellip_sne(std::complex<double>(1.0, 0.0) - u, k);
}

/* Jacobi sn(u * K(k), k) for real u in [0, 1] */
double ellip_sne_real(double u, double k) {
    return ellip_sne(std::complex<double>(u, 0.0), k).real();
}

const Elliptic10Proto &cauer10_proto() {
    static const Elliptic10Proto P = []() {
        Elliptic10Proto out{};
        constexpr int N = 10;
        constexpr double Rp_db = 0.05;
        constexpr double As_db = 95.0;
        const double ep = std::sqrt(std::pow(10.0, Rp_db * 0.1) - 1.0);
        const double es = std::sqrt(std::pow(10.0, As_db * 0.1) - 1.0);
        const double k1 = ep / es;
        const double k1p = std::sqrt(std::max(1e-30, (1.0 - k1) * (1.0 + k1)));
        const double target_ratio = ellip_K(k1p) / ellip_K(k1); /* = N * K(kp) / K(k) */

        /* Bisection for exact selectivity k = Wp / Ws */
        double lo = 0.1, hi = 0.9999;
        for (int it = 0; it < 64; ++it) {
            const double mid = 0.5 * (lo + hi);
            const double mp = std::sqrt(std::max(1e-30, (1.0 - mid) * (1.0 + mid)));
            const double r = static_cast<double>(N) * ellip_K(mp) / ellip_K(mid);
            if (r > target_ratio) lo = mid; /* K(kp)/K(k) decreases monotonically with k */
            else hi = mid;
        }
        const double k = 0.5 * (lo + hi);

        /* Solve sn(N * v0 * K(k1'), k1') = 1 / sqrt(1 + ep^2) for normalized imaginary shift v0 */
        const double want_sn = 1.0 / std::sqrt(1.0 + ep * ep);
        double vlo = 0.0, vhi = 1.0;
        for (int it = 0; it < 64; ++it) {
            const double vm = 0.5 * (vlo + vhi);
            if (ellip_sne_real(vm, k1p) < want_sn) vlo = vm;
            else vhi = vm;
        }
        const double kp = std::sqrt(std::max(1e-30, (1.0 - k) * (1.0 + k)));
        const double v0_norm = (0.5 * (vlo + vhi)) * (ellip_K(kp) / ellip_K(k));

        for (int m = 1; m <= 5; ++m) {
            const double um = static_cast<double>(2 * m - 1) / static_cast<double>(N);
            const double cd_u = ellip_cde(std::complex<double>(um, 0.0), k).real();
            const double wz = 1.0 / (k * cd_u);
            const std::complex<double> p = std::complex<double>(0.0, 1.0) * ellip_cde(std::complex<double>(um, -v0_norm), k);
            const double wp = std::abs(p);
            const double re_abs = std::max(1e-12, std::abs(p.real()));
            const double qp = wp / (2.0 * re_abs);
            out.s[static_cast<size_t>(m - 1)] = { wp, qp, wz };
        }
        out.dc_corr = 1.0 / std::sqrt(1.0 + ep * ep);
        return out;
    }();
    return P;
}

void set_svf_core(ZdfSvf &s, double g, double k, double m0, double m1, double m2) {
    s.a1 = 1.0 / (1.0 + g * (g + k));
    s.a2 = g * s.a1;
    s.a3 = g * s.a2;
    s.m0 = m0;
    s.m1 = m1;
    s.m2 = m2;
}

/* Exact bijective mapping from normalized digital biquad (b0 + b1*z^-1 + b2*z^-2)/(1 + a1*z^-1 + a2*z^-2)
   to trapezoidal ZDF SVF (g, k, m0, m1, m2) with zero low-frequency quantization noise shelf. */
void biquad_to_svf(double b0, double b1, double b2, double a1, double a2,
                   ZdfSvf &s, double &g_out, double &k_out) {
    const double d0 = std::max(1e-15, 1.0 + a1 + a2);
    const double d2 = std::max(1e-15, 1.0 - a1 + a2);
    const double d1 = std::max(1e-15, 2.0 * (1.0 - a2));
    const double root = std::sqrt(d0 * d2);
    const double g = std::sqrt(d0 / d2);
    const double k = d1 / root;
    const double n2 = (b0 - b1 + b2) / d2;
    const double n1 = 2.0 * (b0 - b2) / root;
    const double n0 = (b0 + b1 + b2) / d0;
    set_svf_core(s, g, k, n2, n1 - k * n2, n0 - n2);
    g_out = g;
    k_out = k;
}

/* Complex frequency response H(e^{j*w}) of one ZDF SVF section at w = 2*pi*f/fs.
 * Using bilinear TPT identity: integrator gains replace (s_norm) -> j * tan(w/2) / g! */
std::complex<double> svf_eval(const ZdfSvf &sec, double g, double k, double tan_half_w) {
    if (sec.a1 == 0.0 && sec.a2 == 0.0 && sec.a3 == 0.0) return { sec.m0, 0.0 };
    /* In trapezoidal SVF:
     *   V1(z) / V0(z) = (g * j*T) / (g^2 + g*k*(j*T) + (j*T)^2)  where j*T -> let s = j * tan(w/2):
     *   Wait: exact discrete integrator H_int(z) = g * (1 + z^-1)/(1 - z^-1) = g / (j * tan(w/2))!
     *   Let u = j * tan(w/2) / g (normalized s/wp):
     *     v2 / v0 = 1 / (u^2 + k*u + 1),  v1 / v0 = u / (u^2 + k*u + 1) */
    const std::complex<double> u(0.0, tan_half_w / std::max(g, 1e-18));
    const std::complex<double> den = u * u + k * u + 1.0;
    const std::complex<double> v2 = 1.0 / den;
    const std::complex<double> v1 = u / den;
    return sec.m0 + sec.m1 * v1 + sec.m2 * v2;
}

/* Design one band into up to 5 ZDF SVF sections (+ parallel metadata g_k, k_k for analytical evaluation) */
struct DesignedBand {
    std::array<ZdfSvf, 5> sec{};
    std::array<double, 5> g{};
    std::array<double, 5> k{};
    uint32_t nsec = 0u;
};

DesignedBand make_band(double fs, EqBandType type, EqSlope slope, EqPhaseMode phase_mode,
                       double freq_hz, double gain_db, double user_q) {
    DesignedBand d{};
    const double nyq = 0.496 * fs;
    const double f0 = std::clamp(freq_hz, 10.0, nyq);
    const double q_clamped = std::clamp(user_q, 0.1, 30.0);

    auto push = [&](double g, double k, double m0, double m1, double m2) {
        if (d.nsec >= 5u) return;
        set_svf_core(d.sec[d.nsec], g, k, m0, m1, m2);
        d.g[d.nsec] = g;
        d.k[d.nsec] = k;
        ++d.nsec;
    };

    switch (type) {
    case EqBandType::Bell: {
        if (std::fabs(gain_db) < 1e-4) break;
        const double q_eff = q_clamped / kSqrt2; /* gain-independent symmetric bandwidth */
        const double A = std::pow(10.0, gain_db / 40.0);
        const double G0 = A * A; /* linear peak power gain */
        if (phase_mode == EqPhaseMode::AnalogPhase && gain_db > 0.0) {
            /* Exact Orfanidis (JAES 1997) Nyquist-gain-matched Analog-Phase Bell Boost mapped into ZDF SVF:
               matches analog prototype magnitude & phase up to 18 kHz with zero >20 kHz overshoot, while
               Bell Cut remains pure Zero-Latency ZDF. */
            const double w0 = 2.0 * kPi * f0 / fs;
            const double dw = std::min(0.95 * kPi, w0 / q_eff);
            const double G = G0;        /* linear peak magnitude 10^(gain_db/20) > 1 */
            const double G2 = G * G;
            const double GB2 = G;       /* half-dB power gain 10^(gain_db/20) */
            /* Analog prototype gain squared at Nyquist (Omega = pi): */
            const double d2_om = (kPi * kPi - w0 * w0) * (kPi * kPi - w0 * w0);
            const double num_a = d2_om + G2 * (dw * kPi / std::sqrt(G)) * (dw * kPi / std::sqrt(G));
            const double den_a = d2_om + (dw * kPi / std::sqrt(G)) * (dw * kPi / std::sqrt(G));
            const double G1_2 = std::clamp(num_a / std::max(den_a, 1e-18), 1.0 + 1e-9, GB2 - 1e-6);
            const double G1 = std::sqrt(G1_2);
            const double F = std::fabs(G2 - GB2);
            const double G00 = std::fabs(G2 - 1.0), F00 = std::fabs(GB2 - 1.0);
            const double G01 = std::fabs(G2 - G1),  G11 = std::fabs(G2 - G1_2);
            const double F01 = std::fabs(GB2 - G1), F11 = std::fabs(GB2 - G1_2);
            if (F > 1e-9 && G00 > 1e-9 && F11 > 1e-9) {
                const double t0 = std::tan(0.5 * w0);
                const double W2 = std::sqrt(G11 / G00) * t0 * t0;
                const double dW = (1.0 + std::sqrt(F00 / F11) * W2) * std::tan(0.5 * dw);
                const double C = (F11 * dW * dW - 2.0 * W2 * (F01 - std::sqrt(F00 * F11)));
                const double D = 2.0 * W2 * (G01 - std::sqrt(G00 * G11));
                if (C + D > 1e-15 && G2 * C + GB2 * D > 1e-15) {
                    const double Ao = std::sqrt((C + D) / F);
                    const double Bo = std::sqrt((G2 * C + GB2 * D) / F);
                    const double inv_a0 = 1.0 / (1.0 + W2 + Ao);
                    const double b0 = (G1 + W2 + Bo) * inv_a0;
                    const double b1 = -2.0 * (G1 - W2) * inv_a0;
                    const double b2 = (G1 + W2 - Bo) * inv_a0;
                    const double a1 = -2.0 * (1.0 - W2) * inv_a0;
                    const double a2 = (1.0 + W2 - Ao) * inv_a0;
                    biquad_to_svf(b0, b1, b2, a1, a2, d.sec[0], d.g[0], d.k[0]);
                    d.nsec = 1u;
                    break;
                }
            }
        }
        const double g = std::tan(kPi * f0 / fs);
        const double k = 1.0 / (q_eff * A);
        push(g, k, 1.0, k * (A * A - 1.0), 0.0);
        break;
    }
    case EqBandType::LowShelf: {
        if (std::fabs(gain_db) < 1e-4) break;
        const double q_eff = 0.709 * std::pow(q_clamped, 0.468);
        const double A = std::pow(10.0, gain_db / 40.0);
        const double g = std::tan(kPi * f0 / fs) / std::sqrt(A);
        const double k = 1.0 / q_eff;
        push(g, k, 1.0, k * (A - 1.0), A * A - 1.0);
        break;
    }
    case EqBandType::HighShelf: {
        if (std::fabs(gain_db) < 1e-4) break;
        const double q_eff = 0.709 * std::pow(q_clamped, 0.468);
        const double A = std::pow(10.0, gain_db / 40.0);
        double f_warp = f0;
        if (phase_mode == EqPhaseMode::AnalogPhase && gain_db < 0.0) {
            /* Gentle prewarp relaxation on High-Shelf Cut matches analog phase & upper slope up to 18 kHz */
            const double norm = f0 / fs;
            f_warp = std::min(nyq, f0 * (1.0 - 0.14 * norm * norm));
        }
        const double g = std::tan(kPi * f_warp / fs) * std::sqrt(A);
        const double k = 1.0 / q_eff;
        push(g, k, A * A, k * (1.0 - A) * A, 1.0 - A * A);
        break;
    }
    case EqBandType::FlatTilt: {
        /* 0.2 * G dB/oct linear spectral tilt centered at f0 across 20 Hz..20 kHz via 5 staggered 1st-order Bode
           shelves embedded into ZDF SVF sections, with outer-pole truncation compensation and exact 0.0 dB pivot at f0. */
        if (std::fabs(gain_db) < 1e-4) break;
        const double slope_db_oct = 0.2 * gain_db;
        constexpr double kSpacingOct = 2.25;
        static constexpr double kEdgeWeight[5] = { 1.32, 1.02, 1.00, 1.02, 1.32 };
        for (int m = -2; m <= 2; ++m) {
            const double fm = std::clamp(f0 * std::pow(2.0, m * kSpacingOct), 14.0, 0.475 * fs);
            const double stage_db = slope_db_oct * kSpacingOct * kEdgeWeight[m + 2];
            /* Exact 1st-order shelf H1(u) = (A*u + 1)/(u + A), 40*log10(A) = stage_db, embedded in ZDF SVF via (u+1)/(u+1): */
            const double A = std::pow(10.0, stage_db / 40.0);
            const double sqA = std::sqrt(A);
            const double g = std::tan(kPi * fm / fs) * sqA;
            const double k = (A + 1.0) / sqA;
            push(g, k, A, k * (1.0 - A), (1.0 / A) - A);
        }
        /* Re-normalize exact 0.00 dB pivot at f0 */
        const double th = std::tan(kPi * f0 / fs);
        std::complex<double> h_piv(1.0, 0.0);
        for (uint32_t i = 0; i < d.nsec; ++i) h_piv *= svf_eval(d.sec[i], d.g[i], d.k[i], th);
        const double corr = 1.0 / std::max(std::abs(h_piv), 1e-9);
        d.sec[0].m0 *= corr;
        d.sec[0].m1 *= corr;
        d.sec[0].m2 *= corr;
        break;
    }
    case EqBandType::Notch: {
        const double q_eff = q_clamped / kSqrt2;
        const double g = std::tan(kPi * f0 / fs);
        const double k = 1.0 / q_eff;
        push(g, k, 1.0, -k, 0.0);
        break;
    }
    case EqBandType::AllPass: {
        const double q_eff = q_clamped / kSqrt2;
        const double g = std::tan(kPi * f0 / fs);
        const double k = 1.0 / q_eff;
        push(g, k, 1.0, -2.0 * k, 0.0);
        break;
    }
    case EqBandType::LowCut:
    case EqBandType::HighCut: {
        const bool is_lp = (type == EqBandType::HighCut);
        const double wc = std::tan(kPi * f0 / fs);
        auto push_butter = [&](double q_stage) {
            const double k = 1.0 / q_stage;
            if (is_lp) push(wc, k, 0.0, 0.0, 1.0);          /* LP: v2 */
            else       push(wc, k, 1.0, -k, -1.0);          /* HP: v0 - k*v1 - v2 */
        };
        if (slope == EqSlope::Db12) {
            push_butter(q_clamped / kSqrt2);
        } else if (slope == EqSlope::Db24) {
            push_butter(0.541196100146197);
            push_butter(1.3065629648763766);
        } else if (slope == EqSlope::Db48) {
            for (int s = 1; s <= 4; ++s)
                push_butter(1.0 / (2.0 * std::cos((2 * s - 1) * kPi / 16.0)));
        } else {
            /* 10th-order Cauer/Elliptic Brickwall (5 ZDF SVF stages with finite transmission zeros, <= -95 dB stopband) */
            const Elliptic10Proto &ep = cauer10_proto();
            for (size_t s = 0; s < 5u; ++s) {
                const double k = 1.0 / ep.s[s].qp;
                if (is_lp) {
                    const double gp = std::min(wc * ep.s[s].wp, 250.0);
                    /* H_s(u) = (1 + alpha * u^2) / (u^2 + k*u + 1) = v2 + alpha * v_hp, where u = j*tan(w/2)/gp.
                       Transmission zero at tan(w/2) = wc * wz <=> alpha = (wp / wz)^2! */
                    const double alpha = (ep.s[s].wp / ep.s[s].wz) * (ep.s[s].wp / ep.s[s].wz);
                    const double gain = (s == 0u) ? ep.dc_corr : 1.0;
                    /* m0*v0 + m1*v1 + m2*v2 = gain * (alpha*(v0 - k*v1 - v2) + v2) */
                    push(gp, k, gain * alpha, -gain * alpha * k, gain * (1.0 - alpha));
                } else {
                    /* High-pass transformation s_proto = wc / s_dig:
                       Poles at gp = wc / wp, zeros at gz = wc / wz!
                       H_s(u) = (u^2 + beta) / (u^2 + k*u + 1) = v_hp + beta * v2, where beta = (gz / gp)^2 = (wp / wz)^2! */
                    const double gp = std::max(wc / ep.s[s].wp, 1e-5);
                    const double beta = (ep.s[s].wp / ep.s[s].wz) * (ep.s[s].wp / ep.s[s].wz);
                    const double gain = (s == 0u) ? ep.dc_corr : 1.0;
                    /* gain * ((v0 - k*v1 - v2) + beta*v2) */
                    push(gp, k, gain, -gain * k, gain * (beta - 1.0));
                }
            }
        }
        break;
    }
    }
    return d;
}

/* In-place radix-2 complex FFT (N = power of two, pre-allocated arrays, 0 allocations) */
void fft_complex(float *re, float *im, uint32_t N, bool inverse) {
    uint32_t j = 0u;
    for (uint32_t i = 1u; i < N; ++i) {
        uint32_t bit = N >> 1u;
        while ((j & bit) != 0u) { j ^= bit; bit >>= 1u; }
        j ^= bit;
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
    }
    const double sgn = inverse ? 1.0 : -1.0;
    for (uint32_t len = 2u; len <= N; len <<= 1u) {
        const double ang = sgn * 2.0 * kPi / static_cast<double>(len);
        const float wlen_r = static_cast<float>(std::cos(ang));
        const float wlen_i = static_cast<float>(std::sin(ang));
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
                const float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
    if (inverse) {
        const float inv = 1.0f / static_cast<float>(N);
        for (uint32_t i = 0u; i < N; ++i) { re[i] *= inv; im[i] *= inv; }
    }
}

} /* namespace */

/* ============================================ BroadcastEqParams ============================================ */

void BroadcastEqParams::reset() {
    static constexpr float kDefFreq[kEqBands] = { 100.0f, 180.0f, 400.0f, 1000.0f, 2200.0f, 4500.0f, 8000.0f, 8000.0f };
    static constexpr EqBandType kDefType[kEqBands] = {
        EqBandType::LowShelf, EqBandType::Bell, EqBandType::Bell, EqBandType::Bell,
        EqBandType::Bell, EqBandType::Bell, EqBandType::Bell, EqBandType::HighShelf
    };
    for (uint32_t i = 0; i < kEqBands; ++i) {
        bands[i].on = true;
        bands[i].type = static_cast<uint8_t>(kDefType[i]);
        bands[i].slope = static_cast<uint8_t>(EqSlope::Db24);
        bands[i].freq_hz = kDefFreq[i];
        bands[i].gain_db = 0.0f;
        bands[i].q = (i == 3u) ? static_cast<float>(kSqrt2) : 1.0f; /* Band 3 Q=sqrt(2) -> Q_eff = 1.0 */
        bands[i].dyn_on = false;
        bands[i].dyn_auto = false;
        bands[i].dyn_range_db = 0.0f;
        bands[i].dyn_thresh_db = -24.0f;
        bands[i].dyn_attack_ms = 10.0f;
        bands[i].dyn_release_ms = 200.0f;
    }
    for (auto &fn : fb_notches) {
        fn.active = false;
        fn.freq_hz = 1000.0f;
        fn.gain_db = -30.0f;
        fn.q = 18.0f;
    }
    phase_mode = static_cast<uint8_t>(EqPhaseMode::ZeroLatency);
    saturation = static_cast<uint8_t>(EqSaturation::Clean);
    rta_on = false;
    auto_notch = false;
}

bool BroadcastEqParams::is_flat_bypass() const {
    if (static_cast<EqSaturation>(saturation.load(std::memory_order_relaxed)) != EqSaturation::Clean) return false;
    if (rta_on.load(std::memory_order_relaxed) || auto_notch.load(std::memory_order_relaxed)) return false;
    for (const auto &fn : fb_notches)
        if (fn.active.load(std::memory_order_relaxed)) return false;
    for (const auto &b : bands) {
        if (!b.on.load(std::memory_order_relaxed)) continue;
        const auto t = static_cast<EqBandType>(b.type.load(std::memory_order_relaxed));
        if (t == EqBandType::Notch || t == EqBandType::AllPass || t == EqBandType::LowCut || t == EqBandType::HighCut)
            return false;
        if (b.dyn_on.load(std::memory_order_relaxed) && std::fabs(b.dyn_range_db.load(std::memory_order_relaxed)) > 1e-4f)
            return false;
        if (std::fabs(b.gain_db.load(std::memory_order_relaxed)) > 1e-4f)
            return false;
    }
    return true;
}

/* ========================================== RtaFeedbackAnalyzer ========================================== */

void RtaFeedbackAnalyzer::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    for (uint32_t i = 0; i < kFftSize; ++i)
        win_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(kFftSize)));
    reset();
}

void RtaFeedbackAnalyzer::reset() {
    write_pos_ = 0u;
    hop_acc_ = 0u;
    next_slot_ = 0u;
    cand_bin_ = -1;
    cand_hold_ = 0u;
    ring_pre_.fill(0.0f);
    ring_post_.fill(0.0f);
    mag_pre_db_.fill(-120.0f);
    mag_post_db_.fill(-120.0f);
    for (auto &v : rta_pre_) v.store(-120.0f, std::memory_order_relaxed);
    for (auto &v : rta_post_) v.store(-120.0f, std::memory_order_relaxed);
    ring_hz_.store(0.0f, std::memory_order_relaxed);
    ring_prom_db_.store(0.0f, std::memory_order_relaxed);
    ring_active_.store(false, std::memory_order_relaxed);
}

void RtaFeedbackAnalyzer::push(const float *pre, const float *post, uint32_t n, bool auto_notch_on, BroadcastEqParams &params) {
    for (uint32_t i = 0; i < n; ++i) {
        ring_pre_[write_pos_] = pre[i];
        ring_post_[write_pos_] = post[i];
        write_pos_ = (write_pos_ + 1u) & (kFftSize - 1u);
        if (++hop_acc_ >= (kFftSize / 2u)) {
            hop_acc_ = 0u;
            analyze_frame(auto_notch_on, params);
        }
    }
}

void RtaFeedbackAnalyzer::analyze_frame(bool auto_notch_on, BroadcastEqParams &params) {
    /* Pack BOTH real signals (pre + j*post) into one single 1024-pt complex FFT (2-for-1 real FFT trick!) */
    for (uint32_t i = 0; i < kFftSize; ++i) {
        const uint32_t idx = (write_pos_ + i) & (kFftSize - 1u);
        const float w = win_[i];
        fft_re_[i] = ring_pre_[idx] * w;
        fft_im_[i] = ring_post_[idx] * w;
    }
    fft_complex(fft_re_.data(), fft_im_.data(), kFftSize, false);

    const float norm = 2.0f / (0.5f * static_cast<float>(kFftSize)); /* Hann coherent gain = 0.5 */
    for (uint32_t k = 0; k < kBins; ++k) {
        const uint32_t nk = (k == 0u || k == kFftSize / 2u) ? k : (kFftSize - k);
        const float r1 = fft_re_[k], i1 = fft_im_[k];
        const float r2 = fft_re_[nk], i2 = fft_im_[nk];
        /* X_pre[k] = 0.5 * ((r1 + r2) + j*(i1 - i2)), X_post[k] = 0.5 * ((i1 + i2) + j*(r2 - r1)) */
        const float pr = 0.5f * (r1 + r2) * norm, pi = 0.5f * (i1 - i2) * norm;
        const float qr = 0.5f * (i1 + i2) * norm, qi = 0.5f * (r2 - r1) * norm;
        const float mp = gain_to_db(std::sqrt(pr * pr + pi * pi));
        const float mq = gain_to_db(std::sqrt(qr * qr + qi * qi));
        mag_pre_db_[k] = 0.35f * mag_pre_db_[k] + 0.65f * mp;
        mag_post_db_[k] = 0.35f * mag_post_db_[k] + 0.65f * mq;
    }

    /* Map to 64 log-spaced RTA bins (20 Hz .. 20 kHz) */
    const double bin_hz = fs_ / static_cast<double>(kFftSize);
    for (uint32_t b = 0; b < kRtaBins; ++b) {
        const double f_lo = 20.0 * std::pow(1000.0, static_cast<double>(b) / static_cast<double>(kRtaBins));
        const double f_hi = 20.0 * std::pow(1000.0, static_cast<double>(b + 1u) / static_cast<double>(kRtaBins));
        uint32_t k0 = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::floor(f_lo / bin_hz)), 1, kBins - 2u));
        uint32_t k1 = static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::ceil(f_hi / bin_hz)), static_cast<int>(k0), kBins - 2u));
        float pk_pre = -120.0f, pk_post = -120.0f;
        for (uint32_t k = k0; k <= k1; ++k) {
            pk_pre = std::max(pk_pre, mag_pre_db_[k]);
            pk_post = std::max(pk_post, mag_post_db_[k]);
        }
        rta_pre_[b].store(pk_pre, std::memory_order_relaxed);
        rta_post_[b].store(pk_post, std::memory_order_relaxed);
    }

    /* Narrowband Feedback Ring Finder on Post-EQ spectrum (120 Hz .. 15 kHz):
       Peak-to-Local-Median Ratio (PMR) + multi-frame frequency persistence + quadratic sub-bin interpolation */
    const int kMin = std::max(3, static_cast<int>(std::ceil(120.0 / bin_hz)));
    const int kMax = std::min(static_cast<int>(kBins) - 14, static_cast<int>(std::floor(15000.0 / bin_hz)));
    int best_k = -1;
    float best_prom = 0.0f;
    float neigh[20];
    for (int k = kMin; k <= kMax; ++k) {
        const float v = mag_post_db_[static_cast<size_t>(k)];
        if (v < -48.0f || v < mag_post_db_[static_cast<size_t>(k - 1)] || v < mag_post_db_[static_cast<size_t>(k + 1)]) continue;
        int cnt = 0;
        for (int d = -12; d <= 12; ++d) {
            if (std::abs(d) <= 2) continue;
            const int idx = k + d;
            if (idx >= 1 && idx < static_cast<int>(kBins) - 1 && cnt < 20)
                neigh[cnt++] = mag_post_db_[static_cast<size_t>(idx)];
        }
        if (cnt < 8) continue;
        std::nth_element(neigh, neigh + cnt / 2, neigh + cnt);
        const float med = neigh[cnt / 2];
        const float prom = v - med;
        if (prom > best_prom) {
            best_prom = prom;
            best_k = k;
        }
    }

    if (best_k > 0 && best_prom >= 14.0f) {
        if (cand_bin_ >= 0 && std::abs(best_k - cand_bin_) <= 1) ++cand_hold_;
        else { cand_bin_ = best_k; cand_hold_ = 1u; }

        if (cand_hold_ >= 2u) {
            /* Parabolic interpolation on log-magnitude dB (exact for Gaussian/Hann mainlobe -> <0.15% freq error) */
            const float a = mag_post_db_[static_cast<size_t>(best_k - 1)];
            const float b = mag_post_db_[static_cast<size_t>(best_k)];
            const float c = mag_post_db_[static_cast<size_t>(best_k + 1)];
            const float denom = a - 2.0f * b + c;
            const float delta = std::fabs(denom) > 1e-5f ? std::clamp(0.5f * (a - c) / denom, -0.5f, 0.5f) : 0.0f;
            const float hz = static_cast<float>((static_cast<double>(best_k) + static_cast<double>(delta)) * bin_hz);
            ring_hz_.store(hz, std::memory_order_relaxed);
            ring_prom_db_.store(best_prom, std::memory_order_relaxed);
            ring_active_.store(true, std::memory_order_relaxed);
            if (auto_notch_on && cand_hold_ >= 3u) {
                place_notch(params, hz);
                cand_hold_ = 0u;
            }
        }
    } else {
        cand_hold_ = 0u;
        ring_active_.store(false, std::memory_order_relaxed);
    }
}

void RtaFeedbackAnalyzer::place_notch(BroadcastEqParams &params, float hz) {
    hz = std::clamp(hz, 60.0f, 16000.0f);
    /* Reuse an existing slot if within 2% of the same feedback mode (deepens cut up to -42 dB) */
    for (uint32_t s = 0; s < kFbNotches; ++s) {
        if (params.fb_notches[s].active.load(std::memory_order_relaxed)) {
            const float f_prev = params.fb_notches[s].freq_hz.load(std::memory_order_relaxed);
            if (std::fabs(hz - f_prev) <= 0.02f * f_prev) {
                params.fb_notches[s].freq_hz.store(hz, std::memory_order_relaxed);
                params.fb_notches[s].gain_db.store(-36.0f, std::memory_order_relaxed);
                params.fb_notches[s].q.store(18.0f, std::memory_order_relaxed);
                return;
            }
        }
    }
    const uint32_t slot = next_slot_ % kFbNotches;
    ++next_slot_;
    params.fb_notches[slot].freq_hz.store(hz, std::memory_order_relaxed);
    params.fb_notches[slot].gain_db.store(-36.0f, std::memory_order_relaxed);
    params.fb_notches[slot].q.store(18.0f, std::memory_order_relaxed);
    params.fb_notches[slot].active.store(true, std::memory_order_relaxed);
}

float RtaFeedbackAnalyzer::kill_feedback(BroadcastEqParams &params) {
    float hz = ring_hz_.load(std::memory_order_relaxed);
    if (hz <= 0.0f) {
        /* Fallback when pressed manually with no active ring: pick strongest RTA bin or cycle 1..4 kHz guard notch */
        float best = -200.0f;
        uint32_t best_b = 32u;
        for (uint32_t b = 8; b < kRtaBins - 4u; ++b) {
            const float v = rta_post_[b].load(std::memory_order_relaxed);
            if (v > best) { best = v; best_b = b; }
        }
        if (best > -80.0f)
            hz = static_cast<float>(20.0 * std::pow(1000.0, (static_cast<double>(best_b) + 0.5) / static_cast<double>(kRtaBins)));
        else
            hz = 1000.0f + 500.0f * static_cast<float>(next_slot_ % kFbNotches);
    }
    place_notch(params, hz);
    ring_active_.store(false, std::memory_order_relaxed);
    return hz;
}

void RtaFeedbackAnalyzer::read_rta(float pre_db[kRtaBins], float post_db[kRtaBins]) const {
    for (uint32_t b = 0; b < kRtaBins; ++b) {
        pre_db[b] = rta_pre_[b].load(std::memory_order_relaxed);
        post_db[b] = rta_post_[b].load(std::memory_order_relaxed);
    }
}

/* ============================================== BroadcastEq ============================================== */

void BroadcastEq::prepare(double sample_rate) {
    fs_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    reset_state();
    /* Warm saturation low-frequency (<300 Hz, +6 dB) pre-emphasis & (-6 dB) de-emphasis shelves */
    const DesignedBand pre = make_band(fs_, EqBandType::LowShelf, EqSlope::Db12, EqPhaseMode::ZeroLatency, 300.0, 6.0, 1.0);
    const DesignedBand post = make_band(fs_, EqBandType::LowShelf, EqSlope::Db12, EqPhaseMode::ZeroLatency, 300.0, -6.0, 1.0);
    warm_pre_ = pre.sec[0];
    warm_post_ = post.sec[0];
    rta_.prepare(fs_);
}

void BroadcastEq::reset_state() {
    for (auto &b : bands_) {
        for (auto &s : b.sec) s.reset_state();
        b.sc_bp.reset_state();
        b.fast_env = 0.0f;
        b.slow_env = 0.0f;
        b.cur_dyn_db = 0.0f;
        b.c_type = 255u;
    }
    for (uint32_t i = 0; i < kFbNotches; ++i) {
        notch_sec_[i].reset_state();
        notch_cf_[i] = -1.0f;
    }
    for (auto &m : dyn_mod_db_) m.store(0.0f, std::memory_order_relaxed);
    warm_pre_.reset_state();
    warm_post_.reset_state();
    dc_x1_ = dc_y1_ = 0.0;
    rta_.reset();
}

void BroadcastEq::design_band(BandRuntime &rt, EqBandType type, EqSlope slope, EqPhaseMode phase_mode,
                              double freq_hz, double total_gain_db, double user_q) const {
    const DesignedBand d = make_band(fs_, type, slope, phase_mode, freq_hz, total_gain_db, user_q);
    rt.nsec = d.nsec;
    for (uint32_t i = 0; i < d.nsec; ++i) {
        /* Preserve integrator states ic1eq / ic2eq across smooth Dynamic EQ updates! */
        const double s1 = rt.sec[i].ic1eq, s2 = rt.sec[i].ic2eq;
        rt.sec[i] = d.sec[i];
        rt.sec[i].ic1eq = s1;
        rt.sec[i].ic2eq = s2;
    }
    /* Bandpass sidechain detector at (freq_hz, user_q / sqrt(2)) */
    const double f0 = std::clamp(freq_hz, 20.0, 0.49 * fs_);
    const double g = std::tan(kPi * f0 / fs_);
    const double k = 1.0 / std::max(0.15, user_q / kSqrt2);
    const double sc1 = rt.sc_bp.ic1eq, sc2 = rt.sc_bp.ic2eq;
    set_svf_core(rt.sc_bp, g, k, 0.0, k, 0.0);
    rt.sc_bp.ic1eq = sc1;
    rt.sc_bp.ic2eq = sc2;
    rt.sc_k = k;
}

void BroadcastEq::process(BroadcastEqParams &p, float *x, uint32_t n,
                          float legacy_low_db, float legacy_mid_db, float legacy_mid_hz, float legacy_high_db) {
    if (n == 0u) return;
    const bool want_rta = p.rta_on.load(std::memory_order_relaxed) || p.auto_notch.load(std::memory_order_relaxed);
    const uint32_t rta_n = std::min<uint32_t>(n, static_cast<uint32_t>(rta_pre_buf_.size()));
    if (want_rta) std::memcpy(rta_pre_buf_.data(), x, rta_n * sizeof(float));

    const auto phase_mode = static_cast<EqPhaseMode>(p.phase_mode.load(std::memory_order_relaxed));
    const auto sat_mode = static_cast<EqSaturation>(p.saturation.load(std::memory_order_relaxed));

    /* ---- 8 Parametric / Dynamic EQ Bands (static sections fused into one cache-resident pass) ---- */
    ZdfSvf *static_secs[kEqBands * 5u];
    uint32_t n_static = 0u;

    for (uint32_t bi = 0; bi < kEqBands; ++bi) {
        const EqBandParams &bp = p.bands[bi];
        BandRuntime &rt = bands_[bi];
        if (!bp.on.load(std::memory_order_relaxed)) {
            dyn_mod_db_[bi].store(0.0f, std::memory_order_relaxed);
            continue;
        }
        const auto type = static_cast<EqBandType>(bp.type.load(std::memory_order_relaxed));
        const auto slope = static_cast<EqSlope>(bp.slope.load(std::memory_order_relaxed));
        float freq = bp.freq_hz.load(std::memory_order_relaxed);
        float gain = bp.gain_db.load(std::memory_order_relaxed);
        const float q = bp.q.load(std::memory_order_relaxed);

        /* Fold legacy StripParams 3-band offsets into Bands 0 (LowShelf 100 Hz), 3 (Mid Bell), 7 (HighShelf 8 kHz) */
        if (bi == 0u) gain += legacy_low_db;
        else if (bi == 3u) {
            gain += legacy_mid_db;
            if (std::fabs(legacy_mid_db) > 1e-4f || legacy_mid_hz != 1000.0f) freq = legacy_mid_hz;
        } else if (bi == 7u) gain += legacy_high_db;

        const bool dyn_on = bp.dyn_on.load(std::memory_order_relaxed);
        const float dyn_range = bp.dyn_range_db.load(std::memory_order_relaxed);

        if (!dyn_on || std::fabs(dyn_range) < 1e-4f) {
            dyn_mod_db_[bi].store(0.0f, std::memory_order_relaxed);
            if (rt.c_type != static_cast<uint8_t>(type) || rt.c_slope != static_cast<uint8_t>(slope) ||
                rt.c_phase != static_cast<uint8_t>(phase_mode) ||
                rt.c_freq != freq || rt.c_gain != gain || rt.c_q != q) {
                design_band(rt, type, slope, phase_mode, freq, gain, q);
                rt.c_type = static_cast<uint8_t>(type);
                rt.c_slope = static_cast<uint8_t>(slope);
                rt.c_phase = static_cast<uint8_t>(phase_mode);
                rt.c_freq = freq;
                rt.c_gain = gain;
                rt.c_q = q;
            }
            for (uint32_t s = 0; s < rt.nsec; ++s) static_secs[n_static++] = &rt.sec[s];
        } else {
            /* Flush any accumulated static sections before running a Dynamic EQ band in order */
            for (uint32_t s = 0; s < n_static; ++s) {
                ZdfSvf sec = *static_secs[s];
                for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>(sec.tick(x[i]));
                *static_secs[s] = sec;
            }
            n_static = 0u;
            /* Dynamic EQ: process in 16-sample sub-blocks (~0.33 ms @ 48 kHz) with band-selective SVF sidechain */
            const float att_ms = std::clamp(bp.dyn_attack_ms.load(std::memory_order_relaxed), 1.5f, 50.0f);
            const float rel_ms = std::clamp(bp.dyn_release_ms.load(std::memory_order_relaxed), 50.0f, 800.0f);
            const float a_att = static_cast<float>(1.0 - std::exp(-1.0 / (fs_ * att_ms * 0.001)));
            const float a_rel = static_cast<float>(1.0 - std::exp(-1.0 / (fs_ * rel_ms * 0.001)));
            const float a_slow = static_cast<float>(1.0 - std::exp(-1.0 / (fs_ * 1.2))); /* 1.2 s auto-threshold tracker */
            const bool auto_thr = bp.dyn_auto.load(std::memory_order_relaxed);
            const float man_thr = bp.dyn_thresh_db.load(std::memory_order_relaxed);
            const float knee = std::max(3.0f, 0.5f * std::fabs(dyn_range));

            if (rt.c_freq != freq || rt.c_q != q) {
                design_band(rt, type, slope, phase_mode, freq, gain + rt.cur_dyn_db, q);
                rt.c_freq = freq;
                rt.c_q = q;
            }

            for (uint32_t off = 0; off < n; off += 16u) {
                const uint32_t chunk = std::min<uint32_t>(16u, n - off);
                float env = rt.fast_env, senv = rt.slow_env;
                for (uint32_t i = 0; i < chunk; ++i) {
                    const float bp_v = static_cast<float>(std::fabs(rt.sc_bp.tick(x[off + i])));
                    env += (bp_v - env) * (bp_v > env ? a_att : a_rel);
                    senv += (bp_v - senv) * a_slow;
                }
                rt.fast_env = env;
                rt.slow_env = senv;

                const float env_db = gain_to_db(env);
                const float thr_db = auto_thr ? std::max(-52.0f, gain_to_db(senv) + 6.0f) : man_thr;
                const float over = env_db - thr_db;
                float norm = 0.0f;
                if (over > -0.5f * knee) {
                    if (over < 0.5f * knee) {
                        const float t = over + 0.5f * knee;
                        norm = (t * t) / (2.0f * knee * std::max(knee, 6.0f));
                    } else {
                        norm = (over) / std::max(std::fabs(dyn_range), 12.0f);
                    }
                }
                norm = std::clamp(norm, 0.0f, 1.0f);
                const float mod_db = dyn_range * norm;
                rt.cur_dyn_db = mod_db;
                const float eff_gain = std::clamp(gain + mod_db, -36.0f, 36.0f);
                design_band(rt, type, slope, phase_mode, freq, eff_gain, q);
                rt.c_gain = eff_gain;

                for (uint32_t i = 0; i < chunk; ++i) {
                    double v = x[off + i];
                    for (uint32_t s = 0; s < rt.nsec; ++s) v = rt.sec[s].tick(v);
                    x[off + i] = static_cast<float>(v);
                }
            }
            dyn_mod_db_[bi].store(rt.cur_dyn_db, std::memory_order_relaxed);
        }
    }
    for (uint32_t s = 0; s < n_static; ++s) {
        ZdfSvf sec = *static_secs[s];
        for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>(sec.tick(x[i]));
        *static_secs[s] = sec;
    }

    /* ---- 4 Surgical Feedback Notches (Q = 18 deep narrow cuts) ---- */
    for (uint32_t fi = 0; fi < kFbNotches; ++fi) {
        const FeedbackNotchSlot &fn = p.fb_notches[fi];
        if (!fn.active.load(std::memory_order_relaxed)) continue;
        const float hz = std::clamp(fn.freq_hz.load(std::memory_order_relaxed), 40.0f, static_cast<float>(0.48 * fs_));
        const float gdb = fn.gain_db.load(std::memory_order_relaxed);
        const float q = std::max(4.0f, fn.q.load(std::memory_order_relaxed));
        if (notch_cf_[fi] != hz || notch_cg_[fi] != gdb || notch_cq_[fi] != q) {
            const double s1 = notch_sec_[fi].ic1eq, s2 = notch_sec_[fi].ic2eq;
            const DesignedBand nb = make_band(fs_, EqBandType::Bell, EqSlope::Db12, EqPhaseMode::ZeroLatency, hz, gdb, q);
            notch_sec_[fi] = nb.sec[0];
            notch_sec_[fi].ic1eq = s1;
            notch_sec_[fi].ic2eq = s2;
            notch_cf_[fi] = hz;
            notch_cg_[fi] = gdb;
            notch_cq_[fi] = q;
        }
        ZdfSvf &ns = notch_sec_[fi];
        for (uint32_t i = 0; i < n; ++i) x[i] = static_cast<float>(ns.tick(x[i]));
    }

    /* ---- Stage Saturation (Clean / Subtle / Warm) ---- */
    if (sat_mode == EqSaturation::Subtle) {
        /* Odd Pade tanh soft-clip near 0 dBFS: transparent at -18 dBFS, smooth odd-harmonic rounding near full-scale */
        for (uint32_t i = 0; i < n; ++i) {
            const float v = std::clamp(x[i], -3.0f, 3.0f);
            const float v2 = v * v;
            x[i] = v * (27.0f + v2) / (27.0f + 9.0f * v2);
        }
    } else if (sat_mode == EqSaturation::Warm) {
        /* +6 dB <300 Hz emphasis -> quadratic 2nd-harmonic shaper (-28 dBc @ 0 dBFS -> k2 = 0.0796) -> de-emphasis + 10 Hz DC block */
        constexpr double k2 = 0.0796; /* 2nd harmonic amplitude = k2/2 * A^2; at A=1, 20*log10(0.0398) = -28.0 dBc */
        const double r_dc = std::exp(-2.0 * kPi * 10.0 / fs_);
        for (uint32_t i = 0; i < n; ++i) {
            const double e = warm_pre_.tick(x[i]);
            const double ec = std::clamp(e, -1.5, 1.5);
            const double quad = ec + k2 * (ec * ec);
            const double de = warm_post_.tick(quad);
            /* 1st-order 10 Hz DC blocker */
            const double y = de - dc_x1_ + r_dc * dc_y1_;
            dc_x1_ = de;
            dc_y1_ = y;
            x[i] = static_cast<float>(std::clamp(y, -1.2, 1.2));
        }
    }

    if (want_rta) {
        rta_.push(rta_pre_buf_.data(), x, rta_n, p.auto_notch.load(std::memory_order_relaxed), p);
    }
}

double BroadcastEq::magnitude_db_at(const BroadcastEqParams &p, double sample_rate, double hz,
                                    float legacy_low_db, float legacy_mid_db, float legacy_mid_hz, float legacy_high_db) {
    const double fs = sample_rate > 0.0 ? sample_rate : 48000.0;
    const double f = std::clamp(hz, 1.0, 0.499 * fs);
    const double th = std::tan(kPi * f / fs);
    const auto phase_mode = static_cast<EqPhaseMode>(p.phase_mode.load(std::memory_order_relaxed));
    std::complex<double> H(1.0, 0.0);

    for (uint32_t bi = 0; bi < kEqBands; ++bi) {
        const EqBandParams &bp = p.bands[bi];
        if (!bp.on.load(std::memory_order_relaxed)) continue;
        const auto type = static_cast<EqBandType>(bp.type.load(std::memory_order_relaxed));
        const auto slope = static_cast<EqSlope>(bp.slope.load(std::memory_order_relaxed));
        float freq = bp.freq_hz.load(std::memory_order_relaxed);
        float gain = bp.gain_db.load(std::memory_order_relaxed);
        const float q = bp.q.load(std::memory_order_relaxed);
        if (bi == 0u) gain += legacy_low_db;
        else if (bi == 3u) {
            gain += legacy_mid_db;
            if (std::fabs(legacy_mid_db) > 1e-4f || legacy_mid_hz != 1000.0f) freq = legacy_mid_hz;
        } else if (bi == 7u) gain += legacy_high_db;

        const DesignedBand d = make_band(fs, type, slope, phase_mode, freq, gain, q);
        for (uint32_t s = 0; s < d.nsec; ++s) H *= svf_eval(d.sec[s], d.g[s], d.k[s], th);
    }
    for (uint32_t fi = 0; fi < kFbNotches; ++fi) {
        const FeedbackNotchSlot &fn = p.fb_notches[fi];
        if (!fn.active.load(std::memory_order_relaxed)) continue;
        const DesignedBand nb = make_band(fs, EqBandType::Bell, EqSlope::Db12, EqPhaseMode::ZeroLatency,
                                          fn.freq_hz.load(std::memory_order_relaxed),
                                          fn.gain_db.load(std::memory_order_relaxed),
                                          fn.q.load(std::memory_order_relaxed));
        for (uint32_t s = 0; s < nb.nsec; ++s) H *= svf_eval(nb.sec[s], nb.g[s], nb.k[s], th);
    }
    const double mag = std::abs(H);
    return mag <= 1e-9 ? -180.0 : 20.0 * std::log10(mag);
}

double BroadcastEq::phase_deg_at(const BroadcastEqParams &p, double sample_rate, double hz) {
    const double fs = sample_rate > 0.0 ? sample_rate : 48000.0;
    const double f = std::clamp(hz, 1.0, 0.499 * fs);
    const double th = std::tan(kPi * f / fs);
    const auto phase_mode = static_cast<EqPhaseMode>(p.phase_mode.load(std::memory_order_relaxed));
    std::complex<double> H(1.0, 0.0);
    for (uint32_t bi = 0; bi < kEqBands; ++bi) {
        const EqBandParams &bp = p.bands[bi];
        if (!bp.on.load(std::memory_order_relaxed)) continue;
        const DesignedBand d = make_band(fs,
                                         static_cast<EqBandType>(bp.type.load(std::memory_order_relaxed)),
                                         static_cast<EqSlope>(bp.slope.load(std::memory_order_relaxed)),
                                         phase_mode,
                                         bp.freq_hz.load(std::memory_order_relaxed),
                                         bp.gain_db.load(std::memory_order_relaxed),
                                         bp.q.load(std::memory_order_relaxed));
        for (uint32_t s = 0; s < d.nsec; ++s) H *= svf_eval(d.sec[s], d.g[s], d.k[s], th);
    }
    return std::arg(H) * (180.0 / kPi);
}

} /* namespace daw::dsp */
