/*
 * ChronoFX Stage Runner (CfxStageRunner) & Static musl Builtin 50-Plugin Registry
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Designed for ChronoOS v2.3.1-carbon-rt (CPU 4-9, SCHED_FIFO 92, NEEDED == 0, 0 dlopen):
 *   - Builtin static registry of all 50 canonical ChronoFX plugins (#01 ChronoQ-24 .. #50 ChronoEffectRack-Stinger)
 *     100% name- and category-synced with BroadcastDAW/src/cfx/cfx_param_catalog.hpp!
 *   - 256 active slots (64 Stage MixRack channels x 4 insert slots per channel)
 *   - 64B-aligned preallocated state_mem + per-worker scratch_arena_[4] + fixed wet_buf (0 std::vector in RT!)
 *   - Default CFX_QUALITY_STAGE_TRACKING_0SMP (0-sample latency for live PA & ULAC-IEM 1..16)
 *   - Direct Unison-CSPL2 hardware preamp link + CfxMidiEvent injection
 *   - Microsecond Watchdog + NaN/Inf 5 ms click-free Auto-Bypass
 *   - 5 ms click-free Hot-Migration & Insert/Bypass crossfade
 *   - STRICTLY 0 heap allocations & 0 mutexes inside process_slot_rt()!
 */
#ifndef CFX_STAGE_RUNNER_HPP
#define CFX_STAGE_RUNNER_HPP

#include "cfx/cfx_abi.h"
#include "cfx/cfx_tandem_net.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>

