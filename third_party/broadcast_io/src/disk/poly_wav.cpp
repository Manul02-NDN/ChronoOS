#include "poly_wav.hpp"

#include "core/daw_core.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace daw::disk {

namespace {
void put16(std::vector<uint8_t> &b, uint16_t v) { b.push_back(static_cast<uint8_t>(v)); b.push_back(static_cast<uint8_t>(v >> 8)); }
void put32(std::vector<uint8_t> &b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
void put64(std::vector<uint8_t> &b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
void puts_(std::vector<uint8_t> &b, const char *s) { b.insert(b.end(), s, s + 4); }
void putfix(std::vector<uint8_t> &b, const std::string &s, size_t n) {
    for (size_t i = 0; i < n; ++i) b.push_back(i < s.size() ? static_cast<uint8_t>(s[i]) : 0u);
}
void le64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
constexpr uint64_t kAlign = 4096u;
} /* namespace */

/* ------------------------------------------------ RawFile ------------------------------------------------ */

#if defined(_WIN32)
bool RawFile::create(const std::string &path) {
    close();
    const int wn = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(wn > 0 ? wn : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), wn);
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    h_ = h;
    return true;
}
bool RawFile::is_open() const { return h_ != nullptr; }
bool RawFile::write_at(uint64_t off, const void *p, size_t n) {
    if (h_ == nullptr) return false;
    const auto *b = static_cast<const uint8_t *>(p);
    while (n > 0u) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(n, 1u << 30));
        DWORD done = 0;
        if (!WriteFile(static_cast<HANDLE>(h_), b, chunk, &done, &ov) || done == 0u) return false;
        b += done;
        off += done;
        n -= done;
    }
    return true;
}
bool RawFile::preallocate(uint64_t total) {
    if (h_ == nullptr) return false;
    FILE_ALLOCATION_INFO ai{};
    ai.AllocationSize.QuadPart = static_cast<LONGLONG>(total);
    return SetFileInformationByHandle(static_cast<HANDLE>(h_), FileAllocationInfo, &ai, sizeof(ai)) != FALSE;
}
bool RawFile::make_sparse() {
    if (h_ == nullptr) return false;
    DWORD ret = 0;
    return DeviceIoControl(static_cast<HANDLE>(h_), FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ret, nullptr) != FALSE;
}
bool RawFile::close() {
    if (h_ == nullptr) return true;
    const bool ok = CloseHandle(static_cast<HANDLE>(h_)) != FALSE;
    h_ = nullptr;
    return ok;
}
#else
bool RawFile::create(const std::string &path) {
    close();
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
    return fd_ >= 0;
}
bool RawFile::is_open() const { return fd_ >= 0; }
bool RawFile::write_at(uint64_t off, const void *p, size_t n) {
    if (fd_ < 0) return false;
    const auto *b = static_cast<const uint8_t *>(p);
    while (n > 0u) {
        const ssize_t k = ::pwrite(fd_, b, n, static_cast<off_t>(off));
        if (k <= 0) return false;
        b += k;
        off += static_cast<uint64_t>(k);
        n -= static_cast<size_t>(k);
    }
    return true;
}
bool RawFile::preallocate(uint64_t total) {
    if (fd_ < 0) return false;
#if defined(__APPLE__)
    struct stat st {};
    if (fstat(fd_, &st) != 0) return false;
    const off_t have = st.st_size;
    if (static_cast<uint64_t>(have) >= total) return true;
    fstore_t fs{};
    fs.fst_flags = F_ALLOCATECONTIG | F_ALLOCATEALL;
    fs.fst_posmode = F_PEOFPOSMODE;
    fs.fst_offset = 0;
    fs.fst_length = static_cast<off_t>(total) - have;
    if (fcntl(fd_, F_PREALLOCATE, &fs) == -1) {
        fs.fst_flags = F_ALLOCATEALL;
        if (fcntl(fd_, F_PREALLOCATE, &fs) == -1) return false;
    }
    return true;
#else
    return posix_fallocate(fd_, 0, static_cast<off_t>(total)) == 0;
#endif
}
bool RawFile::make_sparse() { return fd_ >= 0; /* APFS / ext4: holes are sparse by default */ }
bool RawFile::close() {
    if (fd_ < 0) return true;
    (void)::fdatasync(fd_);
    const bool ok = ::close(fd_) == 0;
    fd_ = -1;
    return ok;
}
#endif

/* ------------------------------------------------ header ------------------------------------------------- */

