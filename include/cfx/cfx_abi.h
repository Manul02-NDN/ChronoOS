/*
 * ChronoFX v1.1 (.cfx) Open Real-Time Audio Plugin Standard — Clean C99/C++20 ABI Contract
 * Copyright (c) 2026 BroadcastDAW / ChronoOS Contributors. Licensed under the MIT License.
 *
 * Hard-RT Guarantees:
 *   - Plugins NEVER allocate heap memory or take mutexes inside process().
 *   - Host pre-allocates persistent_state (64B aligned) and per-worker L1/L2 scratch_arena.
 *   - Shared ROM_ARENA (4096B aligned inside .cfx) is mmap'd read-only once across all N instances.
 *   - Dual-mode latency contract: latency_tracking_samples (0 for Stage) vs latency_mixing_samples (HQ/Linear-Phase).
 */
#ifndef CFX_ABI_H
#define CFX_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#define CFX_EXPORT __declspec(dllexport)
#else
#define CFX_EXPORT __attribute__((visibility("default")))
#endif

#define CFX_ABI_VERSION_1_1   0x00010100u
#define CFX_FILE_MAGIC        0x31584643u /* "CFX1" */
#define CFX_SECTION_ALIGN     4096u
#define CFX_MAX_CHANNELS      12u         /* up to 7.1.4 */
#define CFX_SPECTRUM_BINS     64u
#define CFX_MAX_BUS_TRACKS    64u

/* Quality / Split-Tandem profiles */
typedef enum CfxQualityProfile {
    CFX_QUALITY_STAGE_TRACKING_0SMP = 0, /* 0-sample latency for live stage monitors */
    CFX_QUALITY_NATURAL_PHASE       = 1, /* Nyquist-matched analog phase */
    CFX_QUALITY_MASTERING_HQ        = 2  /* Linear-Phase / Oversampled mastering */
} CfxQualityProfile;

/* Category bitflags */
typedef enum CfxCategoryFlags {
    CFX_CAT_EQ        = 1u << 0,
    CFX_CAT_DYNAMICS  = 1u << 1,
    CFX_CAT_SPECTRAL  = 1u << 2,
    CFX_CAT_ANALOG    = 1u << 3,
    CFX_CAT_SPATIAL   = 1u << 4,
    CFX_CAT_UTILITY   = 1u << 5
} CfxCategoryFlags;

/* Section identifiers inside .cfx container */
typedef enum CfxSectionKind {
    CFX_SEC_MANIFEST  = 0,
    CFX_SEC_DSP_SLICE = 1,
    CFX_SEC_VECTOR_UI = 2,
    CFX_SEC_ROM_ARENA = 3,
    CFX_SEC_COUNT     = 4
} CfxSectionKind;

/* 128-byte .cfx File Header (at offset 0) */
typedef struct CfxSectionEntry {
    uint64_t offset; /* 4096-byte aligned */
    uint64_t size;   /* exact payload bytes */
} CfxSectionEntry;

typedef struct CfxFileHeader {
    uint32_t        magic;          /* CFX_FILE_MAGIC ("CFX1") */
    uint32_t        abi_version;    /* CFX_ABI_VERSION_1_1 */
    uint8_t         uuid[16];
    uint32_t        category_flags;
    uint32_t        section_count;  /* 4 */
    char            plugin_name[32];
    CfxSectionEntry sections[CFX_SEC_COUNT]; /* 4 x 16 = 64 bytes */
} CfxFileHeader; /* Total = 128 bytes */

/* 128-byte Cryptographic Passport (at offset 128) */
typedef struct CfxCryptoPassport {
    uint8_t merkle_root_sha256[32]; /* SHA-256 over header + 4 section SHA-256 hashes */
    uint8_t ed25519_pubkey[32];
    uint8_t ed25519_sig[64];        /* Detached RFC 8032 Ed25519 signature over merkle_root_sha256 */
} CfxCryptoPassport; /* Total = 128 bytes */

