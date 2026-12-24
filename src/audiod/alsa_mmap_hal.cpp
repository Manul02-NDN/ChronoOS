/*
 * ChronoOS Sovereign Direct ALSA Kernel MMAP HAL Implementation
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

inline void mask_set(struct snd_mask *m, unsigned int bit) {
    m->bits[bit / 32U] |= (1U << (bit % 32U));
}

inline void mask_any(struct snd_mask *m) {
    std::memset(m, 0xFF, sizeof(*m));
}

inline void interval_any(struct snd_interval *i) {
    i->min      = 0;
    i->max      = ~0U;
    i->openmin  = 0;
    i->openmax  = 0;
    i->integer  = 0;
    i->empty    = 0;
}

inline void interval_set_minmax(struct snd_interval *i, unsigned int mn, unsigned int mx) {
    i->min      = mn;
    i->max      = mx;
    i->openmin  = 0;
    i->openmax  = 0;
    i->integer  = 1;
    i->empty    = 0;
}

void hw_params_any(struct snd_pcm_hw_params *p) {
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

inline struct snd_mask *hw_mask(struct snd_pcm_hw_params *p, int param) {
    return &p->masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
}

inline struct snd_interval *hw_interval(struct snd_pcm_hw_params *p, int param) {
    return &p->intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

} /* namespace */

bool AlsaMmapHal::open_auto(uint32_t target_rate, uint32_t target_period) {
    close();
    FILE *f = std::fopen("/proc/asound/cards", "r");
    int first_card = -1;
    std::string first_name;
    int preferred_usb = -1;
    std::string preferred_usb_name;

    if (f) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            int idx = -1;
            char bracket[64]{};
            if (std::sscanf(line, " %d [%63[^]]]:", &idx, bracket) == 2 && idx >= 0) {
                std::string nm = bracket;
                while (!nm.empty() && (nm.back() == ' ' || nm.back() == '\t')) nm.pop_back();
                if (first_card < 0) {
                    first_card = idx;
                    first_name = nm;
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
        if (open_device(preferred_usb, 0, preferred_usb_name, target_rate, target_period)) return true;
    }
    if (first_card >= 0) {
        if (open_device(first_card, 0, first_name, target_rate, target_period)) return true;
    }
    return false;
}

bool AlsaMmapHal::open_device(int card, int dev, const std::string &name,
                              uint32_t target_rate, uint32_t target_period) {
    char path[64];
    std::snprintf(path, sizeof(path), "/dev/snd/pcmC%dD%dp", card, dev);
    int fd = ::open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    /* Try S32_LE first (native 24-in-32 bit for ALC897 / USB audio), fall back to S16_LE */
    bool ok = false;
    bool use_s32 = true;
    struct snd_pcm_hw_params hw{};
    for (int fmt_try = 0; fmt_try < 2; ++fmt_try) {
        use_s32 = (fmt_try == 0);
        hw_params_any(&hw);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS), SNDRV_PCM_ACCESS_MMAP_INTERLEAVED);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT),
                 use_s32 ? SNDRV_PCM_FORMAT_S32_LE : SNDRV_PCM_FORMAT_S16_LE);

        std::memset(hw_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT), 0, sizeof(struct snd_mask));
        mask_set(hw_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT), SNDRV_PCM_SUBFORMAT_STD);

        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_CHANNELS), 2, 2);
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_RATE), target_rate, target_rate);
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
                            target_period, std::max<uint32_t>(target_period * 4U, 256U));
        interval_set_minmax(hw_interval(&hw, SNDRV_PCM_HW_PARAM_PERIODS), 2, 4);

        if (::ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) == 0) {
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
    const uint32_t frame_bytes   = actual_ch * (use_s32 ? 4U : 2U);

    struct snd_pcm_sw_params sw{};
    sw.tstamp_mode      = SNDRV_PCM_TSTAMP_ENABLE;
    sw.period_step      = 1;
    sw.avail_min        = actual_period;
    sw.start_threshold  = actual_period * 2U;
    sw.stop_threshold   = actual_buf;
    sw.silence_threshold = 0;
    sw.silence_size     = 0;
    sw.boundary         = actual_buf;
    while (sw.boundary * 2ULL <= (1ULL << 60)) {
        sw.boundary *= 2ULL;
    }
    if (::ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) != 0) {
        ::close(fd);
        return false;
    }

    size_t map_len = static_cast<size_t>(actual_buf) * frame_bytes;
    void *mem = ::mmap(nullptr, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    std::memset(mem, 0, map_len);

    if (::ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) != 0) {
        ::munmap(mem, map_len);
        ::close(fd);
        return false;
    }

    fd_                 = fd;
    mmap_base_          = static_cast<uint8_t *>(mem);
    mmap_bytes_         = map_len;
    boundary_           = sw.boundary;
    appl_ptr_           = 0;
    hw_ptr_             = 0;
    started_            = false;
    info_.card_index    = card;
    info_.dev_index     = dev;
    info_.card_name     = name;
    info_.dev_path      = path;
    info_.sample_rate   = actual_rate;
    info_.channels      = actual_ch;
    info_.period_frames = actual_period;
    info_.buffer_frames = actual_buf;
    info_.format_s32    = use_s32;
    info_.mmap_active   = true;

    /* Pre-fill 2 silent periods and start DMA cleanly so hardware clock ticks continuously */
    appl_ptr_ = actual_period * 2U;
    sync_ptr(SNDRV_PCM_SYNC_PTR_APPL | SNDRV_PCM_SYNC_PTR_HWSYNC);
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
    sp.flags          = flags;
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
    std::memset(mmap_base_, 0, mmap_bytes_);
    if (::ioctl(fd_, SNDRV_PCM_IOCTL_PREPARE) != 0) return false;
    appl_ptr_ = info_.period_frames * 2U;
    sync_ptr(SNDRV_PCM_SYNC_PTR_APPL | SNDRV_PCM_SYNC_PTR_HWSYNC);
    started_ = (::ioctl(fd_, SNDRV_PCM_IOCTL_START) == 0);
    return started_;
}