std::vector<uint8_t> poly_header(const PolyFormat &f, uint64_t &data_offset) {
    const uint16_t ch = static_cast<uint16_t>(f.map.size());
    const uint16_t bytes = f.bits == 32u ? 4u : 3u;
    std::vector<uint8_t> h;
    puts_(h, "RF64"); put32(h, 0xFFFFFFFFu); puts_(h, "WAVE");
    puts_(h, "ds64"); put32(h, 28u); put64(h, 0u); put64(h, 0u); put64(h, 0u); put32(h, 0u);
    /* fmt: WAVE_FORMAT_EXTENSIBLE, KSDATAFORMAT_SUBTYPE_PCM */
    puts_(h, "fmt "); put32(h, 40u);
    put16(h, 0xFFFEu); put16(h, ch); put32(h, f.sample_rate); put32(h, f.sample_rate * ch * bytes); put16(h, static_cast<uint16_t>(ch * bytes));
    put16(h, static_cast<uint16_t>(bytes * 8u));
    put16(h, 22u); put16(h, static_cast<uint16_t>(bytes * 8u)); put32(h, 0u);
    static const uint8_t pcm_guid[16] = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
    h.insert(h.end(), pcm_guid, pcm_guid + 16);
    /* bext v1 */
    puts_(h, "bext"); put32(h, 602u);
    putfix(h, f.bext.description, 256);
    putfix(h, f.bext.originator, 32);
    putfix(h, "", 32);
    char date[11] = "2000-01-01", tim[9] = "00:00:00";
    const std::time_t now = std::time(nullptr);
    std::tm tmv{};
#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    std::strftime(date, sizeof(date), "%Y-%m-%d", &tmv);
    std::strftime(tim, sizeof(tim), "%H:%M:%S", &tmv);
    putfix(h, date, 10);
    putfix(h, tim, 8);
    put64(h, f.bext.time_reference);
    put16(h, 1u);
    for (int i = 0; i < 64 + 10 + 180; ++i) h.push_back(0u);
    putfix(h, "", 602 - (256 + 32 + 32 + 10 + 8 + 8 + 2 + 64 + 10 + 180));
    /* channel map */
    const uint32_t tsz = 2u + 2u * ch;
    puts_(h, "trkm"); put32(h, tsz); put16(h, ch);
    for (uint16_t v : f.map) put16(h, v);
    if ((tsz & 1u) != 0u) h.push_back(0u);
    /* pad: data body starts at a 4096-byte boundary */
    const uint64_t after = h.size() + 8u /* JUNK hdr */ + 8u /* data hdr */;
    const uint64_t pad = (kAlign - (after % kAlign)) % kAlign;
    puts_(h, "JUNK"); put32(h, static_cast<uint32_t>(pad));
    h.insert(h.end(), static_cast<size_t>(pad), 0u);
    puts_(h, "data"); put32(h, 0xFFFFFFFFu);
    data_offset = h.size();
    return h;
}

/* ------------------------------------------------ writer ------------------------------------------------- */

bool PolyWavWriter::open(const std::string &path, const PolyFormat &f, size_t block_bytes, uint64_t prealloc_step) {
    close();
    failed_ = false;
    if (f.map.empty()) return false;
    fmt_ = f;
    fmt_.bits = f.bits == 32u ? 32u : 24u;
    block_ = std::max<size_t>(kAlign, block_bytes / kAlign * kAlign);
    blk_.assign(block_, 0u);
    blk_fill_ = 0u;
    data_bytes_ = 0u;
    blocks_ = 0u;
    max_block_ns_ = 0;
    prealloc_step_ = prealloc_step;
    if (!file_.create(path)) return false;
    const std::vector<uint8_t> h = poly_header(fmt_, data_off_);
    if (!file_.write_at(0u, h.data(), h.size())) { file_.close(); return false; }
    file_pos_ = data_off_;
    allocated_ = 0u;
    if (prealloc_step_ != 0u && file_.preallocate(data_off_ + prealloc_step_)) allocated_ = data_off_ + prealloc_step_;
    return true;
}

bool PolyWavWriter::flush_block(bool final_tail) {
    if (blk_fill_ == 0u) return true;
    const size_t n = final_tail ? blk_fill_ : block_;
    if (prealloc_step_ != 0u && file_pos_ + n + block_ > allocated_) {
        const uint64_t want = file_pos_ + n + prealloc_step_;
        if (file_.preallocate(want)) allocated_ = want;
    }
    const int64_t t0 = mono_ns();
    const bool ok = file_.write_at(file_pos_, blk_.data(), n);
    const int64_t dt = mono_ns() - t0;
    max_block_ns_ = std::max(max_block_ns_, dt);
    if (!ok) { failed_ = true; return false; }
    if (sink_) sink_(blk_.data(), n);
    file_pos_ += n;
    ++blocks_;
    blk_fill_ = 0u;
    return true;
}

bool PolyWavWriter::write_encoded(const uint8_t *p, size_t n) {
    if (!file_.is_open() || failed_) return false;
    while (n > 0u) {
        const size_t k = std::min(n, block_ - blk_fill_);
        std::memcpy(blk_.data() + blk_fill_, p, k);
        blk_fill_ += k;
        data_bytes_ += k;
        p += k;
        n -= k;
        if (blk_fill_ == block_ && !flush_block(false)) return false;
    }
    return true;
}

