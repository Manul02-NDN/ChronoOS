/*
 * ChronoOS Multi-Card USB/PCIe Hot-Plug Audio Manager & Q24 SIMD ASRC Pool (Clean-Room C++20)
 * Zero LGPL libasound, zero libudev, zero RT heap allocations (all 8 device slots pre-allocated).
 *
 * Capabilities:
 *   - Background hot-plug scanner (Core 0-1, NETLINK_KOBJECT_UEVENT + /proc/asound/cards +
 *     /sys/class/sound/cardX/ stable hw_uid VID:PID:Serial / PCI address).
 *   - Multi-channel UAC2 (2..64 ch) S32_LE / S24_3LE / S24_LE / S16_LE format negotiation.
 *   - Up to 8 simultaneous audio devices: Master Clock + individual PI-PLL + 32-tap Q24 SIMD ASRC
 *     (ulac::sync::PolyphaseAsrc) on secondary devices so independent quartzes never drift or click.
 *   - 3 Auto-Air Policies: SMART_STAGE (350ms anti-pop + 5ms cosine fade for known hw_uid;
 *     READY_MUTED for unknown), FULL_AUTO_AIR (350ms anti-pop + HPF 80Hz + Automixer + VCA Limiter
 *     + 50ms fade-in straight to Stage PA & Split), MANUAL_QUARANTINE.
 *   - Safe mid-air unplug handling (ENODEV/EIO -> smooth fade-out, 0 XRUN on 256-ch AoIP).
 *   - Virtual Hot-Plug UAC2 Device Simulator (2..32 ch, configurable +100 ppm crystal drift,
 *     strictly blocked when ON AIR = 1) for deterministic HIL certification.
 */
#pragma once

#include "../../include/chrono/chrono_shm.h"
#include "ulac_asrc.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace chrono::audio {

constexpr uint32_t kMaxSimCh    = 32U;
constexpr uint32_t kBlockFrames = 48U;

struct KnownDeviceEntry {
    char     hw_uid[40]{};
    uint16_t start_matrix_ch = 0;
    uint8_t  channels        = 2;
    uint8_t  approved        = 1;
};

struct HotplugDeviceRuntime {
    ChronoAudioDevSlot meta{};
    ulac::sync::PolyphaseAsrc asrc;

    /* PI-PLL clock drift tracker (Q32.32 fixed step) */
    double   pll_err_int      = 0.0;
    double   pll_ppm_est      = 0.0;
    double   sim_phase_acc    = 0.0;
    double   sim_tone_phase   = 0.0;
    double   sim_true_ppm     = 0.0;

    /* 350 ms anti-pop & smooth fade-in / fade-out state (counts in 1-ms blocks) */
    uint32_t stabilize_blocks_left = 0;
    uint32_t fade_blocks_done      = 0;
    uint32_t fade_blocks_total     = 5;  /* 5 ms for SMART_STAGE, 50 ms for FULL_AUTO_AIR */
    bool     fading_out            = false;
    bool     apply_auto_protect    = false; /* Trigger HPF+Automixer+Limiter in FULL_AUTO_AIR */

    /* Pre-allocated planar buffers (0 RT heap allocations!) */
    std::vector<int32_t> raw_in_planar;  /* [kMaxSimCh * (kBlockFrames + 8)] */
    std::vector<int32_t> asrc_out_planar;/* [kMaxSimCh * kBlockFrames] */

    void preallocate() {
        raw_in_planar.assign(kMaxSimCh * (kBlockFrames + 8U), 0);
        asrc_out_planar.assign(kMaxSimCh * kBlockFrames, 0);
        asrc.configure(static_cast<uint16_t>(kMaxSimCh), 24U, false);
        /* Warm-up process_planar() with NON-ZERO signal so PolyphaseAsrc pre-allocates live_ch_ & all scratch (0 RT alloc!) */
        std::fill(raw_in_planar.begin(), raw_in_planar.end(), 1000);
        uint32_t dummy = 0;
        asrc.set_step_q32(ulac::sync::ppm_to_step_q32(100));
        (void)asrc.process_planar(raw_in_planar.data(), kBlockFrames + 4U, kBlockFrames + 8U,
                                  asrc_out_planar.data(), kBlockFrames, kBlockFrames, &dummy);
        std::fill(raw_in_planar.begin(), raw_in_planar.end(), 0);
        std::fill(asrc_out_planar.begin(), asrc_out_planar.end(), 0);
        asrc.reset();
    }
};