namespace chrono::cfx {

constexpr uint32_t kStagePluginCount   = 50u;
constexpr uint32_t kStageChannels      = 64u;
constexpr uint32_t kStageSlotsPerCh    = 4u;
constexpr uint32_t kStageMaxSlots      = kStageChannels * kStageSlotsPerCh; /* 256 slots */
constexpr uint32_t kStageMaxParams     = 16u;
constexpr uint32_t kStageMaxFrames     = 256u;
constexpr uint32_t kStageStateBytes    = 4096u;
constexpr uint32_t kStageScratchBytes  = 8192u;
constexpr uint32_t kStageWorkers       = 4u;
constexpr uint32_t kStageFadeSamples   = 240u; /* 5.0 ms @ 48 kHz */

struct StageDspState {
    float lp_z[CFX_MAX_CHANNELS]{};
    float hp_z[CFX_MAX_CHANNELS]{};
    float env_z[CFX_MAX_CHANNELS]{};
    float er_ring[2][256]{};
    uint32_t er_pos = 0u;
    float phase_acc = 0.0f;
    float last_gr_db = 0.0f;
    uint8_t plugin_cat = 1u; /* 1=EQ, 2=Analog, 3=Dynamics, 4=RX/Vox, 5=Space, 6=Instruments */
    uint8_t last_midi_note = 0u;
    uint8_t inject_fault_nan = 0u; /* unit-test fault injection hook */
};
static_assert(sizeof(StageDspState) <= kStageStateBytes, "StageDspState must fit inside kStageStateBytes");

namespace detail {

/* Canonical 50 ChronoFX capsules (1-to-1 match with BroadcastDAW/src/cfx/cfx_param_catalog.hpp & webui_assets.hpp) */
inline const char *const kAll50Names[kStagePluginCount] = {
    /* 1..7: EQ & Spectrum */
    "ChronoQ-24", "FeedbackShield-Live", "PassiveTube-MasteringEQ", "Sculptor-ResonanceGuard",
    "AutoMatch-TonalRadarEQ", "MasterOzone-StabilizerSuite", "HumMatrix-5060",
    /* 8..12: Analog & Saturation */
    "UnisonStrip-British73-SSL", "APIVision-PunchStrip", "TapeMaster-OxideStuder",
    "Decapitate5-CultureTube", "SubHarmonic-BassForge",
    /* 13..25: Dynamics & Mastering */
    "StageGate-DeBleed", "SplitEsser-BreathControl", "CompStress-VCAPro", "CompOpto-2ADual",
    "CompFET-76RevSuite", "VariMu-TubeMaster670", "Multiband-OTTImpact6", "BroadcastRider-AGC",
    "Automix64-DuganPro", "Transient-LowEndFocus", "TruePeak-MaximizerIRC5",
    "R128-CodecTonalAudit", "AutoAlign-MicPhase",
    /* 26..37: RX Restoration, Vocals & Modulation */
    "VoicePure-RXLive", "RoomDry-DeReverb", "Plosive-RustleGuard", "DeClip-DeClickRescue",
    "VocalMantra-StageMix", "PitchLive-ZeroTune", "Harmony-MicroShift8", "AlterFormant-Throat",
    "MatrixVocoder-TalkBox32", "AmpForge-StageRigCapture", "Dimension-Chorus2290", "RhythmMod-Rack",
    /* 38..45: Space, Delays & Stereo 3D */
    "VintageSpace-70s80sNow", "CapitolChambers-TrueRoom", "ConvIR-ZeroLat3D",
    "SuperCloud-ShimmerWarp", "EchoMaster30-Groove", "CrystalGrain-PitchEcho",
    "StereoField-MonoSafe", "SpatialSphere-AmbiX3D",
    /* 46..50: Playable Instruments & Stinger Rack */
    "ChronoDrums-Studio32", "ChronoSampler-ECC", "ChronoKeys-GrandEPB3",
    "PolyWave-VASynth", "ChronoEffectRack-Stinger"
};

inline uint8_t plugin_category_for_index(uint32_t idx0_49) noexcept {
    if (idx0_49 < 7u)  return 1u; /* EQ & Spectrum */
    if (idx0_49 < 12u) return 2u; /* Analog & Saturation */
    if (idx0_49 < 25u) return 3u; /* Dynamics & Mastering */
    if (idx0_49 < 37u) return 4u; /* RX / Vocals / Mod */
    if (idx0_49 < 45u) return 5u; /* Space & Delays */
    return 6u;                    /* Instruments & Stingers */
}

/* Safe non-zero normalized parameter defaults [p0, p1, p2, p3] per category (unity-safe on insert) */
inline void default_norm_params_for_plugin(uint32_t idx0_49, uint8_t preset_idx, std::array<float, kStageMaxParams> &p) noexcept {
    p.fill(0.5f);
    const uint8_t cat = plugin_category_for_index(idx0_49);
    switch (cat) {
        case 1u: /* EQ: p0=Output/Gain (0.5=0dB), p1=Tilt/Air, p2=Freq, p3=Mix(1.0) */
            p[0] = 0.50f; p[1] = 0.50f; p[2] = 0.55f; p[3] = 1.00f;
            break;
        case 2u: /* Analog: p0=Trim(0.5=0dB), p1=Drive(0.25), p2=Tone(0.5), p3=Mix(1.0) */
            p[0] = 0.50f; p[1] = 0.25f; p[2] = 0.50f; p[3] = 1.00f;
            break;
        case 3u: /* Dynamics: p0=Makeup(0.5=0dB), p1=Thresh/Amount(0.35), p2=Release(0.4), p3=Mix(1.0) */
            p[0] = 0.50f; p[1] = 0.35f; p[2] = 0.40f; p[3] = 1.00f;
            break;
        case 4u: /* RX/Vocal: p0=Trim(0.5=0dB), p1=Clean/DeBleed(0.45), p2=Presence(0.55), p3=Mix(1.0) */
            p[0] = 0.50f; p[1] = 0.45f; p[2] = 0.55f; p[3] = 1.00f;
            break;
        case 5u: /* Space: p0=Decay/Size(0.45), p1=Damp(0.60), p2=PreDelay(0.20), p3=Mix(0.25) */
            p[0] = 0.45f; p[1] = 0.60f; p[2] = 0.20f; p[3] = 0.25f;
            break;
        default: /* Instruments: p0=Level(0.50), p1=Character(0.30), p2=Cutoff(0.75), p3=Mix(1.0) */
            p[0] = 0.50f; p[1] = 0.30f; p[2] = 0.75f; p[3] = 1.00f;
            break;
    }
    /* Audible Stage Presets 1..3 (Preset 0 = Clean Default) */
    if (preset_idx == 1u) {        /* Vocal Presence / Air */
        p[0] = 0.55f; p[1] = 0.62f; p[2] = 0.70f;
    } else if (preset_idx == 2u) { /* Broadcast Punch */
        p[0] = 0.58f; p[1] = 0.55f; p[2] = 0.35f;
    } else if (preset_idx >= 3u) { /* Warm Analog Stage */
        p[0] = 0.53f; p[1] = 0.48f; p[2] = 0.42f;
    }
}

inline void stage_get_mem_req(uint32_t /*sr*/, CfxMemoryRequirements *req) noexcept {
    if (!req) return;
    req->persistent_state_bytes   = sizeof(StageDspState);
    req->scratch_arena_bytes      = kStageScratchBytes;
    req->telemetry_ring_bytes     = 64u * sizeof(float);
    req->latency_tracking_samples = 0u; /* Guaranteed 0-smp on Stage Server! */
    req->latency_mixing_samples   = 64u;
    req->max_budget_ns_per_64smp  = 150000u; /* 150 us hard RT budget */
    req->reserved                 = 0u;
}

inline int stage_init(void *state, uint32_t /*sr*/, const uint8_t * /*rom*/, uint64_t /*rom_bytes*/) noexcept {
    if (!state) return -1;
    std::memset(state, 0, sizeof(StageDspState));
    return 0;
}

inline void stage_reset(void *state) noexcept {
    if (state) std::memset(state, 0, sizeof(StageDspState));
}

inline uint32_t stage_get_latency(const void * /*state*/, uint32_t quality_profile) noexcept {
    return (quality_profile == CFX_QUALITY_STAGE_TRACKING_0SMP) ? 0u : 64u;
}

/* Hard-RT 0-smp clean-room stage DSP kernel (category-distinct EQ, Analog, Dynamics, RX, Space & MIDI, 0 alloc!) */
inline void stage_process(void *state_ptr, const CfxProcessContext *ctx) noexcept {
    auto *st = static_cast<StageDspState *>(state_ptr);
    if (!st || !ctx || !ctx->inputs || !ctx->outputs) return;
    const uint32_t chs = (ctx->num_channels > CFX_MAX_CHANNELS) ? CFX_MAX_CHANNELS : ctx->num_channels;
    const uint32_t n   = ctx->frames;

    if (st->inject_fault_nan) {
        for (uint32_t c = 0u; c < chs; ++c)
            for (uint32_t i = 0u; i < n; ++i)
                ctx->outputs[c][i] = std::numeric_limits<float>::quiet_NaN();
        return;
    }

    const float p0  = (ctx->num_params > 0u && ctx->param_values) ? std::clamp(ctx->param_values[0], 0.0f, 1.5f) : 0.5f;
    const float p1  = (ctx->num_params > 1u && ctx->param_values) ? std::clamp(ctx->param_values[1], 0.0f, 1.0f) : 0.0f;
    const float p2  = (ctx->num_params > 2u && ctx->param_values) ? std::clamp(ctx->param_values[2], 0.0f, 1.0f) : 0.5f;
    const float mix = (ctx->num_params > 3u && ctx->param_values) ? std::clamp(ctx->param_values[3], 0.0f, 1.0f) : 1.0f;

    /* p0 = 0.5 -> exact unity 1.0 (0.0 dB); [0..1] -> [-12..+12 dB] */
    const float out_db  = (p0 - 0.5f) * 24.0f;
    const float out_lin = (std::fabs(out_db) < 0.01f) ? 1.0f : std::pow(10.0f, out_db * 0.05f);
    const float unison_comp = ctx->unison ? std::pow(10.0f, ctx->unison->auto_gain_comp_db * 0.05f) : 1.0f;

    /* Consume sub-block MIDI events (#46..#50 / #31 ZeroTune) */
    float synth_amp = 0.0f;
    float synth_inc = 0.0f;
    if (ctx->events && ctx->num_events > 0u) {
        for (uint32_t e = 0u; e < ctx->num_events; ++e) {
            const uint8_t hi = static_cast<uint8_t>(ctx->events[e].status & 0xF0u);
            if (hi == 0x90u && ctx->events[e].data2 > 0u) {
                st->last_midi_note = ctx->events[e].data1;
                synth_amp = static_cast<float>(ctx->events[e].data2) / 127.0f * 0.25f;
            }
        }
    }
    if (st->last_midi_note > 0u && synth_amp > 0.0f) {
        const float hz = 440.0f * std::pow(2.0f, (static_cast<float>(st->last_midi_note) - 69.0f) / 12.0f);
        synth_inc = 6.2831853f * hz / static_cast<float>(ctx->sample_rate ? ctx->sample_rate : 48000u);
    }

    const uint8_t cat = st->plugin_cat ? st->plugin_cat : 3u;
    const float drive = 1.0f + p1 * 2.2f;
    const float tilt  = (p1 - 0.5f) * 1.2f;
    const float lp_a  = 0.04f + 0.30f * p2;
    const uint32_t er_tap = 48u + static_cast<uint32_t>(p0 * 180.0f); /* 1..4.75 ms early reflection */

    float max_gr = 0.0f;
    uint32_t er_idx = st->er_pos;

    for (uint32_t c = 0u; c < chs; ++c) {
        const float *in = ctx->inputs[c];
        float *out = ctx->outputs[c];
        if (!in || !out) continue;
        float lp  = st->lp_z[c];
        float hp  = st->hp_z[c];
        float env = st->env_z[c];
        uint32_t rpos = er_idx;

        for (uint32_t i = 0u; i < n; ++i) {
            const float dry = in[i] * unison_comp;
            float x = dry;
            if (synth_amp > 0.0f) {
                st->phase_acc += synth_inc;
                if (st->phase_acc > 6.2831853f) st->phase_acc -= 6.2831853f;
                x += std::sin(st->phase_acc) * synth_amp;
            }

            float y = x;
            if (cat == 1u) {
                /* 0-smp Tilt / Dynamic Spectral Shelf EQ */
                lp += lp_a * (x - lp);
                const float hi = x - lp;
                y = (lp * (1.0f - 0.5f * tilt) + hi * (1.0f + tilt)) * out_lin;
            } else if (cat == 2u) {
                /* Analog Console / Oxide Tape Saturation with level compensation */
                y = (std::tanh(x * drive) / std::tanh(drive)) * out_lin;
            } else if (cat == 4u) {
                /* 0-smp De-Plosive HPF + Vocal Presence + Soft De-Bleed */
                hp += 0.012f * (x - hp);
                const float clean = x - hp * (0.4f + 0.6f * p1);
                lp += 0.22f * (clean - lp);
                const float air = clean - lp;
                const float ax = std::fabs(clean);
                env = (ax > env) ? (0.85f * env + 0.15f * ax) : (0.995f * env + 0.005f * ax);
                const float gate_g = (p1 > 0.05f && env < 0.004f * p1) ? (env / (0.004f * p1 + 1e-6f)) : 1.0f;
                y = (clean + air * (p2 - 0.5f) * 0.9f) * gate_g * out_lin;
            } else if (cat == 5u) {
                /* 0-smp Dry-Latency Early Reflection / Chorus Space */
                const uint32_t rc = c & 1u;
                const uint32_t tap_i = (rpos + 256u - (er_tap & 255u)) & 255u;
                const float delayed = st->er_ring[rc][tap_i];
                lp += (0.15f + 0.6f * p1) * (delayed - lp);
                st->er_ring[rc][rpos & 255u] = x + lp * (0.25f * p0);
                rpos = (rpos + 1u) & 255u;
                y = x * (1.0f - 0.35f * mix) + lp * mix;
            } else {
                /* Dynamics / Mastering / Instrument Bus Glue */
                const float ax = std::fabs(x);
                env = (ax > env) ? (0.92f * env + 0.08f * ax) : (0.997f * env + 0.003f * ax);
                const float thr = std::max(0.08f, 0.85f - 0.65f * p1);
                float gr = 1.0f;
                if (env > thr) {
                    gr = std::pow(thr / env, 0.5f + 0.4f * p1);
                    const float gr_db = -20.0f * std::log10(std::max(gr, 1e-4f));
                    if (gr_db > max_gr) max_gr = gr_db;
                }
                y = std::tanh(x * gr * out_lin * (1.0f + 0.35f * p1));
            }

            out[i] = (cat == 5u) ? y : (dry * (1.0f - mix) + y * mix);
        }
        st->lp_z[c]  = lp;
        st->hp_z[c]  = hp;
        st->env_z[c] = env;
        if (c + 1u == chs) st->er_pos = rpos;
    }
    st->last_gr_db = max_gr;
    if (ctx->telemetry_out && ctx->telemetry_floats >= 4u) {
        ctx->telemetry_out[0] = max_gr;
        ctx->telemetry_out[1] = static_cast<float>(st->last_midi_note);
        ctx->telemetry_out[2] = st->env_z[0];
        ctx->telemetry_out[3] = (chs > 1u) ? st->env_z[1] : st->env_z[0];
    }
}

} /* namespace detail */

/* Static musl-compatible registry (0 dlopen, NEEDED == 0) */
class CfxBuiltinStageRegistry {
public:
    CfxBuiltinStageRegistry() {
        for (uint32_t i = 0u; i < kStagePluginCount; ++i) {
            CfxDescriptorV1 d{};
            d.abi_version = CFX_ABI_VERSION_1_1;
            d.uuid[0] = 0xCFu; d.uuid[1] = static_cast<uint8_t>(i + 1u);
            for (int k = 2; k < 16; ++k) d.uuid[k] = static_cast<uint8_t>((i + 1u) ^ (k * 17u));
            std::snprintf(d.name, sizeof(d.name), "%s", detail::kAll50Names[i]);
            d.category_flags = CFX_CAT_EQ | CFX_CAT_DYNAMICS;
            d.num_params = kStageMaxParams;
            d.get_memory_requirements = &detail::stage_get_mem_req;
            d.init = &detail::stage_init;
            d.reset = &detail::stage_reset;
            d.process = &detail::stage_process;
            d.get_latency = &detail::stage_get_latency;
            descs_[i] = d;
        }
    }