bool AlsaMmapHal::wait_period(int timeout_ms) {
    if (fd_ < 0) return false;
    struct pollfd pfd{};
    pfd.fd     = fd_;
    pfd.events = POLLOUT | POLLERR | POLLNVAL;
    int rc = ::poll(&pfd, 1, timeout_ms);
    return rc > 0 && (pfd.revents & POLLOUT);
}

bool AlsaMmapHal::write_stereo_i24(const int32_t *left_24, const int32_t *right_24, uint32_t frames) {
    if (!is_open() || frames == 0) return false;
    if (!sync_ptr(SNDRV_PCM_SYNC_PTR_HWSYNC)) return false;

    if (state_ == SNDRV_PCM_STATE_XRUN || state_ == SNDRV_PCM_STATE_SUSPENDED) {
        if (!recover_xrun()) return false;
    }

    int64_t avail = static_cast<int64_t>(hw_ptr_) + static_cast<int64_t>(info_.buffer_frames)
                  - static_cast<int64_t>(appl_ptr_);
    if (avail < 0) avail += static_cast<int64_t>(boundary_);
    else if (avail >= static_cast<int64_t>(boundary_)) avail -= static_cast<int64_t>(boundary_);

    if (avail < static_cast<int64_t>(frames)) {
        /* Buffer full: smoothly advance without stalling the 1 ms RT loop */
        return true;
    }

    const uint32_t buf_sz = info_.buffer_frames;
    uint32_t pos = static_cast<uint32_t>(appl_ptr_ % buf_sz);

    if (info_.format_s32) {
        auto *dst = reinterpret_cast<int32_t *>(mmap_base_);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t idx = (pos + i) % buf_sz;
            dst[idx * 2U + 0U] = left_24[i] << 8;  /* 24-bit signed -> S32_LE MSB-aligned */
            dst[idx * 2U + 1U] = right_24[i] << 8;
        }
    } else {
        auto *dst = reinterpret_cast<int16_t *>(mmap_base_);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t idx = (pos + i) % buf_sz;
            dst[idx * 2U + 0U] = static_cast<int16_t>(left_24[i] >> 8);
            dst[idx * 2U + 1U] = static_cast<int16_t>(right_24[i] >> 8);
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

bool AlsaMmapHal::write_multichannel_i24(const int32_t *const *ch_ptrs, uint32_t num_ch, uint32_t frames) {
    if (!is_open() || !ch_ptrs || frames == 0 || num_ch == 0) return false;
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

    if (info_.format_s32) {
        auto *dst = reinterpret_cast<int32_t *>(mmap_base_);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
            for (uint32_t c = 0; c < copy_c; ++c) {
                dst[base + c] = ch_ptrs[c] ? (ch_ptrs[c][i] << 8) : 0;
            }
            for (uint32_t c = copy_c; c < hw_ch; ++c) dst[base + c] = 0;
        }
    } else {
        auto *dst = reinterpret_cast<int16_t *>(mmap_base_);
        for (uint32_t i = 0; i < frames; ++i) {
            const uint32_t base = ((pos + i) % buf_sz) * hw_ch;
            for (uint32_t c = 0; c < copy_c; ++c) {
                dst[base + c] = ch_ptrs[c] ? static_cast<int16_t>(ch_ptrs[c][i] >> 8) : 0;
            }
            for (uint32_t c = copy_c; c < hw_ch; ++c) dst[base + c] = 0;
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

} /* namespace chrono::audio */