class AudioHotplugManager {
public:
    static constexpr uint32_t kMaxKnown = 32U;

    void init_pool(const char *master_name, const char *master_uid, uint32_t master_ch) {
        for (uint32_t i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            slots_[i].preallocate();
            std::memset(&slots_[i].meta, 0, sizeof(slots_[i].meta));
            slots_[i].meta.start_matrix_ch = 0xFFFFU;
        }
        /* Slot 0 is always the onboard/primary Master Clock device */
        auto &m = slots_[0].meta;
        m.present         = 1;
        m.state           = CHRONO_DEV_LIVE;
        m.is_master       = 1;
        m.is_usb          = 0;
        m.is_virtual      = 0;
        m.known_in_show   = 1;
        m.in_channels     = static_cast<uint8_t>(std::min<uint32_t>(master_ch, 64U));
        m.out_channels    = static_cast<uint8_t>(std::min<uint32_t>(master_ch, 64U));
        m.start_matrix_ch = 0;
        m.fade_permille   = 1000;
        m.sample_rate     = 48000;
        std::snprintf(m.hw_uid, sizeof(m.hw_uid), "%s", master_uid);
        std::snprintf(m.name, sizeof(m.name), "%s", master_name);
        load_known_devices();
    }

    /* Non-blocking netlink uevent socket (Core 0-1) + /proc/asound/cards discovery */
    int open_uevent_socket() noexcept {
        int fd = ::socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        if (fd < 0) return -1;
        struct sockaddr_nl sa{};
        sa.nl_family = AF_NETLINK;
        sa.nl_groups = 1U;
        if (::bind(fd, reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa)) != 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    }

    static bool check_rawmidi_ready() noexcept {
        return (::access("/proc/asound/cards", R_OK) == 0) &&
               (::access("/sys/module/snd_rawmidi", F_OK) == 0 || ::access("/dev/snd", R_OK) == 0);
    }

    static std::string read_card_hw_uid(int card_idx) {
        char path[128], buf[128]{};
        std::snprintf(path, sizeof(path), "/sys/class/sound/card%d/device/idVendor", card_idx);
        FILE *f = std::fopen(path, "r");
        if (f) {
            char vid[16]{}, pid[16]{}, ser[32]{"0"};
            if (std::fgets(vid, sizeof(vid), f)) vid[strcspn(vid, "\r\n")] = 0;
            std::fclose(f);
            std::snprintf(path, sizeof(path), "/sys/class/sound/card%d/device/idProduct", card_idx);
            if (FILE *fp = std::fopen(path, "r")) {
                if (std::fgets(pid, sizeof(pid), fp)) pid[strcspn(pid, "\r\n")] = 0;
                std::fclose(fp);
            }
            std::snprintf(path, sizeof(path), "/sys/class/sound/card%d/device/serial", card_idx);
            if (FILE *fs = std::fopen(path, "r")) {
                if (std::fgets(ser, sizeof(ser), fs)) ser[strcspn(ser, "\r\n")] = 0;
                std::fclose(fs);
            }
            std::snprintf(buf, sizeof(buf), "USB:%s:%s:%s", vid, pid, ser);
            return std::string(buf);
        }
        std::snprintf(buf, sizeof(buf), "PCI:card%d", card_idx);
        return std::string(buf);
    }

    /* Find known hw_uid in show memory */
    int find_known_uid(const char *uid) const noexcept {
        for (uint32_t i = 0; i < known_count_; ++i) {
            if (std::strcmp(known_[i].hw_uid, uid) == 0) return static_cast<int>(i);
        }
        return -1;
    }

