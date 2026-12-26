/*
 * ChronoFX Tandem Network Protocol v1 (CFXT1) — Signed Stage-Server Plugin Control & 60 FPS Telemetry
 * Copyright (c) 2026 ChronoOS / BroadcastDAW Contributors. Licensed under the MIT License.
 *
 * UDP Port: :50217 (HMAC-SHA256-64 authenticated + monotonic seq_nonce_64 anti-replay)
 * Executed strictly on non-RT service threads (0 sockets & 0 allocations in audio callbacks).
 */
#ifndef CFX_TANDEM_NET_H
#define CFX_TANDEM_NET_H

#include "chrono/chrono_tandem.h"
#include "cfx/cfx_abi.h"

#include <stddef.h>
#include <stdint.h>

#define CFXT_PORT_DEFAULT           50217U
#define CFXT_MAGIC_0                'C'
#define CFXT_MAGIC_1                'F'
#define CFXT_MAGIC_2                'X'
#define CFXT_MAGIC_3                'T'
#define CFXT_VERSION                1U
#define CFXT_FLAG_HMAC64            0x01U

/* 3-Way DSP Placement Modes in CfxHeaderBar */
typedef enum CfxDspPlacement {
    CFX_PLACE_LOCAL_PC          = 0, /* Local PC only */
    CFX_PLACE_STAGE_SERVER_0SMP = 1, /* ChronoOS Stage Server (0-smp tracking) + remote 60 FPS UI */
    CFX_PLACE_SPLIT_TANDEM      = 2  /* Stage Server 0-smp (IEM/PA) + Local PC Mastering HQ (Mix) */
} CfxDspPlacement;

/* CFXT1 Command / Telemetry Opcodes */
typedef enum CfxtOpcode {
    CFXT_CMD_SLOT_LOAD_PLUGIN = 1,
    CFXT_CMD_SLOT_BYPASS      = 2,
    CFXT_CMD_PARAM_BATCH_SET  = 3,
    CFXT_CMD_PRESET_STATE_SYNC= 4,
    CFXT_CMD_MIDI_EVENT_INJECT= 5,
    CFXT_CMD_TELEMETRY_FRAME  = 10
} CfxtOpcode;

#ifdef __cplusplus
#include <cstring>

