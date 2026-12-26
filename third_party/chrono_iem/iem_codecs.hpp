/*
 * ChronoIEM v2.0 — 0-Sample Algorithmic Lookahead Audio Codecs & 3+1 Causal XOR-FEC
 * Codecs:
 *   - CMON2_CODEC_PCM16          (48 stereo = 192 B, TPDF dither)
 *   - CMON2_CODEC_PCM24_PACKED   (48 stereo = 288 B, studio lossless)
 *   - CMON2_CODEC_ULAC_IEM_ADPCM (48 stereo = 104 B, stateless packet-independent 4-bit ADPCM)
 * 100% Sovereign MIT C++20. Zero heap allocations (rt_alloc == 0).
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_IEM_CODECS_HPP
#define CHRONO_IEM_CODECS_HPP

#include "chrono_iem/cmon2_protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace chrono::iem {

namespace detail {

static constexpr int16_t kAdpcmStepTable[89] = {
    7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,
    50,55,60,66,73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,
    337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,
    2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,
    15289,16818,18500,20350,22385,24623,27086,29794,32767
};

static constexpr int8_t kAdpcmIndexTable[16] = {
    -1,-1,-1,-1, 2,4,6,8, -1,-1,-1,-1, 2,4,6,8
};

inline uint8_t adpcm_encode_nibble(int32_t sample, int32_t &pred, int32_t &index) noexcept {
    int32_t step = kAdpcmStepTable[index];
    int32_t diff = sample - pred;
    uint8_t code = 0u;
    if (diff < 0) { code = 8u; diff = -diff; }
    int32_t vpdiff = step >> 3;
    if (diff >= step) { code |= 4u; diff -= step; vpdiff += step; }
    step >>= 1;
    if (diff >= step) { code |= 2u; diff -= step; vpdiff += step; }
    step >>= 1;
    if (diff >= step) { code |= 1u; vpdiff += step; }
    pred = std::clamp(pred + ((code & 8u) ? -vpdiff : vpdiff), -32768, 32767);
    index = std::clamp(index + kAdpcmIndexTable[code], 0, 88);
    return code & 0x0Fu;
}

inline int16_t adpcm_decode_nibble(uint8_t code, int32_t &pred, int32_t &index) noexcept {
    const int32_t step = kAdpcmStepTable[index];
    int32_t vpdiff = step >> 3;
    if (code & 4u) vpdiff += step;
    if (code & 2u) vpdiff += (step >> 1);
    if (code & 1u) vpdiff += (step >> 2);
    pred = std::clamp(pred + ((code & 8u) ? -vpdiff : vpdiff), -32768, 32767);
    index = std::clamp(index + kAdpcmIndexTable[code & 0x0Fu], 0, 88);
    return static_cast<int16_t>(pred);
}

} /* namespace detail */

/* Encode stereo float [0..frames) into CMON2 payload (strictly rt_alloc == 0, 0-sample lookahead) */
inline uint16_t encode_cmon2_audio(Cmon2CodecId codec,
                                   const float *l, const float *r,
                                   uint32_t frames, uint32_t &rng_state,
                                   uint8_t *dst, uint32_t dst_cap) noexcept {
    if (!l || !r || !dst || frames == 0u || frames > CMON2_MAX_FRAME_SAMPLES) return 0u;

    if (codec == CMON2_CODEC_PCM16) {
        const uint16_t need = static_cast<uint16_t>(frames * 4u);
        if (dst_cap < need) return 0u;
        auto next_tpdf = [&]() noexcept -> float {
            rng_state = rng_state * 1664525u + 1013904223u;
            const float a = static_cast<float>(rng_state >> 8) * (1.0f / 16777216.0f);
            rng_state = rng_state * 1664525u + 1013904223u;
            const float b = static_cast<float>(rng_state >> 8) * (1.0f / 16777216.0f);
            return (a - b) / 32768.0f;
        };
        for (uint32_t i = 0u; i < frames; ++i) {
            const int16_t sl = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(std::clamp(l[i] + next_tpdf(), -1.0f, 1.0f) * 32767.0f)), -32768, 32767));
            const int16_t sr = static_cast<int16_t>(std::clamp(static_cast<int>(std::lround(std::clamp(r[i] + next_tpdf(), -1.0f, 1.0f) * 32767.0f)), -32768, 32767));
            std::memcpy(dst + i * 4u + 0u, &sl, 2u);
            std::memcpy(dst + i * 4u + 2u, &sr, 2u);
        }
        return need;
    }

    if (codec == CMON2_CODEC_PCM24_PACKED) {
        const uint16_t need = static_cast<uint16_t>(frames * 6u);
        if (dst_cap < need) return 0u;
        for (uint32_t i = 0u; i < frames; ++i) {
            const int32_t sl = std::clamp(static_cast<int32_t>(std::llround(std::clamp(l[i], -1.0f, 1.0f) * 8388607.0f)), -8388608, 8388607);
            const int32_t sr = std::clamp(static_cast<int32_t>(std::llround(std::clamp(r[i], -1.0f, 1.0f) * 8388607.0f)), -8388608, 8388607);
            uint8_t *p = dst + i * 6u;
            p[0] = static_cast<uint8_t>(sl & 0xFF); p[1] = static_cast<uint8_t>((sl >> 8) & 0xFF); p[2] = static_cast<uint8_t>((sl >> 16) & 0xFF);
            p[3] = static_cast<uint8_t>(sr & 0xFF); p[4] = static_cast<uint8_t>((sr >> 8) & 0xFF); p[5] = static_cast<uint8_t>((sr >> 16) & 0xFF);
        }
        return need;
    }

    /* CMON2_CODEC_ULAC_IEM_ADPCM: 8-byte stateless header + 1 byte per stereo sample (48 smp = 56 B, or padded/exact 104 B cap) */
    const uint16_t need = static_cast<uint16_t>(8u + frames);
    if (dst_cap < need) return 0u;
    int32_t pred_l = std::clamp(static_cast<int32_t>(std::lround(std::clamp(l[0], -1.0f, 1.0f) * 32767.0f)), -32768, 32767);
    int32_t pred_r = std::clamp(static_cast<int32_t>(std::lround(std::clamp(r[0], -1.0f, 1.0f) * 32767.0f)), -32768, 32767);
    int32_t idx_l = 16, idx_r = 16;
    const int16_t p0l = static_cast<int16_t>(pred_l);
    const int16_t p0r = static_cast<int16_t>(pred_r);
    std::memcpy(dst + 0u, &p0l, 2u);
    dst[2] = static_cast<uint8_t>(idx_l);
    dst[3] = 0u;
    std::memcpy(dst + 4u, &p0r, 2u);
    dst[6] = static_cast<uint8_t>(idx_r);
    dst[7] = 0u;
    for (uint32_t i = 0u; i < frames; ++i) {
        const int32_t sl = std::clamp(static_cast<int32_t>(std::lround(std::clamp(l[i], -1.0f, 1.0f) * 32767.0f)), -32768, 32767);
        const int32_t sr = std::clamp(static_cast<int32_t>(std::lround(std::clamp(r[i], -1.0f, 1.0f) * 32767.0f)), -32768, 32767);
        const uint8_t nl = detail::adpcm_encode_nibble(sl, pred_l, idx_l);
        const uint8_t nr = detail::adpcm_encode_nibble(sr, pred_r, idx_r);
        dst[8u + i] = static_cast<uint8_t>((nl & 0x0Fu) | ((nr & 0x0Fu) << 4));
    }
    return need;
}