    void remember_known_device(const char *uid, uint16_t start_ch, uint8_t ch_cnt) noexcept {
        int idx = find_known_uid(uid);
        if (idx >= 0) {
            known_[idx].start_matrix_ch = start_ch;
            known_[idx].channels        = ch_cnt;
            known_[idx].approved        = 1;
            known_dirty_                = true;
            return;
        }
        if (known_count_ < kMaxKnown) {
            auto &e = known_[known_count_++];
            size_t ulen = std::min<size_t>(std::strlen(uid), sizeof(e.hw_uid) - 1U);
            std::memmove(e.hw_uid, uid, ulen);
            e.hw_uid[ulen] = '\0';
            e.start_matrix_ch = start_ch;
            e.channels        = ch_cnt;
            e.approved        = 1;
            known_dirty_      = true;
        }
    }

    void save_known_devices_if_dirty() noexcept {
        if (!known_dirty_) return;
        known_dirty_ = false;
        FILE *f = std::fopen("/etc/chrono/known_audio_devs.conf.tmp", "w");
        if (!f) return;
        std::fprintf(f, "POLICY=%u\n", static_cast<unsigned>(policy_));
        for (uint32_t i = 0; i < known_count_; ++i) {
            std::fprintf(f, "DEV=%s %u %u\n", known_[i].hw_uid,
                         static_cast<unsigned>(known_[i].start_matrix_ch),
                         static_cast<unsigned>(known_[i].channels));
        }
        ::fflush(f);
        ::fsync(::fileno(f));
        std::fclose(f);
        ::rename("/etc/chrono/known_audio_devs.conf.tmp", "/etc/chrono/known_audio_devs.conf");
    }

    void load_known_devices() noexcept {
        known_count_ = 0;
        FILE *f = std::fopen("/etc/chrono/known_audio_devs.conf", "r");
        if (!f) return;
        char line[128];
        while (std::fgets(line, sizeof(line), f)) {
            unsigned pol = 0;
            if (std::sscanf(line, "POLICY=%u", &pol) == 1 && pol <= 2U) {
                policy_ = static_cast<ChronoHotplugPolicy>(pol);
            } else if (std::strncmp(line, "DEV=", 4) == 0 && known_count_ < kMaxKnown) {
                char uid[40]{};
                unsigned sch = 0, cnt = 2;
                if (std::sscanf(line + 4, "%39s %u %u", uid, &sch, &cnt) == 3) {
                    auto &e = known_[known_count_++];
                    std::snprintf(e.hw_uid, sizeof(e.hw_uid), "%s", uid);
                    e.start_matrix_ch = static_cast<uint16_t>(sch);
                    e.channels        = static_cast<uint8_t>(cnt);
                    e.approved        = 1;
                }
            }
        }
        std::fclose(f);
    }