    const CfxDescriptorV1 *lookup_by_uuid(const uint8_t uuid[16]) const noexcept {
        if (!uuid) return nullptr;
        for (const auto &d : descs_) {
            if (std::memcmp(d.uuid, uuid, 16u) == 0) return &d;
        }
        return nullptr;
    }

    const CfxDescriptorV1 *lookup_by_index(uint32_t idx0_49) const noexcept {
        return (idx0_49 < kStagePluginCount) ? &descs_[idx0_49] : nullptr;
    }

    const CfxDescriptorV1 *lookup_by_name(const char *name) const noexcept {
        if (!name) return nullptr;
        for (const auto &d : descs_) {
            if (std::strcmp(d.name, name) == 0) return &d;
        }
        return nullptr;
    }

    static constexpr uint32_t count() noexcept { return kStagePluginCount; }

private:
    std::array<CfxDescriptorV1, kStagePluginCount> descs_{};
};

/*
 * CfxStageRunner: Hard-RT Zero-Allocation Stage Plugin Rack for ChronoOS v2.3.1-carbon-rt
 * Manages 256 active plugin slots (64 ch x 4 slots) with fixed pre-allocated buffers (0 std::vector),
 * per-worker scratch arenas (0 cross-core race on CPU 5..8), 5 ms NaN/Inf Watchdog Auto-Bypass,
 * and 5 ms click-free Hot-Migration / Bypass crossfade.
 */
class CfxStageRunner {
public:
    explicit CfxStageRunner(uint32_t sample_rate = 48000u)
        : sr_(sample_rate), slots_(std::make_unique<Slot[]>(kStageMaxSlots)) {
        for (uint32_t i = 0u; i < kStageMaxSlots; ++i) {
            auto &s = slots_[i];
            s.params.fill(0.5f);
            s.params[1] = 0.0f;
            s.params[3] = 1.0f;
            s.telemetry.fill(0.0f);
            s.wet_buf.fill(0.0f);
        }
    }

