/*
 * ChronoOS Tandem Hub, CLNK v2 Session/Discovery, CSPL2 256-ch HMAC Manifest & ULAC-IEM Contract (v1.4.0-unified)
 * Clean-Room C++20 / C99 header shared between Xeon (Linux musl) and Windows/macOS Studio Clients.
 *
 * UDP Port Allocation:
 *   :50210  Primary Path A 256x256 ULAC-256 v3 + RAID-6 Duplex Media, CLNK v2 SESSION/PING/PONG/BYE & PTP-Lite
 *   :50211  60 Hz 256-ch Cryptographic Tandem Split Manifest & Remote Control (CSPL2 + HMAC-SHA256-64)
 *   :50212  16x Stereo ULAC-IEM Mobile Streams (CIEM2 HMAC-SHA256-64 subscribe + 1+1 Twin-Tail audio frames)
 *   :50213  Secondary Path B SMPTE 2022-7 Redundant Return RX (keeps :50218 free for CFAB2 Control)
 *   :50214  Additional Path A 256-ch ULAC-256 v3 + RAID-6 Studio Return RX (backward-compatible return port)
 *   :50215  Bidirectional LAN MIDI2 Hub (ulac_midi.h LVSP 0x8 / CrossLink 0x5 + HMAC-SHA256-64)
 *   :50216  Secondary Path B SMPTE 2022-7 Redundant Split TX (physical multi-NIC enforced)
 *   :50300  CLNK v2 Peer Discovery Beacon (100% wire-compatible with CrossLink v1.1.0-ulac)
 */
#ifndef CHRONO_TANDEM_H
#define CHRONO_TANDEM_H

#include <stddef.h>
#include <stdint.h>

#define CHRONO_PORT_SPLIT_TX_A    50210U
#define CHRONO_PORT_MANIFEST      50211U
#define CHRONO_PORT_ULAC_IEM      50212U
#define CHRONO_PORT_RETURN_RX_A   50214U
#define CHRONO_PORT_LAN_MIDI      50215U
#define CHRONO_PORT_SPLIT_TX_B    50216U
#define CHRONO_PORT_RETURN_RX_B   50213U
#define CHRONO_PORT_CLNK_DISC     50300U
#define CHRONO_PORT_LVSP_DISC     5028U

#define CHRONO_MATRIX_DIM         512U   /* 256 Stage Local (0..255) + 256 AoIP Return RX (256..511) */
#define CHRONO_MAX_SPARSE_ROUTES  4096U
#define CHRONO_MAX_SCENES         64U
#define CHRONO_SHOW_MAGIC         0x4348534857303430ULL /* "CHSHW040" */
#define CHRONO_TANDEM_KEY_BYTES   32U
#define CHRONO_HMAC64_BYTES       8U

/* Binary Header for ULAC-IEM 1+1 Twin-Tail Packet (16 bytes, Little-Endian) */
#define CHRONO_IEM_MAGIC_0 'C'
#define CHRONO_IEM_MAGIC_1 'I'
#define CHRONO_IEM_MAGIC_2 'E'
#define CHRONO_IEM_MAGIC_3 'M'
#define CHRONO_IEM_FLAG_TWIN_TAIL 0x01U

/* CSPL2 Flags & Control Operations */
#define CHRONO_CSPL2_VERSION          2U
#define CHRONO_CSPL2_TYPE_MANIFEST    1U
#define CHRONO_CSPL2_TYPE_CONTROL_CMD 2U
#define CHRONO_CSPL2_FLAG_HMAC64      0x01U
#define CHRONO_CSPL2_FLAG_STUDIO_PTT  0x02U
#define CHRONO_CSPL2_FLAG_STAGE_PTT   0x04U
#define CHRONO_CSPL2_FLAG_CUE_DIM     0x08U
#define CHRONO_CSPL2_FLAG_ON_AIR      0x10U

