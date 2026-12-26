/*
 * ChronoIEM v2.0 — CMON2 Ultra-Low-Latency Wi-Fi IEM Network Protocol (C99/C++20)
 * Target End-to-End Budget: ~4.5-5.0 ms (0.00 ms algorithmic lookahead, < 320 B UDP packets)
 * Default Ports: UDP :50220 (Audio Data, WMM AC_VO DSCP 46), UDP :50221 (Control & Telemetry)
 * 100% Sovereign MIT License. Zero third-party dependencies.
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_IEM_CMON2_PROTOCOL_H
#define CHRONO_IEM_CMON2_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CMON2_PORT_AUDIO_DEFAULT   50220u
#define CMON2_PORT_CTRL_DEFAULT    50221u

#define CMON2_MAGIC_0              'C'
#define CMON2_MAGIC_1              'M'
#define CMON2_MAGIC_2              'N'
#define CMON2_MAGIC_3              '2'
#define CMON2_VERSION              2u

#define CMON2_MAX_BUSES            16u
#define CMON2_MAX_CHANNELS         256u
#define CMON2_MAX_FRAME_SAMPLES    48u   /* 16 (0.333 ms), 24 (0.500 ms), 32 (0.667 ms), or 48 (1.000 ms) @ 48 kHz */
#define CMON2_MAX_AUDIO_PAYLOAD    344u  /* Primary + optional Twin-Tail (T-1, T-2) <= 344 B; total UDP <= 376 B < 380 B */
#define CMON2_AUDIO_HEADER_BYTES   24u
#define CMON2_MAX_AUDIO_PACKET     (CMON2_AUDIO_HEADER_BYTES + 8u + CMON2_MAX_AUDIO_PAYLOAD)

/* Audio packet flags */
#define CMON2_FLAG_TALKBACK_DUCK    (1u << 0)
#define CMON2_FLAG_MICRO_DUP_05MS   (1u << 1)
#define CMON2_FLAG_XOR_FEC_PARITY   (1u << 2)
#define CMON2_FLAG_LATENCY_PROBE    (1u << 3)
#define CMON2_FLAG_TWIN_TAIL_EMBEDDED (1u << 4) /* In-packet T-1 (-0.5ms) & T-2 (-1.0ms) ADPCM recovery tails */

/* ASRC filter mode */
typedef enum Cmon2AsrcMode {
    IEM_ASRC_QUALITY_32TAP = 0, /* 256x32-tap Kaiser-Sinc (15.5 smp = 0.323 ms group delay) */
    IEM_ASRC_TURBO_8TAP    = 1  /* 256x8-tap  Kaiser-Sinc ( 3.5 smp = 0.073 ms group delay, THD+N > 95 dB) */
} Cmon2AsrcMode;

/* Zero-lookahead audio codecs */
typedef enum Cmon2CodecId {
    CMON2_CODEC_PCM16          = 0, /* 48 stereo = 192 B (~1.54 Mbps) + TPDF dither */
    CMON2_CODEC_PCM24_PACKED   = 1, /* 48 stereo = 288 B (~2.30 Mbps) studio lossless */
    CMON2_CODEC_ULAC_IEM_ADPCM = 2  /* 48 stereo = 104 B (~0.85 Mbps) stateless 0-lookahead 4-bit ADPCM */
} Cmon2CodecId;

/* Client playout buffer profile */
typedef enum Cmon2LatencyProfile {
    CMON2_PROFILE_STAGE_IEM_ULTRA_LOCK = 0, /* 1.00-1.50 ms target (48-72 smp), hard cap 120 smp (2.50 ms) */
    CMON2_PROFILE_DIRECTOR_SMOOTH_LOCK = 1  /* 15.0 ms target for producers/guests in adjacent rooms */
} Cmon2LatencyProfile;

/* Headphone physical output status reported in 10 ms heartbeat */
typedef enum Cmon2HeadphoneStatus {
    CMON2_HP_UNKNOWN            = 0,
    CMON2_HP_WIRED_LOWLAT       = 1, /* USB-C / Lightning / 3.5 mm wired IEMs (< 2 ms DAC) */
    CMON2_HP_BLUETOOTH_WARN     = 2  /* Bluetooth A2DP/SCO detected (+40..180 ms warning!) */
} Cmon2HeadphoneStatus;

/* Control opcodes (UDP :50221) */
typedef enum Cmon2CtrlOpcode {
    CMON2_CTRL_DISCOVER_REQ          = 1,
    CMON2_CTRL_DISCOVER_RESP         = 2,
    CMON2_CTRL_RADIO_AWAKE_HEARTBEAT = 3, /* 24 B every 10 ms to prevent 802.11 PSM sleep */
    CMON2_CTRL_SET_MORE_ME_MACRO     = 4,
    CMON2_CTRL_SET_CHANNEL_MIX       = 5,
    CMON2_CTRL_SET_PERSONAL_DSP      = 6,
    CMON2_CTRL_TELEMETRY_PUSH        = 7
} Cmon2CtrlOpcode;

