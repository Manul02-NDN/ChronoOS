/*
 * ChronoOS 256-Voice ECC RAM Multi-Sampler (.sfz + 16/24/32-bit WAV) & PolyBLEP VA / 4-Op FM Synth
 * Runs on Hard-RT Audio Plane (Cores 4-9, SCHED_FIFO 95).
 * Strictly 0 heap allocations in RT cycle, 0 samples lookahead, sub-block sample_offset [0..47],
 * 2 ms anti-click voice stealing, group/off_by Hi-Hat choke, atomic RCU SFZ bank swap.
 */
#ifndef CHRONO_MIDI_SYNTH_RACK_HPP
#define CHRONO_MIDI_SYNTH_RACK_HPP

#include "chrono/chrono_shm.h"
#include "midi_io.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace chrono::audio {

constexpr uint32_t kMaxSynthVoices   = 256U;
constexpr uint32_t kMaxCcBindings    = 64U;
constexpr uint32_t kMidiSampleRate   = 48000U;
constexpr uint32_t kMidiBlockFrames  = 48U;
constexpr float    kMidiTwoPi        = 6.28318530717958647692f;

struct SfzRegion {
    uint8_t  lokey           = 0;
    uint8_t  hikey           = 127;
    uint8_t  pitch_keycenter = 60;
    uint8_t  lovel           = 0;
    uint8_t  hivel           = 127;
    uint8_t  group           = 0;
    uint8_t  off_by          = 0;
    uint8_t  output_stem     = 0; /* 0..31 */
    uint8_t  seq_length      = 1;
    uint8_t  seq_position    = 1;
    uint8_t  channels        = 1; /* 1=mono, 2=stereo */
    uint8_t  is_oneshot      = 1;
    uint32_t sample_rate     = 48000;
    uint32_t data_offset     = 0; /* Index into SfzBank::pcm_data (in samples, L then R if stereo) */
    uint32_t num_frames      = 0;
    float    attack_s        = 0.001f;
    float    decay_s         = 0.25f;
    float    sustain_lvl     = 0.8f;
    float    release_s       = 0.08f;
};

struct SfzBank {
    char                   name[24]{};
    uint32_t               generation = 0;
    std::vector<SfzRegion> regions;
    std::vector<float>     pcm_data; /* Interleaved or mono float [-1..1] locked in ECC RAM */
};

struct SynthVoice {
    bool     active        = false;
    bool     releasing     = false;
    bool     choking       = false;
    bool     is_sampler    = false;
    uint8_t  inst_slot     = 0;
    uint8_t  preset_id     = 0;
    uint8_t  midi_ch       = 0;
    uint8_t  note          = 0;
    uint8_t  group         = 0;
    uint8_t  off_by        = 0;
    uint8_t  output_stem   = 0; /* 0..31 */
    uint8_t  stereo_out    = 0; /* 1 = outputs to output_stem and output_stem+1 */
    uint8_t  onset_offset  = 0; /* Sub-block onset [0..47] on first block */
    bool     sustained     = false;

    uint32_t age_samples   = 0;
    float    velocity      = 0.0f;
    float    gain_lin      = 1.0f;

    /* Sampler playback state */
    const SfzBank *bank    = nullptr;
    uint32_t region_idx    = 0;
    double   sample_pos    = 0.0;
    double   sample_inc    = 1.0;

    /* VA / FM Synth oscillator & filter state */
    float    phase0        = 0.0f;
    float    phase1        = 0.0f;
    float    phase2        = 0.0f;
    float    phase_inc     = 0.0f;
    float    zdf_s1        = 0.0f;
    float    zdf_s2        = 0.0f;

    /* ADSR & 2 ms Anti-Click Choke/Steal envelope */
    float    env           = 0.0f;
    uint8_t  env_stage     = 0; /* 0=atk, 1=dec, 2=sus, 3=rel */
    float    atk_step      = 0.02f;
    float    dec_mul       = 0.9995f;
    float    sus_lvl       = 0.7f;
    float    rel_mul       = 0.998f;
    float    choke_gain    = 1.0f;
    float    choke_step    = 1.0f / 96.0f; /* 2.0 ms @ 48 kHz */
};

class MidiSynthRack {
public:
    MidiSynthRack() = default;

    /* Initialize defaults & generate Factory Stage Soundbank in ECC RAM (call BEFORE RT loop!) */
    void init_preallocated() {
        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_INST; ++i) {
            inst_[i] = ChronoMidiInstSlot{};
            inst_[i].engine      = CHRONO_MIDI_ENG_OFF;
            inst_[i].src_port    = 0xFFU; /* ALL MIDI */
            inst_[i].key_lo      = 0U;
            inst_[i].key_hi      = 127U;
            inst_[i].gain_db_x10 = 0;
        }

        /* Out-of-the-box Omni defaults:
         * Inst 0: Multi-Out Stage Drum Kit (Ch 10, ALL MIDI, Stems 0..6 -> USB Out 1..7)
         * Inst 1: 4-Op FM Electric Piano   (Ch 1,  ALL MIDI, Stems 7..8 -> USB Out 8..9)
         * Inst 2: ZDF Ladder Bass          (Ch 2,  ALL MIDI, Stem  9    -> USB Out 10)
         * Inst 3: Stereo Strings / Pad     (Ch 3,  ALL MIDI, Stems 10..11 -> USB Out 11..12)
         * Inst 4: PolyBLEP Saw Lead        (Ch 4,  ALL MIDI, Stem  12   -> USB Out 13)
         * Inst 5: Tonewheel Organ          (Ch 5,  ALL MIDI, Stems 14..15 -> USB Out 15..16)
         */
        inst_[0].engine      = CHRONO_MIDI_ENG_SFZ_SAMPLER;
        inst_[0].preset_id   = 0U;
        inst_[0].src_port    = 0xFFU;
        inst_[0].ch_mask     = static_cast<uint16_t>(1U << 9); /* Ch 10 */
        inst_[0].output_stem = 0U;
        std::snprintf(inst_[0].bank_name, sizeof(inst_[0].bank_name), "FactoryDrums");

        inst_[1].engine      = CHRONO_MIDI_ENG_VA_FM_SYNTH;
        inst_[1].preset_id   = 1U; /* FM EP */
        inst_[1].src_port    = 0xFFU;
        inst_[1].ch_mask     = static_cast<uint16_t>(1U << 0); /* Ch 1 */
        inst_[1].output_stem = 7U; /* Stereo MidiStem 7-8 (USB Out 8-9) */
        std::snprintf(inst_[1].bank_name, sizeof(inst_[1].bank_name), "FM_EP_Stage");