#define CHRONO_CSPL2_CMD_SET_PREAMP   1U /* ch(0..255), gain_db_x10, flags(bit0=48V, bit1=Pad, bit2=Phase) */
#define CHRONO_CSPL2_CMD_SET_TIELINE  2U /* dir(0..2), active(0/1) */
#define CHRONO_CSPL2_CMD_PING_SUB     3U /* Studio keepalive / manifest subscription */
#define CHRONO_CSPL2_CMD_SET_TAP      4U /* ch(0..255), param_u32(0=TAP_PRE_DSP, 1=TAP_POST_CLEAN) */

#ifdef __cplusplus
#include <cstring>

namespace chrono::tandem {

/* ======================== Endian & Standalone HMAC-SHA256-64 ======================== */
inline void store_le16(uint8_t *p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}
inline void store_le32(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}
inline void store_le64(uint8_t *p, uint64_t v) noexcept {
    store_le32(p, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    store_le32(p + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}
inline uint16_t load_le16(const uint8_t *p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}
inline uint32_t load_le32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t load_le64(const uint8_t *p) noexcept {
    return static_cast<uint64_t>(load_le32(p)) | (static_cast<uint64_t>(load_le32(p + 4)) << 32);
}

namespace detail {
inline uint32_t rotr32(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32U - n)); }

inline void sha256_compress(uint32_t st[8], const uint8_t blk[64]) noexcept {
    static constexpr uint32_t K[64] = {
        0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
        0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
        0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
        0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
        0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
        0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
        0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
        0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<uint32_t>(blk[i * 4]) << 24) |
               (static_cast<uint32_t>(blk[i * 4 + 1]) << 16) |
               (static_cast<uint32_t>(blk[i * 4 + 2]) << 8) |
               static_cast<uint32_t>(blk[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7U) ^ rotr32(w[i - 15], 18U) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17U) ^ rotr32(w[i - 2], 19U) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3], e = st[4], f = st[5], g = st[6], h = st[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = h + S1 + ch + K[i] + w[i];
        const uint32_t S0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
        const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
    st[4] += e; st[5] += f; st[6] += g; st[7] += h;
}

struct Sha256Mini {
    uint32_t st[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    uint8_t  buf[64]{};
    uint64_t total = 0;

    void update(const uint8_t *p, size_t n) noexcept {
        size_t fill = static_cast<size_t>(total & 63ULL);
        total += n;
        if (fill > 0U && fill + n >= 64U) {
            const size_t take = 64U - fill;
            std::memcpy(buf + fill, p, take);
            sha256_compress(st, buf);
            p += take;
            n -= take;
            fill = 0U;
        }
        while (n >= 64U) {
            sha256_compress(st, p);
            p += 64U;
            n -= 64U;
        }
        if (n > 0U) std::memcpy(buf + fill, p, n);
    }

    void finish(uint8_t out[32]) noexcept {
        const uint64_t bits = total * 8ULL;
        size_t fill = static_cast<size_t>(total & 63ULL);
        buf[fill++] = 0x80U;
        if (fill > 56U) {
            std::memset(buf + fill, 0, 64U - fill);
            sha256_compress(st, buf);
            fill = 0U;
        }
        std::memset(buf + fill, 0, 56U - fill);
        for (int i = 0; i < 8; ++i) buf[56 + i] = static_cast<uint8_t>((bits >> ((7 - i) * 8)) & 0xFFU);
        sha256_compress(st, buf);
        for (int i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<uint8_t>((st[i] >> 24) & 0xFFU);
            out[i * 4 + 1] = static_cast<uint8_t>((st[i] >> 16) & 0xFFU);
            out[i * 4 + 2] = static_cast<uint8_t>((st[i] >> 8) & 0xFFU);
            out[i * 4 + 3] = static_cast<uint8_t>(st[i] & 0xFFU);
        }
    }
};
} /* namespace detail */

inline void hmac_sha256_64(const uint8_t key32[CHRONO_TANDEM_KEY_BYTES],
                           const uint8_t *msg, size_t msg_len,
                           uint8_t out_tag8[CHRONO_HMAC64_BYTES]) noexcept {
    uint8_t k_ipad[64]{}, k_opad[64]{};
    for (size_t i = 0; i < 64U; ++i) {
        const uint8_t kb = (i < CHRONO_TANDEM_KEY_BYTES) ? key32[i] : 0U;
        k_ipad[i] = static_cast<uint8_t>(kb ^ 0x36U);
        k_opad[i] = static_cast<uint8_t>(kb ^ 0x5CU);
    }
    uint8_t inner[32];
    detail::Sha256Mini h1;
    h1.update(k_ipad, 64U);
    if (msg_len > 0U) h1.update(msg, msg_len);
    h1.finish(inner);

    uint8_t full[32];
    detail::Sha256Mini h2;
    h2.update(k_opad, 64U);
    h2.update(inner, 32U);
    h2.finish(full);
    std::memcpy(out_tag8, full, CHRONO_HMAC64_BYTES);
}

inline bool ct_tag8_eq(const uint8_t a[8], const uint8_t b[8]) noexcept {
    uint8_t diff = 0U;
    for (size_t i = 0; i < 8U; ++i) diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0U;
}

/* Sliding-window 64-nonce anti-replay guard (0 heap allocations) */
class AntiReplayWindow64 {
public:
    void reset() noexcept {
        initialized_ = false;
        max_nonce_   = 0ULL;
        bitmap_      = 0ULL;
    }

    bool accept(uint64_t nonce) noexcept {
        if (nonce == 0ULL) return false;
        if (!initialized_) {
            initialized_ = true;
            max_nonce_   = nonce;
            bitmap_      = 1ULL;
            return true;
        }
        if (nonce > max_nonce_) {
            const uint64_t shift = nonce - max_nonce_;
            bitmap_ = (shift >= 64ULL) ? 1ULL : ((bitmap_ << shift) | 1ULL);
            max_nonce_ = nonce;
            return true;
        }
        const uint64_t age = max_nonce_ - nonce;
        if (age >= 64ULL) return false; /* Too old */
        const uint64_t bit = 1ULL << age;
        if ((bitmap_ & bit) != 0ULL) return false; /* Replay detected! */
        bitmap_ |= bit;
        return true;
    }

private:
    bool     initialized_ = false;
    uint64_t max_nonce_   = 0ULL;
    uint64_t bitmap_      = 0ULL;
};

/* ======================== CLNK v2 Native Session & Discovery ======================== */
namespace clnk {

enum Type : uint8_t {
    kSession = 1U,
    kBye     = 2U,
    kPing    = 3U,
    kPong    = 4U,
    kBeacon  = 5U
};
constexpr uint8_t kVersion = 2U;

struct Session {
    uint16_t channels    = 256U;
    uint16_t frame_size  = 48U;
    uint32_t sample_rate = 48000U;
    uint8_t  profile     = 0U;   /* 0=L0..3=L3, 0xFF=Adaptive */
    uint8_t  fec         = 1U;   /* 0=Off, 1=RAID-6, 2=Cauchy */
    uint8_t  transport   = 0U;   /* 0=Eth1472, 1=WiFi1200, 2=Jumbo8900 */
    uint8_t  test_signal = 0U;   /* 2=StudioHarmonicMix */
    uint8_t  verify_ok   = 0U;   /* 1 when deterministic test generator active */
    uint8_t  bit_depth   = 24U;
    uint32_t stream_id   = 0x43485233U;
    uint32_t session_id  = 1U;
    uint64_t seq_base    = 0ULL;
};

struct Beacon {
    char     name[32]{};
    uint16_t port     = CHRONO_PORT_SPLIT_TX_A;
    uint8_t  mode     = 2U; /* 0=Send, 1=Receive, 2=Duplex Stagebox */
    uint16_t channels = 256U;
    uint32_t node_id  = 0U;
    /* Optional Quick-Air v2.4+ extension (bytes 47..98, backward-compatible with 47-byte CLNK v2 readers) */
    uint8_t  on_air_streaming = 0U; /* 1 = server actively broadcasting Quick-Air stream */
    uint8_t  source_kind      = 0U; /* 0 = ALSA physical console, 1 = Builtin Multitrack, 2 = Session Multitrack */
    char     source_title[48]{};    /* UTF-8 human-readable source title */
};

inline bool is_clnk(const uint8_t *p, size_t n) noexcept {
    return n >= 6U && p[0] == 'C' && p[1] == 'L' && p[2] == 'N' && p[3] == 'K' && p[5] == kVersion;
}

inline size_t write_session(const Session &s, uint8_t out[36]) noexcept {
    out[0] = 'C'; out[1] = 'L'; out[2] = 'N'; out[3] = 'K';
    out[4] = kSession; out[5] = kVersion;
    store_le16(out + 6,  s.channels);
    store_le16(out + 8,  s.frame_size);
    store_le32(out + 10, s.sample_rate);
    out[14] = s.profile;
    out[15] = s.fec;
    out[16] = s.transport;
    out[17] = s.test_signal;
    out[18] = s.verify_ok;
    out[19] = s.bit_depth;
    store_le32(out + 20, s.stream_id);
    store_le32(out + 24, s.session_id);
    store_le64(out + 28, s.seq_base);
    return 36U;
}

inline bool read_session(const uint8_t *p, size_t n, Session &s) noexcept {
    if (!is_clnk(p, n) || p[4] != kSession || n < 36U) return false;
    s.channels    = load_le16(p + 6);
    s.frame_size  = load_le16(p + 8);
    s.sample_rate = load_le32(p + 10);
    s.profile     = p[14];
    s.fec         = p[15];
    s.transport   = p[16];
    s.test_signal = p[17];
    s.verify_ok   = p[18];
    s.bit_depth   = p[19];
    s.stream_id   = load_le32(p + 20);
    s.session_id  = load_le32(p + 24);
    s.seq_base    = load_le64(p + 28);
    return s.channels >= 1U && s.channels <= 256U &&
           (s.frame_size == 24U || s.frame_size == 48U || s.frame_size == 96U || s.frame_size == 192U) &&
           (s.sample_rate == 48000U || s.sample_rate == 96000U) &&
           (s.bit_depth == 16U || s.bit_depth == 24U);
}

inline size_t write_bye(uint32_t session_id, uint8_t out[10]) noexcept {
    out[0] = 'C'; out[1] = 'L'; out[2] = 'N'; out[3] = 'K';
    out[4] = kBye; out[5] = kVersion;
    store_le32(out + 6, session_id);
    return 10U;
}

inline bool read_bye(const uint8_t *p, size_t n, uint32_t &session_id) noexcept {
    if (!is_clnk(p, n) || p[4] != kBye || n < 10U) return false;
    session_id = load_le32(p + 6);
    return true;
}

inline size_t write_ping_pong(Type t, uint64_t t0_ns, uint8_t out[14]) noexcept {
    out[0] = 'C'; out[1] = 'L'; out[2] = 'N'; out[3] = 'K';
    out[4] = static_cast<uint8_t>(t); out[5] = kVersion;
    store_le64(out + 6, t0_ns);
    return 14U;
}

inline bool read_ping_pong(const uint8_t *p, size_t n, Type &t, uint64_t &t0_ns) noexcept {
    if (!is_clnk(p, n) || (p[4] != kPing && p[4] != kPong) || n < 14U) return false;
    t     = static_cast<Type>(p[4]);
    t0_ns = load_le64(p + 6);
    return true;
}

inline size_t write_beacon(const Beacon &b, uint8_t out[47]) noexcept {
    out[0] = 'C'; out[1] = 'L'; out[2] = 'N'; out[3] = 'K';
    out[4] = kBeacon; out[5] = kVersion;
    std::memset(out + 6, 0, 32U);
    std::memcpy(out + 6, b.name, strnlen(b.name, 31U));
    store_le16(out + 38, b.port);
    out[40] = b.mode;
    store_le16(out + 41, b.channels);
    store_le32(out + 43, b.node_id);
    return 47U;
}

inline size_t write_beacon_ext(const Beacon &b, uint8_t out[99]) noexcept {
    (void)write_beacon(b, out);
    out[47] = 'Q';
    out[48] = 'A';
    out[49] = b.on_air_streaming;
    out[50] = b.source_kind;
    std::memset(out + 51, 0, 48U);
    std::memcpy(out + 51, b.source_title, strnlen(b.source_title, 47U));
    return 99U;
}

inline bool read_beacon(const uint8_t *p, size_t n, Beacon &b) noexcept {
    if (!is_clnk(p, n) || p[4] != kBeacon || n < 47U) return false;
    std::memcpy(b.name, p + 6, 31U);
    b.name[31] = '\0';
    b.port     = load_le16(p + 38);
    b.mode     = p[40];
    b.channels = load_le16(p + 41);
    b.node_id  = load_le32(p + 43);
    b.on_air_streaming = 0U;
    b.source_kind      = 0U;
    b.source_title[0]  = '\0';
    if (n >= 99U && p[47] == 'Q' && p[48] == 'A') {
        b.on_air_streaming = p[49];
        b.source_kind      = p[50];
        std::memcpy(b.source_title, p + 51, 47U);
        b.source_title[47] = '\0';
    }
    return true;
}

} /* namespace clnk */

/* ======================== CSPL2 256-Channel Signed Manifest & Control ======================== */
#pragma pack(push, 1)
struct Cspl2ManifestPacket {
    uint8_t  magic[4];                    /* "CSPL" */
    uint8_t  version;                     /* 2 */
    uint8_t  pkt_type;                    /* CHRONO_CSPL2_TYPE_MANIFEST (1) */
    uint8_t  flags;                       /* CHRONO_CSPL2_FLAG_* */
    uint8_t  active_scene_id;             /* 0..63 */
    uint64_t seq_nonce;                   /* Monotonic 64-bit anti-replay counter */
    uint64_t split_rev_64;                /* Monotonic manifest state revision */
    int16_t  cue_dim_db_x10;              /* -200 when Tie-Line active, else 0 */
    uint16_t active_channels;             /* 1..256 */
    uint32_t sample_rate;                 /* 48000 / 96000 */
    uint64_t phantom_48v[4];              /* 256-bit mask: +48V Phantom Power */
    uint64_t pad_on[4];                   /* 256-bit mask: -20 dB Input Pad */
    uint64_t phase_inv[4];                /* 256-bit mask: 180-deg Polarity Invert */
    uint64_t tap_post_clean[4];           /* 256-bit mask: 1=TAP_POST_CLEAN, 0=TAP_PRE_DSP */
    uint64_t stage_muted[4];              /* 256-bit mask: Stage FOH Mute */
    uint64_t hot_spare_b[4];              /* 256-bit mask: Hot-Spare Capsule B Active */
    uint64_t clip_alert[4];               /* 256-bit mask: Preamp/ADC Clip Latched */
    uint64_t recall_safe[4];              /* 256-bit mask: Scene Recall Safe */
    int16_t  analog_gain_db_x10[256];     /* Shared preamp gain in 0.1 dB (-120..+600) */
    int16_t  studio_trim_comp_db_x10[256];/* Exact studio auto-compensation trim in 0.1 dB */
    uint8_t  name_chunk_base;             /* Base channel index (0..254, step 2) for cyclic names */
    uint8_t  name_chunk_count;            /* 2 names per packet (full 256 names every ~2.1s) */
    uint16_t clip_alert_count;
    uint16_t ch0_fb_notch_hz;
    uint16_t reserved_hdr;
    char     ch_names[2][16];             /* Cyclic 16-byte channel labels */
    uint8_t  hmac64[8];                   /* HMAC-SHA256-64 over [0 .. sizeof-9] */
};
static_assert(sizeof(Cspl2ManifestPacket) == 1360, "Cspl2ManifestPacket must be 1360 bytes (< 1420 WireGuard & 1500 LAN MTU)");

struct Cspl2ControlPacket {
    uint8_t  magic[4];      /* "CSPL" */
    uint8_t  version;       /* 2 */
    uint8_t  pkt_type;      /* CHRONO_CSPL2_TYPE_CONTROL_CMD (2) */
    uint8_t  cmd_op;        /* CHRONO_CSPL2_CMD_* */
    uint8_t  flags;         /* CHRONO_CSPL2_FLAG_HMAC64 */
    uint64_t seq_nonce;     /* Monotonic anti-replay counter */
    uint16_t channel;       /* 0..255 */
    int16_t  param_i16;     /* e.g. preamp_db_x10 */
    uint32_t param_u32;     /* e.g. bit0=48V, bit1=Pad, bit2=Phase, bit3=has_48v_mask */
    uint8_t  hmac64[8];     /* HMAC-SHA256-64 over [0 .. 23] */
};
static_assert(sizeof(Cspl2ControlPacket) == 32, "Cspl2ControlPacket must be 32 bytes");

struct Ciem2SubPacket {
    uint8_t  magic[4];      /* "CIEM" */
    uint8_t  version;       /* 2 */
    uint8_t  op;            /* 1 = Subscribe, 2 = Unsubscribe */
    uint8_t  aux_bus;       /* 1..16 */
    uint8_t  frame_samples; /* 24 or 48 */
    uint8_t  profile;       /* 0..2 */
    uint8_t  flags;         /* bit0 = HMAC64 present */
    uint8_t  reserved[6];
    uint64_t seq_nonce;     /* Monotonic anti-replay counter */
    uint8_t  hmac64[8];     /* HMAC-SHA256-64 over [0 .. 23] */
};
static_assert(sizeof(Ciem2SubPacket) == 32, "Ciem2SubPacket must be 32 bytes");
#pragma pack(pop)

inline void sign_cspl2_manifest(Cspl2ManifestPacket &pkt, const uint8_t key32[CHRONO_TANDEM_KEY_BYTES]) noexcept {
    pkt.magic[0] = 'C'; pkt.magic[1] = 'S'; pkt.magic[2] = 'P'; pkt.magic[3] = 'L';
    pkt.version  = CHRONO_CSPL2_VERSION;
    pkt.pkt_type = CHRONO_CSPL2_TYPE_MANIFEST;
    pkt.flags   |= CHRONO_CSPL2_FLAG_HMAC64;
    hmac_sha256_64(key32, reinterpret_cast<const uint8_t *>(&pkt),
                   sizeof(Cspl2ManifestPacket) - CHRONO_HMAC64_BYTES, pkt.hmac64);
}

inline bool verify_cspl2_manifest(const uint8_t *buf, size_t len,
                                  const uint8_t key32[CHRONO_TANDEM_KEY_BYTES],
                                  bool require_hmac,
                                  AntiReplayWindow64 *replay,
                                  Cspl2ManifestPacket &out) noexcept {
    if (len != sizeof(Cspl2ManifestPacket)) return false;
    if (buf[0] != 'C' || buf[1] != 'S' || buf[2] != 'P' || buf[3] != 'L' ||
        buf[4] != CHRONO_CSPL2_VERSION || buf[5] != CHRONO_CSPL2_TYPE_MANIFEST) {
        return false;
    }
    std::memcpy(&out, buf, sizeof(Cspl2ManifestPacket));
    const bool has_hmac = (out.flags & CHRONO_CSPL2_FLAG_HMAC64) != 0U;
    if (require_hmac && !has_hmac) return false;
    if (has_hmac && key32 != nullptr) {
        uint8_t exp[8];
        hmac_sha256_64(key32, buf, sizeof(Cspl2ManifestPacket) - CHRONO_HMAC64_BYTES, exp);
        if (!ct_tag8_eq(exp, out.hmac64)) return false;
    }
    if (replay != nullptr && !replay->accept(out.seq_nonce)) return false;
    return true;
}

inline void sign_cspl2_control(Cspl2ControlPacket &pkt, const uint8_t key32[CHRONO_TANDEM_KEY_BYTES]) noexcept {
    pkt.magic[0] = 'C'; pkt.magic[1] = 'S'; pkt.magic[2] = 'P'; pkt.magic[3] = 'L';
    pkt.version  = CHRONO_CSPL2_VERSION;
    pkt.pkt_type = CHRONO_CSPL2_TYPE_CONTROL_CMD;
    pkt.flags   |= CHRONO_CSPL2_FLAG_HMAC64;
    hmac_sha256_64(key32, reinterpret_cast<const uint8_t *>(&pkt),
                   sizeof(Cspl2ControlPacket) - CHRONO_HMAC64_BYTES, pkt.hmac64);
}

inline bool verify_cspl2_control(const uint8_t *buf, size_t len,
                                 const uint8_t key32[CHRONO_TANDEM_KEY_BYTES],
                                 bool require_hmac,
                                 AntiReplayWindow64 *replay,
                                 Cspl2ControlPacket &out) noexcept {
    if (len != sizeof(Cspl2ControlPacket)) return false;
    if (buf[0] != 'C' || buf[1] != 'S' || buf[2] != 'P' || buf[3] != 'L' ||
        buf[4] != CHRONO_CSPL2_VERSION || buf[5] != CHRONO_CSPL2_TYPE_CONTROL_CMD) {
        return false;
    }
    std::memcpy(&out, buf, sizeof(Cspl2ControlPacket));
    const bool has_hmac = (out.flags & CHRONO_CSPL2_FLAG_HMAC64) != 0U;
    if (require_hmac && !has_hmac) return false;
    if (has_hmac && key32 != nullptr) {
        uint8_t exp[8];
        hmac_sha256_64(key32, buf, sizeof(Cspl2ControlPacket) - CHRONO_HMAC64_BYTES, exp);
        if (!ct_tag8_eq(exp, out.hmac64)) return false;
    }
    if (replay != nullptr && !replay->accept(out.seq_nonce)) return false;
    return true;
}

inline void sign_ciem2_sub(Ciem2SubPacket &pkt, const uint8_t key32[CHRONO_TANDEM_KEY_BYTES]) noexcept {
    pkt.magic[0] = 'C'; pkt.magic[1] = 'I'; pkt.magic[2] = 'E'; pkt.magic[3] = 'M';
    pkt.version  = 2U;
    pkt.flags   |= 0x01U;
    hmac_sha256_64(key32, reinterpret_cast<const uint8_t *>(&pkt),
                   sizeof(Ciem2SubPacket) - CHRONO_HMAC64_BYTES, pkt.hmac64);
}

inline bool verify_ciem2_sub(const uint8_t *buf, size_t len,
                             const uint8_t key32[CHRONO_TANDEM_KEY_BYTES],
                             bool require_hmac,
                             AntiReplayWindow64 *replay,
                             Ciem2SubPacket &out) noexcept {
    if (len != sizeof(Ciem2SubPacket)) return false;
    if (buf[0] != 'C' || buf[1] != 'I' || buf[2] != 'E' || buf[3] != 'M' || buf[4] != 2U) {
        return false;
    }
    std::memcpy(&out, buf, sizeof(Ciem2SubPacket));
    const bool has_hmac = (out.flags & 0x01U) != 0U;
    if (require_hmac && !has_hmac) return false;
    if (has_hmac && key32 != nullptr) {
        uint8_t exp[8];
        hmac_sha256_64(key32, buf, sizeof(Ciem2SubPacket) - CHRONO_HMAC64_BYTES, exp);
        if (!ct_tag8_eq(exp, out.hmac64)) return false;
    }
    if (replay != nullptr && !replay->accept(out.seq_nonce)) return false;
    return out.aux_bus >= 1U && out.aux_bus <= 16U;
}

struct IemPacketHeader {
    uint8_t  magic[4];      /* "CIEM" */
    uint8_t  aux_bus;       /* 1..16 */
    uint8_t  frame_samples; /* 24 (0.50 ms) or 48 (1.00 ms) */
    uint8_t  profile;       /* 0=L0, 1=L1, 2=L2 */
    uint8_t  flags;         /* bit 0 = 1+1 Twin-Tail present */
    uint32_t seq;           /* Monotonic frame sequence */
    uint16_t cur_len;       /* Encoded bytes of frame(seq) */
    uint16_t prev_len;      /* Encoded bytes of frame(seq-1), 0 if none */
};
static_assert(sizeof(IemPacketHeader) == 16, "IemPacketHeader must be 16 bytes");

/* Lock-free 256-slot SMPTE 2022-7 Dual-Path Hitless Deduplication Window.
 * Tracks (sample_seq_64, slice_id) across Path A & Path B with 0 heap allocations. */
class Smpte20227Dedup {
public:
    static constexpr uint32_t kSlots = 256U;

    void reset() noexcept {
        for (uint32_t i = 0; i < kSlots; ++i) {
            slots_[i].valid = false;
            slots_[i].sample_seq = 0;
            slots_[i].slice_mask[0] = 0;
            slots_[i].slice_mask[1] = 0;
        }
        accepted_a_ = 0;
        accepted_b_ = 0;
        duplicates_dropped_ = 0;
    }

    /* Returns true if (sample_seq, slice_id) is NEW (accept into RxMatrix), false if duplicate from other path! */
    bool accept(uint64_t sample_seq, uint8_t slice_id, bool is_path_b, uint32_t frame_samples = 48U) noexcept {
        const uint32_t step = (frame_samples > 0U) ? frame_samples : 48U;
        const uint32_t idx  = static_cast<uint32_t>((sample_seq / static_cast<uint64_t>(step)) & (kSlots - 1U));
        Slot &s = slots_[idx];
        if (!s.valid || s.sample_seq != sample_seq) {
            s.valid = true;
            s.sample_seq = sample_seq;
            s.slice_mask[0] = 0;
            s.slice_mask[1] = 0;
        }
        const uint32_t bit = static_cast<uint32_t>(slice_id & 127U);
        const uint64_t mask = 1ULL << (bit & 63U);
        uint64_t &word = s.slice_mask[bit >> 6];
        if ((word & mask) != 0ULL) {
            duplicates_dropped_++;
            return false;
        }
        word |= mask;
        if (is_path_b) accepted_b_++; else accepted_a_++;
        return true;
    }

    uint64_t accepted_a() const noexcept { return accepted_a_; }
    uint64_t accepted_b() const noexcept { return accepted_b_; }
    uint64_t duplicates_dropped() const noexcept { return duplicates_dropped_; }

private:
    struct Slot {
        bool     valid = false;
        uint64_t sample_seq = 0;
        uint64_t slice_mask[2]{0, 0};
    };
    Slot     slots_[kSlots]{};
    uint64_t accepted_a_ = 0;
    uint64_t accepted_b_ = 0;
    uint64_t duplicates_dropped_ = 0;
};

inline void derive_default_tandem_key(uint8_t out_key32[CHRONO_TANDEM_KEY_BYTES]) noexcept {
    const char *dom  = "CHRONO_TANDEM_CSPL2_KEY|";
    const char *seed = "CHRONO_TANDEM_DEFAULT_BOOTSTRAP_SEED_V140";
    detail::Sha256Mini h;
    h.update(reinterpret_cast<const uint8_t *>(dom), std::strlen(dom));
    h.update(reinterpret_cast<const uint8_t *>(seed), std::strlen(seed));
    h.finish(out_key32);
}

inline bool parse_key_hex32(const char *hex, uint8_t out_key32[CHRONO_TANDEM_KEY_BYTES]) noexcept {
    if (hex == nullptr) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < CHRONO_TANDEM_KEY_BYTES; ++i) {
        if (hex[i * 2] == '\0' || hex[i * 2 + 1] == '\0') return false;
        const int hi = nib(hex[i * 2]);
        const int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out_key32[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

} /* namespace chrono::tandem */
#endif /* __cplusplus */

#endif /* CHRONO_TANDEM_H */