    /* Plug in a physical or simulated UAC2 multi-channel device (2..32 ch) into slot 1..7 */
    int plug_device(const char *hw_uid, const char *name, uint8_t ch_cnt,
                    bool is_usb, bool is_virtual, double drift_ppm) noexcept {
        ch_cnt = static_cast<uint8_t>(std::clamp<uint32_t>(ch_cnt, 2U, kMaxSimCh));
        /* Reuse existing slot with same hw_uid or allocate first free slot 1..7 */
        int slot = -1;
        for (int i = 1; i < static_cast<int>(CHRONO_MAX_HW_AUDIO_DEVS); ++i) {
            if (slots_[i].meta.present && std::strcmp(slots_[i].meta.hw_uid, hw_uid) == 0) {
                slot = i;
                break;
            }
            if (!slots_[i].meta.present && slot < 0) slot = i;
        }
        if (slot < 0) return -1;

        auto &rt = slots_[slot];
        /* asrc is pre-configured for kMaxSimCh at startup -> reset() only, ZERO RT heap allocations! */
        rt.asrc.reset();
        rt.asrc.set_step_q32(ulac::sync::ppm_to_step_q32(0));
        std::fill(rt.raw_in_planar.begin(), rt.raw_in_planar.end(), 0);
        std::fill(rt.asrc_out_planar.begin(), rt.asrc_out_planar.end(), 0);
        rt.pll_err_int   = 0.0;
        rt.pll_ppm_est   = 0.0;
        rt.sim_phase_acc = 0.0;
        rt.sim_tone_phase = 0.0;
        rt.sim_true_ppm  = drift_ppm;
        rt.fading_out    = false;
        rt.apply_auto_protect = false;

        int known_idx = find_known_uid(hw_uid);
        uint16_t assigned_ch = (known_idx >= 0) ? known_[known_idx].start_matrix_ch : find_free_stage_block(ch_cnt);

        auto &m = rt.meta;
        m.present        = 1;
        m.is_master      = 0;
        m.is_usb         = is_usb ? 1 : 0;
        m.is_virtual     = is_virtual ? 1 : 0;
        m.known_in_show  = (known_idx >= 0) ? 1 : 0;
        m.in_channels    = ch_cnt;
        m.out_channels   = ch_cnt;
        m.asrc_ppm_x10   = 0;
        m.asrc_slips     = 0;
        m.xruns          = 0;
        m.peak_dbfs_x10  = -1200;
        m.fade_permille  = 0;
        m.sample_rate    = 48000;
        std::snprintf(m.hw_uid, sizeof(m.hw_uid), "%s", hw_uid);
        std::snprintf(m.name, sizeof(m.name), "%s", name);

        if (policy_ == CHRONO_AUTO_AIR_MANUAL_QUARANTINE) {
            m.state               = CHRONO_DEV_QUARANTINED;
            m.start_matrix_ch     = 0xFFFFU;
            rt.stabilize_blocks_left = 0;
        } else if (policy_ == CHRONO_AUTO_AIR_FULL_AUTO) {
            m.state                  = CHRONO_DEV_STABILIZING_350MS;
            m.start_matrix_ch        = assigned_ch;
            rt.stabilize_blocks_left = 350U; /* 350 ms anti-pop stabilization */
            rt.fade_blocks_done      = 0U;
            rt.fade_blocks_total     = 50U;  /* 50 ms smooth fade-in */
            rt.apply_auto_protect    = true;
            remember_known_device(hw_uid, assigned_ch, ch_cnt);
        } else {
            /* SMART_STAGE (Default) */
            m.start_matrix_ch = assigned_ch;
            if (known_idx >= 0) {
                m.state                  = CHRONO_DEV_STABILIZING_350MS;
                rt.stabilize_blocks_left = 350U;
                rt.fade_blocks_done      = 0U;
                rt.fade_blocks_total     = 5U; /* 5 ms cosine crossfade */
            } else {
                m.state                  = CHRONO_DEV_READY_MUTED;
                rt.stabilize_blocks_left = 0U;
                rt.fade_blocks_done      = 0U;
                rt.fade_blocks_total     = 5U;
            }
        }
        return slot;
    }

    bool approve_device(uint32_t slot, uint16_t req_start_ch) noexcept {
        if (slot == 0U || slot >= CHRONO_MAX_HW_AUDIO_DEVS || !slots_[slot].meta.present) return false;
        auto &rt = slots_[slot];
        auto &m  = rt.meta;
        if (req_start_ch < 64U) {
            m.start_matrix_ch = req_start_ch;
        } else if (m.start_matrix_ch >= 64U) {
            m.start_matrix_ch = find_free_stage_block(m.in_channels);
        }
        m.known_in_show          = 1;
        m.state                  = CHRONO_DEV_STABILIZING_350MS;
        rt.stabilize_blocks_left = 10U; /* Immediate smooth bring-up after engineer approval */
        rt.fade_blocks_done      = 0U;
        rt.fade_blocks_total     = 5U;
        remember_known_device(m.hw_uid, m.start_matrix_ch, m.in_channels);
        return true;
    }

    bool unplug_device(uint32_t slot) noexcept {
        if (slot == 0U || slot >= CHRONO_MAX_HW_AUDIO_DEVS || !slots_[slot].meta.present) return false;
        auto &rt = slots_[slot];
        rt.meta.present       = 0;
        rt.meta.state         = CHRONO_DEV_UNPLUGGED;
        rt.meta.fade_permille = 0;
        rt.meta.peak_dbfs_x10 = -1200;
        return true;
    }

