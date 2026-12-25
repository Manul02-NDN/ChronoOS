/*
 * ChronoOS Sovereign Direct ALSA Kernel MMAP HAL Implementation (1..64 ch Duplex)
 * Clean-Room C++20 over <sound/asound.h> ioctl + mmap (0 LGPL/GPL userspace libraries).
 */
#include "alsa_mmap_hal.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sound/asound.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace chrono::audio {

namespace {

inline void mask_set(struct snd_mask *m, unsigned int bit) noexcept {
    m->bits[bit / 32U] |= (1U << (bit % 32U));
}

inline void mask_any(struct snd_mask *m) noexcept {
    std::memset(m, 0xFF, sizeof(*m));
}

inline void interval_any(struct snd_interval *i) noexcept {
    i->min     = 0;
    i->max     = ~0U;
    i->openmin = 0;
    i->openmax = 0;
    i->integer = 0;
    i->empty   = 0;
}

inline void interval_set_minmax(struct snd_interval *i, unsigned int mn, unsigned int mx) noexcept {
    i->min     = mn;
    i->max     = mx;
    i->openmin = 0;
    i->openmax = 0;
    i->integer = 1;
    i->empty   = 0;
}

void hw_params_any(struct snd_pcm_hw_params *p) noexcept {
    std::memset(p, 0, sizeof(*p));
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_MASK; k <= SNDRV_PCM_HW_PARAM_LAST_MASK; ++k) {
        mask_any(&p->masks[k - SNDRV_PCM_HW_PARAM_FIRST_MASK]);
    }
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; k <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; ++k) {
        interval_any(&p->intervals[k - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL]);
    }
    p->rmask = ~0U;
    p->cmask = 0;
    p->info  = ~0U;
}

inline struct snd_mask *hw_mask(struct snd_pcm_hw_params *p, int param) noexcept {
    return &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
}

inline struct snd_interval *hw_interval(struct snd_pcm_hw_params *p, int param) noexcept {
    return &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

inline int32_t clamp_i24(int32_t v) noexcept {
    if (v >  8388607) return  8388607;
    if (v < -8388608) return -8388608;
    return v;
}

struct FmtCandidate {
    unsigned int  alsa_fmt;
    AlsaSampleFmt hal_fmt;
    uint32_t      bps;
};

constexpr FmtCandidate kFmtCandidates[4] = {
    {SNDRV_PCM_FORMAT_S32_LE,  AlsaSampleFmt::S32_LE,  4U},
    {SNDRV_PCM_FORMAT_S24_LE,  AlsaSampleFmt::S24_LE,  4U},
    {SNDRV_PCM_FORMAT_S24_3LE, AlsaSampleFmt::S24_3LE, 3U},
    {SNDRV_PCM_FORMAT_S16_LE,  AlsaSampleFmt::S16_LE,  2U},
};

} /* namespace */

bool AlsaMmapHal::open_auto(uint32_t target_rate, uint32_t target_period, uint32_t requested_channels) {
    close();
    FILE *f = std::fopen("/proc/asound/cards", "r");
    int first_hw_card = -1;
    std::string first_hw_name;
    int preferred_usb = -1;
    std::string preferred_usb_name;
    int loopback_card = -1;
    std::string loopback_name;

    if (f) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            int idx = -1;
            char bracket[64]{};
            if (std::sscanf(line, " %d [%63[^]]]:", &idx, bracket) == 2 && idx >= 0) {
                std::string nm = bracket;
                while (!nm.empty() && (nm.back() == ' ' || nm.back() == '\t')) nm.pop_back();
                if (nm == "Loopback") {
                    if (loopback_card < 0) {
                        loopback_card = idx;
                        loopback_name = nm;
                    }
                    continue; /* Keep Loopback free for secondary multi-channel hotplug / duplex cable! */
                }
                if (first_hw_card < 0) {
                    first_hw_card = idx;
                    first_hw_name = nm;
                }
                if (nm != "PCH" && nm != "NVidia" && preferred_usb < 0) {
                    preferred_usb      = idx;
                    preferred_usb_name = nm;
                }
            }
        }
        std::fclose(f);
    }

    if (preferred_usb >= 0) {
        if (open_card(preferred_usb, 0, preferred_usb_name, AlsaStreamDir::Playback,
                      target_rate, target_period, requested_channels)) {
            return true;
        }
    }
    if (first_hw_card >= 0) {
        if (open_card(first_hw_card, 0, first_hw_name, AlsaStreamDir::Playback,
                      target_rate, target_period, requested_channels)) {
            return true;
        }
    }
    if (loopback_card >= 0) {
        if (open_card(loopback_card, 0, loopback_name, AlsaStreamDir::Playback,
                      target_rate, target_period, requested_channels)) {
            return true;
        }
    }
    return false;
}

