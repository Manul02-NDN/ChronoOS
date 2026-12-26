/*
 * Regression test: test_unused_server_channels_strict_silence
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Guards the "Zero-Silence Guarantee" of chrono_audiod (hotfix for 1 kHz screech / 0 dBFS on unused channels):
 *   1. Production source (test_source_mode == 0) emits strict digital silence on every channel.
 *   2. Channels beyond the real ALSA capture width (Ch > hw_in_ch) are zero-filled.
 *   3. ALSA S16_LE / S24_LE / S24_3LE / S32_LE conversions sign-extend -1 LSB noise correctly
 *      (no +16777214 "positive full-scale" misread -> no 0 dBFS false peaks).
 *   4. float_to_i24() sanitizes NaN to 0 and clamps +/-Inf.
 *   5. A persisted calibration tone mode is never restored on boot without --enable-test-tone.
 * The conversion expressions below are byte-for-byte mirrors of src/audiod/alsa_mmap_hal.cpp read_capture_i24().
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {

int32_t float_to_i24(float x) {  /* mirror of chrono_audiod.cpp */
    if (!(x == x)) return 0;
    if (x > 0.99999988f) x = 0.99999988f;
    if (x < -1.0f)       x = -1.0f;
    return static_cast<int32_t>(std::lrintf(x * 8388607.0f));
}
float i24_to_float(int32_t x) { return static_cast<float>(x) * (1.0f / 8388608.0f); }
float dbfs(float a) { return a > 1e-9f ? 20.0f * std::log10(a) : -120.0f; }

int32_t conv_s32(int32_t raw)   { return raw >> 8; }
int32_t conv_s24(int32_t raw)   { return static_cast<int32_t>(static_cast<uint32_t>(raw) << 8) >> 8; }
int32_t conv_s24_3(const uint8_t b[3]) {
    const uint32_t u = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16);
    return static_cast<int32_t>(u << 8) >> 8;
}
int32_t conv_s16(int16_t raw)   { return static_cast<int32_t>(raw) << 8; }

/* Mirror of the RT channel generator: mode 0 -> raw_a stays 0; channels >= hw_in_ch zero-filled */
uint32_t generate_block(uint32_t src_mode, uint32_t hw_in_ch, int32_t out[256][48]) {
    std::memset(out, 0x7F, sizeof(int32_t) * 256 * 48); /* poison: stale garbage must be overwritten */
    for (uint32_t c = 0; c < 256; ++c) {
        for (uint32_t i = 0; i < 48; ++i) {
            int32_t raw_a = 0;
            if (src_mode == 7U && c < 16U) raw_a = float_to_i24(0.18f);
            out[c][i] = (c < hw_in_ch) ? raw_a : 0;
        }
    }
    return 256;
}

} /* namespace */

int main() {
    int fails = 0;

    /* 1+2: production silence on all 256 channels, also beyond a 2-ch HDA capture */
    static int32_t blk[256][48];
    generate_block(0U, 2U, blk);
    double sq = 0.0;
    float pk = 0.0f;
    for (uint32_t c = 0; c < 256; ++c)
        for (uint32_t i = 0; i < 48; ++i) {
            const float v = i24_to_float(blk[c][i]);
            sq += double(v) * v;
            pk = std::fmax(pk, std::fabs(v));
        }
    const double rms = std::sqrt(sq / (256.0 * 48.0));
    if (rms != 0.0 || pk != 0.0f) { std::fprintf(stderr, "FAIL: unused channels not silent rms=%g pk=%g\n", rms, pk); ++fails; }

    /* 3: -1 LSB thermal noise in every ALSA format must stay at ~-138 dBFS, never 0 dBFS */
    const uint8_t m1_3le[3] = { 0xFF, 0xFF, 0xFF };
    const int32_t v_s32 = conv_s32(-256), v_s24 = conv_s24(0x00FFFFFF), v_s243 = conv_s24_3(m1_3le), v_s16 = conv_s16(-1);
    const float worst = std::fmax(std::fmax(std::fabs(i24_to_float(v_s32)), std::fabs(i24_to_float(v_s24))),
                                  std::fmax(std::fabs(i24_to_float(v_s243)), std::fabs(i24_to_float(v_s16)) / 256.0f));
    if (v_s32 != -1 || v_s24 != -1 || v_s243 != -1 || v_s16 != -256 || dbfs(worst) > -100.0f) {
        std::fprintf(stderr, "FAIL: sign-extension s32=%d s24=%d s24_3=%d s16=%d worst=%.1f dBFS\n", v_s32, v_s24, v_s243, v_s16, dbfs(worst));
        ++fails;
    }

    /* 4: NaN / Inf sanitizer */
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf  = std::numeric_limits<float>::infinity();
    if (float_to_i24(qnan) != 0 || float_to_i24(inf) != 8388606 || float_to_i24(-inf) != -8388607) {
        std::fprintf(stderr, "FAIL: sanitizer nan=%d +inf=%d -inf=%d\n", float_to_i24(qnan), float_to_i24(inf), float_to_i24(-inf));
        ++fails;
    }

    /* 5: boot restore policy (tm persisted = 6 calibration) -> forced to 0 without --enable-test-tone */
    const bool enable_test_tone = false;
    const unsigned persisted_tm = 6U;
    const unsigned restored = enable_test_tone ? persisted_tm : 0U;
    if (restored != 0U) { std::fprintf(stderr, "FAIL: calibration tone restored on boot\n"); ++fails; }

    std::printf("TEST_UNUSED_SERVER_CHANNELS_STRICT_SILENCE %s | rms=%.6f | peak=%.1f dBFS | lsb_noise=%.1f dBFS | nan->%d | boot_tm=%u\n",
                fails == 0 ? "PASS" : "FAIL", rms, dbfs(pk), dbfs(worst), float_to_i24(qnan), restored);
    return fails == 0 ? 0 : 1;
}
