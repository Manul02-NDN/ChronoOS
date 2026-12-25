#include "wav.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

#if defined(_WIN32)
#define daw_fseek _fseeki64
#define daw_ftell _ftelli64
#else
#define daw_fseek fseeko
#define daw_ftell ftello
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
uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t *p) { return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24); }
uint64_t get64(const uint8_t *p) { return static_cast<uint64_t>(get32(p)) | (static_cast<uint64_t>(get32(p + 4)) << 32); }
bool w32at(std::FILE *f, uint64_t pos, uint32_t v) {
    uint8_t b[4] = { static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24) };
    return daw_fseek(f, static_cast<int64_t>(pos), SEEK_SET) == 0 && std::fwrite(b, 1, 4, f) == 4;
}
} /* namespace */

/* layout: RIFF hdr (12) | JUNK 28 (-> ds64 on promotion) | bext 602 | fmt 16 | data */
bool WavWriter::open(const std::string &path, uint32_t sample_rate, uint16_t bits, const BextInfo &bext) {
    close();
    bytes_ = bits == 32u ? 4u : 3u;
    f_ = std::fopen(path.c_str(), "wb");
    if (f_ == nullptr) return false;
    std::setvbuf(f_, nullptr, _IOFBF, 1u << 17);
    std::vector<uint8_t> h;
    puts_(h, "RIFF"); put32(h, 0u); puts_(h, "WAVE");
    puts_(h, "JUNK"); put32(h, 28u); for (int i = 0; i < 28; ++i) h.push_back(0u);
    /* bext v1 */
    puts_(h, "bext"); put32(h, 602u);
    putfix(h, bext.description, 256);
    putfix(h, bext.originator, 32);
    putfix(h, "", 32); /* originator reference */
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
    put64(h, bext.time_reference);
    put16(h, 1u); /* version */
    for (int i = 0; i < 64 + 10 + 180; ++i) h.push_back(0u); /* UMID, loudness (v2 fields zero), reserved */
    putfix(h, "", 602 - (256 + 32 + 32 + 10 + 8 + 8 + 2 + 64 + 10 + 180)); /* coding history (empty) */
    puts_(h, "fmt "); put32(h, 16u);
    put16(h, 1u); put16(h, 1u); put32(h, sample_rate); put32(h, sample_rate * bytes_); put16(h, bytes_); put16(h, static_cast<uint16_t>(bytes_ * 8u));
    puts_(h, "data");
    data_size_pos_ = h.size();
    put32(h, 0u);
    data_start_ = h.size();
    frames_ = data_bytes_ = 0u;
    rf64_ = false;
    if (std::fwrite(h.data(), 1, h.size(), f_) != h.size()) { close(); return false; }
    return true;
}

bool WavWriter::write(const int32_t *s, uint32_t n) {
    if (f_ == nullptr) return false;
    enc_.resize(static_cast<size_t>(n) * bytes_);
    uint8_t *p = enc_.data();
    if (bytes_ == 3u) {
        for (uint32_t i = 0; i < n; ++i, p += 3) {
            const uint32_t v = static_cast<uint32_t>(s[i]);
            p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); p[2] = static_cast<uint8_t>(v >> 16);
        }
    } else {
        for (uint32_t i = 0; i < n; ++i, p += 4) {
            const uint32_t v = static_cast<uint32_t>(s[i]) << 8;
            p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); p[2] = static_cast<uint8_t>(v >> 16); p[3] = static_cast<uint8_t>(v >> 24);
        }
    }
    if (std::fwrite(enc_.data(), 1, enc_.size(), f_) != enc_.size()) return false;
    frames_ += n;
    data_bytes_ += enc_.size();
    if (!rf64_ && data_start_ + data_bytes_ >= rf64_threshold_) {
        /* promote in place: RIFF -> RF64, JUNK -> ds64; sizes 0xFFFFFFFF */
        const uint64_t end = static_cast<uint64_t>(daw_ftell(f_));
        std::vector<uint8_t> d;
        puts_(d, "ds64"); put32(d, 28u); put64(d, 0u); put64(d, 0u); put64(d, 0u); put32(d, 0u);
        bool ok = daw_fseek(f_, 0, SEEK_SET) == 0 && std::fwrite("RF64", 1, 4, f_) == 4 && daw_fseek(f_, 12, SEEK_SET) == 0 &&
                  std::fwrite(d.data(), 1, d.size(), f_) == d.size();
        ok = ok && daw_fseek(f_, static_cast<int64_t>(end), SEEK_SET) == 0;
        if (!ok) return false;
        rf64_ = true;
    }
    return true;
}

