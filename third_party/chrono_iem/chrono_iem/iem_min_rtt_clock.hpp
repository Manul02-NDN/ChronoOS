/*
 * ChronoIEM v2.3 — ChronoAnchor Min-RTT / 2 Radio Clock Filter
 * Computes pure forward Wi-Fi propagation (Ethernet -> AP -> Smartphone) using a
 * 64-sample sliding window of (t4 - t1) - (t3 - t2), rejecting asymmetric return CSMA jitter.
 * Strictly zero heap allocations (stack-only O(64) sort).
 * 100% Sovereign MIT C++20. Zero third-party dependencies.
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_IEM_MIN_RTT_CLOCK_HPP
#define CHRONO_IEM_MIN_RTT_CLOCK_HPP

#include <algorithm>
#include <array>
#include <cstdint>

namespace chrono::iem {

struct MinRttStats {
    float    air_oneway_min_ms = 0.0f;
    float    air_oneway_p50_ms = 0.0f;
    float    air_oneway_p95_ms = 0.0f;
    float    air_jitter_p95_ms = 0.0f;
    uint32_t sample_count      = 0u;
    bool     valid             = false;
};

class ChronoAnchorMinRttFilter {
public:
    static constexpr uint32_t kWindow = 64u;

    void reset() noexcept {
        ring_.fill(0.0f);
        head_  = 0u;
        count_ = 0u;
    }

    /* Record one RTT exchange: client t1/t4, server processing (t3 - t2) in ns */
    void push_sample_ns(int64_t t1_ns, int64_t t4_ns, uint32_t server_proc_ns = 0u) noexcept {
        if (t4_ns <= t1_ns) return;
        const int64_t raw_ns = (t4_ns - t1_ns) - static_cast<int64_t>(server_proc_ns);
        if (raw_ns <= 20000 || raw_ns > 100000000) return; /* filter out < 0.02 ms or > 100 ms outliers */
        ring_[head_] = static_cast<float>(raw_ns) * 1e-6f;
        head_ = (head_ + 1u) & (kWindow - 1u);
        if (count_ < kWindow) ++count_;
    }

    /* Convenience for tests / direct ms input */
    void push_rtt_ms(float rtt_ms) noexcept {
        if (rtt_ms <= 0.02f || rtt_ms > 100.0f) return;
        ring_[head_] = rtt_ms;
        head_ = (head_ + 1u) & (kWindow - 1u);
        if (count_ < kWindow) ++count_;
    }

    MinRttStats stats() const noexcept {
        MinRttStats s{};
        if (count_ == 0u) return s;
        std::array<float, kWindow> tmp{};
        for (uint32_t i = 0u; i < count_; ++i) tmp[i] = ring_[i];
        std::sort(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(count_));

        const float min_rtt = tmp[0];
        const float p50_rtt = tmp[count_ / 2u];
        const uint32_t idx95 = (count_ > 1u) ? ((count_ * 95u) / 100u) : 0u;
        const float p95_rtt = tmp[idx95 < count_ ? idx95 : (count_ - 1u)];

        s.air_oneway_min_ms = min_rtt * 0.5f;
        s.air_oneway_p50_ms = p50_rtt * 0.5f;
        s.air_oneway_p95_ms = p95_rtt * 0.5f;
        s.air_jitter_p95_ms = std::max(0.0f, p95_rtt - min_rtt);
        s.sample_count      = count_;
        s.valid             = true;
        return s;
    }

private:
    std::array<float, kWindow> ring_{};
    uint32_t head_  = 0u;
    uint32_t count_ = 0u;
};

} /* namespace chrono::iem */

#endif /* CHRONO_IEM_MIN_RTT_CLOCK_HPP */
