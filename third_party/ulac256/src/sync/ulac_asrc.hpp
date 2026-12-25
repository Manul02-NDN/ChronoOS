#ifndef ULAC_SYNC_ASRC_HPP
#define ULAC_SYNC_ASRC_HPP

#include "ulac_asrc_table.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ulac::sync {

inline constexpr uint64_t kUnitStepQ32 = (1ULL << 32);
inline constexpr int32_t  kMaxAsrcPpm  = 5000;  /* mechanical limit of the resampler */
inline constexpr int32_t  kMaxMusicalPpm = 1800; /* control loop + elastic slew: 3.1 cents */

inline uint64_t ppm_to_step_q32(int32_t ppm) {
    if (ppm > kMaxAsrcPpm)  ppm = kMaxAsrcPpm;
    if (ppm < -kMaxAsrcPpm) ppm = -kMaxAsrcPpm;
    const int64_t delta = (static_cast<int64_t>(ppm) * static_cast<int64_t>(kUnitStepQ32)) / 1000000LL;
    return static_cast<uint64_t>(static_cast<int64_t>(kUnitStepQ32) + delta);
}

inline int32_t step_q32_to_ppm(uint64_t step_q32) {
    const int64_t delta = static_cast<int64_t>(step_q32) - static_cast<int64_t>(kUnitStepQ32);
    return static_cast<int32_t>((delta * 1000000LL) / static_cast<int64_t>(kUnitStepQ32));
}

/*
 * Studio Polyphase Q32.32 SIMD ASRC (0 FP instructions):
 *   - 256 subphases x 32 taps Kaiser-Sinc in int32_t Q24 (exact row sum == 1<<24)
 *   - > 135 dB @ 1 kHz, > 109 dB @ 18 kHz THD+N/SNR
 *   - Single shared phase_q32 across all channels (0.00 samples inter-channel skew)
 *   - Bit-Exact Bypass when step_q32 == 1.0 && subphase == 0 or clock_sync_disabled
 */
class WorkerPool;

class PolyphaseAsrc {
public:
    PolyphaseAsrc();

    void configure(uint16_t num_channels, uint8_t bit_depth, bool clock_sync_disabled = false);
    void reset();

    void     set_step_q32(uint64_t step_q32);
    uint64_t step_q32() const { return step_q32_; }
    uint64_t phase_q32() const { return phase_q32_; }
    bool     is_bit_exact_bypass() const;

    uint32_t process_planar(
        const int32_t *in_planar,
        uint32_t       in_frames,
        uint32_t       in_stride,
        int32_t       *out_planar,
        uint32_t       out_frames,
        uint32_t       out_stride,
        uint32_t      *out_produced = nullptr
    );

    /* v1.7.2: units of 8 live channels run on this pool (nullptr = the calling thread only) */
    void set_worker_pool(WorkerPool *pool) { pool_ = pool; }

    static int32_t convolve_32_simd(const int32_t *x32, const int32_t *h0, const int32_t *h1, int32_t alpha_q15);
    static int32_t convolve_32_scalar(const int32_t *x32, const int32_t *h0, const int32_t *h1, int32_t alpha_q15);

private:
    uint16_t             num_channels_;
    uint8_t              bit_depth_;
    bool                 clock_sync_disabled_;
    uint64_t             phase_q32_;
    uint64_t             step_q32_;
    std::vector<int32_t> hist_;
    std::vector<int32_t> lin_; /* v1.7: [32 history | input] of one channel, so every window is a plain pointer */
    /* v1.7.1 vertical path: 8 channels interleaved [32 + in][8], per-output phase tables, channel lists */
    std::vector<int32_t>  vlin_;
    std::vector<int32_t>  vout_;
    std::vector<uint32_t> o_ip_;
    std::vector<uint16_t> o_sub_;
    std::vector<int32_t>  o_alpha_;
    std::vector<uint16_t> live_ch_;
    uint64_t              silent_ch_frames_ = 0u;
    WorkerPool           *pool_ = nullptr;
    struct UnitJob {
        PolyphaseAsrc *self;
        const int32_t *in_planar;
        uint32_t       in_frames, in_stride;
        int32_t       *out_planar;
        uint32_t       out_stride, produced;
        size_t         line;
    };
    static void unit_task(void *ctx, uint32_t task, uint32_t worker);
    void        process_unit(const UnitJob &j, uint32_t u, uint32_t w);
public:
    uint64_t silent_channel_frames() const { return silent_ch_frames_; }
};

} /* namespace ulac::sync */

#endif /* ULAC_SYNC_ASRC_HPP */