bool AlsaMmapHal::open_card(int card, int dev, const std::string &name, AlsaStreamDir dir,
                            uint32_t target_rate, uint32_t target_period, uint32_t requested_channels) {
    close();
    char path[64];
    std::snprintf(path, sizeof(path), "/dev/snd/pcmC%dD%d%c",
                  card, dev, (dir == AlsaStreamDir::Capture) ? 'c' : 'p');
    int fd = ::open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    /* 1. Query exact hardware channel & rate bounds via SNDRV_PCM_IOCTL_HW_REFINE (1..64 ch) */
    uint32_t hw_min_ch = (dir == AlsaStreamDir::Capture) ? 1U : 2U;
    uint32_t hw_max_ch = 64U;
    {
        struct snd_pcm_hw_params ref{};
        hw_params_any(&ref);
        std::memset(hw_mask(&ref, SNDRV_PCM_HW_PARAM_ACCESS), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&ref, SNDRV_PCM_HW_PARAM_ACCESS), SNDRV_PCM_ACCESS_MMAP_INTERLEAVED);
        interval_set_minmax(hw_interval(&ref, SNDRV_PCM_HW_PARAM_CHANNELS), 1U, 64U);
        if (::ioctl(fd, SNDRV_PCM_IOCTL_HW_REFINE, &ref) == 0) {
            hw_min_ch = std::max<uint32_t>(1U, hw_interval(&ref, SNDRV_PCM_HW_PARAM_CHANNELS)->min);
            hw_max_ch = std::min<uint32_t>(64U, hw_interval(&ref, SNDRV_PCM_HW_PARAM_CHANNELS)->max);
            if (hw_max_ch < hw_min_ch) hw_max_ch = hw_min_ch;
        }
    }

    const uint32_t want_ch = std::clamp<uint32_t>(requested_channels ? requested_channels : 2U, hw_min_ch, hw_max_ch);

    /* 2. Negotiate HW_PARAMS across S32_LE -> S24_LE -> S24_3LE -> S16_LE */
    bool ok = false;
    FmtCandidate chosen_fmt = kFmtCandidates[0];
    struct snd_pcm_hw_params hw{};

    for (const auto &cand : kFmtCandidates) {
        hw_params_any(&hw);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS), SNDRV_PCM_ACCESS_MMAP_INTERLEAVED);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT), cand.alsa_fmt);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT), SNDRV_PCM_SUBFORMAT_STD);

        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_CHANNELS), want_ch, want_ch);
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_RATE), target_rate, target_rate);
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
                            target_period, std::max<uint32_t>(target_period * 8U, 256U));
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_PERIODS), 2U, 8U);

        if (::ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) == 0) {
            chosen_fmt = cand;
            ok = true;
            break;
        }
    }
    if (!ok) {
        ::close(fd);
        return false;
    }

    const uint32_t actual_rate   = hw_interval(&hw, SNDRV_PCM_HW_PARAM_RATE)->min;
    const uint32_t actual_ch     = hw_interval(&hw, SNDRV_PCM_HW_PARAM_CHANNELS)->min;
    const uint32_t actual_period = hw_interval(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    const uint32_t actual_buf    = hw_interval(&hw, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    const uint32_t frame_bytes   = actual_ch * chosen_fmt.bps;

    struct snd_pcm_sw_params sw{};
    sw.tstamp_mode       = SNDRV_PCM_TSTAMP_ENABLE;
    sw.period_step       = 1;
    sw.avail_min         = actual_period;
    sw.start_threshold   = (dir == AlsaStreamDir::Playback) ? (actual_period * 2U) : 1U;
    sw.stop_threshold    = actual_buf;
    sw.silence_threshold = 0;
    sw.silence_size      = 0;
    sw.boundary          = actual_buf;
    while (sw.boundary * 2ULL <= (1ULL << 60)) {
        sw.boundary *= 2ULL;
    }
    if (::ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) != 0) {
        ::close(fd);
        return false;
    }

    const size_t map_len = static_cast<size_t>(actual_buf) * frame_bytes;
    const int prot = (dir == AlsaStreamDir::Capture) ? PROT_READ : (PROT_READ | PROT_WRITE);
    void *mem = ::mmap(nullptr, map_len, prot, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED && dir == AlsaStreamDir::Capture) {
        mem = ::mmap(nullptr, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    if (mem == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    if (dir == AlsaStreamDir::Playback) {
        std::memset(mem, 0, map_len);
    }

    if (::ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) != 0) {
        ::munmap(mem, map_len);
        ::close(fd);
        return false;
    }

    fd_                    = fd;
    mmap_base_             = static_cast<uint8_t *>(mem);
    mmap_bytes_            = map_len;
    boundary_              = sw.boundary;
    appl_ptr_              = 0;
    hw_ptr_                = 0;
    started_               = false;
    xruns_.store(0U, std::memory_order_relaxed);
    info_.card_index       = card;
    info_.dev_index        = dev;
    info_.dir              = dir;
    info_.sample_fmt       = chosen_fmt.hal_fmt;
    info_.bytes_per_sample = chosen_fmt.bps;
    info_.card_name        = name;
    info_.dev_path         = path;
    info_.sample_rate      = actual_rate;
    info_.channels         = actual_ch;
    info_.hw_min_channels  = hw_min_ch;
    info_.hw_max_channels  = hw_max_ch;
    info_.period_frames    = actual_period;
    info_.buffer_frames    = actual_buf;
    info_.format_s32       = (chosen_fmt.hal_fmt == AlsaSampleFmt::S32_LE);
    info_.mmap_active      = true;

    if (dir == AlsaStreamDir::Playback) {
        /* Pre-fill 2 silent periods and start DMA cleanly so hardware clock ticks continuously */
        appl_ptr_ = std::min<uint64_t>(actual_period * 2U, actual_buf);
        sync_ptr(SNDRV_PCM_SYNC_PTR_APPL | SNDRV_PCM_SYNC_PTR_HWSYNC);
    } else {
        appl_ptr_ = 0;
        sync_ptr(SNDRV_PCM_SYNC_PTR_APPL | SNDRV_PCM_SYNC_PTR_HWSYNC);
    }
    if (::ioctl(fd_, SNDRV_PCM_IOCTL_START) == 0) {
        started_ = true;
    }
    return true;
}

void AlsaMmapHal::close() {
    if (fd_ >= 0) {
        (void)::ioctl(fd_, SNDRV_PCM_IOCTL_DROP);
    }
    if (mmap_base_ != nullptr) {
        ::munmap(mmap_base_, mmap_bytes_);
        mmap_base_  = nullptr;
        mmap_bytes_ = 0;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    started_ = false;
    info_.mmap_active = false;
}

bool AlsaMmapHal::sync_ptr(uint32_t flags) {
    if (fd_ < 0) return false;
    struct snd_pcm_sync_ptr sp{};
    sp.flags               = flags;
    sp.c.control.appl_ptr  = appl_ptr_;
    sp.c.control.avail_min = info_.period_frames;
    if (::ioctl(fd_, SNDRV_PCM_IOCTL_SYNC_PTR, &sp) != 0) {
        return false;
    }
    hw_ptr_ = sp.s.status.hw_ptr;
    state_  = sp.s.status.state;
    return true;
}

bool AlsaMmapHal::recover_xrun() {
    xruns_.fetch_add(1U, std::memory_order_relaxed);
    if (info_.dir == AlsaStreamDir::Playback && mmap_base_ != nullptr) {
        std::memset(mmap_base_, 0, mmap_bytes_);
    }
    if (::ioctl(fd_, SNDRV_PCM_IOCTL_PREPARE) != 0) return false;
    appl_ptr_ = (info_.dir == AlsaStreamDir::Playback)
                    ? std::min<uint64_t>(info_.period_frames * 2U, info_.buffer_frames)
                    : 0ULL;
    sync_ptr(SNDRV_PCM_SYNC_PTR_APPL | SNDRV_PCM_SYNC_PTR_HWSYNC);
    started_ = (::ioctl(fd_, SNDRV_PCM_IOCTL_START) == 0);
    return started_;
}

bool AlsaMmapHal::wait_period(int timeout_ms) {
    if (fd_ < 0) return false;
    struct pollfd pfd{};
    pfd.fd     = fd_;
    const short want = (info_.dir == AlsaStreamDir::Capture) ? POLLIN : POLLOUT;
    pfd.events = static_cast<short>(want | POLLERR | POLLNVAL);
    int rc = ::poll(&pfd, 1, timeout_ms);
    return rc > 0 && ((pfd.revents & want) != 0);
}

bool AlsaMmapHal::write_stereo_i24(const int32_t *left_24, const int32_t *right_24, uint32_t frames) {
    const int32_t *ptrs[2] = {left_24, right_24};
    return write_multichannel_i24(ptrs, 2U, frames);
}

bool AlsaMmapHal::write_multichannel_i24(const int32_t *const *ch_ptrs, uint32_t num_ch, uint32_t frames) {
    if (!is_open() || info_.dir != AlsaStreamDir::Playback || !ch_ptrs || frames == 0 || num_ch == 0) return false;
    if (!sync_ptr(SNDRV_PCM_SYNC_PTR_HWSYNC)) return false;

    if (state_ == SNDRV_PCM_STATE_XRUN || state_ == SNDRV_PCM_STATE_SUSPENDED) {
        if (!recover_xrun()) return false;
    }

    int64_t avail = static_cast<int64_t>(hw_ptr_) + static_cast<int64_t>(info_.buffer_frames)
                  - static_cast<int64_t>(appl_ptr_);
    if (avail < 0) avail += static_cast<int64_t>(boundary_);
    else if (avail >= static_cast<int64_t>(boundary_)) avail -= static_cast<int64_t>(boundary_);
    if (avail < static_cast<int64_t>(frames)) return true;

    const uint32_t hw_ch  = info_.channels > 0 ? info_.channels : 2U;
    const uint32_t copy_c = (num_ch < hw_ch) ? num_ch : hw_ch;
    const uint32_t buf_sz = info_.buffer_frames;
    const uint32_t pos    = static_cast<uint32_t>(appl_ptr_ % buf_sz);

    switch (info_.sample_fmt) {
        case AlsaSampleFmt::S32_LE: {
            auto *dst = reinterpret_cast<int32_t *>(mmap_base_);
            for (uint32_t i = 0; i < frames; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const int32_t s = ch_ptrs[c] ? clamp_i24(ch_ptrs[c][i]) : 0;
                    dst[base + c] = static_cast<int32_t>(static_cast<uint32_t>(s) << 8);
                }
                for (uint32_t c = copy_c; c < hw_ch; ++c) dst[base + c] = 0;
            }
            break;
        }
        case AlsaSampleFmt::S24_LE: {
            auto *dst = reinterpret_cast<int32_t *>(mmap_base_);
            for (uint32_t i = 0; i < frames; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const int32_t s = ch_ptrs[c] ? clamp_i24(ch_ptrs[c][i]) : 0;
                    dst[base + c] = static_cast<int32_t>(static_cast<uint32_t>(s) & 0x00FFFFFFU);
                }
                for (uint32_t c = copy_c; c < hw_ch; ++c) dst[base + c] = 0;
            }
            break;
        }
        case AlsaSampleFmt::S24_3LE: {
            for (uint32_t i = 0; i < frames; ++i) {
                uint8_t *row = mmap_base_ + static_cast<size_t>((pos + i) % buf_sz) * hw_ch * 3U;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const uint32_t u = static_cast<uint32_t>(ch_ptrs[c] ? clamp_i24(ch_ptrs[c][i]) : 0);
                    row[c * 3U + 0U] = static_cast<uint8_t>(u & 0xFFU);
                    row[c * 3U + 1U] = static_cast<uint8_t>((u >> 8) & 0xFFU);
                    row[c * 3U + 2U] = static_cast<uint8_t>((u >> 16) & 0xFFU);
                }
                if (copy_c < hw_ch) {
                    std::memset(row + copy_c * 3U, 0, (hw_ch - copy_c) * 3U);
                }
            }
            break;
        }
        case AlsaSampleFmt::S16_LE: {
            auto *dst = reinterpret_cast<int16_t *>(mmap_base_);
            for (uint32_t i = 0; i < frames; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const int32_t s = ch_ptrs[c] ? clamp_i24(ch_ptrs[c][i]) : 0;
                    dst[base + c] = static_cast<int16_t>(s >> 8);
                }
                for (uint32_t c = copy_c; c < hw_ch; ++c) dst[base + c] = 0;
            }
            break;
        }
    }

    appl_ptr_ += frames;
    if (appl_ptr_ >= boundary_) appl_ptr_ -= boundary_;
    sync_ptr(SNDRV_PCM_SYNC_PTR_APPL);

    if (!started_ && state_ == SNDRV_PCM_STATE_PREPARED) {
        started_ = (::ioctl(fd_, SNDRV_PCM_IOCTL_START) == 0);
    }
    return true;
}