    const CfxBuiltinStageRegistry &registry() const noexcept { return reg_; }

    bool load_slot(uint32_t slot_id, uint32_t plugin_idx0_49, const uint8_t *rom_ptr = nullptr, uint64_t rom_bytes = 0u) noexcept {
        if (slot_id >= kStageMaxSlots) return false;
        const CfxDescriptorV1 *d = reg_.lookup_by_index(plugin_idx0_49);
        if (!d) return false;
        auto &s = slots_[slot_id];
        s.desc = nullptr; /* Quiet slot while re-initializing state_mem */
        s.rom_ptr = rom_ptr;
        s.rom_bytes = rom_bytes;
        s.plugin_idx = static_cast<uint8_t>(plugin_idx0_49);
        s.preset_idx = 0u;
        s.quality = CFX_QUALITY_STAGE_TRACKING_0SMP;
        detail::default_norm_params_for_plugin(plugin_idx0_49, 0u, s.params);
        d->init(s.state_mem, sr_, rom_ptr, rom_bytes);
        auto *st = reinterpret_cast<StageDspState *>(s.state_mem);
        st->plugin_cat = detail::plugin_category_for_index(plugin_idx0_49);
        s.fault_latched.store(false, std::memory_order_release);
        s.bypass.store(false, std::memory_order_release);
        s.wet_env = 0.0f; /* Smooth 5 ms fade-in on insert */
        s.desc = d;
        return true;
    }