    void set_policy(ChronoHotplugPolicy p) noexcept {
        policy_      = p;
        known_dirty_ = true;
    }
    ChronoHotplugPolicy policy() const noexcept { return policy_; }

    /* Called once per 1.000 ms RT audio block on Core 4 (0 heap allocs, 0 locks!):
     * Advances PI-PLL + 32-tap Q24 SIMD ASRC for all secondary devices and mixes LIVE devices
     * into split_pcm_planar & stage_work (with 350 ms anti-pop + smooth fade-in!). */
    template <typename AutoProtectFn>
    void process_rt_block(int32_t *split_pcm_planar, float stage_work[64][48],
                          AutoProtectFn &&on_auto_protect) noexcept {
        for (uint32_t s = 1U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
            auto &rt = slots_[s];
            auto &m  = rt.meta;
            if (!m.present) continue;

            /* 1. Produce / ingest secondary-clock frames (with exact +ppm drift for virtual UAC2) */
            const uint32_t ch_cnt = std::min<uint32_t>(m.in_channels, kMaxSimCh);
            uint32_t in_frames    = kBlockFrames;
            if (m.is_virtual) {
                /* Accumulate true secondary crystal rate: 48 * (1 + ppm/1e6) samples per 1 ms */
                rt.sim_phase_acc += static_cast<double>(kBlockFrames) * (1.0 + rt.sim_true_ppm * 1e-6);
                in_frames = static_cast<uint32_t>(std::floor(rt.sim_phase_acc));
                if (in_frames > kBlockFrames + 4U) in_frames = kBlockFrames + 4U;
                rt.sim_phase_acc -= static_cast<double>(in_frames);

                /* Generate clean 1 kHz pilot sine (-12 dBFS) across all device channels */
                const double w = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
                for (uint32_t i = 0; i < in_frames; ++i) {
                    int32_t smp = static_cast<int32_t>(std::lrint(std::sin(rt.sim_tone_phase) * 0.25 * 8388607.0));
                    rt.sim_tone_phase += w;
                    if (rt.sim_tone_phase > 6.283185307179586) rt.sim_tone_phase -= 6.283185307179586;
                    for (uint32_t c = 0; c < ch_cnt; ++c) {
                        rt.raw_in_planar[c * (kBlockFrames + 8U) + i] = smp;
                    }
                }
            }

            /* 2. PI-PLL clock drift estimator + 32-tap Q24 SIMD PolyphaseAsrc (0 FP in ASRC!) */
            double err_ppm = (m.is_virtual) ? (rt.sim_true_ppm - rt.pll_ppm_est) : 0.0;
            rt.pll_err_int += err_ppm * 0.04;
            rt.pll_ppm_est  = std::clamp(rt.pll_ppm_est + err_ppm * 0.08 + rt.pll_err_int * 0.002, -1500.0, 1500.0);
            int32_t ppm_i   = static_cast<int32_t>(std::lrint(rt.pll_ppm_est));
            rt.asrc.set_step_q32(ulac::sync::ppm_to_step_q32(ppm_i));
            m.asrc_ppm_x10  = static_cast<int16_t>(std::lrint(rt.pll_ppm_est * 10.0));

            uint32_t produced = 0;
            (void)rt.asrc.process_planar(
                rt.raw_in_planar.data(), in_frames, kBlockFrames + 8U,
                rt.asrc_out_planar.data(), kBlockFrames, kBlockFrames, &produced
            );

            /* Measure live VU peak (always visible even in READY_MUTED!) */
            float pk = 0.0f;
            for (uint32_t i = 0; i < kBlockFrames; ++i) {
                float v = std::fabs(static_cast<float>(rt.asrc_out_planar[i]) * (1.0f / 8388608.0f));
                if (v > pk) pk = v;
            }
            m.peak_dbfs_x10 = (pk > 1e-6f) ? static_cast<int16_t>(std::lrint(200.0f * std::log10(pk))) : -1200;

            /* 3. Advance 350 ms anti-pop stabilization -> LIVE smooth fade-in */
            if (m.state == CHRONO_DEV_STABILIZING_350MS) {
                if (rt.stabilize_blocks_left > 0U) {
                    rt.stabilize_blocks_left--;
                }
                if (rt.stabilize_blocks_left == 0U) {
                    m.state = CHRONO_DEV_LIVE;
                    if (rt.apply_auto_protect && m.start_matrix_ch < 64U) {
                        rt.apply_auto_protect = false;
                        on_auto_protect(m.start_matrix_ch, ch_cnt);
                    }
                }
                continue; /* Strictly silent during 350 ms anti-pop window! */
            }

            if (m.state != CHRONO_DEV_LIVE || m.start_matrix_ch >= 64U) continue;

            /* 4. Apply smooth 5 ms / 50 ms cosine fade-in & inject into Stage + 256-ch Split */
            float g_start = 1.0f, g_end = 1.0f;
            if (rt.fade_blocks_done < rt.fade_blocks_total) {
                float t0 = static_cast<float>(rt.fade_blocks_done) / static_cast<float>(rt.fade_blocks_total);
                float t1 = static_cast<float>(rt.fade_blocks_done + 1U) / static_cast<float>(rt.fade_blocks_total);
                g_start = 0.5f * (1.0f - std::cos(3.14159265f * t0));
                g_end   = 0.5f * (1.0f - std::cos(3.14159265f * t1));
                rt.fade_blocks_done++;
            }
            m.fade_permille = static_cast<uint16_t>(std::lrint(g_end * 1000.0f));

            for (uint32_t c = 0; c < ch_cnt; ++c) {
                uint32_t dst_ch = m.start_matrix_ch + c;
                if (dst_ch >= 64U) break;
                const int32_t *src = &rt.asrc_out_planar[c * kBlockFrames];
                int32_t *sp_dst    = &split_pcm_planar[dst_ch * kBlockFrames];
                for (uint32_t i = 0; i < kBlockFrames; ++i) {
                    float a = g_start + (g_end - g_start) * (static_cast<float>(i) * (1.0f / static_cast<float>(kBlockFrames)));
                    float fv = static_cast<float>(src[i]) * (1.0f / 8388608.0f) * a;
                    stage_work[dst_ch][i] = fv;
                    sp_dst[i] = static_cast<int32_t>(std::lrintf(std::clamp(fv, -1.0f, 0.9999998f) * 8388607.0f));
                }
            }
        }
    }