/* Memory & Real-Time Budget Requirements declared by plugin */
typedef struct CfxMemoryRequirements {
    uint64_t persistent_state_bytes; /* aligned to 64 B */
    uint64_t scratch_arena_bytes;    /* per-worker L1/L2 scratch buffer */
    uint64_t telemetry_ring_bytes;   /* lock-free telemetry output buffer */
    uint32_t latency_tracking_samples; /* 0 for stage tracking */
    uint32_t latency_mixing_samples;   /* HQ / linear-phase latency for PDC */
    uint32_t max_budget_ns_per_64smp;  /* Watchdog RT budget per 64 frames */
    uint32_t reserved;
} CfxMemoryRequirements;

/* Unison-CSPL2 bidirectional analog/stage preamp link */
typedef struct CfxUnisonPreampState {
    float impedance_ohm;
    float transformer_drive;
    float preamp_gain_db;
    float auto_gain_comp_db;
} CfxUnisonPreampState;

/* Musical Groove & Transient Context */
typedef struct CfxGrooveContext {
    float bpm;
    float swing_pct;
    float shuffle_pct;
    float feel_offset_ms;
    float transient_env;
} CfxGrooveContext;

/* Zero-copy Cross-Track Spectral, Loudness & 64-ch Dugan Automix Bus */
typedef struct CfxCrossTrackBus {
    uint32_t num_tracks;
    uint32_t masking_source_track; /* conflicting track index (e.g. Kick or Lead Vocal) */
    float    track_spectrum_64[CFX_MAX_BUS_TRACKS][CFX_SPECTRUM_BINS];
    float    track_lufs_short[CFX_MAX_BUS_TRACKS];
    /* Wave-2 Automix64-DuganPro 4-group power accumulators */
    float    automix_track_power[4][CFX_MAX_BUS_TRACKS];
    float    automix_chairman_active[4];
} CfxCrossTrackBus;

/* Sub-block RT MIDI / Note event (zero-allocation, passed via CfxProcessContext::events) */
typedef struct CfxMidiEvent {
    uint32_t sample_offset;
    uint8_t  status;   /* 0x90 = NoteOn, 0x80 = NoteOff, 0xB0 = CC */
    uint8_t  data1;    /* MIDI note 0..127 or CC */
    uint8_t  data2;    /* velocity 0..127 or value */
    uint8_t  channel;  /* 0..15 */
} CfxMidiEvent;

/* Per-block Process Context passed by Host to Plugin (0 allocations!) */
typedef struct CfxProcessContext {
    const float *const    *inputs;
    float *const          *outputs;
    const float *const    *sidechain;
    uint32_t               num_channels;
    uint32_t               frames;
    uint32_t               sample_rate;
    uint32_t               quality_profile; /* CfxQualityProfile */
    uint32_t               track_index;
    uint32_t               num_params;
    const float           *param_values;
    const uint8_t         *rom_arena;       /* Shared read-only mmap ROM_ARENA */
    uint64_t               rom_arena_bytes;
    uint8_t               *scratch_arena;   /* Thread-local L1/L2 scratch */
    uint64_t               scratch_arena_bytes;
    float                 *telemetry_out;   /* Preallocated telemetry floats */
    uint32_t               telemetry_floats;
    CfxUnisonPreampState  *unison;
    const CfxGrooveContext *groove;
    CfxCrossTrackBus      *cross_track_bus;
    const CfxMidiEvent    *events;          /* Optional sub-block MIDI events */
    uint32_t               num_events;
} CfxProcessContext;

/* Plugin Descriptor returned by single exported symbol: cfx_get_descriptor_v1 */
typedef struct CfxDescriptorV1 {
    uint32_t abi_version;
    uint8_t  uuid[16];
    char     name[64];
    uint32_t category_flags;
    uint32_t num_params;

    void (*get_memory_requirements)(uint32_t sample_rate, CfxMemoryRequirements *out_req);
    int  (*init)(void *persistent_state, uint32_t sample_rate, const uint8_t *rom_arena, uint64_t rom_bytes);
    void (*reset)(void *persistent_state);
    void (*process)(void *persistent_state, const CfxProcessContext *ctx);
    /* Optional SIMD multi-track batch processing hook */
    void (*process_multi_track_batch)(void **states, const CfxProcessContext *ctxs, uint32_t count);
    uint32_t (*get_latency)(const void *persistent_state, uint32_t quality_profile);
} CfxDescriptorV1;

typedef const CfxDescriptorV1 *(*CfxGetDescriptorFn)(void);

#ifdef __cplusplus
}
#endif

#endif /* CFX_ABI_H */