bool WavWriter::patch_sizes() {
    const uint64_t end = static_cast<uint64_t>(daw_ftell(f_));
    const uint64_t riff = end - 8u;
    bool ok = true;
    if (rf64_) {
        ok = w32at(f_, 4, 0xFFFFFFFFu) && w32at(f_, data_size_pos_, 0xFFFFFFFFu);
        /* ds64 body at 20: riffSize, dataSize, sampleCount */
        uint8_t b[24];
        for (int i = 0; i < 8; ++i) { b[i] = static_cast<uint8_t>(riff >> (8 * i)); b[8 + i] = static_cast<uint8_t>(data_bytes_ >> (8 * i)); b[16 + i] = static_cast<uint8_t>(frames_ >> (8 * i)); }
        ok = ok && daw_fseek(f_, 20, SEEK_SET) == 0 && std::fwrite(b, 1, 24, f_) == 24;
    } else {
        ok = w32at(f_, 4, static_cast<uint32_t>(riff)) && w32at(f_, data_size_pos_, static_cast<uint32_t>(data_bytes_));
    }
    ok = ok && daw_fseek(f_, static_cast<int64_t>(end), SEEK_SET) == 0;
    return ok;
}

bool WavWriter::close() {
    if (f_ == nullptr) return true;
    bool ok = true;
    if ((data_bytes_ & 1u) != 0u) ok = std::fputc(0, f_) != EOF; /* pad byte */
    ok = patch_sizes() && ok;
    ok = std::fclose(f_) == 0 && ok;
    f_ = nullptr;
    return ok;
}

bool WavReader::open(const std::string &path) {
    close();
    f_ = std::fopen(path.c_str(), "rb");
    if (f_ == nullptr) return false;
    uint8_t h[12];
    if (std::fread(h, 1, 12, f_) != 12 || (std::memcmp(h, "RIFF", 4) != 0 && std::memcmp(h, "RF64", 4) != 0) || std::memcmp(h + 8, "WAVE", 4) != 0) { close(); return false; }
    rf64_ = std::memcmp(h, "RF64", 4) == 0;
    map_.clear();
    time_ref_ = 0u;
    uint64_t ds64_data = 0u;
    bool have_fmt = false, have_data = false;
    uint64_t data_bytes = 0u;
    for (;;) {
        uint8_t c[8];
        if (std::fread(c, 1, 8, f_) != 8) break;
        const uint32_t sz = get32(c + 4);
        const int64_t body = daw_ftell(f_);
        if (std::memcmp(c, "ds64", 4) == 0 && sz >= 24u) {
            uint8_t b[24];
            if (std::fread(b, 1, 24, f_) != 24) break;
            ds64_data = get64(b + 8);
        } else if (std::memcmp(c, "fmt ", 4) == 0 && sz >= 16u) {
            uint8_t b[40] = {};
            if (std::fread(b, 1, std::min<uint32_t>(sz, 40u), f_) < 16u) break;
            uint16_t tag = get16(b);
            ch_ = get16(b + 2);
            rate_ = get32(b + 4);
            align_ = get16(b + 12);
            bits_ = get16(b + 14);
            if (tag == 0xFFFEu && sz >= 40u) tag = get16(b + 24); /* extensible: sub-format GUID starts with the tag */
            float_ = tag == 3u;
            have_fmt = (tag == 1u && (bits_ == 16u || bits_ == 24u || bits_ == 32u)) || (float_ && bits_ == 32u);
        } else if (std::memcmp(c, "bext", 4) == 0 && sz >= 346u) {
            uint8_t b[346];
            if (std::fread(b, 1, 346, f_) != 346) break;
            time_ref_ = get64(b + 338);
        } else if (std::memcmp(c, "trkm", 4) == 0 && sz >= 2u && sz <= 2u + 2u * 4096u) {
            std::vector<uint8_t> b(sz);
            if (std::fread(b.data(), 1, sz, f_) != sz) break;
            const uint16_t n = get16(b.data());
            map_.clear();
            for (uint16_t i = 0; i < n && 2u + 2u * i + 1u < sz; ++i) map_.push_back(get16(b.data() + 2u + 2u * i));
        } else if (std::memcmp(c, "data", 4) == 0) {
            data_start_ = static_cast<uint64_t>(body);
            data_bytes = (rf64_ && sz == 0xFFFFFFFFu) ? ds64_data : sz;
            have_data = true;
            break;
        }
        if (daw_fseek(f_, body + static_cast<int64_t>(sz) + static_cast<int64_t>(sz & 1u), SEEK_SET) != 0) break;
    }
    if (!have_fmt || !have_data || ch_ == 0u || align_ == 0u) { close(); return false; }
    frames_ = data_bytes / align_;
    pos_ = 0u;
    return seek(0u);
}