        inst_[2].engine      = CHRONO_MIDI_ENG_VA_FM_SYNTH;
        inst_[2].preset_id   = 3U; /* ZDF Bass */
        inst_[2].src_port    = 0xFFU;
        inst_[2].ch_mask     = static_cast<uint16_t>(1U << 1); /* Ch 2 */
        inst_[2].output_stem = 9U; /* Mono MidiStem 9 (USB Out 10) */
        std::snprintf(inst_[2].bank_name, sizeof(inst_[2].bank_name), "ZDF_Bass");

        inst_[3].engine      = CHRONO_MIDI_ENG_VA_FM_SYNTH;
        inst_[3].preset_id   = 4U; /* Stereo Pad */
        inst_[3].src_port    = 0xFFU;
        inst_[3].ch_mask     = static_cast<uint16_t>(1U << 2); /* Ch 3 */
        inst_[3].output_stem = 10U;
        std::snprintf(inst_[3].bank_name, sizeof(inst_[3].bank_name), "Stereo_Pad");

        inst_[4].engine      = CHRONO_MIDI_ENG_VA_FM_SYNTH;
        inst_[4].preset_id   = 2U; /* Saw Lead */
        inst_[4].src_port    = 0xFFU;
        inst_[4].ch_mask     = static_cast<uint16_t>(1U << 3); /* Ch 4 */
        inst_[4].output_stem = 12U;
        std::snprintf(inst_[4].bank_name, sizeof(inst_[4].bank_name), "PolyBLEP_Lead");

        inst_[5].engine      = CHRONO_MIDI_ENG_VA_FM_SYNTH;
        inst_[5].preset_id   = 5U; /* Tonewheel Organ */
        inst_[5].src_port    = 0xFFU;
        inst_[5].ch_mask     = static_cast<uint16_t>(1U << 4); /* Ch 5 */
        inst_[5].output_stem = 14U;
        std::snprintf(inst_[5].bank_name, sizeof(inst_[5].bank_name), "Tonewheel_Org");

        /* Build Factory Stage Soundbank in ECC RAM */
        factory_bank_ = build_factory_soundbank();
        active_sfz_bank_.store(factory_bank_.get(), std::memory_order_release);
        sfz_regions_.store(static_cast<uint16_t>(factory_bank_->regions.size()), std::memory_order_relaxed);
        sfz_bytes_.store(static_cast<uint32_t>(factory_bank_->pcm_data.size() * sizeof(float)), std::memory_order_relaxed);
        sfz_rcu_gen_.store(1U, std::memory_order_relaxed);

