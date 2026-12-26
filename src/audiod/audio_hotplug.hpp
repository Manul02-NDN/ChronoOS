/*
 * ChronoOS Multi-Card USB/PCIe/Loopback Duplex Hot-Plug Audio Manager & Q24 SIMD ASRC Pool (Clean-Room C++20)
 * Zero LGPL libasound, zero libudev, zero RT heap allocations (all 8 device slots x 64 ch pre-allocated).
 *
 * Capabilities:
 *   - Live kernel NETLINK_KOBJECT_UEVENT listener (PF_NETLINK on Core 2-3) + /proc/asound/cards discovery
 *     + stable hw_uid (USB VID:PID:Serial or PCI/Loopback address).
 *   - Full-Duplex ALSA Direct MMAP (Capture 1..64 ch + Playback 2..64 ch) across S32_LE / S24_LE / S24_3LE / S16_LE.
 *   - Lock-free SPSC DMA staging rings between Core 2-3 ALSA MMAP I/O and Core 4 Hard-RT audio master,
 *     with individual PI-PLL + 32-tap Q24 SIMD PolyphaseAsrc on secondary devices (plus bit-exact 1:1 sync mode).
 *   - 3 Auto-Air Policies: SMART_STAGE, FULL_AUTO_AIR, MANUAL_QUARANTINE.
 *   - Safe mid-air unplug handling (ENODEV/EIO/uevent remove -> smooth release, 0 XRUN on 256-ch AoIP).
 */
#pragma once

#include "../../include/chrono/chrono_shm.h"
#include "alsa_mmap_hal.hpp"
#include "ulac_asrc.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace chrono::audio {

constexpr uint32_t kMaxSimCh      = 64U;
constexpr uint32_t kBlockFrames   = 48U;
constexpr uint32_t kDmaRingFrames = 512U; /* Power-of-two lock-free SPSC staging ring (10.6 ms @ 48 kHz) */

struct KnownDeviceEntry {
    char     hw_uid[40]{};
    uint16_t start_matrix_ch = 0;
    uint8_t  channels        = 2;
    uint8_t  approved        = 1;
};

struct HotplugDeviceRuntime {
    ChronoAudioDevSlot        meta{};
    ulac::sync::PolyphaseAsrc asrc;
    AlsaMmapHal               cap_hal{};
    AlsaMmapHal               play_hal{};
    int                       alsa_card_idx = -1;
    bool                      has_hw_cap    = false;
    bool                      has_hw_play   = false;
    bool                      is_loopback   = false;

    /* Lock-free SPSC Capture Ring (Core 2-3 ALSA Capture -> Core 4 ASRC/Stage) */
    alignas(64) std::atomic<uint32_t> cap_w{0};
    alignas(64) std::atomic<uint32_t> cap_r{0};
    std::vector<int32_t>              cap_ring_planar; /* [kMaxSimCh * kDmaRingFrames] */

    /* Lock-free SPSC Playback Ring (Core 4 USB Out Patch -> Core 2-3 ALSA Playback) */
    alignas(64) std::atomic<uint32_t> play_w{0};
    alignas(64) std::atomic<uint32_t> play_r{0};
    std::vector<int32_t>              play_ring_planar; /* [kMaxSimCh * kDmaRingFrames] */

    /* Core 2-3 non-RT I/O scratch buffers (pre-allocated) */
    std::vector<int32_t> io_cap_scratch;  /* [kMaxSimCh * 128] */
    std::vector<int32_t> io_play_scratch; /* [kMaxSimCh * kBlockFrames] */

    /* PI-PLL clock drift tracker (Q32.32 fixed step) */
    double   pll_err_int   = 0.0;
    double   pll_ppm_est   = 0.0;
    double   sim_phase_acc = 0.0;
    double   sim_tone_phase= 0.0;
    double   sim_true_ppm  = 0.0;
    bool     cap_primed    = false;

    /* 350 ms anti-pop & smooth fade-in / fade-out state (counts in 1-ms blocks) */
    uint32_t stabilize_blocks_left = 0;
    uint32_t fade_blocks_done      = 0;
    uint32_t fade_blocks_total     = 5;
    bool     fading_out            = false;
    bool     apply_auto_protect    = false;

    /* Pre-allocated Core 4 RT planar buffers (0 RT heap allocations!) */
    std::vector<int32_t> raw_in_planar;   /* [kMaxSimCh * (kBlockFrames + 16)] */
    std::vector<int32_t> asrc_out_planar; /* [kMaxSimCh * kBlockFrames] */

