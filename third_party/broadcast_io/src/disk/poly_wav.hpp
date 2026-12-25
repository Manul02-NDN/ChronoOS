/*
 * RF64 / BW64 multichannel ("Poly-WAV") recorder file: one interleaved file for all recorded tracks.
 *
 *   RF64 <0xFFFFFFFF> WAVE
 *   ds64 (riffSize, dataSize, sampleCount: 64-bit; table length 0)
 *   fmt  WAVE_FORMAT_EXTENSIBLE, PCM 24 or 32-bit, N channels, channel mask 0
 *   bext v1 (description, originator, date / time, time reference = first sample's session position)
 *   trkm BroadcastDAW channel map: uint16 count, then one uint16 per channel = source (1..256 track, 0x8001 PGM L,
 *        0x8002 PGM R, 0x8003 Clean L, 0x8004 Clean R)
 *   JUNK pad so that the sample data starts at a 4096-byte boundary
 *   data <0xFFFFFFFF>
 *
 * The sample stream is written in whole blocks (4 MiB by default) at block-aligned file offsets. The file is
 * extended ahead of the writes (macOS fcntl F_PREALLOCATE, Windows SetFileInformationByHandle FileAllocationInfo),
 * so the file system allocates in large runs instead of per write. Sizes are patched in place on close.
 * Own code on POSIX / Win32 file APIs. Not real-time: the disk thread (and the mirror thread) call it.
 */
#ifndef DAW_POLY_WAV_HPP
#define DAW_POLY_WAV_HPP

#include "wav.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace daw::disk {

constexpr uint16_t kMapPgmL = 0x8001u, kMapPgmR = 0x8002u, kMapCleanL = 0x8003u, kMapCleanR = 0x8004u;

/* raw OS file: sequential writes, preallocation, positioned header patches */
class RawFile {
public:
    ~RawFile() { close(); }
    bool create(const std::string &path);
    bool write_at(uint64_t off, const void *p, size_t n);
    bool preallocate(uint64_t total_bytes); /* best effort; true if the OS accepted it */
    bool make_sparse();                     /* tests: holes read as zeros without being written */
    bool close();
    bool is_open() const;

private:
#if defined(_WIN32)
    void *h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

struct PolyFormat {
    uint32_t sample_rate = 48000u;
    uint16_t bits = 24u;            /* 24 | 32 */
    std::vector<uint16_t> map;      /* channel -> source (see trkm) */
    BextInfo bext;
};

/* builds the header; data_offset = where the sample bytes start (4096-aligned) */
std::vector<uint8_t> poly_header(const PolyFormat &f, uint64_t &data_offset);

class PolyWavWriter {
public:
    static constexpr size_t kDefaultBlock = 4u << 20;
    ~PolyWavWriter() { close(); }
    bool open(const std::string &path, const PolyFormat &f, size_t block_bytes = kDefaultBlock, uint64_t prealloc_step = 256ull << 20);
    /* interleaved frames (channels() values per frame, 24-bit in int32) */
    bool write_frames(const int32_t *interleaved, uint32_t frames);
    /* already-encoded bytes (the mirror writes the primary's blocks) */
    bool write_encoded(const uint8_t *p, size_t n);
    bool close();
    bool is_open() const { return file_.is_open(); }
    uint16_t channels() const { return static_cast<uint16_t>(fmt_.map.size()); }
    uint32_t frame_bytes() const { return static_cast<uint32_t>(fmt_.map.size()) * (fmt_.bits == 32u ? 4u : 3u); }
    uint64_t frames() const { return frame_bytes() != 0u ? data_bytes_ / frame_bytes() : 0u; }
    uint64_t data_bytes() const { return data_bytes_; }
    int64_t max_block_ns() const { return max_block_ns_; }
    uint64_t blocks() const { return blocks_; }
    bool failed() const { return failed_; }
    /* called with every full block written (the mirror) */
    void set_block_sink(std::function<void(const uint8_t *, size_t)> f) { sink_ = std::move(f); }
    /* tests: skip ahead by `frames` without writing them (sparse hole) to exercise > 4 GiB sizes */
    bool test_skip_frames(uint64_t frames);

private:
    bool flush_block(bool final_tail);
    RawFile file_;
    PolyFormat fmt_;
    uint64_t data_off_ = 0u, data_bytes_ = 0u, file_pos_ = 0u, allocated_ = 0u, prealloc_step_ = 0u;
    std::vector<uint8_t> blk_;
    size_t blk_fill_ = 0u, block_ = kDefaultBlock;
    int64_t max_block_ns_ = 0;
    uint64_t blocks_ = 0u;
    bool failed_ = false;
    std::function<void(const uint8_t *, size_t)> sink_;
};

/*
 * Dual-Drive Mirror: a second copy of the file written by its own thread from a queue of block copies. The primary
 * never waits for it: when the queue is full the mirror drops the block and is marked degraded.
 */
class PolyMirror {
public:
    ~PolyMirror() { stop(); }
    bool start(const std::string &path, const PolyFormat &f, size_t block_bytes, uint32_t queue_blocks = 16u);
    void push(const uint8_t *p, size_t n); /* primary thread */
    void stop();                           /* drains the queue, closes the file */
    bool active() const { return th_.joinable(); }
    bool degraded() const { return degraded_.load(); }
    uint64_t written_blocks() const { return written_.load(); }
    uint64_t dropped_blocks() const { return dropped_.load(); }
    int64_t max_block_ns() const { return max_ns_.load(); }

private:
    void run();
    PolyWavWriter w_;
    std::vector<std::vector<uint8_t>> q_;
    std::vector<size_t> qn_;
    std::atomic<uint64_t> head_{0u}, tail_{0u}, written_{0u}, dropped_{0u};
    std::atomic<int64_t> max_ns_{0};
    std::atomic<bool> degraded_{false}, quit_{false};
    std::mutex m_;
    std::condition_variable cv_;
    std::thread th_;
};

/* multichannel reader for Poly-WAV (and any WAV): channel map from trkm (identity if absent) */
class PolyWavReader {
public:
    bool open(const std::string &path) {
        if (!r_.open(path)) return false;
        map_ = r_.track_map();
        if (map_.size() != r_.channels()) { map_.clear(); for (uint16_t c = 0; c < r_.channels(); ++c) map_.push_back(static_cast<uint16_t>(c + 1u)); }
        time_ref_ = r_.time_reference();
        return true;
    }
    void close() { r_.close(); }
    bool is_open() const { return r_.is_open(); }
    uint16_t channels() const { return r_.channels(); }
    uint32_t sample_rate() const { return r_.sample_rate(); }
    uint64_t frames() const { return r_.frames(); }
    uint64_t remaining() const { return r_.remaining(); }
    bool rf64() const { return r_.rf64(); }
    uint64_t data_bytes() const { return r_.frames() * r_.channels() * (r_.bits() / 8u); }
    uint64_t time_reference() const { return time_ref_; }
    const std::vector<uint16_t> &map() const { return map_; }
    bool seek(uint64_t frame) { return r_.seek(frame); }
    /* deinterleaves up to n frames: dst[c] for c < channels() (null entries skipped) */
    uint32_t read(int32_t *const *dst, uint32_t n) { return r_.read_multi(dst, n); }

private:
    WavReader r_;
    std::vector<uint16_t> map_;
    uint64_t time_ref_ = 0u;
};

} /* namespace daw::disk */
#endif