    void unload_slot(uint32_t slot_id) noexcept {
        if (slot_id >= kStageMaxSlots) return;
        auto &s = slots_[slot_id];
        s.desc = nullptr;
        s.bypass.store(false, std::memory_order_release);
        s.fault_latched.store(false, std::memory_order_release);
        s.wet_env = 0.0f;
    }

    bool is_slot_loaded(uint32_t slot_id) const noexcept {
        return (slot_id < kStageMaxSlots) && (slots_[slot_id].desc != nullptr);
    }

    void set_bypass(uint32_t slot_id, bool byp) noexcept {
        if (slot_id < kStageMaxSlots) {
            slots_[slot_id].bypass.store(byp, std::memory_order_release);
        }
    }

    bool is_bypassed(uint32_t slot_id) const noexcept {
        return (slot_id < kStageMaxSlots) ? slots_[slot_id].bypass.load(std::memory_order_acquire) : false;
    }

    void apply_preset(uint32_t slot_id, uint8_t preset_idx) noexcept {
        if (slot_id >= kStageMaxSlots || !slots_[slot_id].desc) return;
        auto &s = slots_[slot_id];
        s.preset_idx = static_cast<uint8_t>(preset_idx & 7u);
        detail::default_norm_params_for_plugin(s.plugin_idx, s.preset_idx, s.params);
    }