uint32_t AlsaMmapHal::read_capture_i24(int32_t *planar_dst, uint32_t max_ch, uint32_t max_frames, uint32_t planar_stride) {
    if (!is_open() || info_.dir != AlsaStreamDir::Capture || !planar_dst || max_ch == 0 || max_frames == 0) {
        return 0U;
    }
    if (!started_) {
        started_ = (::ioctl(fd_, SNDRV_PCM_IOCTL_START) == 0);
    }
    if (!sync_ptr(SNDRV_PCM_SYNC_PTR_HWSYNC)) return 0U;

    if (state_ == SNDRV_PCM_STATE_XRUN || state_ == SNDRV_PCM_STATE_SUSPENDED) {
        (void)recover_xrun();
        return 0U;
    }

    int64_t avail = static_cast<int64_t>(hw_ptr_) - static_cast<int64_t>(appl_ptr_);
    if (avail < 0) avail += static_cast<int64_t>(boundary_);
    else if (avail >= static_cast<int64_t>(boundary_)) avail -= static_cast<int64_t>(boundary_);

    if (avail <= 0) return 0U;
    if (avail > static_cast<int64_t>(info_.buffer_frames)) {
        (void)recover_xrun();
        return 0U;
    }

    const uint32_t to_read = std::min<uint32_t>(static_cast<uint32_t>(avail), max_frames);
    const uint32_t hw_ch   = info_.channels > 0 ? info_.channels : 1U;
    const uint32_t copy_c  = std::min<uint32_t>(max_ch, hw_ch);
    const uint32_t buf_sz  = info_.buffer_frames;
    const uint32_t pos     = static_cast<uint32_t>(appl_ptr_ % buf_sz);

    switch (info_.sample_fmt) {
        case AlsaSampleFmt::S32_LE: {
            const auto *src = reinterpret_cast<const int32_t *>(mmap_base_);
            for (uint32_t i = 0; i < to_read; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    planar_dst[c * planar_stride + i] = src[base + c] >> 8;
                }
            }
            break;
        }
        case AlsaSampleFmt::S24_LE: {
            const auto *src = reinterpret_cast<const int32_t *>(mmap_base_);
            for (uint32_t i = 0; i < to_read; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const int32_t s = static_cast<int32_t>(static_cast<uint32_t>(src[base + c]) << 8) >> 8;
                    planar_dst[c * planar_stride + i] = s;
                }
            }
            break;
        }
        case AlsaSampleFmt::S24_3LE: {
            for (uint32_t i = 0; i < to_read; ++i) {
                const uint8_t *row = mmap_base_ + static_cast<size_t>((pos + i) % buf_sz) * hw_ch * 3U;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    const uint32_t u = static_cast<uint32_t>(row[c * 3U + 0U]) |
                                       (static_cast<uint32_t>(row[c * 3U + 1U]) << 8) |
                                       (static_cast<uint32_t>(row[c * 3U + 2U]) << 16);
                    planar_dst[c * planar_stride + i] = static_cast<int32_t>(u << 8) >> 8;
                }
            }
            break;
        }
        case AlsaSampleFmt::S16_LE: {
            const auto *src = reinterpret_cast<const int16_t *>(mmap_base_);
            for (uint32_t i = 0; i < to_read; ++i) {
                const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
                for (uint32_t c = 0; c < copy_c; ++c) {
                    planar_dst[c * planar_stride + i] = static_cast<int32_t>(src[base + c]) << 8;
                }
            }
            break;
        }
    }
    for (uint32_t c = copy_c; c < max_ch; ++c) {
        std::memset(&planar_dst[c * planar_stride], 0, sizeof(int32_t) * to_read);
    }

    appl_ptr_ += to_read;
    if (appl_ptr_ >= boundary_) appl_ptr_ -= boundary_;
    sync_ptr(SNDRV_PCM_SYNC_PTR_APPL);
    return to_read;
}

} /* namespace chrono::audio */
