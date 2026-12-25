/*
 * ChronoOS Sovereign Direct ALSA Kernel MMAP HAL (0 LGPL libasound dependencies!)
 * Communicates directly across the Linux kernel syscall boundary (<sound/asound.h> ioctl + mmap)
 * for zero-copy full-duplex (Capture 1..64 ch + Playback 2..64 ch) hardware PCM DMA on onboard
 * ALC897 (hw:0,0), kernel Loopback (hw:1,0/1), and attached USB/PCIe UAC2 audio consoles.
 */
#ifndef CHRONO_ALSA_MMAP_HAL_HPP
#define CHRONO_ALSA_MMAP_HAL_HPP

#include <atomic>
#include <cstdint>
#include <string>

namespace chrono::audio {

enum class AlsaStreamDir : uint8_t {
    Playback = 0,
    Capture  = 1
};

enum class AlsaSampleFmt : uint8_t {
    S32_LE   = 0, /* 24-in-32 MSB-aligned (4 bytes/sample) */
    S24_LE   = 1, /* 24-in-32 LSB-aligned (4 bytes/sample) */
    S24_3LE  = 2, /* Packed 24-bit (3 bytes/sample) */
    S16_LE   = 3  /* Signed 16-bit (2 bytes/sample) */
};

struct AlsaDeviceInfo {
    int           card_index       = -1;
    int           dev_index        = 0;
    AlsaStreamDir dir              = AlsaStreamDir::Playback;
    AlsaSampleFmt sample_fmt       = AlsaSampleFmt::S32_LE;
    uint32_t      bytes_per_sample = 4;
    std::string   card_name;
    std::string   dev_path;
    uint32_t      sample_rate      = 48000;
    uint32_t      channels         = 2;
    uint32_t      hw_min_channels  = 1;
    uint32_t      hw_max_channels  = 2;
    uint32_t      period_frames    = 48;
    uint32_t      buffer_frames    = 192;
    bool          format_s32       = true;
    bool          mmap_active      = false;
};

class AlsaMmapHal {
public:
    AlsaMmapHal() = default;
    ~AlsaMmapHal() { close(); }

    AlsaMmapHal(const AlsaMmapHal &) = delete;
    AlsaMmapHal &operator=(const AlsaMmapHal &) = delete;

    /* Auto-discovers /proc/asound/cards for primary Stage Master Clock playback (prefers physical USB/PCIe over Loopback) */
    bool open_auto(uint32_t target_rate = 48000, uint32_t target_period = 48, uint32_t requested_channels = 64);

    /* Opens a specific card/device for Playback (2..64 ch) or Capture (1..64 ch) using HW_REFINE + MMAP_INTERLEAVED */
    bool open_card(int card, int dev, const std::string &name, AlsaStreamDir dir,
                   uint32_t target_rate = 48000, uint32_t target_period = 48, uint32_t requested_channels = 16);

    void close();

    /* Non-blocking stereo playback write (24-bit signed in int32_t). Zero heap allocations. */
    bool write_stereo_i24(const int32_t *left_24, const int32_t *right_24, uint32_t frames);

    /* Non-blocking discrete multi-channel playback write (1..64 channels) directly into kernel ALSA MMAP DMA ring. */
    bool write_multichannel_i24(const int32_t *const *ch_ptrs, uint32_t num_ch, uint32_t frames);

    /* Non-blocking multi-channel capture read (1..64 channels) directly from kernel ALSA MMAP DMA ring.
     * De-interleaves up to `max_frames` into `planar_dst[c * planar_stride + i]` and returns frames read (0..max_frames). */
    uint32_t read_capture_i24(int32_t *planar_dst, uint32_t max_ch, uint32_t max_frames, uint32_t planar_stride);

    /* Wait until at least one hardware period is available. */
    bool wait_period(int timeout_ms = 5);

    bool                  is_open() const noexcept { return fd_ >= 0 && mmap_base_ != nullptr; }
    const AlsaDeviceInfo &info() const noexcept { return info_; }
    uint32_t              xruns() const noexcept { return xruns_.load(std::memory_order_relaxed); }

private:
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