void WavReader::close() {
    if (f_ != nullptr) std::fclose(f_);
    f_ = nullptr;
}

bool WavReader::seek(uint64_t frame) {
    if (f_ == nullptr) return false;
    pos_ = std::min(frame, frames_);
    return daw_fseek(f_, static_cast<int64_t>(data_start_ + pos_ * align_), SEEK_SET) == 0;
}

uint32_t WavReader::read(int32_t *dst, uint32_t n) {
    if (f_ == nullptr) return 0u;
    const uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(n, frames_ - pos_));
    if (k == 0u) return 0u;
    raw_.resize(static_cast<size_t>(k) * align_);
    const size_t got = std::fread(raw_.data(), 1, raw_.size(), f_);
    const uint32_t fr = static_cast<uint32_t>(got / align_);
    const uint8_t *p = raw_.data();
    for (uint32_t i = 0; i < fr; ++i, p += align_) dst[i] = decode(p);
    pos_ += fr;
    return fr;
}

int32_t WavReader::decode(const uint8_t *p) const {
    if (float_) {
        float x;
        std::memcpy(&x, p, 4);
        const float s = x * 8388608.0f;
        return !(s > -8388608.5f) ? -8388608 : (s >= 8388607.0f ? 8388607 : static_cast<int32_t>(std::lrintf(s)));
    }
    if (bits_ == 16u) return static_cast<int32_t>(static_cast<int16_t>(get16(p))) * 256;
    if (bits_ == 24u) return static_cast<int32_t>(static_cast<uint32_t>(p[0]) << 8 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 24) >> 8;
    return static_cast<int32_t>(get32(p)) >> 8;
}

uint32_t WavReader::read_multi(int32_t *const *dst, uint32_t n) {
    if (f_ == nullptr) return 0u;
    const uint32_t k = static_cast<uint32_t>(std::min<uint64_t>(n, frames_ - pos_));
    if (k == 0u) return 0u;
    raw_.resize(static_cast<size_t>(k) * align_);
    const size_t got = std::fread(raw_.data(), 1, raw_.size(), f_);
    const uint32_t fr = static_cast<uint32_t>(got / align_);
    const uint32_t bps = bits_ / 8u;
    for (uint16_t c = 0; c < ch_; ++c) {
        int32_t *d = dst[c];
        if (d == nullptr) continue;
        const uint8_t *p = raw_.data() + static_cast<size_t>(c) * bps;
        for (uint32_t i = 0; i < fr; ++i, p += align_) d[i] = decode(p);
    }
    pos_ += fr;
    return fr;
}

} /* namespace daw::disk */
