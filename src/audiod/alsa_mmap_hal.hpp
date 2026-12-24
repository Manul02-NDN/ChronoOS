/*
 * ChronoOS Sovereign Direct ALSA Kernel MMAP HAL (0 LGPL libasound dependencies!)
 * Communicates directly across the Linux kernel syscall boundary (<sound/asound.h> ioctl + mmap)
 * for zero-copy hardware PCM clocking on onboard ALC897 (hw:0,0) and attached USB/PCIe audio consoles.
 */
#ifndef CHRONO_ALSA_MMAP_HAL_HPP
#define CHRONO_ALSA_MMAP_HAL_HPP

#include <atomic>
#include <cstdint>
#include <string>

namespace chrono::audio {

struct AlsaDeviceInfo {
    int         card_index = -1;
    int         dev_index  = 0;
    std::string card_name;
    std::string dev_path;
    uint32_t    sample_rate = 48000;
    uint32_t    channels    = 2;
    uint32_t    period_frames = 48;
    uint32_t    buffer_frames = 192;
    bool        format_s32    = true;
    bool        mmap_active   = false;
};

class AlsaMmapHal {
public:
    AlsaMmapHal() = default;
    ~AlsaMmapHal() { close(); }

    AlsaMmapHal(const AlsaMmapHal &) = delete;
    AlsaMmapHal &operator=(const AlsaMmapHal &) = delete;

    /* Auto-discovers /proc/asound/cards (prefers external USB/PCIe console, falls back to hw:0,0 ALC897)
     * and configures SNDRV_PCM_ACCESS_MMAP_INTERLEAVED @ 48 kHz. */
    bool open_auto(uint32_t target_rate = 48000, uint32_t target_period = 48);
    void close();

    /* Non-blocking / poll-paced write of one stereo frame block into the kernel ALSA MMAP DMA ring.
     * Zero heap allocations; safe on Hard-RT SCHED_FIFO threads.
     * Returns true if hardware DMA consumed frames, false on fallback/error. */
    bool write_stereo_i24(const int32_t *left_24, const int32_t *right_24, uint32_t frames);

    /* Multi-channel discrete playback (2..64 channels) directly into kernel ALSA MMAP DMA ring. */
    bool write_multichannel_i24(const int32_t *const *ch_ptrs, uint32_t num_ch, uint32_t frames);

    /* Wait until at least one hardware period is available (for ALSA-clocked master mode). */
    bool wait_period(int timeout_ms = 5);

    bool                  is_open() const noexcept { return fd_ >= 0 && mmap_base_ != nullptr; }
    const AlsaDeviceInfo &info() const noexcept { return info_; }
    uint32_t              xruns() const noexcept { return xruns_.load(std::memory_order_relaxed); }

private:
    bool open_device(int card, int dev, const std::string &name, uint32_t target_rate, uint32_t target_period);
    bool sync_ptr(uint32_t flags);
    bool recover_xrun();

    int            fd_         = -1;
    uint8_t       *mmap_base_  = nullptr;
    size_t         mmap_bytes_ = 0;
    uint64_t       boundary_   = 0;
    uint64_t       appl_ptr_   = 0;
    uint64_t       hw_ptr_     = 0;
    uint32_t       state_      = 0;
    bool           started_    = false;
    AlsaDeviceInfo info_{};
    std::atomic<uint32_t> xruns_{0};
};

} /* namespace chrono::audio */

#endif /* CHRONO_ALSA_MMAP_HAL_HPP */