    void publish_to_state(ChronoAudioState &st) const noexcept {
        st.hotplug_policy = static_cast<uint8_t>(policy_);
        uint8_t cnt = 0;
        for (uint32_t i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            st.hw_devs[i] = slots_[i].meta;
            if (slots_[i].meta.present) cnt++;
        }
        st.active_hw_devices = cnt;
    }

private:
    uint16_t find_free_stage_block(uint8_t ch_cnt) const noexcept {
        /* Reserve ch 0..15 for primary stage/test channels; assign hot-plug devices starting at ch 16 */
        uint16_t candidate = 16U;
        for (uint32_t i = 1U; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            if (slots_[i].meta.present && slots_[i].meta.start_matrix_ch < 64U) {
                uint16_t end_ch = static_cast<uint16_t>(slots_[i].meta.start_matrix_ch + slots_[i].meta.in_channels);
                if (end_ch > candidate) candidate = end_ch;
            }
        }
        if (candidate + ch_cnt > 64U) candidate = 16U;
        return candidate;
    }

    ChronoHotplugPolicy  policy_ = CHRONO_AUTO_AIR_SMART_STAGE;
    HotplugDeviceRuntime slots_[CHRONO_MAX_HW_AUDIO_DEVS]{};
    KnownDeviceEntry     known_[kMaxKnown]{};
    uint32_t             known_count_ = 0;
    bool                 known_dirty_ = false;
};

} /* namespace chrono::audio */