bool PolyWavWriter::write_frames(const int32_t *s, uint32_t frames) {
    if (!file_.is_open() || failed_) return false;
    const bool b32 = fmt_.bits == 32u;
    const size_t bpv = b32 ? 4u : 3u;
    size_t vals = static_cast<size_t>(frames) * fmt_.map.size();
    uint8_t enc[3u * 4u * 1024u];
    const size_t per = sizeof(enc) / 4u;
    while (vals > 0u) {
        const size_t k = std::min(vals, per);
        uint8_t *p = enc;
        if (b32) {
            for (size_t j = 0; j < k; ++j, p += 4) {
                const uint32_t v = static_cast<uint32_t>(s[j]) << 8;
                p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); p[2] = static_cast<uint8_t>(v >> 16); p[3] = static_cast<uint8_t>(v >> 24);
            }
        } else {
            for (size_t j = 0; j < k; ++j, p += 3) {
                const uint32_t v = static_cast<uint32_t>(s[j]);
                p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); p[2] = static_cast<uint8_t>(v >> 16);
            }
        }
        if (!write_encoded(enc, k * bpv)) return false;
        s += k;
        vals -= k;
    }
    return true;
}

bool PolyWavWriter::test_skip_frames(uint64_t frames) {
    if (!file_.is_open() || blk_fill_ != 0u) return false; /* only on a block boundary */
    const uint64_t bytes = frames * frame_bytes();
    const uint64_t blocks = bytes / block_;
    if (blocks == 0u) return true;
    (void)file_.make_sparse();
    prealloc_step_ = 0u; /* a sparse file is not preallocated */
    file_pos_ += blocks * block_;
    data_bytes_ += blocks * block_;
    return true;
}

bool PolyWavWriter::close() {
    if (!file_.is_open()) return true;
    bool ok = flush_block(true);
    uint64_t end = file_pos_;
    if ((data_bytes_ & 1u) != 0u) {
        const uint8_t z = 0u;
        ok = file_.write_at(end, &z, 1u) && ok;
        ++end;
    }
    /* ds64 body at offset 20: RIFF size, data size, sample count */
    uint8_t b[24];
    le64(b, end - 8u);
    le64(b + 8, data_bytes_);
    le64(b + 16, frames());
    ok = file_.write_at(20u, b, sizeof(b)) && ok;
    ok = file_.close() && ok;
    return ok && !failed_;
}

/* ------------------------------------------------ mirror ------------------------------------------------- */

bool PolyMirror::start(const std::string &path, const PolyFormat &f, size_t block_bytes, uint32_t queue_blocks) {
    stop();
    if (!w_.open(path, f, block_bytes)) return false;
    q_.assign(std::max<uint32_t>(2u, queue_blocks), std::vector<uint8_t>(block_bytes));
    qn_.assign(q_.size(), 0u);
    head_ = tail_ = written_ = dropped_ = 0u;
    max_ns_ = 0;
    degraded_ = false;
    quit_ = false;
    th_ = std::thread([this]() { run(); });
    return true;
}

void PolyMirror::push(const uint8_t *p, size_t n) {
    if (!th_.joinable()) return;
    const uint64_t h = head_.load(std::memory_order_relaxed);
    if (h - tail_.load(std::memory_order_acquire) >= q_.size() || degraded_.load(std::memory_order_relaxed)) {
        /* the mirror fell behind: never wait for it; its copy is incomplete from here on */
        dropped_.fetch_add(1u, std::memory_order_relaxed);
        degraded_.store(true, std::memory_order_relaxed);
        return;
    }
    const size_t i = static_cast<size_t>(h % q_.size());
    const size_t k = std::min(n, q_[i].size());
    std::memcpy(q_[i].data(), p, k);
    qn_[i] = k;
    head_.store(h + 1u, std::memory_order_release);
    cv_.notify_one();
}

void PolyMirror::run() {
    for (;;) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        if (t == head_.load(std::memory_order_acquire)) {
            if (quit_.load(std::memory_order_acquire)) break;
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait_for(lk, std::chrono::milliseconds(20));
            continue;
        }
        const size_t i = static_cast<size_t>(t % q_.size());
        const int64_t t0 = mono_ns();
        if (!w_.write_encoded(q_[i].data(), qn_[i])) degraded_.store(true);
        const int64_t dt = mono_ns() - t0;
        if (dt > max_ns_.load(std::memory_order_relaxed)) max_ns_.store(dt, std::memory_order_relaxed);
        written_.fetch_add(1u, std::memory_order_relaxed);
        tail_.store(t + 1u, std::memory_order_release);
    }
    w_.close();
}

void PolyMirror::stop() {
    if (!th_.joinable()) return;
    quit_.store(true, std::memory_order_release);
    cv_.notify_one();
    th_.join();
}

} /* namespace daw::disk */