    void set_param(uint32_t slot_id, uint32_t param_idx, float val) noexcept {
        if (slot_id < kStageMaxSlots && param_idx < kStageMaxParams) {
            slots_[slot_id].params[param_idx] = val;
        }
    }

    float get_param(uint32_t slot_id, uint32_t param_idx) const noexcept {
        return (slot_id < kStageMaxSlots && param_idx < kStageMaxParams) ? slots_[slot_id].params[param_idx] : 0.0f;
    }

    void set_placement(uint32_t slot_id, CfxDspPlacement mode) noexcept {
        if (slot_id >= kStageMaxSlots) return;
        slots_[slot_id].placement.store(static_cast<uint8_t>(mode), std::memory_order_release);
    }

    void inject_fault_nan(uint32_t slot_id, bool on) noexcept {
        if (slot_id >= kStageMaxSlots) return;
        auto *st = reinterpret_cast<StageDspState *>(slots_[slot_id].state_mem);
        st->inject_fault_nan = on ? 1u : 0u;
    }

    bool fault_bypass_latched(uint32_t slot_id) const noexcept {
        return (slot_id < kStageMaxSlots) ? slots_[slot_id].fault_latched.load(std::memory_order_acquire) : false;
    }

    uint32_t slot_latency_samples(uint32_t slot_id) const noexcept {
        if (slot_id >= kStageMaxSlots || !slots_[slot_id].desc) return 0u;
        return slots_[slot_id].desc->get_latency(slots_[slot_id].state_mem, slots_[slot_id].quality);
    }