    void preallocate() {
        cap_ring_planar.assign(kMaxSimCh * kDmaRingFrames, 0);
        play_ring_planar.assign(kMaxSimCh * kDmaRingFrames, 0);
        io_cap_scratch.assign(kMaxSimCh * 128U, 0);
        io_play_scratch.assign(kMaxSimCh * kBlockFrames, 0);
        raw_in_planar.assign(kMaxSimCh * (kBlockFrames + 16U), 0);
        asrc_out_planar.assign(kMaxSimCh * kBlockFrames, 0);
        asrc.configure(static_cast<uint16_t>(kMaxSimCh), 24U, false, kBlockFrames + 16U, 1U);
        asrc.reset();
    }
};

class AudioHotplugManager {
public:
    static constexpr uint32_t kMaxKnown = 32U;

    ~AudioHotplugManager() { close_all(); }

    void init_pool(const char *master_name, const char *master_uid, uint32_t master_out_ch, int master_card_idx = 0) {
        for (uint32_t i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            slots_[i].preallocate();
            std::memset(&slots_[i].meta, 0, sizeof(slots_[i].meta));
            slots_[i].meta.start_matrix_ch = 0xFFFFU;
            slots_[i].alsa_card_idx = -1;
        }
        master_card_idx_ = master_card_idx;
        auto &m = slots_[0].meta;
        m.present         = 1;
        m.state           = CHRONO_DEV_LIVE;
        m.is_master       = 1;
        m.is_usb          = 0;
        m.is_virtual      = 0;
        m.known_in_show   = 1;
        m.out_channels    = static_cast<uint8_t>(std::min<uint32_t>(master_out_ch, kMaxSimCh));
        m.in_channels     = m.out_channels;
        m.start_matrix_ch = 0;
        m.fade_permille   = 1000;
        m.sample_rate     = 48000;
        std::snprintf(m.hw_uid, sizeof(m.hw_uid), "%s", master_uid);
        std::snprintf(m.name, sizeof(m.name), "%s", master_name);
        slots_[0].alsa_card_idx = master_card_idx;

        /* Also open Master Card Capture (1..64 ch) if available on pcmC<master>D0c */
        if (master_card_idx >= 0 &&
            slots_[0].cap_hal.open_card(master_card_idx, 0, master_name, AlsaStreamDir::Capture, 48000U, kBlockFrames, 64U)) {
            slots_[0].has_hw_cap = true;
            m.in_channels = static_cast<uint8_t>(slots_[0].cap_hal.info().channels);
        }

        load_known_devices();
        if (uevent_fd_ < 0) {
            uevent_fd_ = open_uevent_socket();
        }
        /* Discover any already-present secondary USB / PCIe / Loopback cards */
        scan_alsa_cards(default_req_channels_);
    }

    void close_all() noexcept {
        for (uint32_t i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            slots_[i].cap_hal.close();
            slots_[i].play_hal.close();
            slots_[i].has_hw_cap  = false;
            slots_[i].has_hw_play = false;
        }
        if (uevent_fd_ >= 0) {
            ::close(uevent_fd_);
            uevent_fd_ = -1;
        }
    }