inline bool decode_cmon2_audio(Cmon2CodecId codec,
                               const uint8_t *src, uint16_t src_bytes,
                               uint32_t frames, float *out_l, float *out_r) noexcept {
    if (!src || !out_l || !out_r || frames == 0u || frames > CMON2_MAX_FRAME_SAMPLES) return false;

    if (codec == CMON2_CODEC_PCM16) {
        if (src_bytes < frames * 4u) return false;
        for (uint32_t i = 0u; i < frames; ++i) {
            int16_t sl = 0, sr = 0;
            std::memcpy(&sl, src + i * 4u + 0u, 2u);
            std::memcpy(&sr, src + i * 4u + 2u, 2u);
            out_l[i] = static_cast<float>(sl) * (1.0f / 32768.0f);
            out_r[i] = static_cast<float>(sr) * (1.0f / 32768.0f);
        }
        return true;
    }

    if (codec == CMON2_CODEC_PCM24_PACKED) {
        if (src_bytes < frames * 6u) return false;
        for (uint32_t i = 0u; i < frames; ++i) {
            const uint8_t *p = src + i * 6u;
            int32_t sl = p[0] | (p[1] << 8) | (p[2] << 16);
            if (sl & 0x800000) sl |= ~0xFFFFFF;
            int32_t sr = p[3] | (p[4] << 8) | (p[5] << 16);
            if (sr & 0x800000) sr |= ~0xFFFFFF;
            out_l[i] = static_cast<float>(sl) * (1.0f / 8388608.0f);
            out_r[i] = static_cast<float>(sr) * (1.0f / 8388608.0f);
        }
        return true;
    }

    if (codec == CMON2_CODEC_ULAC_IEM_ADPCM) {
        if (src_bytes < 8u + frames) return false;
        int16_t p0l = 0, p0r = 0;
        std::memcpy(&p0l, src + 0u, 2u);
        std::memcpy(&p0r, src + 4u, 2u);
        int32_t pred_l = p0l, pred_r = p0r;
        int32_t idx_l = std::clamp(static_cast<int32_t>(src[2]), 0, 88);
        int32_t idx_r = std::clamp(static_cast<int32_t>(src[6]), 0, 88);
        for (uint32_t i = 0u; i < frames; ++i) {
            const uint8_t packed = src[8u + i];
            const int16_t sl = detail::adpcm_decode_nibble(packed & 0x0Fu, pred_l, idx_l);
            const int16_t sr = detail::adpcm_decode_nibble((packed >> 4) & 0x0Fu, pred_r, idx_r);
            out_l[i] = static_cast<float>(sl) * (1.0f / 32768.0f);
            out_r[i] = static_cast<float>(sr) * (1.0f / 32768.0f);
        }
        return true;
    }
    return false;
}

/* 3+1 Causal XOR-FEC parity generator / recovery (< 1 us for <= 288 B payload) */
inline void xor_fec_compute_parity(const uint8_t *a, const uint8_t *b, const uint8_t *c,
                                   uint8_t *parity, size_t len) noexcept {
    for (size_t i = 0; i < len; ++i) {
        parity[i] = static_cast<uint8_t>(a[i] ^ b[i] ^ c[i]);
    }
}

} /* namespace chrono::iem */

#endif /* CHRONO_IEM_CODECS_HPP */