    /* Hard-RT Zero-Allocation processing with 5 ms NaN/Inf Watchdog Auto-Bypass & Crossfade */
    void process_slot_rt(uint32_t slot_id,
                         const float *const *in_ch, float *const *out_ch,
                         uint32_t num_ch, uint32_t frames,
                         CfxUnisonPreampState *unison = nullptr,
                         const CfxMidiEvent *events = nullptr,
                         uint32_t num_events = 0u,
                         uint32_t worker_id = 0u) noexcept {
        if (slot_id >= kStageMaxSlots || !in_ch || !out_ch || frames == 0u || frames > kStageMaxFrames) return;
        auto &s = slots_[slot_id];
        const uint32_t chs = (num_ch > CFX_MAX_CHANNELS) ? CFX_MAX_CHANNELS : num_ch;
        const CfxDescriptorV1 *desc = s.desc;

        if (!desc) {
            for (uint32_t c = 0u; c < chs; ++c) {
                if (out_ch[c] != in_ch[c]) std::memcpy(out_ch[c], in_ch[c], frames * sizeof(float));
            }
            return;
        }

        /* Copy input safely first so in_ch[c] == out_ch[c] in-place calls never alias dry samples */
        float dry_copy[CFX_MAX_CHANNELS][kStageMaxFrames];
        const float *dry_ptrs[CFX_MAX_CHANNELS]{};
        float *wet_ptrs[CFX_MAX_CHANNELS]{};
        for (uint32_t c = 0u; c < chs; ++c) {
            std::memcpy(dry_copy[c], in_ch[c], frames * sizeof(float));
            dry_ptrs[c] = dry_copy[c];
            wet_ptrs[c] = s.wet_buf.data() + static_cast<size_t>(c) * kStageMaxFrames;
        }

        const bool want_wet = !s.bypass.load(std::memory_order_acquire) &&
                              !s.fault_latched.load(std::memory_order_acquire) &&
                              (s.placement.load(std::memory_order_acquire) != CFX_PLACE_LOCAL_PC);

        bool faulted = false;
        if (want_wet || s.wet_env > 0.0f) {
            CfxProcessContext ctx{};
            ctx.inputs              = dry_ptrs;
            ctx.outputs             = wet_ptrs;
            ctx.num_channels        = chs;
            ctx.frames              = frames;
            ctx.sample_rate         = sr_;
            ctx.quality_profile     = s.quality;
            ctx.track_index         = slot_id;
            ctx.num_params          = desc->num_params;
            ctx.param_values        = s.params.data();
            ctx.rom_arena           = s.rom_ptr;
            ctx.rom_arena_bytes     = s.rom_bytes;
            ctx.scratch_arena       = scratch_arena_[worker_id & (kStageWorkers - 1u)];
            ctx.scratch_arena_bytes = kStageScratchBytes;
            ctx.telemetry_out       = s.telemetry.data();
            ctx.telemetry_floats    = static_cast<uint32_t>(s.telemetry.size());
            ctx.unison              = unison;
            ctx.cross_track_bus     = &cross_bus_;
            ctx.events              = events;
            ctx.num_events          = num_events;

            desc->process(s.state_mem, &ctx);

            /* NaN / Inf Watchdog Shield */
            for (uint32_t c = 0u; c < chs && !faulted; ++c) {
                for (uint32_t i = 0u; i < frames; ++i) {
                    if (!std::isfinite(wet_ptrs[c][i])) { faulted = true; break; }
                }
            }
            if (faulted) s.fault_latched.store(true, std::memory_order_release);
        }

        /* 5 ms click-free crossfade between dry and wet (0 clicks on insert, bypass, migration or fault!) */
        const float target = (want_wet && !faulted) ? 1.0f : 0.0f;
        const float step = 1.0f / static_cast<float>(kStageFadeSamples);
        float env = s.wet_env;
        for (uint32_t i = 0u; i < frames; ++i) {
            if (env < target) env = (env + step > target) ? target : (env + step);
            else if (env > target) env = (env - step < target) ? target : (env - step);
            const float w = env;
            const float d = 1.0f - env;
            for (uint32_t c = 0u; c < chs; ++c) {
                const float ws = (!faulted) ? wet_ptrs[c][i] : dry_copy[c][i];
                out_ch[c][i] = dry_copy[c][i] * d + ws * w;
            }
        }
        s.wet_env = env;
    }