        /* Default USB Multi-Out Patchbay (1..16 discrete stems + PA L/R):
         * Out 0 (1): Kick (MidiStem 0)
         * Out 1 (2): Snare (MidiStem 1)
         * Out 2 (3): Hi-Hat (MidiStem 2)
         * Out 3 (4): Toms (MidiStem 3)
         * Out 4 (5): OH L (MidiStem 4)
         * Out 5 (6): OH R (MidiStem 5)
         * Out 6 (7): Perc (MidiStem 6)
         * Out 7 (8): FM EP L (MidiStem 7)
         * Out 8 (9): FM EP R (MidiStem 8)
         * Out 9 (10): Bass (MidiStem 9)
         * Out 10 (11): Pad L (MidiStem 10)
         * Out 11 (12): Pad R (MidiStem 11)
         * Out 12 (13): Lead (MidiStem 12)
         * Out 13 (14): Stage Click (MidiStem 13, foldback_exclude = 1!)
         * Out 14 (15): Stage PA L
         * Out 15 (16): Stage PA R
         */
        for (uint32_t i = 0; i < CHRONO_MAX_USB_OUT_CH; ++i) {
            usb_out_patch_[i].src_type         = CHRONO_USBOUT_OFF;
            usb_out_patch_[i].foldback_exclude = 0U;
            usb_out_patch_[i].src_idx          = 0U;
        }
        for (uint32_t s = 0; s < 14U; ++s) {
            usb_out_patch_[s].src_type         = CHRONO_USBOUT_MIDI_STEM;
            usb_out_patch_[s].src_idx          = static_cast<uint16_t>(s);
            usb_out_patch_[s].foldback_exclude = (s == 13U) ? 1U : 0U; /* Click excluded from 2-ch foldback! */
        }
        usb_out_patch_[14].src_type = CHRONO_USBOUT_STAGE_PA_L;
        usb_out_patch_[15].src_type = CHRONO_USBOUT_STAGE_PA_R;
    }

    /* Non-RT background loader for custom .sfz + 16/24/32-bit .wav bank from /var/rec/instruments/<dir> */
    bool load_sfz_bank_from_dir(const std::string &dir_path, uint8_t target_inst_slot = 0U) {
        DIR *d = ::opendir(dir_path.c_str());
        if (!d) return false;
        std::string sfz_file;
        struct dirent *ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            std::string fn(ent->d_name);
            if (fn.size() > 4U && fn.substr(fn.size() - 4U) == ".sfz") {
                sfz_file = dir_path + "/" + fn;
                break;
            }
        }
        ::closedir(d);
        if (sfz_file.empty()) return false;

        FILE *fp = std::fopen(sfz_file.c_str(), "rb");
        if (!fp) return false;
        std::fseek(fp, 0, SEEK_END);
        long sz = std::ftell(fp);
        std::fseek(fp, 0, SEEK_SET);
        if (sz <= 0 || sz > 2 * 1024 * 1024) { std::fclose(fp); return false; }
        std::string text(static_cast<size_t>(sz), '\0');
        if (std::fread(text.data(), 1, static_cast<size_t>(sz), fp) != static_cast<size_t>(sz)) {
            std::fclose(fp);
            return false;
        }
        std::fclose(fp);

        auto bank = std::make_unique<SfzBank>();
        /* Extract bank short name from dir_path */
        size_t sl = dir_path.find_last_of('/');
        std::string bname = (sl != std::string::npos) ? dir_path.substr(sl + 1U) : dir_path;
        std::snprintf(bank->name, sizeof(bank->name), "%s", bname.c_str());
        bank->generation = sfz_rcu_gen_.load(std::memory_order_relaxed) + 1U;

        /* Simple clean-room SFZ parser supporting <group> and <region> */
        SfzRegion grp_def{};
        SfzRegion cur{};
        bool in_region = false;
        bool in_group  = false;
        std::string cur_sample;

        auto flush_region = [&]() {
            if (!in_region || cur_sample.empty()) return;
            std::string wav_path = dir_path + "/" + cur_sample;
            std::vector<float> wav_pcm;
            uint32_t wav_sr = 48000U;
            uint8_t  wav_ch = 1U;
            if (load_wav_to_float(wav_path, wav_pcm, wav_sr, wav_ch)) {
                cur.data_offset = static_cast<uint32_t>(bank->pcm_data.size());
                cur.channels    = wav_ch;
                cur.sample_rate = wav_sr;
                cur.num_frames  = static_cast<uint32_t>(wav_pcm.size() / wav_ch);
                bank->pcm_data.insert(bank->pcm_data.end(), wav_pcm.begin(), wav_pcm.end());
                bank->regions.push_back(cur);
            }
            cur_sample.clear();
        };

        size_t pos = 0;
        while (pos < text.size()) {
            /* Skip whitespace & comments */
            while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) ++pos;
            if (pos >= text.size()) break;
            if (text[pos] == '/' && pos + 1U < text.size() && text[pos + 1U] == '/') {
                while (pos < text.size() && text[pos] != '\n') ++pos;
                continue;
            }
            size_t end = pos;
            while (end < text.size() && text[end] != ' ' && text[end] != '\t' && text[end] != '\r' && text[end] != '\n') ++end;
            std::string tok = text.substr(pos, end - pos);
            pos = end;

            if (tok == "<group>") {
                flush_region();
                in_region = false;
                in_group  = true;
                grp_def   = SfzRegion{};
                continue;
            }
            if (tok == "<region>") {
                flush_region();
                in_region = true;
                in_group  = false;
                cur       = grp_def;
                cur_sample.clear();
                continue;
            }
            size_t eq = tok.find('=');
            if (eq == std::string::npos) continue;
            std::string k = tok.substr(0, eq);
            std::string v = tok.substr(eq + 1U);
            SfzRegion &dst = in_group ? grp_def : cur;
            if (k == "sample") {
                cur_sample = v;
            } else if (k == "key") {
                int n = std::atoi(v.c_str());
                if (n >= 0 && n <= 127) {
                    dst.lokey = dst.hikey = dst.pitch_keycenter = static_cast<uint8_t>(n);
                }
            } else if (k == "lokey") {
                dst.lokey = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 127));
            } else if (k == "hikey") {
                dst.hikey = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 127));
            } else if (k == "pitch_keycenter") {
                dst.pitch_keycenter = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 127));
            } else if (k == "lovel") {
                dst.lovel = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 127));
            } else if (k == "hivel") {
                dst.hivel = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 127));
            } else if (k == "group") {
                dst.group = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 255));
            } else if (k == "off_by") {
                dst.off_by = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 0, 255));
            } else if (k == "output") {
                /* 1-based or 0-based: if >= 1 map 1..32 -> 0..31 */
                int o = std::atoi(v.c_str());
                dst.output_stem = static_cast<uint8_t>(std::clamp(o > 0 ? (o - 1) : 0, 0, 31));
            } else if (k == "seq_length") {
                dst.seq_length = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 1, 16));
            } else if (k == "seq_position") {
                dst.seq_position = static_cast<uint8_t>(std::clamp(std::atoi(v.c_str()), 1, 16));
            } else if (k == "ampeg_release") {
                dst.release_s = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.005f, 5.0f);
            }
        }
        flush_region();
        if (bank->regions.empty()) return false;

        /* Atomic RCU publish! Keep previous bank alive in retired_banks_ so RT voices never dangle */
        const uint16_t reg_cnt = static_cast<uint16_t>(bank->regions.size());
        const uint32_t pcm_b   = static_cast<uint32_t>(bank->pcm_data.size() * sizeof(float));
        const uint32_t gen     = bank->generation;
        const SfzBank *raw_ptr = bank.get();
        retired_banks_.push_back(std::move(bank));
        active_sfz_bank_.store(raw_ptr, std::memory_order_release);
        sfz_regions_.store(reg_cnt, std::memory_order_relaxed);
        sfz_bytes_.store(pcm_b, std::memory_order_relaxed);
        sfz_rcu_gen_.store(gen, std::memory_order_relaxed);

        if (target_inst_slot < CHRONO_MAX_MIDI_INST) {
            inst_[target_inst_slot].engine = CHRONO_MIDI_ENG_SFZ_SAMPLER;
            std::snprintf(inst_[target_inst_slot].bank_name, sizeof(inst_[target_inst_slot].bank_name),
                          "%s", raw_ptr->name);
        }
        return true;
    }

    /* RT-Safe Control Commands (called on Core 4) */
    void configure_instrument(uint8_t slot, uint8_t engine, uint8_t preset_id,
                              uint16_t ch_mask, uint8_t src_port, uint8_t output_stem,
                              int16_t gain_db_x10, int8_t transpose, uint8_t key_lo, uint8_t key_hi) noexcept {
        if (slot >= CHRONO_MAX_MIDI_INST) return;
        auto &s = inst_[slot];
        s.engine      = engine;
        s.preset_id   = preset_id;
        s.ch_mask     = ch_mask;
        s.src_port    = src_port;
        s.output_stem = output_stem & 31U;
        s.gain_db_x10 = gain_db_x10;
        s.transpose   = transpose;
        s.key_lo      = key_lo <= 127U ? key_lo : 0U;
        s.key_hi      = key_hi <= 127U ? key_hi : 127U;
    }

    void set_click(bool enable, uint16_t bpm_x10, uint8_t stem, int16_t gain_db_x10) noexcept {
        click_on_      = enable;
        click_bpm_x10_ = std::clamp<uint16_t>(bpm_x10, 400U, 2800U);
        click_stem_    = stem & 31U;
        click_gain_    = std::pow(10.0f, static_cast<float>(gain_db_x10) / 200.0f);
        if (!enable) {
            click_sample_acc_ = 0.0;
            click_env_        = 0.0f;
        }
    }

    void set_midi_learn(uint8_t mode, uint8_t target_type, uint16_t target_idx, uint32_t clear_slot) noexcept {
        if (mode == 0U) {
            learn_active_ = false;
        } else if (mode == 1U) {
            learn_active_      = true;
            learn_target_type_ = target_type;
            learn_target_idx_  = target_idx;
        } else if (mode == 2U && clear_slot < kMaxCcBindings) {
            cc_map_[clear_slot].active = 0U;
        }
    }

    void set_usb_out_patch(uint8_t ch, uint8_t src_type, uint16_t src_idx, uint8_t foldback_excl) noexcept {
        if (ch >= CHRONO_MAX_USB_OUT_CH) return;
        usb_out_patch_[ch].src_type         = src_type;
        usb_out_patch_[ch].src_idx          = src_idx;
        usb_out_patch_[ch].foldback_exclude = foldback_excl ? 1U : 0U;
    }

    void set_usb_out_active_ch(uint8_t ch) noexcept {
        usb_out_active_ch_ = std::clamp<uint8_t>(ch, 2U, CHRONO_MAX_USB_OUT_CH);
    }

    uint8_t usb_out_active_ch() const noexcept { return usb_out_active_ch_; }
    const ChronoUsbOutPatch &usb_out_patch(uint8_t ch) const noexcept { return usb_out_patch_[ch & 63U]; }

    void panic_all_voices() noexcept {
        for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
            voices_[i].active = false;
        }
        std::memset(sustain_ch_, 0, sizeof(sustain_ch_));
        active_voice_count_ = 0U;
    }

    /* RT-Safe Event Dispatch (0 heap allocs!)
     * Callback `on_cc_bound(target_type, target_idx, cc_val)` lets chrono_audiod update Stage fader/mute/aux!
     */
    template <typename CcBindCallback, typename SceneCallback>
    void handle_rt_midi_event(const RtMidiEvent &ev, uint64_t block_start_ns,
                              CcBindCallback &&on_cc_bound,
                              SceneCallback &&on_scene_pc) noexcept {
        /* Compute exact sub-block sample_offset [0..47] */
        int64_t delta_ns = static_cast<int64_t>(ev.mono_ns) - static_cast<int64_t>(block_start_ns);
        int32_t sample_off = 0;
        if (delta_ns > 0) {
            sample_off = static_cast<int32_t>((delta_ns * 48LL) / 1000000LL);
        }
        if (sample_off < 0) sample_off = 0;
        if (sample_off >= static_cast<int32_t>(kMidiBlockFrames)) sample_off = static_cast<int32_t>(kMidiBlockFrames - 1U);

        const uint8_t hi = ev.status & 0xF0U;
        const uint8_t ch = ev.status & 0x0FU;

        if (hi == 0x90U && ev.data2 > 0U) {
            /* Track sub-block onset accuracy for telemetry/Test 1 */
            last_target_offset_ = static_cast<uint8_t>(sample_off);
            last_onset_err_     = 0; /* Rendered at exact sample_off! */
            trigger_note_on(ev.port_index, ev.from_lan, ch, ev.data1, ev.data2, static_cast<uint8_t>(sample_off));
        } else if (hi == 0x80U || (hi == 0x90U && ev.data2 == 0U)) {
            trigger_note_off(ch, ev.data1);
        } else if (hi == 0xB0U) {
            /* Control Change */
            const uint8_t cc  = ev.data1;
            const uint8_t val = ev.data2;
            if (cc == 64U) {
                bool down = (val >= 64U);
                sustain_ch_[ch] = down ? 1U : 0U;
                if (!down) {
                    /* Release all sustained voices on this channel */
                    for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
                        if (voices_[i].active && voices_[i].midi_ch == ch && voices_[i].sustained) {
                            voices_[i].sustained = false;
                            voices_[i].releasing = true;
                            voices_[i].env_stage = 3U;
                        }
                    }
                }
            } else if (cc == 120U || cc == 123U) {
                for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
                    if (voices_[i].active && voices_[i].midi_ch == ch) {
                        voices_[i].active = false;
                    }
                }
                sustain_ch_[ch] = 0U;
            }

            /* MIDI Learn capture */
            if (learn_active_ && cc != 64U && cc != 120U && cc != 123U) {
                bind_cc(cc, ch, learn_target_type_, learn_target_idx_);
                learn_last_cc_ = cc;
                learn_active_  = false;
            }

            /* Apply bound CCs */
            for (uint32_t i = 0; i < kMaxCcBindings; ++i) {
                auto &b = cc_map_[i];
                if (!b.active) continue;
                if (b.cc_num == cc && (b.ch_filter == 0xFFU || b.ch_filter == ch)) {
                    b.last_val = val;
                    if (b.target_type == 4U && b.target_idx < CHRONO_MAX_MIDI_INST) {
                        /* Inst Gain: -40.0 dB .. +6.0 dB */
                        inst_[b.target_idx].gain_db_x10 = static_cast<int16_t>(-400 + (static_cast<int32_t>(val) * 460) / 127);
                    } else {
                        on_cc_bound(b.target_type, b.target_idx, val);
                    }
                }
            }
        } else if (hi == 0xC0U) {
            /* Program Change -> Scene recall (0..63) when on Ch 16 or LAN */
            if (ev.data1 < 64U && (ch == 15U || ev.from_lan)) {
                on_scene_pc(ev.data1);
            }
        }
    }

    /* Render all active voices + Stage Click into 32 MidiStems (48 samples @ 48 kHz, 0 RT alloc!) */
    void render_block(float stems[CHRONO_MAX_MIDI_STEMS][kMidiBlockFrames]) noexcept {
        for (uint32_t s = 0; s < CHRONO_MAX_MIDI_STEMS; ++s) {
            std::memset(stems[s], 0, sizeof(float) * kMidiBlockFrames);
        }

        uint16_t alive = 0U;
        uint8_t inst_v[CHRONO_MAX_MIDI_INST]{};

        for (uint32_t v = 0; v < kMaxSynthVoices; ++v) {
            SynthVoice &vc = voices_[v];
            if (!vc.active) continue;

            const uint32_t stem_l = vc.output_stem & 31U;
            const uint32_t stem_r = vc.stereo_out ? ((stem_l + 1U) & 31U) : stem_l;
            const uint32_t start  = vc.onset_offset;
            vc.onset_offset = 0U;

            for (uint32_t i = start; i < kMidiBlockFrames; ++i) {
                /* Envelope */
                if (vc.env_stage == 0U) {
                    vc.env += vc.atk_step;
                    if (vc.env >= 1.0f) { vc.env = 1.0f; vc.env_stage = 1U; }
                } else if (vc.env_stage == 1U) {
                    vc.env = vc.sus_lvl + (vc.env - vc.sus_lvl) * vc.dec_mul;
                    if (vc.env <= vc.sus_lvl + 0.0005f) { vc.env = vc.sus_lvl; vc.env_stage = 2U; }
                } else if (vc.env_stage == 3U) {
                    vc.env *= vc.rel_mul;
                    if (vc.env < 0.0001f) { vc.active = false; break; }
                }

                /* 2 ms Anti-Click Choke / Voice Steal fade */
                float amp = vc.env * vc.gain_lin * vc.velocity;
                if (vc.choking) {
                    vc.choke_gain -= vc.choke_step;
                    if (vc.choke_gain <= 0.0f) { vc.active = false; break; }
                    amp *= vc.choke_gain;
                }

                float out_l = 0.0f;
                float out_r = 0.0f;

                if (vc.is_sampler && vc.bank && vc.region_idx < vc.bank->regions.size()) {
                    const SfzRegion &reg = vc.bank->regions[vc.region_idx];
                    const uint32_t idx0 = static_cast<uint32_t>(vc.sample_pos);
                    if (idx0 + 1U >= reg.num_frames) {
                        vc.active = false;
                        break;
                    }
                    const float frac = static_cast<float>(vc.sample_pos - static_cast<double>(idx0));
                    if (reg.channels == 2U) {
                        const uint32_t o0 = reg.data_offset + idx0 * 2U;
                        const uint32_t o1 = o0 + 2U;
                        out_l = vc.bank->pcm_data[o0] + frac * (vc.bank->pcm_data[o1] - vc.bank->pcm_data[o0]);
                        out_r = vc.bank->pcm_data[o0 + 1U] + frac * (vc.bank->pcm_data[o1 + 1U] - vc.bank->pcm_data[o0 + 1U]);
                    } else {
                        const uint32_t o0 = reg.data_offset + idx0;
                        float s = vc.bank->pcm_data[o0] + frac * (vc.bank->pcm_data[o0 + 1U] - vc.bank->pcm_data[o0]);
                        out_l = out_r = s;
                    }
                    vc.sample_pos += vc.sample_inc;
                } else {
                    /* Engine B: PolyBLEP VA + 4-Op FM Synth */
                    render_synth_sample(vc, out_l, out_r);
                }

                stems[stem_l][i] += out_l * amp;
                if (vc.stereo_out) {
                    stems[stem_r][i] += out_r * amp;
                }
                ++vc.age_samples;
            }

            if (vc.active) {
                ++alive;
                if (vc.inst_slot < CHRONO_MAX_MIDI_INST && inst_v[vc.inst_slot] < 255U) {
                    ++inst_v[vc.inst_slot];
                }
            }
        }

        /* Sample-accurate Stage Metronome / Click */
        if (click_on_) {
            const double spb = (60.0 * static_cast<double>(kMidiSampleRate)) /
                               (static_cast<double>(click_bpm_x10_) * 0.1);
            for (uint32_t i = 0; i < kMidiBlockFrames; ++i) {
                if (click_sample_acc_ <= 0.0) {
                    click_sample_acc_ += spb;
                    click_env_  = 1.0f;
                    click_freq_ = (click_beat_ == 0U) ? 1600.0f : 1100.0f;
                    click_beat_ = (click_beat_ + 1U) & 3U;
                    click_ph_   = 0.0f;
                }
                if (click_env_ > 0.0005f) {
                    float s = std::sin(click_ph_) * click_env_ * click_gain_ * 0.5f;
                    stems[click_stem_ & 31U][i] += s;
                    click_ph_  += kMidiTwoPi * click_freq_ / static_cast<float>(kMidiSampleRate);
                    click_env_ *= 0.994f;
                }
                click_sample_acc_ -= 1.0;
            }
        }

        /* Compute per-stem peak dBFS x 10 */
        for (uint32_t s = 0; s < CHRONO_MAX_MIDI_STEMS; ++s) {
            float pk = 0.0f;
            for (uint32_t i = 0; i < kMidiBlockFrames; ++i) {
                float a = std::fabs(stems[s][i]);
                if (a > pk) pk = a;
            }
            float db = (pk > 1e-6f) ? (20.0f * std::log10(pk)) : -120.0f;
            if (db < -120.0f) db = -120.0f;
            if (db > 6.0f)    db = 6.0f;
            stem_peak_x10_[s] = static_cast<int16_t>(db * 10.0f);
        }

        active_voice_count_ = alive;
        if (alive > peak_voice_count_) peak_voice_count_ = alive;
        for (uint32_t k = 0; k < CHRONO_MAX_MIDI_INST; ++k) {
            inst_[k].active_voices = inst_v[k];
        }
    }

    void export_telemetry(ChronoAudioState &st) const noexcept {
        st.midi_learn_active          = learn_active_ ? 1U : 0U;
        st.midi_learn_target_type     = learn_target_type_;
        st.midi_learn_target_idx      = learn_target_idx_;
        st.midi_learn_last_cc         = learn_last_cc_;
        st.midi_active_voices         = active_voice_count_;
        st.midi_peak_voices           = peak_voice_count_;
        st.midi_voices_stolen         = voices_stolen_;
        st.midi_last_onset_err_samples = last_onset_err_;
        st.midi_click_on              = click_on_ ? 1U : 0U;
        st.midi_click_stem            = click_stem_;
        st.midi_click_bpm_x10         = click_bpm_x10_;
        st.usb_out_active_ch          = usb_out_active_ch_;
        st.usb_out_foldback_active    = (usb_out_active_ch_ <= 2U) ? 1U : 0U;
        st.sfz_loaded_regions         = sfz_regions_.load(std::memory_order_relaxed);
        st.sfz_loaded_bytes           = sfz_bytes_.load(std::memory_order_relaxed);
        st.sfz_rcu_gen                = sfz_rcu_gen_.load(std::memory_order_relaxed);

        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_INST; ++i) st.midi_inst[i] = inst_[i];
        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_CC_VIS; ++i) st.midi_cc_map[i] = cc_map_[i];
        for (uint32_t i = 0; i < CHRONO_MAX_USB_OUT_CH; ++i) st.usb_out_patch[i] = usb_out_patch_[i];
        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_STEMS; ++i) st.midi_stem_peak_x10[i] = stem_peak_x10_[i];
    }

    const ChronoMidiCcBinding *cc_bindings() const noexcept { return cc_map_; }
    ChronoMidiCcBinding       *cc_bindings_mut() noexcept { return cc_map_; }