    /* Non-blocking kernel netlink uevent socket (PF_NETLINK / NETLINK_KOBJECT_UEVENT) */
    int open_uevent_socket() noexcept {
        int fd = ::socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
        if (fd < 0) return -1;
        int rcv = 262144;
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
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

    static std::string read_card_hw_uid(int card_idx, const char *card_id_str = nullptr) {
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
        if (card_id_str && std::strcmp(card_id_str, "Loopback") == 0) {
            std::snprintf(buf, sizeof(buf), "ALSA:Loopback:card%d", card_idx);
            return std::string(buf);
        }
        std::snprintf(buf, sizeof(buf), "PCI:card%d", card_idx);
        return std::string(buf);
    }

    /* Poll kernel NETLINK_KOBJECT_UEVENT & transfer ALSA MMAP Capture/Playback rings on Core 2-3 (0 RT alloc!) */
    void poll_hotplug_io() noexcept {
        /* 1. Drain kernel PF_NETLINK uevents (SUBSYSTEM=sound, ACTION=add|remove|change) */
        if (uevent_fd_ >= 0) {
            char ubuf[4096];
            for (int iter = 0; iter < 16; ++iter) {
                ssize_t n = ::recv(uevent_fd_, ubuf, sizeof(ubuf) - 1U, MSG_DONTWAIT);
                if (n <= 0) break;
                ubuf[n] = '\0';
                const char *action = nullptr;
                const char *subsys = nullptr;
                const char *devpath = nullptr;
                ssize_t pos = 0;
                while (pos < n) {
                    const char *kv = ubuf + pos;
                    size_t klen = std::strlen(kv);
                    if (std::strncmp(kv, "ACTION=", 7) == 0)    action  = kv + 7;
                    else if (std::strncmp(kv, "SUBSYSTEM=", 10) == 0) subsys = kv + 10;
                    else if (std::strncmp(kv, "DEVPATH=", 8) == 0)    devpath = kv + 8;
                    pos += static_cast<ssize_t>(klen) + 1;
                }
                if (subsys && std::strcmp(subsys, "sound") == 0 && action) {
                    uevent_events_.fetch_add(1U, std::memory_order_relaxed);
                    int card_num = -1;
                    if (devpath) {
                        const char *cp = std::strstr(devpath, "/card");
                        if (cp && cp[5] >= '0' && cp[5] <= '9') {
                            card_num = std::atoi(cp + 5);
                        }
                    }
                    if (std::strcmp(action, "remove") == 0) {
                        if (card_num >= 0 && card_num != master_card_idx_) {
                            detach_hardware_card(card_num);
                        }
                    } else if (std::strcmp(action, "add") == 0 || std::strcmp(action, "change") == 0) {
                        if (card_num >= 0 && card_num != master_card_idx_) {
                            (void)attach_hardware_card(card_num, default_req_channels_);
                        } else {
                            scan_alsa_cards(default_req_channels_);
                        }
                    }
                }
            }
        }

        /* 2. Pump full-duplex ALSA Direct MMAP Capture & Playback for all active hardware devices */
        for (uint32_t s = 0U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
            auto &rt = slots_[s];
            if (!rt.meta.present || rt.meta.is_virtual) continue;

            /* 2a. Playback Ring -> ALSA MMAP Playback (Core 4 -> Core 2-3 -> /dev/snd/pcmC*D*p) */
            if (rt.has_hw_play && rt.play_hal.is_open()) {
                const uint32_t pch = std::min<uint32_t>(rt.play_hal.info().channels, kMaxSimCh);
                uint32_t pr = rt.play_r.load(std::memory_order_relaxed);
                uint32_t pw = rt.play_w.load(std::memory_order_acquire);
                while ((pw - pr) >= kBlockFrames) {
                    if ((pw - pr) > (kDmaRingFrames - kBlockFrames)) {
                        pr = pw - kBlockFrames * 2U;
                    }
                    const int32_t *ptrs[kMaxSimCh]{};
                    for (uint32_t c = 0; c < pch; ++c) {
                        int32_t *dst = &rt.io_play_scratch[c * kBlockFrames];
                        const int32_t *ring = &rt.play_ring_planar[c * kDmaRingFrames];
                        for (uint32_t i = 0; i < kBlockFrames; ++i) {
                            dst[i] = ring[(pr + i) & (kDmaRingFrames - 1U)];
                        }
                        ptrs[c] = dst;
                    }
                    if (!rt.play_hal.write_multichannel_i24(ptrs, pch, kBlockFrames)) {
                        /* Device unplugged mid-stream (ENODEV/EIO) */
                        if (s > 0U) unplug_device(s);
                        break;
                    }
                    rt.meta.xruns = rt.play_hal.xruns() + rt.cap_hal.xruns();
                    pr += kBlockFrames;
                    rt.play_r.store(pr, std::memory_order_release);
                }
            }

            /* 2b. ALSA MMAP Capture -> Capture Ring (/dev/snd/pcmC*D*c -> Core 2-3 -> Core 4) */
            if (rt.has_hw_cap && rt.cap_hal.is_open()) {
                const uint32_t cch = std::min<uint32_t>(rt.cap_hal.info().channels, kMaxSimCh);
                for (int burst = 0; burst < 4; ++burst) {
                    uint32_t got = rt.cap_hal.read_capture_i24(rt.io_cap_scratch.data(), cch, 96U, 128U);
                    if (got == 0U) break;
                    uint32_t cw = rt.cap_w.load(std::memory_order_relaxed);
                    uint32_t cr = rt.cap_r.load(std::memory_order_acquire);
                    const uint32_t space = kDmaRingFrames - (cw - cr);
                    const uint32_t push_n = std::min<uint32_t>(got, space);
                    for (uint32_t c = 0; c < cch; ++c) {
                        int32_t *ring = &rt.cap_ring_planar[c * kDmaRingFrames];
                        const int32_t *src = &rt.io_cap_scratch[c * 128U];
                        for (uint32_t i = 0; i < push_n; ++i) {
                            ring[(cw + i) & (kDmaRingFrames - 1U)] = src[i];
                        }
                    }
                    rt.cap_w.store(cw + push_n, std::memory_order_release);
                    rt.meta.xruns = rt.play_hal.xruns() + rt.cap_hal.xruns();
                }
            }
        }
    }

    void scan_alsa_cards(uint32_t req_channels = 16U) noexcept {
        default_req_channels_ = std::clamp<uint32_t>(req_channels, 1U, kMaxSimCh);
        FILE *f = std::fopen("/proc/asound/cards", "r");
        if (!f) return;
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            int idx = -1;
            char bracket[64]{};
            if (std::sscanf(line, " %d [%63[^]]]:", &idx, bracket) == 2 && idx >= 0) {
                if (idx == master_card_idx_) continue;
                std::string nm = bracket;
                while (!nm.empty() && (nm.back() == ' ' || nm.back() == '\t')) nm.pop_back();
                if (nm == "NVidia") continue;
                bool already = false;
                for (uint32_t s = 1U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
                    if (slots_[s].meta.present && slots_[s].alsa_card_idx == idx) {
                        already = true;
                        break;
                    }
                }
                if (!already) {
                    (void)attach_hardware_card(idx, default_req_channels_);
                }
            }
        }
        std::fclose(f);
    }