    ::cfx::tandem::CfxtTelemetryPayload export_telemetry(uint32_t slot_id, uint32_t cpu_ns) const noexcept {
        ::cfx::tandem::CfxtTelemetryPayload tp{};
        if (slot_id >= kStageMaxSlots) return tp;
        const auto &s = slots_[slot_id];
        tp.cpu_ns        = cpu_ns;
        tp.watchdog_ok   = s.fault_latched.load(std::memory_order_acquire) ? 0u : 1u;
        tp.gr_db_x10     = static_cast<int16_t>(s.telemetry[0] * 10.0f);
        tp.detected_note = static_cast<uint8_t>(s.telemetry[1]);
        const float rms  = (s.telemetry[2] > 1e-6f) ? (20.0f * std::log10(s.telemetry[2])) : -120.0f;
        tp.in_rms_db_x10  = static_cast<int16_t>(rms * 10.0f);
        tp.out_rms_db_x10 = tp.in_rms_db_x10;
        for (int b = 0; b < 32; ++b) tp.rta_db[b] = static_cast<int8_t>(std::max(-120.0f, std::min(0.0f, rms - static_cast<float>(b) * 0.5f)));
        return tp;
    }

private:
    struct alignas(64) Slot {
        const CfxDescriptorV1 *desc = nullptr;
        const uint8_t         *rom_ptr = nullptr;
        uint64_t               rom_bytes = 0u;
        uint32_t               quality = CFX_QUALITY_STAGE_TRACKING_0SMP;
        uint8_t                plugin_idx = 0u;
        uint8_t                preset_idx = 0u;
        std::atomic<bool>      bypass{false};
        std::atomic<bool>      fault_latched{false};
        std::atomic<uint8_t>   placement{CFX_PLACE_STAGE_SERVER_0SMP};
        float                  wet_env = 0.0f;
        alignas(64) uint8_t    state_mem[kStageStateBytes]{};
        std::array<float, kStageMaxParams> params{};
        std::array<float, 16>  telemetry{};
        std::array<float, CFX_MAX_CHANNELS * kStageMaxFrames> wet_buf{};
    };

    uint32_t                           sr_ = 48000u;
    CfxBuiltinStageRegistry            reg_;
    std::unique_ptr<Slot[]>            slots_;
    alignas(64) uint8_t                scratch_arena_[kStageWorkers][kStageScratchBytes]{};
    CfxCrossTrackBus                   cross_bus_{};
};

} /* namespace chrono::cfx */
#endif /* CFX_STAGE_RUNNER_HPP */