/* Wire-compact 24-byte Audio Packet Header (little-endian) */
#pragma pack(push, 1)
typedef struct Cmon2AudioHeader {
    uint8_t  magic[4];       /* "CMN2" */
    uint8_t  version;        /* 2 */
    uint8_t  bus_id;         /* 0..15 */
    uint8_t  codec_id;       /* Cmon2CodecId */
    uint8_t  flags;          /* CMON2_FLAG_* */
    uint16_t frame_samples;  /* 32 or 48 */
    uint16_t payload_bytes;  /* <= 288 */
    uint32_t seq_32;         /* monotonic packet sequence */
    uint64_t sample_pos_64;  /* timeline sample position (or tx_mono_ns_64 low/packed) */
} Cmon2AudioHeader;

/* Extended timestamp trailer (optional 8 bytes when space permits, total <= 320 B) */
typedef struct Cmon2AudioPacket {
    Cmon2AudioHeader hdr;
    uint64_t         tx_mono_ns_64;
    uint8_t          payload[CMON2_MAX_AUDIO_PAYLOAD];
} Cmon2AudioPacket;

/* 24-byte Radio-Awake Heartbeat (sent every 10 ms to prevent Wi-Fi 802.11 PSM sleep) */
typedef struct Cmon2RadioHeartbeat {
    uint8_t  magic[4];         /* "CMN2" */
    uint8_t  version;          /* 2 */
    uint8_t  opcode;           /* CMON2_CTRL_RADIO_AWAKE_HEARTBEAT */
    uint8_t  bus_id;           /* 0..15 */
    uint8_t  headphone_status; /* Cmon2HeadphoneStatus */
    uint64_t client_tx_ns_64;  /* client monotonic timestamp for RTT/clock offset */
    uint32_t jitter_us_x10;    /* client measured jitter (0.1 us units) */
    uint16_t buf_fill_samples; /* current playout buffer fill */
    uint16_t loss_ppm;         /* recent loss rate */
} Cmon2RadioHeartbeat;

/* Authenticated Control Envelope (HMAC-SHA256-64 + Monotonic Nonce Anti-Replay + RBAC bus_id) */
typedef struct Cmon2CtrlHeader {
    uint8_t  magic[4];    /* "CMN2" */
    uint8_t  version;     /* 2 */
    uint8_t  opcode;      /* Cmon2CtrlOpcode */
    uint8_t  bus_id;      /* 0..15 (RBAC-enforced against musician token!) */
    uint8_t  reserved;
    uint64_t nonce_64;    /* strictly monotonic per bus_id */
    uint64_t hmac_64;     /* truncated HMAC-SHA256(bus_key, header[0..15] || body) */
} Cmon2CtrlHeader;

typedef struct Cmon2MoreMePayload {
    uint16_t my_channel_id;        /* 0..255 */
    uint16_t reserved;
    float    more_me_db;           /* -24.0 .. +12.0 dB */
    float    band_backing_db;      /* -36.0 .. +6.0 dB */
    float    group_gains_db[8];    /* Drums, Bass, Guitars, Keys, Vocals, Tracks, FX, Click */
} Cmon2MoreMePayload;

typedef struct Cmon2ChannelMixPayload {
    uint16_t channel_id;           /* 0..255 */
    uint8_t  mute;                 /* 0/1 */
    uint8_t  iem_solo;             /* 0/1 (strictly local to this bus_id!) */
    float    gain_db;              /* -60.0 .. +12.0 dB */
    float    pan;                  /* -1.0 (L) .. +1.0 (R) */
} Cmon2ChannelMixPayload;

typedef struct Cmon2PersonalDspPayload {
    float hpf_hz;                  /* 20..250 Hz */
    float eq_freq_hz[4];           /* LowShelf, LowMid, HighMid, HighAir */
    float eq_gain_db[4];           /* -12..+12 dB */
    float eq_q[4];                 /* 0.4..6.0 */
    float comp_thresh_db;          /* -40..0 dB */
    float comp_ratio;              /* 1.0..10.0 */
    float comp_makeup_db;          /* 0..18 dB */
    float room_mix;                /* 0.0..0.35 */
    float room_size;               /* 0.1..1.0 */
    float limiter_ceiling_db;      /* -18.0..-0.5 dBFS */
} Cmon2PersonalDspPayload;
#pragma pack(pop)

/* Static compile-time wire size guarantees */
#ifdef __cplusplus
static_assert(sizeof(Cmon2AudioHeader) == 24u, "Cmon2AudioHeader must be 24 bytes");
static_assert(sizeof(Cmon2RadioHeartbeat) == 24u, "Cmon2RadioHeartbeat must be 24 bytes");
static_assert(sizeof(Cmon2AudioPacket) <= 380u, "Cmon2AudioPacket must fit in <= 380 B Wi-Fi 6 OFDMA slot");
#endif

#ifdef __cplusplus
}
#endif

#endif /* CHRONO_IEM_CMON2_PROTOCOL_H */