    int attach_hardware_card(int card_idx, uint32_t req_channels = 16U) noexcept {
        if (card_idx < 0 || card_idx == master_card_idx_) return -1;
        req_channels = std::clamp<uint32_t>(req_channels, 1U, kMaxSimCh);
        default_req_channels_ = req_channels;

        /* Read ALSA card ID from /sys/class/sound/cardN/id */
        char id_path[128], card_id[40]{};
        std::snprintf(id_path, sizeof(id_path), "/sys/class/sound/card%d/id", card_idx);
        if (FILE *idf = std::fopen(id_path, "r")) {
            if (std::fgets(card_id, sizeof(card_id), idf)) card_id[strcspn(card_id, "\r\n")] = 0;
            std::fclose(idf);
        }
        if (card_id[0] == '\0') std::snprintf(card_id, sizeof(card_id), "Card%d", card_idx);
        if (std::strcmp(card_id, "NVidia") == 0) return -1;

        const bool is_loop = (std::strcmp(card_id, "Loopback") == 0);
        const std::string uid = read_card_hw_uid(card_idx, card_id);
        const bool is_usb = (uid.rfind("USB:", 0) == 0);

        /* Close existing instance on same card_idx if re-attaching with new channel count */
        detach_hardware_card(card_idx);

        int slot = -1;
        for (int i = 1; i < static_cast<int>(CHRONO_MAX_HW_AUDIO_DEVS); ++i) {
            if (!slots_[i].meta.present) { slot = i; break; }
        }
        if (slot < 0) return -1;

        auto &rt = slots_[slot];
        rt.cap_hal.close();
        rt.play_hal.close();

        /* For kernel snd-aloop ("Loopback"), cable 0 pairs pcmCND0p (Playback) -> pcmCND1c (Capture)! */
        const int cap_dev = is_loop ? 1 : 0;
        rt.has_hw_play = rt.play_hal.open_card(card_idx, 0, card_id, AlsaStreamDir::Playback,
                                               48000U, kBlockFrames, std::max<uint32_t>(2U, req_channels));
        rt.has_hw_cap  = rt.cap_hal.open_card(card_idx, cap_dev, card_id, AlsaStreamDir::Capture,
                                              48000U, kBlockFrames, req_channels);
        if (!rt.has_hw_cap && is_loop) {
            rt.has_hw_cap = rt.cap_hal.open_card(card_idx, 0, card_id, AlsaStreamDir::Capture,
                                                 48000U, kBlockFrames, req_channels);
        }
        if (!rt.has_hw_play && !rt.has_hw_cap) {
            return -1;
        }

        const uint8_t in_ch  = rt.has_hw_cap  ? static_cast<uint8_t>(rt.cap_hal.info().channels)  : 0U;
        const uint8_t out_ch = rt.has_hw_play ? static_cast<uint8_t>(rt.play_hal.info().channels) : 0U;
        const uint8_t max_c  = std::max<uint8_t>(in_ch ? in_ch : 2U, out_ch ? out_ch : 2U);

        char disp_name[40];
        std::snprintf(disp_name, sizeof(disp_name), "%.22s (%ux%uch MMAP)", card_id,
                      static_cast<unsigned>(in_ch), static_cast<unsigned>(out_ch));

        (void)plug_device(uid.c_str(), disp_name, max_c, is_usb, false, 0.0, slot);
        rt.alsa_card_idx     = card_idx;
        rt.is_loopback       = is_loop;
        rt.meta.in_channels  = in_ch;
        rt.meta.out_channels = out_ch;
        rt.cap_w.store(0U, std::memory_order_relaxed);
        rt.cap_r.store(0U, std::memory_order_relaxed);
        rt.play_w.store(0U, std::memory_order_relaxed);
        rt.play_r.store(0U, std::memory_order_relaxed);
        rt.cap_primed = false;

        /* Loopback & pre-known hardware cards come immediately LIVE when policy != MANUAL_QUARANTINE */
        if (is_loop && policy_ != CHRONO_AUTO_AIR_MANUAL_QUARANTINE) {
            rt.meta.known_in_show    = 1;
            rt.meta.state            = CHRONO_DEV_LIVE;
            rt.stabilize_blocks_left = 0U;
            rt.fade_blocks_done      = rt.fade_blocks_total;
            rt.meta.fade_permille    = 1000U;
        }
        return slot;
    }