namespace cfx::tandem {

constexpr size_t kCfxtHeaderBytes     = 24u;
constexpr size_t kCfxtMaxPayloadBytes = 512u;
constexpr size_t kCfxtMaxParamBatch   = 32u;

struct CfxtHeader {
    uint8_t  version     = CFXT_VERSION;
    uint8_t  opcode      = 0u;
    uint16_t flags       = 0u;
    uint64_t seq_nonce   = 0u;
    uint16_t slot_id     = 0u;
    uint16_t track_idx   = 0u;
    uint16_t payload_len = 0u;
    uint16_t reserved    = 0u;
};

struct CfxtParamPair {
    uint16_t param_idx = 0u;
    float    value     = 0.0f;
};

struct CfxtTelemetryPayload {
    uint32_t cpu_ns         = 0u;
    uint8_t  watchdog_ok    = 1u;
    uint8_t  detected_note  = 0u;
    int16_t  gr_db_x10      = 0;
    int16_t  in_rms_db_x10  = -1200;
    int16_t  out_rms_db_x10 = -1200;
    int8_t   rta_db[32]{}; /* 32-band quantized RTA (-120..0 dB) */
};

inline uint32_t float_to_u32(float f) noexcept {
    uint32_t u = 0u;
    std::memcpy(&u, &f, 4u);
    return u;
}
inline float u32_to_float(uint32_t u) noexcept {
    float f = 0.0f;
    std::memcpy(&f, &u, 4u);
    return f;
}

inline size_t pack_cfxt(uint8_t *out, size_t cap,
                        const CfxtHeader &h,
                        const uint8_t *payload, uint16_t payload_len,
                        const uint8_t *key32) noexcept {
    const bool use_hmac = (key32 != nullptr);
    const size_t total = kCfxtHeaderBytes + payload_len + (use_hmac ? CHRONO_HMAC64_BYTES : 0u);
    if (!out || cap < total || payload_len > kCfxtMaxPayloadBytes) return 0u;
    out[0] = CFXT_MAGIC_0; out[1] = CFXT_MAGIC_1; out[2] = CFXT_MAGIC_2; out[3] = CFXT_MAGIC_3;
    out[4] = CFXT_VERSION;
    out[5] = h.opcode;
    const uint16_t fl = static_cast<uint16_t>(h.flags | (use_hmac ? CFXT_FLAG_HMAC64 : 0u));
    chrono::tandem::store_le16(out + 6,  fl);
    chrono::tandem::store_le64(out + 8,  h.seq_nonce);
    chrono::tandem::store_le16(out + 16, h.slot_id);
    chrono::tandem::store_le16(out + 18, h.track_idx);
    chrono::tandem::store_le16(out + 20, payload_len);
    chrono::tandem::store_le16(out + 22, h.reserved);
    if (payload_len > 0u && payload) std::memcpy(out + kCfxtHeaderBytes, payload, payload_len);
    if (use_hmac) {
        chrono::tandem::hmac_sha256_64(key32, out, kCfxtHeaderBytes + payload_len,
                                       out + kCfxtHeaderBytes + payload_len);
    }
    return total;
}

inline bool verify_cfxt(const uint8_t *buf, size_t len,
                        const uint8_t *key32, bool require_hmac,
                        CfxtHeader &h_out,
                        const uint8_t **payload_out) noexcept {
    if (!buf || len < kCfxtHeaderBytes) return false;
    if (buf[0] != CFXT_MAGIC_0 || buf[1] != CFXT_MAGIC_1 ||
        buf[2] != CFXT_MAGIC_2 || buf[3] != CFXT_MAGIC_3 ||
        buf[4] != CFXT_VERSION) return false;
    h_out.version     = buf[4];
    h_out.opcode      = buf[5];
    h_out.flags       = chrono::tandem::load_le16(buf + 6);
    h_out.seq_nonce   = chrono::tandem::load_le64(buf + 8);
    h_out.slot_id     = chrono::tandem::load_le16(buf + 16);
    h_out.track_idx   = chrono::tandem::load_le16(buf + 18);
    h_out.payload_len = chrono::tandem::load_le16(buf + 20);
    h_out.reserved    = chrono::tandem::load_le16(buf + 22);

    const bool has_hmac = (h_out.flags & CFXT_FLAG_HMAC64) != 0u;
    if (require_hmac && !has_hmac) return false;
    const size_t expected = kCfxtHeaderBytes + h_out.payload_len + (has_hmac ? CHRONO_HMAC64_BYTES : 0u);
    if (len < expected) return false;
    if (has_hmac && key32 != nullptr) {
        uint8_t calc[CHRONO_HMAC64_BYTES]{};
        chrono::tandem::hmac_sha256_64(key32, buf, kCfxtHeaderBytes + h_out.payload_len, calc);
        uint8_t diff = 0u;
        for (size_t i = 0u; i < CHRONO_HMAC64_BYTES; ++i)
            diff |= static_cast<uint8_t>(calc[i] ^ buf[kCfxtHeaderBytes + h_out.payload_len + i]);
        if (diff != 0u) return false;
    }
    if (payload_out) *payload_out = buf + kCfxtHeaderBytes;
    return true;
}

inline size_t encode_param_batch(uint8_t *out, size_t cap, const CfxtParamPair *pairs, uint16_t count) noexcept {
    const uint16_t n = (count > kCfxtMaxParamBatch) ? static_cast<uint16_t>(kCfxtMaxParamBatch) : count;
    const size_t need = 2u + static_cast<size_t>(n) * 6u;
    if (!out || cap < need) return 0u;
    chrono::tandem::store_le16(out, n);
    for (uint16_t i = 0u; i < n; ++i) {
        chrono::tandem::store_le16(out + 2u + i * 6u, pairs[i].param_idx);
        chrono::tandem::store_le32(out + 4u + i * 6u, float_to_u32(pairs[i].value));
    }
    return need;
}

inline uint16_t decode_param_batch(const uint8_t *in, size_t len, CfxtParamPair *out, uint16_t cap) noexcept {
    if (!in || len < 2u || !out) return 0u;
    const uint16_t n = chrono::tandem::load_le16(in);
    const uint16_t m = (n < cap) ? n : cap;
    uint16_t parsed = 0u;
    for (uint16_t i = 0u; i < m && (2u + (i + 1u) * 6u <= len); ++i) {
        out[i].param_idx = chrono::tandem::load_le16(in + 2u + i * 6u);
        out[i].value     = u32_to_float(chrono::tandem::load_le32(in + 4u + i * 6u));
        ++parsed;
    }
    return parsed;
}

inline size_t encode_telemetry(uint8_t *out, size_t cap, const CfxtTelemetryPayload &t) noexcept {
    constexpr size_t kSize = 44u;
    if (!out || cap < kSize) return 0u;
    chrono::tandem::store_le32(out + 0, t.cpu_ns);
    out[4] = t.watchdog_ok;
    out[5] = t.detected_note;
    chrono::tandem::store_le16(out + 6,  static_cast<uint16_t>(t.gr_db_x10));
    chrono::tandem::store_le16(out + 8,  static_cast<uint16_t>(t.in_rms_db_x10));
    chrono::tandem::store_le16(out + 10, static_cast<uint16_t>(t.out_rms_db_x10));
    std::memcpy(out + 12, t.rta_db, 32u);
    return kSize;
}

inline bool decode_telemetry(const uint8_t *in, size_t len, CfxtTelemetryPayload &t) noexcept {
    if (!in || len < 44u) return false;
    t.cpu_ns         = chrono::tandem::load_le32(in + 0);
    t.watchdog_ok    = in[4];
    t.detected_note  = in[5];
    t.gr_db_x10      = static_cast<int16_t>(chrono::tandem::load_le16(in + 6));
    t.in_rms_db_x10  = static_cast<int16_t>(chrono::tandem::load_le16(in + 8));
    t.out_rms_db_x10 = static_cast<int16_t>(chrono::tandem::load_le16(in + 10));
    std::memcpy(t.rta_db, in + 12, 32u);
    return true;
}

class AntiReplayGuard {
public:
    bool accept(uint64_t seq) noexcept {
        if (seq == 0u || seq <= last_seq_) return false;
        last_seq_ = seq;
        return true;
    }
    void reset() noexcept { last_seq_ = 0u; }
private:
    uint64_t last_seq_ = 0u;
};

} /* namespace cfx::tandem */
#endif
#endif /* CFX_TANDEM_NET_H */