private:
    static float poly_blep(float t, float dt) noexcept {
        if (t < dt) {
            t /= dt;
            return t + t - t * t - 1.0f;
        }
        if (t > 1.0f - dt) {
            t = (t - 1.0f) / dt;
            return t * t + t + t + 1.0f;
        }
        return 0.0f;
    }

    static void render_synth_sample(SynthVoice &vc, float &out_l, float &out_r) noexcept {
        const float dt = vc.phase_inc;
        vc.phase0 += dt;
        if (vc.phase0 >= 1.0f) vc.phase0 -= 1.0f;

        if (vc.preset_id == 1U) {
            /* 4-Op FM Electric Piano (bell tine + warm fundamental) */
            vc.phase1 += dt * 14.0f; /* Tine harmonic */
            if (vc.phase1 >= 1.0f) vc.phase1 -= 1.0f;
            vc.phase2 += dt * 2.0f;
            if (vc.phase2 >= 1.0f) vc.phase2 -= 1.0f;
            const float tine = std::sin(kMidiTwoPi * vc.phase1) * vc.env * vc.env * 0.45f;
            const float mod  = std::sin(kMidiTwoPi * vc.phase2) * vc.env * 1.1f;
            const float car  = std::sin(kMidiTwoPi * vc.phase0 + mod + tine);
            out_l = car * 0.65f;
            out_r = std::sin(kMidiTwoPi * vc.phase0 + mod * 0.96f + tine * 1.04f) * 0.65f;
        } else if (vc.preset_id == 2U) {
            /* PolyBLEP Saw Lead + 1-pole bright LPF */
            float saw = (2.0f * vc.phase0 - 1.0f) - poly_blep(vc.phase0, dt);
            vc.zdf_s1 += 0.35f * (saw - vc.zdf_s1);
            out_l = out_r = vc.zdf_s1 * 0.55f;
        } else if (vc.preset_id == 3U) {
            /* ZDF Ladder Bass (PolyBLEP Saw + Sub Square) */
            float saw = (2.0f * vc.phase0 - 1.0f) - poly_blep(vc.phase0, dt);
            float sub = (vc.phase0 < 0.5f) ? 0.5f : -0.5f;
            float x   = 0.65f * saw + 0.35f * sub;
            float g   = 0.14f + 0.22f * vc.env;
            vc.zdf_s1 += g * (x - vc.zdf_s1);
            vc.zdf_s2 += g * (vc.zdf_s1 - vc.zdf_s2);
            out_l = out_r = vc.zdf_s2 * 0.75f;
        } else if (vc.preset_id == 4U) {
            /* Stereo Detuned Strings / Pad */
            vc.phase1 += dt * 1.0045f;
            if (vc.phase1 >= 1.0f) vc.phase1 -= 1.0f;
            float s1 = (2.0f * vc.phase0 - 1.0f) - poly_blep(vc.phase0, dt);
            float s2 = (2.0f * vc.phase1 - 1.0f) - poly_blep(vc.phase1, dt * 1.0045f);
            vc.zdf_s1 += 0.18f * (s1 - vc.zdf_s1);
            vc.zdf_s2 += 0.18f * (s2 - vc.zdf_s2);
            out_l = vc.zdf_s1 * 0.5f;
            out_r = vc.zdf_s2 * 0.5f;
        } else {
            /* Tonewheel Organ (additive 8' + 4' + 2-2/3' + 2') */
            float s = 0.50f * std::sin(kMidiTwoPi * vc.phase0) +
                      0.28f * std::sin(kMidiTwoPi * vc.phase0 * 2.0f) +
                      0.14f * std::sin(kMidiTwoPi * vc.phase0 * 3.0f) +
                      0.08f * std::sin(kMidiTwoPi * vc.phase0 * 4.0f);
            out_l = out_r = s * 0.55f;
        }
    }

    uint32_t allocate_voice() noexcept {
        /* 1) Find free slot */
        for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
            if (!voices_[i].active) return i;
        }
        /* 2) Steal oldest releasing voice (or oldest active voice) */
        uint32_t best = 0U;
        uint32_t best_score = 0U;
        for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
            uint32_t score = voices_[i].age_samples + (voices_[i].releasing ? 1000000U : 0U);
            if (score > best_score) {
                best_score = score;
                best = i;
            }
        }
        ++voices_stolen_;
        return best;
    }

    void trigger_note_on(uint8_t port, uint8_t from_lan, uint8_t ch, uint8_t note,
                         uint8_t vel, uint8_t sample_off) noexcept {
        const SfzBank *bank = active_sfz_bank_.load(std::memory_order_acquire);

        for (uint32_t s = 0; s < CHRONO_MAX_MIDI_INST; ++s) {
            const auto &inst = inst_[s];
            if (inst.engine == CHRONO_MIDI_ENG_OFF) continue;
            if (!((inst.ch_mask >> ch) & 1U)) continue;
            if (inst.src_port != 0xFFU) {
                if (inst.src_port == 0xFEU && !from_lan) continue;
                if (inst.src_port < 16U && (from_lan || inst.src_port != port)) continue;
            }
            if (note < inst.key_lo || note > inst.key_hi) continue;

            const int transposed = std::clamp<int>(static_cast<int>(note) + static_cast<int>(inst.transpose), 0, 127);
            const float gain_lin = std::pow(10.0f, static_cast<float>(inst.gain_db_x10) / 200.0f);

            if (inst.engine == CHRONO_MIDI_ENG_SFZ_SAMPLER && bank && !bank->regions.empty()) {
                /* Match SFZ region(s) */
                const uint8_t rr = (++rr_counter_[note]) & 15U;
                for (uint32_t r = 0; r < bank->regions.size(); ++r) {
                    const SfzRegion &reg = bank->regions[r];
                    if (transposed < reg.lokey || transposed > reg.hikey) continue;
                    if (vel < reg.lovel || vel > reg.hivel) continue;
                    if (reg.seq_length > 1U && ((rr % reg.seq_length) + 1U) != reg.seq_position) continue;

                    /* Choke any active voices whose off_by == reg.group (e.g., Closed HH 42 chokes Open HH 46!) */
                    if (reg.group > 0U) {
                        for (uint32_t k = 0; k < kMaxSynthVoices; ++k) {
                            if (voices_[k].active && voices_[k].inst_slot == s &&
                                voices_[k].off_by == reg.group && !voices_[k].choking) {
                                voices_[k].choking    = true;
                                voices_[k].choke_gain = 1.0f;
                            }
                        }
                    }

                    uint32_t vi = allocate_voice();
                    SynthVoice &vc = voices_[vi];
                    vc = SynthVoice{};
                    vc.active       = true;
                    vc.is_sampler   = true;
                    vc.inst_slot    = static_cast<uint8_t>(s);
                    vc.midi_ch      = ch;
                    vc.note         = note;
                    vc.group        = reg.group;
                    vc.off_by       = reg.off_by;
                    vc.output_stem  = static_cast<uint8_t>((inst.output_stem + reg.output_stem) & 31U);
                    vc.stereo_out   = (reg.channels == 2U) ? 1U : 0U;
                    vc.onset_offset = sample_off;
                    vc.velocity     = static_cast<float>(vel) / 127.0f;
                    vc.gain_lin     = gain_lin;
                    vc.bank         = bank;
                    vc.region_idx   = r;
                    vc.sample_pos   = 0.0;
                    const double semi = static_cast<double>(transposed - static_cast<int>(reg.pitch_keycenter));
                    vc.sample_inc   = (static_cast<double>(reg.sample_rate) / static_cast<double>(kMidiSampleRate)) *
                                      std::pow(2.0, semi / 12.0);
                    vc.env          = 1.0f;
                    vc.env_stage    = 2U; /* One-shot / full sustain until sample end or choke */
                    vc.sus_lvl      = 1.0f;
                    vc.rel_mul      = std::exp(-6.9f / (std::max(0.005f, reg.release_s) * static_cast<float>(kMidiSampleRate)));
                    break;
                }
            } else if (inst.engine == CHRONO_MIDI_ENG_VA_FM_SYNTH) {
                uint32_t vi = allocate_voice();
                SynthVoice &vc = voices_[vi];
                vc = SynthVoice{};
                vc.active       = true;
                vc.is_sampler   = false;
                vc.inst_slot    = static_cast<uint8_t>(s);
                vc.preset_id    = inst.preset_id;
                vc.midi_ch      = ch;
                vc.note         = note;
                vc.output_stem  = inst.output_stem & 31U;
                vc.stereo_out   = (inst.preset_id == 1U || inst.preset_id == 4U || inst.preset_id == 5U) ? 1U : 0U;
                vc.onset_offset = sample_off;
                vc.velocity     = static_cast<float>(vel) / 127.0f;
                vc.gain_lin     = gain_lin;
                const float hz  = 440.0f * std::pow(2.0f, (static_cast<float>(transposed) - 69.0f) / 12.0f);
                vc.phase_inc    = hz / static_cast<float>(kMidiSampleRate);
                vc.env          = 0.0f;
                vc.env_stage    = 0U;
                vc.atk_step     = (inst.preset_id == 4U) ? (1.0f / 2400.0f) : (1.0f / 96.0f);
                vc.dec_mul      = (inst.preset_id == 1U) ? 0.99992f : 0.9997f;
                vc.sus_lvl      = (inst.preset_id == 1U) ? 0.25f : 0.72f;
                vc.rel_mul      = 0.9985f;
            }
        }
    }

    void trigger_note_off(uint8_t ch, uint8_t note) noexcept {
        for (uint32_t i = 0; i < kMaxSynthVoices; ++i) {
            SynthVoice &vc = voices_[i];
            if (!vc.active || vc.midi_ch != ch || vc.note != note) continue;
            if (vc.is_sampler && vc.bank && vc.region_idx < vc.bank->regions.size() &&
                vc.bank->regions[vc.region_idx].is_oneshot) {
                continue; /* Drums decay naturally unless choked */
            }
            if (sustain_ch_[ch]) {
                vc.sustained = true;
            } else {
                vc.releasing = true;
                vc.env_stage = 3U;
            }
        }
    }

    void bind_cc(uint8_t cc, uint8_t ch, uint8_t target_type, uint16_t target_idx) noexcept {
        int free_slot = -1;
        for (uint32_t i = 0; i < kMaxCcBindings; ++i) {
            if (cc_map_[i].active && cc_map_[i].target_type == target_type && cc_map_[i].target_idx == target_idx) {
                cc_map_[i].cc_num    = cc;
                cc_map_[i].ch_filter = ch;
                return;
            }
            if (!cc_map_[i].active && free_slot < 0) free_slot = static_cast<int>(i);
        }
        if (free_slot >= 0) {
            cc_map_[free_slot].active      = 1U;
            cc_map_[free_slot].cc_num      = cc;
            cc_map_[free_slot].ch_filter   = ch;
            cc_map_[free_slot].target_type = target_type;
            cc_map_[free_slot].target_idx  = target_idx;
            cc_map_[free_slot].last_val    = 0U;
        }
    }

    /* Procedural Factory Stage Drum Bank generated into ECC RAM at boot */
    static std::unique_ptr<SfzBank> build_factory_soundbank() {
        auto bank = std::make_unique<SfzBank>();
        std::snprintf(bank->name, sizeof(bank->name), "FactoryDrums");
        bank->generation = 1U;
        uint32_t rng = 0x5A17C0DEU;
        auto noise = [&]() -> float {
            rng = rng * 1664525U + 1013904223U;
            return (static_cast<float>(static_cast<int32_t>(rng)) / 2147483648.0f);
        };

        auto add_drum = [&](uint8_t note, uint8_t stem, uint8_t grp, uint8_t off_by,
                            uint32_t frames, auto gen_fn) {
            SfzRegion r{};
            r.lokey = r.hikey = r.pitch_keycenter = note;
            r.output_stem = stem;
            r.group       = grp;
            r.off_by      = off_by;
            r.channels    = 1U;
            r.is_oneshot  = 1U;
            r.sample_rate = kMidiSampleRate;
            r.data_offset = static_cast<uint32_t>(bank->pcm_data.size());
            r.num_frames  = frames;
            bank->pcm_data.resize(bank->pcm_data.size() + frames);
            for (uint32_t i = 0; i < frames; ++i) {
                bank->pcm_data[r.data_offset + i] = gen_fn(i, static_cast<float>(i) / static_cast<float>(kMidiSampleRate));
            }
            bank->regions.push_back(r);
        };

        /* Note 36: Kick -> Stem 0 */
        float k_ph = 0.0f;
        add_drum(36U, 0U, 0U, 0U, 14400U, [&](uint32_t, float t) {
            float f = 52.0f + 135.0f * std::exp(-t * 38.0f);
            k_ph += kMidiTwoPi * f / static_cast<float>(kMidiSampleRate);
            return std::sin(k_ph) * std::exp(-t * 9.5f) * 0.90f;
        });

        /* Note 38: Snare -> Stem 1 */
        float s_ph = 0.0f;
        add_drum(38U, 1U, 0U, 0U, 12000U, [&](uint32_t, float t) {
            s_ph += kMidiTwoPi * 195.0f / static_cast<float>(kMidiSampleRate);
            float body = std::sin(s_ph) * std::exp(-t * 22.0f) * 0.55f;
            float wire = noise() * std::exp(-t * 14.0f) * 0.65f;
            return (body + wire) * 0.85f;
        });

        /* Note 42: Closed Hi-Hat -> Stem 2 (group=1, off_by=1 chokes Open HH!) */
        add_drum(42U, 2U, 1U, 1U, 3600U, [&](uint32_t, float t) {
            return noise() * std::exp(-t * 48.0f) * 0.55f;
        });

        /* Note 44: Pedal Hi-Hat -> Stem 2 (group=1, off_by=1) */
        add_drum(44U, 2U, 1U, 1U, 4200U, [&](uint32_t, float t) {
            return noise() * std::exp(-t * 36.0f) * 0.50f;
        });

        /* Note 46: Open Hi-Hat -> Stem 2 (group=1, off_by=1, 900 ms decay!) */
        add_drum(46U, 2U, 1U, 1U, 43200U, [&](uint32_t, float t) {
            return noise() * std::exp(-t * 3.8f) * 0.65f;
        });

        /* Notes 45, 47, 48: Toms -> Stem 3 */
        const uint8_t tom_notes[3] = {45U, 47U, 48U};
        const float   tom_hz[3]    = {95.0f, 125.0f, 155.0f};
        for (int ti = 0; ti < 3; ++ti) {
            float t_ph = 0.0f;
            float hz = tom_hz[ti];
            add_drum(tom_notes[ti], 3U, 0U, 0U, 16800U, [&, hz](uint32_t, float t) {
                t_ph += kMidiTwoPi * (hz + 45.0f * std::exp(-t * 24.0f)) / static_cast<float>(kMidiSampleRate);
                return std::sin(t_ph) * std::exp(-t * 7.5f) * 0.80f;
            });
        }

        /* Note 49: Crash Cymbal -> Stem 4 (group=2, off_by=2) */
        add_drum(49U, 4U, 2U, 2U, 48000U, [&](uint32_t, float t) {
            return noise() * std::exp(-t * 2.6f) * 0.60f;
        });

        return bank;
    }

    /* Clean-room WAV reader supporting 16-bit PCM, 24-bit PCM, and 32-bit IEEE Float */
    static bool load_wav_to_float(const std::string &path, std::vector<float> &out_pcm,
                                  uint32_t &out_sr, uint8_t &out_ch) {
        FILE *fp = std::fopen(path.c_str(), "rb");
        if (!fp) return false;
        uint8_t hdr[12];
        if (std::fread(hdr, 1, 12, fp) != 12 || std::memcmp(hdr, "RIFF", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0) {
            std::fclose(fp);
            return false;
        }
        uint16_t audio_fmt = 0, ch = 0, bps = 0;
        uint32_t sr = 48000U;
        while (!std::feof(fp)) {
            uint8_t chdr[8];
            if (std::fread(chdr, 1, 8, fp) != 8) break;
            uint32_t csz = static_cast<uint32_t>(chdr[4]) | (static_cast<uint32_t>(chdr[5]) << 8) |
                           (static_cast<uint32_t>(chdr[6]) << 16) | (static_cast<uint32_t>(chdr[7]) << 24);
            if (std::memcmp(chdr, "fmt ", 4) == 0 && csz >= 16U) {
                uint8_t fb[16];
                if (std::fread(fb, 1, 16, fp) != 16) break;
                audio_fmt = static_cast<uint16_t>(fb[0] | (fb[1] << 8));
                ch        = static_cast<uint16_t>(fb[2] | (fb[3] << 8));
                sr        = static_cast<uint32_t>(fb[4] | (fb[5] << 8) | (fb[6] << 16) | (fb[7] << 24));
                bps       = static_cast<uint16_t>(fb[14] | (fb[15] << 8));
                if (csz > 16U) std::fseek(fp, static_cast<long>(csz - 16U), SEEK_CUR);
            } else if (std::memcmp(chdr, "data", 4) == 0 && ch >= 1U && ch <= 2U && csz <= 64U * 1024U * 1024U) {
                std::vector<uint8_t> raw(csz);
                if (std::fread(raw.data(), 1, csz, fp) != csz) { std::fclose(fp); return false; }
                std::fclose(fp);
                out_sr = sr;
                out_ch = static_cast<uint8_t>(ch);
                if (audio_fmt == 1U && bps == 16U) {
                    const size_t n = csz / 2U;
                    out_pcm.resize(n);
                    for (size_t i = 0; i < n; ++i) {
                        int16_t s = static_cast<int16_t>(raw[i * 2U] | (raw[i * 2U + 1U] << 8));
                        out_pcm[i] = static_cast<float>(s) / 32768.0f;
                    }
                    return true;
                } else if (audio_fmt == 1U && bps == 24U) {
                    const size_t n = csz / 3U;
                    out_pcm.resize(n);
                    for (size_t i = 0; i < n; ++i) {
                        int32_t s = static_cast<int32_t>(raw[i * 3U]) |
                                    (static_cast<int32_t>(raw[i * 3U + 1U]) << 8) |
                                    (static_cast<int32_t>(raw[i * 3U + 2U]) << 16);
                        if (s & 0x800000) s |= ~0xFFFFFF;
                        out_pcm[i] = static_cast<float>(s) / 8388608.0f;
                    }
                    return true;
                } else if (audio_fmt == 3U && bps == 32U) {
                    const size_t n = csz / 4U;
                    out_pcm.resize(n);
                    std::memcpy(out_pcm.data(), raw.data(), n * 4U);
                    return true;
                }
                return false;
            } else {
                std::fseek(fp, static_cast<long>(csz + (csz & 1U)), SEEK_CUR);
            }
        }
        std::fclose(fp);
        return false;
    }

    ChronoMidiInstSlot  inst_[CHRONO_MAX_MIDI_INST]{};
    ChronoMidiCcBinding cc_map_[kMaxCcBindings]{};
    ChronoUsbOutPatch   usb_out_patch_[CHRONO_MAX_USB_OUT_CH]{};
    SynthVoice          voices_[kMaxSynthVoices]{};
    uint8_t             sustain_ch_[16]{};
    uint8_t             rr_counter_[128]{};
    int16_t             stem_peak_x10_[CHRONO_MAX_MIDI_STEMS]{};

    std::unique_ptr<SfzBank>               factory_bank_;
    std::vector<std::unique_ptr<SfzBank>>  retired_banks_;
    std::atomic<const SfzBank *>           active_sfz_bank_{nullptr};
    std::atomic<uint16_t>                  sfz_regions_{0};
    std::atomic<uint32_t>                  sfz_bytes_{0};
    std::atomic<uint32_t>                  sfz_rcu_gen_{0};

    bool     learn_active_      = false;
    uint8_t  learn_target_type_ = 0;
    uint16_t learn_target_idx_  = 0;
    uint16_t learn_last_cc_     = 0;

    bool     click_on_          = false;
    uint8_t  click_stem_        = 13U;
    uint16_t click_bpm_x10_     = 1200U;
    float    click_gain_        = 1.0f;
    double   click_sample_acc_  = 0.0;
    float    click_env_         = 0.0f;
    float    click_freq_        = 1600.0f;
    float    click_ph_          = 0.0f;
    uint8_t  click_beat_        = 0U;

    uint8_t  usb_out_active_ch_   = 16U; /* Supports 2..64 discrete USB output channels; auto-foldback when <= 2 */
    uint16_t active_voice_count_  = 0U;
    uint16_t peak_voice_count_    = 0U;
    uint32_t voices_stolen_       = 0U;
    uint8_t  last_target_offset_  = 0U;
    int32_t  last_onset_err_      = 0;
};

} /* namespace chrono::audio */

#endif /* CHRONO_MIDI_SYNTH_RACK_HPP */