    bool detach_hardware_card(int card_idx) noexcept {
        bool removed = false;
        for (uint32_t s = 1U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
            if (slots_[s].meta.present && slots_[s].alsa_card_idx == card_idx) {
                slots_[s].cap_hal.close();
                slots_[s].play_hal.close();
                slots_[s].has_hw_cap    = false;
                slots_[s].has_hw_play   = false;
                slots_[s].alsa_card_idx = -1;
                unplug_device(s);
                removed = true;
            }
        }
        return removed;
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

    /* Plug in a physical or simulated multi-channel device (1..64 ch) into slot 1..7 */
    int plug_device(const char *hw_uid, const char *name, uint8_t ch_cnt,
                    bool is_usb, bool is_virtual, double drift_ppm, int forced_slot = -1) noexcept {
        ch_cnt = static_cast<uint8_t>(std::clamp<uint32_t>(ch_cnt, 1U, kMaxSimCh));
        int slot = forced_slot;
        if (slot < 1 || slot >= static_cast<int>(CHRONO_MAX_HW_AUDIO_DEVS)) {
            slot = -1;
            for (int i = 1; i < static_cast<int>(CHRONO_MAX_HW_AUDIO_DEVS); ++i) {
                if (slots_[i].meta.present && std::strcmp(slots_[i].meta.hw_uid, hw_uid) == 0) {
                    slot = i;
                    break;
                }
                if (!slots_[i].meta.present && slot < 0) slot = i;
            }
        }
        if (slot < 0) return -1;

        auto &rt = slots_[slot];
        if (is_virtual) {
            rt.cap_hal.close();
            rt.play_hal.close();
            rt.has_hw_cap    = false;
            rt.has_hw_play   = false;
            rt.alsa_card_idx = -1;
            rt.is_loopback   = false;
        }
        rt.asrc.reset();
        rt.asrc.set_step_q32(ulac::sync::ppm_to_step_q32(0));
        std::fill(rt.raw_in_planar.begin(), rt.raw_in_planar.end(), 0);
        std::fill(rt.asrc_out_planar.begin(), rt.asrc_out_planar.end(), 0);
        rt.pll_err_int        = 0.0;
        rt.pll_ppm_est        = 0.0;
        rt.sim_phase_acc      = 0.0;
        rt.sim_tone_phase     = 0.0;
        rt.sim_true_ppm       = drift_ppm;
        rt.fading_out         = false;
        rt.apply_auto_protect = false;
        rt.cap_primed         = false;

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
            m.state                  = CHRONO_DEV_QUARANTINED;
            m.start_matrix_ch        = 0xFFFFU;
            rt.stabilize_blocks_left = 0;
        } else if (policy_ == CHRONO_AUTO_AIR_FULL_AUTO) {
            m.state                  = CHRONO_DEV_STABILIZING_350MS;
            m.start_matrix_ch        = assigned_ch;
            rt.stabilize_blocks_left = 350U;
            rt.fade_blocks_done      = 0U;
            rt.fade_blocks_total     = 50U;
            rt.apply_auto_protect    = true;
            remember_known_device(hw_uid, assigned_ch, ch_cnt);
        } else {
            m.start_matrix_ch = assigned_ch;
            if (known_idx >= 0) {
                m.state                  = CHRONO_DEV_STABILIZING_350MS;
                rt.stabilize_blocks_left = 350U;
                rt.fade_blocks_done      = 0U;
                rt.fade_blocks_total     = 5U;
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
        if (req_start_ch < CHRONO_MAX_AUDIO_CH) {
            m.start_matrix_ch = req_start_ch;
        } else if (m.start_matrix_ch >= CHRONO_MAX_AUDIO_CH) {
            m.start_matrix_ch = find_free_stage_block(m.in_channels);
        }
        m.known_in_show          = 1;
        m.state                  = CHRONO_DEV_STABILIZING_350MS;
        rt.stabilize_blocks_left = 10U;
        rt.fade_blocks_done      = 0U;
        rt.fade_blocks_total     = 5U;
        remember_known_device(m.hw_uid, m.start_matrix_ch, m.in_channels);
        return true;
    }

    bool unplug_device(uint32_t slot) noexcept {
        if (slot == 0U || slot >= CHRONO_MAX_HW_AUDIO_DEVS || !slots_[slot].meta.present) return false;
        auto &rt = slots_[slot];
        rt.cap_hal.close();
        rt.play_hal.close();
        rt.has_hw_cap         = false;
        rt.has_hw_play        = false;
        rt.alsa_card_idx      = -1;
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

    uint32_t uevent_events() const noexcept { return uevent_events_.load(std::memory_order_relaxed); }

    uint8_t total_capture_channels() const noexcept {
        uint32_t sum = 0;
        for (uint32_t i = 0; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            if (slots_[i].meta.present && (slots_[i].has_hw_cap || slots_[i].meta.is_virtual)) {
                sum += slots_[i].meta.in_channels;
            }
        }
        return static_cast<uint8_t>(std::min<uint32_t>(sum, 255U));
    }

    uint8_t max_playback_channels() const noexcept {
        uint8_t mx = slots_[0].meta.out_channels;
        for (uint32_t i = 1U; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            if (slots_[i].meta.present && slots_[i].has_hw_play && slots_[i].meta.out_channels > mx) {
                mx = slots_[i].meta.out_channels;
            }
        }
        return mx;
    }

    /* Push Core 4 multi-channel USB output block (2..64 ch) lock-free into secondary ALSA Playback rings */
    void push_rt_playback_block(const int32_t usb_out_i24[CHRONO_MAX_USB_OUT_CH][kBlockFrames]) noexcept {
        for (uint32_t s = 1U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
            auto &rt = slots_[s];
            if (!rt.meta.present || !rt.has_hw_play) continue;
            const uint32_t pch = std::min<uint32_t>(rt.meta.out_channels, kMaxSimCh);
            uint32_t pw = rt.play_w.load(std::memory_order_relaxed);
            uint32_t pr = rt.play_r.load(std::memory_order_acquire);
            if ((kDmaRingFrames - (pw - pr)) < kBlockFrames) continue;
            for (uint32_t c = 0; c < pch; ++c) {
                int32_t *ring = &rt.play_ring_planar[c * kDmaRingFrames];
                const int32_t *src = usb_out_i24[c];
                for (uint32_t i = 0; i < kBlockFrames; ++i) {
                    ring[(pw + i) & (kDmaRingFrames - 1U)] = src[i];
                }
            }
            rt.play_w.store(pw + kBlockFrames, std::memory_order_release);
        }
    }

    /* Called once per 1.000 ms RT audio block on Core 4 (0 heap allocs, 0 locks, 0 syscalls!):
     * Advances PI-PLL + 32-tap Q24 SIMD ASRC for all secondary devices and writes LIVE channels
     * into split_pcm_planar (0..255) & stage_work (0..63). */
    template <typename AutoProtectFn>
    void process_rt_block(int32_t *split_pcm_planar, float stage_work[64][48],
                          AutoProtectFn &&on_auto_protect) noexcept {
        for (uint32_t s = 1U; s < CHRONO_MAX_HW_AUDIO_DEVS; ++s) {
            auto &rt = slots_[s];
            auto &m  = rt.meta;
            if (!m.present) continue;

            const uint32_t ch_cnt = std::min<uint32_t>(m.in_channels, kMaxSimCh);
            if (ch_cnt == 0U) continue;
            const uint32_t in_stride = kBlockFrames + 16U;
            uint32_t in_frames = 0U;

            if (m.is_virtual) {
                /* Simulated UAC2 crystal with exact +ppm drift */
                rt.sim_phase_acc += static_cast<double>(kBlockFrames) * (1.0 + rt.sim_true_ppm * 1e-6);
                in_frames = static_cast<uint32_t>(std::floor(rt.sim_phase_acc));
                if (in_frames > kBlockFrames + 8U) in_frames = kBlockFrames + 8U;
                rt.sim_phase_acc -= static_cast<double>(in_frames);

                const double w = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
                for (uint32_t i = 0; i < in_frames; ++i) {
                    int32_t smp = static_cast<int32_t>(std::lrint(std::sin(rt.sim_tone_phase) * 0.25 * 8388607.0));
                    rt.sim_tone_phase += w;
                    if (rt.sim_tone_phase > 6.283185307179586) rt.sim_tone_phase -= 6.283185307179586;
                    for (uint32_t c = 0; c < ch_cnt; ++c) {
                        rt.raw_in_planar[c * in_stride + i] = smp;
                    }
                }

                double err_ppm = rt.sim_true_ppm - rt.pll_ppm_est;
                rt.pll_err_int += err_ppm * 0.04;
                rt.pll_ppm_est  = std::clamp(rt.pll_ppm_est + err_ppm * 0.08 + rt.pll_err_int * 0.002, -1500.0, 1500.0);
                int32_t ppm_i   = static_cast<int32_t>(std::lrint(rt.pll_ppm_est));
                rt.asrc.set_step_q32(ulac::sync::ppm_to_step_q32(ppm_i));
                m.asrc_ppm_x10  = static_cast<int16_t>(std::lrint(rt.pll_ppm_est * 10.0));

                uint32_t produced = 0;
                (void)rt.asrc.process_planar(
                    rt.raw_in_planar.data(), in_frames, in_stride,
                    rt.asrc_out_planar.data(), kBlockFrames, kBlockFrames, &produced
                );
            } else if (rt.has_hw_cap) {
                /* Real hardware ALSA MMAP Capture via lock-free SPSC ring */
                uint32_t cr = rt.cap_r.load(std::memory_order_relaxed);
                uint32_t cw = rt.cap_w.load(std::memory_order_acquire);
                uint32_t avail = cw - cr;

                if (!rt.cap_primed) {
                    if (avail < kBlockFrames * 3U) continue; /* Wait for 3 ms prime */
                    rt.cap_primed = true;
                }
                if (avail < kBlockFrames) {
                    /* Underrun protection: output silence without heap alloc */
                    for (uint32_t c = 0; c < ch_cnt; ++c) {
                        std::memset(&rt.asrc_out_planar[c * kBlockFrames], 0, sizeof(int32_t) * kBlockFrames);
                    }
                    rt.cap_primed = false;
                } else {
                    if (rt.is_loopback) {
                        /* Synchronous CLOCK_MONOTONIC kernel Loopback: direct bit-exact 1:1 DMA transfer */
                        if (avail > kBlockFrames * 6U) {
                            cr = cw - kBlockFrames * 3U;
                        }
                        for (uint32_t c = 0; c < ch_cnt; ++c) {
                            const int32_t *ring = &rt.cap_ring_planar[c * kDmaRingFrames];
                            int32_t *dst = &rt.asrc_out_planar[c * kBlockFrames];
                            for (uint32_t i = 0; i < kBlockFrames; ++i) {
                                dst[i] = ring[(cr + i) & (kDmaRingFrames - 1U)];
                            }
                        }
                        rt.cap_r.store(cr + kBlockFrames, std::memory_order_release);
                        m.asrc_ppm_x10 = 0;
                    } else {
                        /* Asynchronous physical USB UAC2 quartz: PI-PLL tracking target fill = 144 frames (3 ms) */
                        const double fill_err = static_cast<double>(avail) - 144.0;
                        rt.pll_err_int = std::clamp(rt.pll_err_int + fill_err * 0.005, -1500.0, 1500.0);
                        rt.pll_ppm_est = std::clamp(fill_err * 1.5 + rt.pll_err_int, -1500.0, 1500.0);
                        const int32_t ppm_i = static_cast<int32_t>(std::lrint(rt.pll_ppm_est));
                        rt.asrc.set_step_q32(ulac::sync::ppm_to_step_q32(ppm_i));
                        m.asrc_ppm_x10 = static_cast<int16_t>(std::lrint(rt.pll_ppm_est * 10.0));

                        uint32_t pop_n = kBlockFrames;
                        if (avail > 192U && avail >= kBlockFrames + 1U) pop_n = kBlockFrames + 1U;
                        else if (avail < 96U && kBlockFrames > 1U)      pop_n = kBlockFrames - 1U;
                        pop_n = std::min<uint32_t>(pop_n, avail);

                        for (uint32_t c = 0; c < ch_cnt; ++c) {
                            const int32_t *ring = &rt.cap_ring_planar[c * kDmaRingFrames];
                            int32_t *dst = &rt.raw_in_planar[c * in_stride];
                            for (uint32_t i = 0; i < pop_n; ++i) {
                                dst[i] = ring[(cr + i) & (kDmaRingFrames - 1U)];
                            }
                        }
                        rt.cap_r.store(cr + pop_n, std::memory_order_release);

                        uint32_t produced = 0;
                        (void)rt.asrc.process_planar(
                            rt.raw_in_planar.data(), pop_n, in_stride,
                            rt.asrc_out_planar.data(), kBlockFrames, kBlockFrames, &produced
                        );
                    }
                }
            } else {
                continue;
            }

            /* Measure live VU peak across active channels */
            float pk = 0.0f;
            for (uint32_t c = 0; c < ch_cnt; ++c) {
                const int32_t *src = &rt.asrc_out_planar[c * kBlockFrames];
                for (uint32_t i = 0; i < kBlockFrames; ++i) {
                    float v = std::fabs(static_cast<float>(src[i]) * (1.0f / 8388608.0f));
                    if (v > pk) pk = v;
                }
            }
            m.peak_dbfs_x10 = (pk > 1e-6f) ? static_cast<int16_t>(std::lrint(200.0f * std::log10(pk))) : -1200;

            /* Advance 350 ms anti-pop stabilization -> LIVE smooth fade-in */
            if (m.state == CHRONO_DEV_STABILIZING_350MS) {
                if (rt.stabilize_blocks_left > 0U) rt.stabilize_blocks_left--;
                if (rt.stabilize_blocks_left == 0U) {
                    m.state = CHRONO_DEV_LIVE;
                    if (rt.apply_auto_protect && m.start_matrix_ch < 64U) {
                        rt.apply_auto_protect = false;
                        on_auto_protect(m.start_matrix_ch, ch_cnt);
                    }
                }
                continue;
            }

            if (m.state != CHRONO_DEV_LIVE || m.start_matrix_ch >= CHRONO_MAX_AUDIO_CH) continue;

            float g_start = 1.0f, g_end = 1.0f;
            const bool unity_fade = (rt.fade_blocks_done >= rt.fade_blocks_total);
            if (!unity_fade) {
                float t0 = static_cast<float>(rt.fade_blocks_done) / static_cast<float>(rt.fade_blocks_total);
                float t1 = static_cast<float>(rt.fade_blocks_done + 1U) / static_cast<float>(rt.fade_blocks_total);
                g_start = 0.5f * (1.0f - std::cos(3.14159265f * t0));
                g_end   = 0.5f * (1.0f - std::cos(3.14159265f * t1));
                rt.fade_blocks_done++;
            }
            m.fade_permille = static_cast<uint16_t>(std::lrint(g_end * 1000.0f));

            for (uint32_t c = 0; c < ch_cnt; ++c) {
                uint32_t dst_ch = m.start_matrix_ch + c;
                if (dst_ch >= CHRONO_MAX_AUDIO_CH) break;
                const int32_t *src = &rt.asrc_out_planar[c * kBlockFrames];
                int32_t *sp_dst    = &split_pcm_planar[dst_ch * kBlockFrames];
                if (unity_fade) {
                    /* Bit-exact 24-bit integer pass-through once fade-in completed! */
                    std::memcpy(sp_dst, src, sizeof(int32_t) * kBlockFrames);
                    if (dst_ch < 64U) {
                        for (uint32_t i = 0; i < kBlockFrames; ++i) {
                            stage_work[dst_ch][i] = static_cast<float>(src[i]) * (1.0f / 8388608.0f);
                        }
                    }
                } else {
                    for (uint32_t i = 0; i < kBlockFrames; ++i) {
                        float a = g_start + (g_end - g_start) * (static_cast<float>(i) * (1.0f / static_cast<float>(kBlockFrames)));
                        float fv = static_cast<float>(src[i]) * (1.0f / 8388608.0f) * a;
                        if (!(fv == fv)) fv = 0.0f; /* NaN sanitizer */
                        if (dst_ch < 64U) stage_work[dst_ch][i] = fv;
                        sp_dst[i] = static_cast<int32_t>(std::lrintf(std::clamp(fv, -1.0f, 0.9999998f) * 8388607.0f));
                    }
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
        st.active_hw_devices     = cnt;
        st.uevent_hotplug_events = uevent_events();
        st.alsa_cap_channels     = total_capture_channels();
        st.alsa_play_channels    = max_playback_channels();
    }

private:
    uint16_t find_free_stage_block(uint8_t ch_cnt) const noexcept {
        uint16_t candidate = 16U;
        for (uint32_t i = 1U; i < CHRONO_MAX_HW_AUDIO_DEVS; ++i) {
            if (slots_[i].meta.present && slots_[i].meta.start_matrix_ch < CHRONO_MAX_AUDIO_CH) {
                uint16_t end_ch = static_cast<uint16_t>(slots_[i].meta.start_matrix_ch + slots_[i].meta.in_channels);
                if (end_ch > candidate) candidate = end_ch;
            }
        }
        if (candidate + ch_cnt > CHRONO_MAX_AUDIO_CH) candidate = 16U;
        return candidate;
    }

    int                   uevent_fd_            = -1;
    int                   master_card_idx_      = 0;
    uint32_t              default_req_channels_ = 16U;
    std::atomic<uint32_t> uevent_events_{0};
    ChronoHotplugPolicy   policy_ = CHRONO_AUTO_AIR_SMART_STAGE;
    HotplugDeviceRuntime  slots_[CHRONO_MAX_HW_AUDIO_DEVS]{};
    KnownDeviceEntry      known_[kMaxKnown]{};
    uint32_t              known_count_ = 0;
    bool                  known_dirty_ = false;
};

} /* namespace chrono::audio */
