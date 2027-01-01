/*
 * ChronoOS v1.5.0-unified — Multitrack Ingest (WAV/RF64/BW64/TAR + PolyphaseAsrc SRC)
 * & Hard-RT Virtual Soundcheck Player (XFS Linear Stream + Pin to ECC RAM).
 * Copyright (c) 2026 ChronoOS Contributors. Licensed under the MIT License.
 *
 * Threading & Hard-RT Contract:
 *   - All file I/O, WAV/RF64/TAR parsing, PolyphaseAsrc resampling, and ECC RAM pinning
 *     execute strictly on background CPU 11 (SCHED_OTHER).
 *   - Audio delivery to CPU 4-9 uses a pre-allocated lock-free SPSC ring (rt_alloc == 0,
 *     0 mutexes, 0 syscalls in consume_rt_block()).
 *   - Clickless 5 ms (240-sample @ 48 kHz) cosine crossfade on PLAY/PAUSE/STOP/SEEK/A-B LOOP.
 */

#ifndef CHRONO_MULTITRACK_PLAYER_HPP
#define CHRONO_MULTITRACK_PLAYER_HPP

#include "../../include/chrono/chrono_shm.h"
#include "ulac_asrc.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace chrono::mt {

static constexpr uint32_t kMtMaxCh        = 256U;
static constexpr uint32_t kMtBlockSamples = 48U;
static constexpr uint32_t kMtTargetRate   = 48000U;
static constexpr uint32_t kMtFadeSamples  = 240U; /* 5.000 ms @ 48 kHz */
static constexpr uint32_t kMtRingSlots    = 512U; /* 512 ms pre-allocated SPSC buffer */
static constexpr uint64_t kMtMaxRamPin    = 2ULL * 1024ULL * 1024ULL * 1024ULL; /* 2 GiB ECC RAM cap */
static constexpr const char *kMtRootDir   = "/var/rec/multitracks";

enum MtState : uint8_t {
    MT_STOPPED = 0,
    MT_PLAYING = 1,
    MT_PAUSED  = 2,
    MT_LOADING = 3
};

enum MtMode : uint8_t {
    MT_MODE_OFF                = 0,
    MT_MODE_VIRTUAL_SOUNDCHECK = 1,
    MT_MODE_DIRECT_LAN_SPLIT   = 2
};

/* ============================================================================
 * Little-Endian & Safe File Helpers (CPU 11 only)
 * ============================================================================ */
inline uint16_t rd_u16(const uint8_t *p) noexcept {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
inline uint32_t rd_u32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t rd_u64(const uint8_t *p) noexcept {
    return static_cast<uint64_t>(rd_u32(p)) | (static_cast<uint64_t>(rd_u32(p + 4)) << 32);
}
inline void wr_u16(uint8_t *p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}
inline void wr_u32(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}
inline void wr_u64(uint8_t *p, uint64_t v) noexcept {
    wr_u32(p, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    wr_u32(p + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

inline int32_t clamp_i24(int64_t v) noexcept {
    if (v > 8388607LL) return 8388607;
    if (v < -8388608LL) return -8388608;
    return static_cast<int32_t>(v);
}

inline int32_t float_to_i24(float x) noexcept {
    if (x >= 1.0f) return 8388607;
    if (x <= -1.0f) return -8388608;
    return clamp_i24(static_cast<int64_t>(std::lrintf(x * 8388607.0f)));
}

inline bool write_all_fd(int fd, const void *buf, size_t n) noexcept {
    const uint8_t *p = static_cast<const uint8_t *>(buf);
    while (n > 0) {
        ssize_t w = ::write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= static_cast<size_t>(w);
    }
    return true;
}

inline bool pread_all_fd(int fd, void *buf, size_t n, uint64_t off) noexcept {
    uint8_t *p = static_cast<uint8_t *>(buf);
    while (n > 0) {
        ssize_t r = ::pread(fd, p, n, static_cast<off_t>(off));
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        p += r;
        off += static_cast<uint64_t>(r);
        n -= static_cast<size_t>(r);
    }
    return true;
}

inline std::string json_esc(std::string_view s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (static_cast<unsigned char>(c) >= 0x20U) o += c;
    }
    return o;
}

inline std::string sanitize_id(std::string_view s) {
    std::string o;
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.') {
            o += c;
        }
    }
    while (!o.empty() && o.front() == '.') o.erase(o.begin());
    if (o.size() > 44) o.resize(44);
    return o;
}

/* Parse clean console track name from stem filename:
 *   "01_Kick_In.wav" -> "Kick In"
 *   "08_Keys_LR.wav" (2 ch) -> "Keys LR.L", "Keys LR.R" */
inline std::string parse_track_name(const std::string &filename, uint32_t ch_idx, uint32_t total_ch) {
    std::string base = filename;
    size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base = base.substr(0, dot);

    /* Strip leading numeric track index like "01_", "01-", "01 " */
    size_t i = 0;
    while (i < base.size() && std::isdigit(static_cast<unsigned char>(base[i]))) ++i;
    if (i > 0 && i < base.size() && (base[i] == '_' || base[i] == '-' || base[i] == ' ')) {
        while (i < base.size() && (base[i] == '_' || base[i] == '-' || base[i] == ' ')) ++i;
        base = base.substr(i);
    }
    for (char &c : base) {
        if (c == '_') c = ' ';
    }
    while (!base.empty() && base.front() == ' ') base.erase(base.begin());
    while (!base.empty() && base.back() == ' ') base.pop_back();
    if (base.empty()) base = "Track";

    if (total_ch == 2U) {
        std::string suf = (ch_idx == 0U) ? ".L" : ".R";
        if (base.size() > 21) base.resize(21);
        base += suf;
    } else if (total_ch > 2U) {
        std::string suf = "." + std::to_string(ch_idx + 1U);
        if (base.size() + suf.size() > 23) base.resize(23 - suf.size());
        base += suf;
    } else if (base.size() > 23) {
        base.resize(23);
    }
    return base;
}

/* ============================================================================
 * Universal WAV / RF64 / BW64 Reader (PCM 16/24/32 + IEEE Float 32, 1..256 ch)
 * ============================================================================ */
struct WavInfo {
    uint16_t format_tag   = 0; /* 1=PCM, 3=IEEE Float */
    uint16_t channels     = 0;
    uint32_t sample_rate  = 0;
    uint16_t bits_per_smp = 0;
    uint16_t block_align  = 0;
    uint64_t data_offset  = 0;
    uint64_t data_bytes   = 0;
    uint64_t total_frames = 0;
    bool     is_rf64      = false;
};

class WavStreamReader {
public:
    WavStreamReader() = default;
    ~WavStreamReader() { close(); }
    WavStreamReader(const WavStreamReader &) = delete;
    WavStreamReader &operator=(const WavStreamReader &) = delete;

    bool open(const std::string &path) {
        close();
        fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd_ < 0) return false;
        struct stat st{};
        if (::fstat(fd_, &st) != 0 || st.st_size < 44) { close(); return false; }
        file_size_ = static_cast<uint64_t>(st.st_size);

        uint8_t hdr[12];
        if (!pread_all_fd(fd_, hdr, 12, 0)) { close(); return false; }
        const bool is_riff = (std::memcmp(hdr, "RIFF", 4) == 0);
        const bool is_rf64 = (std::memcmp(hdr, "RF64", 4) == 0 || std::memcmp(hdr, "BW64", 4) == 0);
        if ((!is_riff && !is_rf64) || std::memcmp(hdr + 8, "WAVE", 4) != 0) { close(); return false; }
        info_.is_rf64 = is_rf64;

        uint64_t ds64_data_size = 0;
        uint64_t pos = 12;
        bool got_fmt = false, got_data = false;

        while (pos + 8ULL <= file_size_) {
            uint8_t chdr[8];
            if (!pread_all_fd(fd_, chdr, 8, pos)) break;
            uint32_t csz32 = rd_u32(chdr + 4);
            uint64_t cdata = pos + 8ULL;
            uint64_t csz = csz32;

            if (std::memcmp(chdr, "ds64", 4) == 0 && csz >= 28ULL) {
                uint8_t ds[28];
                if (pread_all_fd(fd_, ds, 28, cdata)) {
                    ds64_data_size = rd_u64(ds + 8);
                }
            } else if (std::memcmp(chdr, "fmt ", 4) == 0 && csz >= 16ULL) {
                uint8_t fmt[40]{};
                size_t to_rd = static_cast<size_t>(std::min<uint64_t>(csz, sizeof(fmt)));
                if (pread_all_fd(fd_, fmt, to_rd, cdata)) {
                    uint16_t tag = rd_u16(fmt + 0);
                    info_.channels     = rd_u16(fmt + 2);
                    info_.sample_rate  = rd_u32(fmt + 4);
                    info_.block_align  = rd_u16(fmt + 12);
                    info_.bits_per_smp = rd_u16(fmt + 14);
                    if (tag == 0xFFFEU && to_rd >= 40) {
                        uint16_t sub_tag = rd_u16(fmt + 24);
                        tag = (sub_tag == 3U) ? 3U : 1U;
                    }
                    info_.format_tag = tag;
                    got_fmt = true;
                }
            } else if (std::memcmp(chdr, "data", 4) == 0) {
                info_.data_offset = cdata;
                if (csz32 == 0xFFFFFFFFU && ds64_data_size > 0ULL) {
                    csz = ds64_data_size;
                }
                if (cdata + csz > file_size_) {
                    csz = file_size_ - cdata;
                }
                info_.data_bytes = csz;
                got_data = true;
                break;
            }
            /* Skip unknown / DAW metadata chunks (JUNK, bext, iXML, LIST, smpl, acid, PAD , fact, cue ) */
            uint64_t next = cdata + csz + (csz & 1ULL);
            if (next <= pos) break;
            pos = next;
        }

        if (!got_fmt || !got_data || info_.channels == 0 || info_.channels > kMtMaxCh || info_.sample_rate == 0) {
            close();
            return false;
        }
        if (info_.format_tag != 1U && info_.format_tag != 3U) { close(); return false; }
        if (info_.format_tag == 1U && info_.bits_per_smp != 16U && info_.bits_per_smp != 24U && info_.bits_per_smp != 32U) {
            close(); return false;
        }
        if (info_.format_tag == 3U && info_.bits_per_smp != 32U) { close(); return false; }
        if (info_.block_align == 0) {
            info_.block_align = static_cast<uint16_t>(info_.channels * (info_.bits_per_smp / 8U));
        }
        info_.total_frames = info_.data_bytes / info_.block_align;
        cur_frame_ = 0;
        return true;
    }

    void close() {
        if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
        info_ = WavInfo{};
        cur_frame_ = 0;
        file_size_ = 0;
    }

    const WavInfo &info() const noexcept { return info_; }

    /* Read up to max_frames into planar int32_t (24-bit signed [-8388608..8388607]),
     * layout: out_planar[ch * stride + i] */
    uint32_t read_planar_i24(int32_t *out_planar, uint32_t stride, uint32_t max_frames, std::vector<uint8_t> &scratch) {
        if (fd_ < 0 || cur_frame_ >= info_.total_frames) return 0;
        uint32_t avail = static_cast<uint32_t>(std::min<uint64_t>(max_frames, info_.total_frames - cur_frame_));
        if (avail == 0) return 0;
        const size_t nbytes = static_cast<size_t>(avail) * info_.block_align;
        if (scratch.size() < nbytes) scratch.resize(nbytes);
        const uint64_t off = info_.data_offset + cur_frame_ * info_.block_align;
        if (!pread_all_fd(fd_, scratch.data(), nbytes, off)) return 0;
        cur_frame_ += avail;

        const uint32_t nch = info_.channels;
        const uint8_t *src = scratch.data();
        if (info_.format_tag == 1U && info_.bits_per_smp == 24U) {
            for (uint32_t f = 0; f < avail; ++f) {
                for (uint32_t c = 0; c < nch; ++c) {
                    int32_t v = static_cast<int32_t>(src[0]) |
                                (static_cast<int32_t>(src[1]) << 8) |
                                (static_cast<int32_t>(static_cast<int8_t>(src[2])) << 16);
                    out_planar[c * stride + f] = v;
                    src += 3;
                }
            }
        } else if (info_.format_tag == 1U && info_.bits_per_smp == 16U) {
            for (uint32_t f = 0; f < avail; ++f) {
                for (uint32_t c = 0; c < nch; ++c) {
                    int16_t v16 = static_cast<int16_t>(rd_u16(src));
                    out_planar[c * stride + f] = static_cast<int32_t>(v16) << 8;
                    src += 2;
                }
            }
        } else if (info_.format_tag == 1U && info_.bits_per_smp == 32U) {
            for (uint32_t f = 0; f < avail; ++f) {
                for (uint32_t c = 0; c < nch; ++c) {
                    int32_t v32 = static_cast<int32_t>(rd_u32(src));
                    out_planar[c * stride + f] = v32 >> 8;
                    src += 4;
                }
            }
        } else { /* IEEE Float 32 */
            for (uint32_t f = 0; f < avail; ++f) {
                for (uint32_t c = 0; c < nch; ++c) {
                    float vf = 0.0f;
                    std::memcpy(&vf, src, 4);
                    out_planar[c * stride + f] = float_to_i24(vf);
                    src += 4;
                }
            }
        }
        return avail;
    }

private:
    int      fd_        = -1;
    uint64_t file_size_ = 0;
    uint64_t cur_frame_ = 0;
    WavInfo  info_{};
};

/* ============================================================================
 * Uncompressed POSIX TAR Extractor (CPU 11 only)
 * ============================================================================ */
inline uint32_t extract_tar_stems(const std::string &tar_path, const std::string &dst_dir) {
    int fd = ::open(tar_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint32_t extracted = 0;
    uint8_t hdr[512];
    std::vector<uint8_t> buf(65536);

    for (;;) {
        ssize_t r = ::read(fd, hdr, 512);
        if (r != 512) break;
        bool all_zero = true;
        for (int i = 0; i < 512; ++i) { if (hdr[i] != 0) { all_zero = false; break; } }
        if (all_zero) break;

        char name_c[101]{};
        std::memcpy(name_c, hdr, 100);
        char size_c[13]{};
        std::memcpy(size_c, hdr + 124, 12);
        uint64_t fsz = std::strtoull(size_c, nullptr, 8);
        char typeflag = static_cast<char>(hdr[156]);

        std::string nm(name_c);
        size_t sl = nm.find_last_of('/');
        if (sl != std::string::npos) nm = nm.substr(sl + 1);
        std::string safe = sanitize_id(nm);

        bool is_wav = false;
        if (safe.size() > 4) {
            std::string ext = safe.substr(safe.size() - 4);
            for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            is_wav = (ext == ".wav" || ext == ".rf64" || ext == ".bw64");
            if (!is_wav && safe.size() > 5) {
                std::string ext5 = safe.substr(safe.size() - 5);
                for (char &c : ext5) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                is_wav = (ext5 == ".rf64" || ext5 == ".bw64");
            }
        }

        uint64_t padded = (fsz + 511ULL) & ~511ULL;
        if ((typeflag == '0' || typeflag == '\0') && is_wav && fsz >= 44ULL) {
            std::string outp = dst_dir + "/" + safe;
            int ofd = ::open(outp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            uint64_t rem = fsz;
            bool ok = (ofd >= 0);
            while (rem > 0) {
                size_t chunk = static_cast<size_t>(std::min<uint64_t>(rem, buf.size()));
                ssize_t rr = ::read(fd, buf.data(), chunk);
                if (rr <= 0) { ok = false; break; }
                if (ok && !write_all_fd(ofd, buf.data(), static_cast<size_t>(rr))) ok = false;
                rem -= static_cast<uint64_t>(rr);
            }
            if (ofd >= 0) ::close(ofd);
            uint64_t pad_rem = padded - fsz;
            if (pad_rem > 0) ::lseek(fd, static_cast<off_t>(pad_rem), SEEK_CUR);
            if (ok) ++extracted;
        } else {
            if (padded > 0) ::lseek(fd, static_cast<off_t>(padded), SEEK_CUR);
        }
    }
    ::close(fd);
    return extracted;
}

/* ============================================================================
 * RF64 Linear Container Writer (24-bit packed LE PCM @ 48 kHz)
 * ============================================================================ */
inline bool write_rf64_header(int fd, uint16_t channels, uint32_t sample_rate, uint64_t total_frames) noexcept {
    const uint16_t block_align = static_cast<uint16_t>(channels * 3U);
    const uint64_t data_bytes  = total_frames * block_align;
    /* RF64(12) + ds64(8+28=36) + fmt (8+16=24) + data(8) = 80 bytes header */
    const uint64_t riff_size   = (80ULL - 8ULL) + data_bytes;

    uint8_t h[80]{};
    std::memcpy(h + 0, "RF64", 4);
    wr_u32(h + 4, 0xFFFFFFFFU);
    std::memcpy(h + 8, "WAVE", 4);

    std::memcpy(h + 12, "ds64", 4);
    wr_u32(h + 16, 28U);
    wr_u64(h + 20, riff_size);
    wr_u64(h + 28, data_bytes);
    wr_u64(h + 36, total_frames);
    wr_u32(h + 44, 0U);

    std::memcpy(h + 48, "fmt ", 4);
    wr_u32(h + 52, 16U);
    wr_u16(h + 56, 1U); /* PCM */
    wr_u16(h + 58, channels);
    wr_u32(h + 60, sample_rate);
    wr_u32(h + 64, sample_rate * block_align);
    wr_u16(h + 68, block_align);
    wr_u16(h + 70, 24U);

    std::memcpy(h + 72, "data", 4);
    wr_u32(h + 76, 0xFFFFFFFFU);

    if (::lseek(fd, 0, SEEK_SET) != 0) return false;
    return write_all_fd(fd, h, sizeof(h));
}

struct SessionMeta {
    std::string id;
    std::string title;
    std::string linear_path;
    std::string source_type; /* "upload", "demo", "vault" */
    uint32_t    channels     = 0;
    uint32_t    sample_rate  = kMtTargetRate;
    uint64_t    total_frames = 0;
    uint64_t    bytes        = 0;
    uint32_t    resampled_stems = 0;
    std::vector<std::string> tracks;
};

inline bool write_session_json(const std::string &session_dir, const SessionMeta &m) {
    std::ostringstream js;
    js << "{\n"
       << "  \"id\": \"" << json_esc(m.id) << "\",\n"
       << "  \"title\": \"" << json_esc(m.title) << "\",\n"
       << "  \"linear_path\": \"" << json_esc(m.linear_path) << "\",\n"
       << "  \"source_type\": \"" << json_esc(m.source_type) << "\",\n"
       << "  \"channels\": " << m.channels << ",\n"
       << "  \"sample_rate\": " << m.sample_rate << ",\n"
       << "  \"total_frames\": " << m.total_frames << ",\n"
       << "  \"bytes\": " << m.bytes << ",\n"
       << "  \"resampled_stems\": " << m.resampled_stems << ",\n"
       << "  \"tracks\": [";
    for (size_t i = 0; i < m.tracks.size(); ++i) {
        if (i) js << ",";
        js << "\"" << json_esc(m.tracks[i]) << "\"";
    }
    js << "]\n}\n";
    std::string tmp = session_dir + "/.session.json.tmp";
    std::string dst = session_dir + "/session.json";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    std::string s = js.str();
    bool ok = write_all_fd(fd, s.data(), s.size());
    ::fdatasync(fd);
    ::close(fd);
    if (!ok) { ::unlink(tmp.c_str()); return false; }
    return ::rename(tmp.c_str(), dst.c_str()) == 0;
}

inline std::string extract_json_str(const std::string &js, const std::string &key) {
    std::string pat = "\"" + key + "\"";
    size_t p = js.find(pat);
    if (p == std::string::npos) return {};
    p = js.find(':', p + pat.size());
    if (p == std::string::npos) return {};
    p = js.find('\"', p);
    if (p == std::string::npos) return {};
    ++p;
    std::string out;
    while (p < js.size() && js[p] != '\"') {
        if (js[p] == '\\' && p + 1 < js.size()) { ++p; out += js[p++]; }
        else out += js[p++];
    }
    return out;
}

inline uint64_t extract_json_u64(const std::string &js, const std::string &key, uint64_t def = 0) {
    std::string pat = "\"" + key + "\"";
    size_t p = js.find(pat);
    if (p == std::string::npos) return def;
    p = js.find(':', p + pat.size());
    if (p == std::string::npos) return def;
    ++p;
    while (p < js.size() && (js[p] == ' ' || js[p] == '\t')) ++p;
    return std::strtoull(js.c_str() + p, nullptr, 10);
}

inline bool load_session_json(const std::string &session_dir, SessionMeta &out) {
    std::string path = session_dir + "/session.json";
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    std::string js;
    char tmp[4096];
    for (;;) {
        ssize_t r = ::read(fd, tmp, sizeof(tmp));
        if (r <= 0) break;
        js.append(tmp, static_cast<size_t>(r));
        if (js.size() > 262144) break;
    }
    ::close(fd);
    if (js.empty()) return false;

    out = SessionMeta{};
    out.id              = extract_json_str(js, "id");
    out.title           = extract_json_str(js, "title");
    out.linear_path     = extract_json_str(js, "linear_path");
    out.source_type     = extract_json_str(js, "source_type");
    out.channels        = static_cast<uint32_t>(extract_json_u64(js, "channels", 0));
    out.sample_rate     = static_cast<uint32_t>(extract_json_u64(js, "sample_rate", kMtTargetRate));
    out.total_frames    = extract_json_u64(js, "total_frames", 0);
    out.bytes           = extract_json_u64(js, "bytes", 0);
    out.resampled_stems = static_cast<uint32_t>(extract_json_u64(js, "resampled_stems", 0));

    size_t tp = js.find("\"tracks\"");
    if (tp != std::string::npos) {
        size_t lb = js.find('[', tp);
        size_t rb = (lb != std::string::npos) ? js.find(']', lb) : std::string::npos;
        if (lb != std::string::npos && rb != std::string::npos) {
            size_t i = lb + 1;
            while (i < rb) {
                size_t q1 = js.find('\"', i);
                if (q1 == std::string::npos || q1 >= rb) break;
                size_t q2 = q1 + 1;
                std::string nm;
                while (q2 < rb && js[q2] != '\"') {
                    if (js[q2] == '\\' && q2 + 1 < rb) { ++q2; nm += js[q2++]; }
                    else nm += js[q2++];
                }
                out.tracks.push_back(nm);
                i = q2 + 1;
            }
        }
    }
    return out.channels > 0 && out.channels <= kMtMaxCh && !out.linear_path.empty();
}

/* ============================================================================
 * Procedural 8..256-ch Musical Ensemble Multitrack & Studio Track Naming (CPU 11)
 * Strictly ZERO 1 kHz sine screech — 100% harmonically coherent musical stems!
 * Every track name is <= 15 bytes so CSPL2 / ASIOGetChannelInfo / DAW never clip.
 * ============================================================================ */
inline void format_demo_track_name(uint32_t idx, char out[24]) noexcept {
    static const char *kCore64[64] = {
        /* 1..8: Complete 8-ch core live band */
        "Kick In",       "Snare Top",     "Hi-Hat",        "Overhead L",
        "Overhead R",    "Bass DI",       "Rhythm Gtr",    "Keys Rhodes",
        /* 9..16: Expanded 16-ch studio band */
        "Kick Out",      "Snare Bot",     "Rack Tom 1",    "Floor Tom",
        "Bass Amp",      "Lead Guitar",   "Lead Vocal",    "Backing Vox",
        /* 17..32: 32-ch concert stage */
        "Rack Tom 2",    "Ride Cymbal",   "Drum Room L",   "Drum Room R",
        "Perc Conga",    "Perc Shaker",   "Acoust Gtr L",  "Acoust Gtr R",
        "Grand Piano L", "Grand Piano R", "Hammond B3 L",  "Hammond B3 R",
        "Brass Horn L",  "Brass Horn R",  "Strings L",     "Strings R",
        /* 33..64: 64-ch broadcast band & orchestra (default!) */
        "Sub Kick",      "Side Snare",    "Tom 3 Mid",     "Floor Tom 2",
        "Bongos",        "Tambourine",    "Timpani",       "Cymbal Swell",
        "Sub Synth",     "Funk Gtr L",    "Funk Gtr R",    "Solo Gtr Amp",
        "Warm Pad L",    "Warm Pad R",    "Synth Arp L",   "Synth Arp R",
        "Trumpet 1",     "Trumpet 2",     "Trombone",      "Tenor Sax",
        "Violin Sect",   "Viola Sect",    "Cello Sect",    "Contrabass",
        "Vocal Double",  "Harmony Hi",    "Harmony Lo",    "Choir L",
        "Choir R",       "Concert Harp",  "Audience L",    "Audience R"
    };
    if (idx < 64U) {
        std::snprintf(out, 24, "%s", kCore64[idx]);
        return;
    }
    if (idx < 80U)       std::snprintf(out, 24, "Violin I-%02u",  idx - 63U);
    else if (idx < 96U)  std::snprintf(out, 24, "Violin II-%02u", idx - 79U);
    else if (idx < 108U) std::snprintf(out, 24, "Viola %02u",     idx - 95U);
    else if (idx < 120U) std::snprintf(out, 24, "Cello %02u",     idx - 107U);
    else if (idx < 128U) std::snprintf(out, 24, "Bass Desk %02u", idx - 119U);
    else if (idx < 136U) std::snprintf(out, 24, "Woodwind %02u",  idx - 127U);
    else if (idx < 144U) std::snprintf(out, 24, "FrenchHorn %u",  idx - 135U);
    else if (idx < 152U) std::snprintf(out, 24, "Brass Desk %u",  idx - 143U);
    else if (idx < 168U) std::snprintf(out, 24, "Choir Vox %02u", idx - 151U);
    else if (idx < 184U) std::snprintf(out, 24, "Perc Stage %02u",idx - 167U);
    else if (idx < 200U) std::snprintf(out, 24, "Synth Lyr %02u", idx - 183U);
    else if (idx < 216U) std::snprintf(out, 24, "Guitar Cab %02u",idx - 199U);
    else if (idx < 232U) std::snprintf(out, 24, "Vocal Mic %02u", idx - 215U);
    else                 std::snprintf(out, 24, "Hall Amb %02u",  idx - 231U);
}

inline std::string demo_track_name(uint32_t idx) {
    char buf[24]{};
    format_demo_track_name(idx, buf);
    return std::string(buf);
}

constexpr uint32_t kEnsembleVoices     = 32U;
constexpr uint32_t kEnsembleLoopSec    = 8U; /* 4 bars @ 120 BPM, seamless loop */
constexpr uint32_t kEnsembleLoopFrames = kEnsembleLoopSec * kMtTargetRate; /* 384,000 samples */

/* Map any channel 0..255 to one of the 32 synthesized musical voices + Haas desk offset */
inline void map_ensemble_channel(uint32_t ch, uint32_t &voice_out, uint32_t &delay_smp_out, float &gain_out) noexcept {
    if (ch < 32U) {
        voice_out     = ch;
        delay_smp_out = 0U;
        gain_out      = 1.0f;
        return;
    }
    if (ch < 64U) {
        static const uint8_t kMap32_63[32] = {
            8,  9, 10, 11, 20, 21, 11, 17,
            5,  6, 22, 13,  7, 25, 24, 25,
            28, 29, 28, 29, 30, 31, 30, 12,
            14, 15, 15, 30, 31, 24, 18, 19
        };
        voice_out     = kMap32_63[ch - 32U];
        delay_smp_out = ((ch - 31U) * 37U) % 480U;
        gain_out      = 0.84f;
        return;
    }
    /* Symphonic / Arena channels 64..255: match instrument family with unique desk delay (2..18 ms) */
    if (ch < 120U)      voice_out = (ch & 1U) ? 31U : 30U; /* Strings */
    else if (ch < 128U) voice_out = 5U;                    /* Contrabass */
    else if (ch < 152U) voice_out = (ch & 1U) ? 29U : 28U; /* Woodwinds & Brass */
    else if (ch < 168U) voice_out = 15U;                   /* Choir */
    else if (ch < 184U) voice_out = (ch & 1U) ? 21U : 20U; /* Percussion */
    else if (ch < 200U) voice_out = (ch & 1U) ? 25U : 7U;  /* Synths & Keys */
    else if (ch < 216U) voice_out = (ch & 1U) ? 23U : 6U;  /* Guitar Stacks */
    else if (ch < 232U) voice_out = (ch & 1U) ? 15U : 14U; /* Vocal Mics */
    else                voice_out = (ch & 1U) ? 19U : 18U; /* Hall Ambience */
    delay_smp_out = 96U + ((ch * 73U) % 768U);
    gain_out      = 0.72f + 0.14f * static_cast<float>((ch * 17U) & 3U) * 0.33f;
}

/* Synthesizes 32 distinct, harmonically coherent musical stems (Am9 -> Fmaj7 -> Cmaj9 -> G6 @ 120 BPM)
 * at studio stem levels (-24..-14 dBFS), strictly ZERO 1 kHz sine tone! */
inline void build_musical_ensemble_table(std::vector<int32_t> &table) {
    table.assign(static_cast<size_t>(kEnsembleVoices) * kEnsembleLoopFrames, 0);
    constexpr double kTwoPi   = 6.28318530717958647692;
    constexpr double kInvRate = 1.0 / static_cast<double>(kMtTargetRate);
    constexpr uint32_t kBeat  = 24000U; /* 0.500 s @ 120 BPM */
    constexpr uint32_t kStep16= 6000U;  /* 16th note = 0.125 s */

    /* 4-bar chord voicings (Hz): Am9, Fmaj7, Cmaj9, G6 */
    static constexpr double kBassHz[4]     = { 55.000, 43.654, 65.406, 48.999 };
    static constexpr double kChordHz[4][4] = {
        { 220.000, 261.626, 329.628, 391.995 }, /* Am7 */
        { 174.614, 220.000, 261.626, 329.628 }, /* Fmaj7 */
        { 130.813, 195.998, 246.942, 293.665 }, /* Cmaj9 */
        { 195.998, 246.942, 293.665, 329.628 }  /* G6 */
    };
    /* 16-step melodic motif (Hz) per bar for Lead Guitar & Vocal phrasing */
    static constexpr double kMelodyHz[16] = {
        440.00, 523.25, 659.25, 587.33,  523.25, 440.00, 392.00, 440.00,
        349.23, 440.00, 523.25, 659.25,  587.33, 523.25, 493.88, 392.00
    };

    double lp_snare = 0.0, lp_hat = 0.0, hp_hat_prev = 0.0, lp_room_l = 0.0, lp_room_r = 0.0;
    double kick_ph = 0.0, bass_ph = 0.0, mel_ph = 0.0, vox_ph = 0.0;

    for (uint32_t f = 0; f < kEnsembleLoopFrames; ++f) {
        const double t        = static_cast<double>(f) * kInvRate;
        const uint32_t bar    = (f / (kBeat * 4U)) & 3U;
        const uint32_t step16 = (f / kStep16) & 15U;
        const double step_t   = static_cast<double>(f % kStep16) * kInvRate;
        const uint32_t beat_in_bar = (f / kBeat) & 3U;
        const double beat_t   = static_cast<double>(f % kBeat) * kInvRate;

        /* Deterministic zero-DC white noise -> warm filtered percussion */
        uint32_t rng = (f * 747796405U + 2891336453U);
        rng = ((rng >> ((rng >> 28U) + 4U)) ^ rng) * 277803737U;
        const double white = static_cast<double>(static_cast<int32_t>(rng ^ (rng >> 22U))) * (1.0 / 2147483648.0);
        lp_snare += 0.22 * (white - lp_snare);
        const double hp_in = white - hp_hat_prev;
        hp_hat_prev = white;
        lp_hat += 0.45 * (hp_in - lp_hat);

        /* Smooth raised-cosine 10 ms micro-fade at loop edges (frames 0..480 and end-480..end) */
        double loop_win = 1.0;
        if (f < 480U) loop_win = 0.5 * (1.0 - std::cos(3.14159265358979323846 * static_cast<double>(f) / 480.0));
        else if (f + 480U > kEnsembleLoopFrames) loop_win = 0.5 * (1.0 - std::cos(3.14159265358979323846 * static_cast<double>(kEnsembleLoopFrames - f) / 480.0));

        float v[kEnsembleVoices]{};

        /* 0 & 8: Kick In / Kick Out (groove on steps 0, 6, 8, 11) */
        const bool is_kick = (step16 == 0U || step16 == 6U || step16 == 8U || step16 == 10U);
        if (is_kick) {
            if (f % kStep16 == 0U) kick_ph = 0.0;
            const double kf = 50.0 + 105.0 * std::exp(-step_t * 38.0);
            kick_ph += kTwoPi * kf * kInvRate;
            const double kenv = std::exp(-step_t * 16.0);
            v[0] = static_cast<float>(0.175 * kenv * std::tanh(1.4 * std::sin(kick_ph)));
            v[8] = static_cast<float>(0.155 * std::exp(-step_t * 11.0) * std::sin(kick_ph * 0.96));
        }

        /* 1 & 9: Snare Top / Snare Bot (beats 2 & 4 + ghost note on step 15) */
        const bool main_snare  = (beat_in_bar == 1U || beat_in_bar == 3U);
        const bool ghost_snare = (step16 == 15U);
        if (main_snare || ghost_snare) {
            const double st = main_snare ? beat_t : step_t;
            const double amp = main_snare ? 0.165 : 0.065;
            const double body = std::exp(-st * 26.0) * (0.65 * std::sin(kTwoPi * 186.0 * st) + 0.35 * std::sin(kTwoPi * 332.0 * st));
            const double snap = std::exp(-st * 19.0) * lp_snare;
            v[1] = static_cast<float>(amp * (0.58 * body + 0.42 * snap));
            v[9] = static_cast<float>(amp * (0.25 * body + 0.75 * snap));
        }

        /* 2 & 17: Hi-Hat & Ride Cymbal (16th groove with offbeat accent) */
        {
            const double h_amp = ((step16 & 1U) == 0U) ? 0.085 : (((step16 & 3U) == 2U) ? 0.115 : 0.050);
            const double henv  = std::exp(-step_t * (((step16 == 14U)) ? 14.0 : 46.0));
            const double metal = 0.65 * lp_hat + 0.35 * std::sin(kTwoPi * 3470.0 * t) * std::sin(kTwoPi * 5190.0 * t);
            v[2]  = static_cast<float>(h_amp * henv * metal);
            v[17] = static_cast<float>(((step16 & 1U) == 0U ? 0.075 : 0.030) * std::exp(-step_t * 12.0) *
                                       (0.5 * lp_hat + 0.5 * std::sin(kTwoPi * 2640.0 * t)));
        }

        /* 10, 11, 16: Toms (musical fill on bar 3 steps 12..15) */
        if (bar == 3U && step16 >= 12U) {
            const uint32_t ti = step16 - 12U;
            const double tf = (ti == 0U) ? 148.0 : ((ti == 1U) ? 124.0 : 92.0);
            const double tsig = 0.16 * std::exp(-step_t * 15.0) * std::sin(kTwoPi * (tf + 35.0 * std::exp(-step_t * 28.0)) * step_t);
            if (ti == 0U)      v[10] = static_cast<float>(tsig);
            else if (ti == 1U) v[16] = static_cast<float>(tsig);
            else               v[11] = static_cast<float>(tsig);
        }

        /* 3, 4, 18, 19: Stereo Overheads & Drum Room */
        v[3] = 0.55f * (v[0] + v[1]) + 0.72f * v[2] + 0.65f * v[10] + 0.30f * v[11];
        v[4] = 0.55f * (v[0] + v[1]) + 0.75f * v[17] + 0.30f * v[10] + 0.68f * v[11] + 0.60f * v[16];
        lp_room_l += 0.08 * (static_cast<double>(v[3]) - lp_room_l);
        lp_room_r += 0.08 * (static_cast<double>(v[4]) - lp_room_r);
        v[18] = static_cast<float>(0.78 * lp_room_l);
        v[19] = static_cast<float>(0.78 * lp_room_r);

        /* 20 & 21: Latin/Studio Percussion (Conga & Shaker) */
        if (step16 == 3U || step16 == 7U || step16 == 11U || step16 == 14U) {
            const double cf = (step16 == 7U) ? 245.0 : 185.0;
            v[20] = static_cast<float>(0.11 * std::exp(-step_t * 22.0) * std::sin(kTwoPi * cf * step_t));
        }
        v[21] = static_cast<float>(0.055 * (0.5 + 0.5 * std::sin(kTwoPi * 8.0 * t)) * lp_snare);

        /* 5 & 12: Bass DI & Bass Amp (8th-note warm finger groove with fifths) */
        {
            const uint32_t eighth = (f / (kStep16 * 2U)) & 7U;
            const double et = static_cast<double>(f % (kStep16 * 2U)) * kInvRate;
            const double bf = kBassHz[bar] * ((eighth == 3U || eighth == 7U) ? 1.4983 : 1.0);
            bass_ph += kTwoPi * bf * kInvRate;
            const double benv = (0.35 + 0.65 * std::exp(-et * 7.5)) * (1.0 - std::exp(-et * 180.0));
            const double bwave = 0.68 * std::sin(bass_ph) + 0.23 * std::sin(bass_ph * 2.0) + 0.09 * std::sin(bass_ph * 3.0);
            v[5]  = static_cast<float>(0.165 * benv * bwave);
            v[12] = static_cast<float>(0.145 * benv * std::tanh(1.6 * bwave));
        }

        /* 6, 22, 23: Rhythm Guitar & Stereo Acoustic Guitars (strummed 8th chords) */
        {
            const double et = static_cast<double>(f % (kStep16 * 2U)) * kInvRate;
            const double senv = (0.25 + 0.75 * std::exp(-et * 11.0)) * (1.0 - std::exp(-et * 220.0));
            double csum_l = 0.0, csum_r = 0.0;
            for (int n = 0; n < 4; ++n) {
                const double w = kTwoPi * kChordHz[bar][n] * t;
                const double tone = 0.70 * std::sin(w) + 0.22 * std::sin(2.0 * w) + 0.08 * std::sin(3.0 * w);
                csum_l += tone * (n & 1 ? 0.6 : 1.0);
                csum_r += std::sin(w + 0.25 * (n + 1)) * (n & 1 ? 1.0 : 0.65);
            }
            v[6]  = static_cast<float>(0.042 * senv * std::tanh(1.2 * csum_l));
            v[22] = static_cast<float>(0.038 * senv * csum_l);
            v[23] = static_cast<float>(0.038 * senv * csum_r);
        }

        /* 7, 24, 25, 26, 27: Keys Rhodes, Grand Piano L/R, Hammond B3 L/R */
        {
            const double bt = static_cast<double>(f % (kBeat * 2U)) * kInvRate;
            const double kenv = (0.45 + 0.55 * std::exp(-bt * 2.8)) * (1.0 - std::exp(-bt * 120.0));
            const double rot  = 0.78 + 0.22 * std::sin(kTwoPi * 5.6 * t);
            double rh = 0.0, org_l = 0.0, org_r = 0.0;
            for (int n = 0; n < 4; ++n) {
                const double hz = kChordHz[bar][n];
                rh    += std::sin(kTwoPi * hz * t + 0.25 * std::sin(kTwoPi * hz * 2.0 * t) * std::exp(-bt * 6.0));
                org_l += 0.6 * std::sin(kTwoPi * hz * t) + 0.3 * std::sin(kTwoPi * hz * 2.002 * t);
                org_r += 0.6 * std::sin(kTwoPi * hz * 1.001 * t + 0.4) + 0.3 * std::sin(kTwoPi * hz * 1.998 * t);
            }
            /* Arpeggiated Grand Piano 16th notes */
            const double arp_hz = kChordHz[bar][step16 & 3U] * ((step16 >= 8U) ? 2.0 : 1.0);
            const double penv   = std::exp(-step_t * 10.5) * (1.0 - std::exp(-step_t * 300.0));
            const double pnote  = penv * (0.72 * std::sin(kTwoPi * arp_hz * t) + 0.28 * std::sin(kTwoPi * arp_hz * 2.0 * t));
            v[7]  = static_cast<float>(0.036 * kenv * rh);
            v[24] = static_cast<float>(0.115 * pnote * ((step16 & 1U) ? 0.65 : 1.0));
            v[25] = static_cast<float>(0.115 * pnote * ((step16 & 1U) ? 1.0 : 0.65));
            v[26] = static_cast<float>(0.032 * rot * org_l);
            v[27] = static_cast<float>(0.032 * rot * org_r);
        }

        /* 13, 14, 15: Lead Guitar, Lead Vocal (formant-shaped legato), Backing Vocals */
        {
            const uint32_t m_idx = ((bar * 4U + (step16 >> 1U)) & 15U);
            const double m_hz = kMelodyHz[m_idx];
            const double vib  = 1.0 + 0.0045 * std::sin(kTwoPi * 5.3 * t);
            mel_ph += kTwoPi * m_hz * vib * kInvRate;
            vox_ph += kTwoPi * (m_hz * 0.5) * vib * kInvRate;
            const double nt = static_cast<double>(f % (kStep16 * 2U)) * kInvRate;
            const double menv = (1.0 - std::exp(-nt * 90.0)) * std::exp(-nt * 3.8);
            v[13] = static_cast<float>(0.105 * menv * std::tanh(1.5 * std::sin(mel_ph)));
            /* Warm vocal-like formant blend (fundamental + 2nd + 3rd harmonic envelope, zero harsh sine) */
            const double vox_env = (1.0 - std::exp(-nt * 35.0)) * (0.55 + 0.45 * std::exp(-nt * 2.2));
            v[14] = static_cast<float>(0.115 * vox_env * (0.52 * std::sin(vox_ph) + 0.33 * std::sin(vox_ph * 2.0) + 0.15 * std::sin(vox_ph * 3.0)));
            v[15] = static_cast<float>(0.075 * vox_env * (0.5 * std::sin(kTwoPi * kChordHz[bar][1] * vib * t) +
                                                          0.5 * std::sin(kTwoPi * kChordHz[bar][2] * vib * t)));
        }

        /* 28, 29, 30, 31: Brass Horns L/R & Symphonic Strings L/R */
        {
            const double bar_t = static_cast<double>(f % (kBeat * 4U)) * kInvRate;
            const double br_env = (bar_t < 0.75) ? ((1.0 - std::exp(-bar_t * 45.0)) * std::exp(-bar_t * 2.6)) : 0.0;
            const double st_env = 0.65 + 0.35 * std::sin(kTwoPi * 0.25 * t);
            double br_l = 0.0, br_r = 0.0, str_l = 0.0, str_r = 0.0;
            for (int n = 0; n < 4; ++n) {
                const double hz = kChordHz[bar][n];
                br_l  += 0.55 * std::sin(kTwoPi * hz * t) + 0.45 * std::sin(kTwoPi * hz * 2.0 * t);
                br_r  += 0.55 * std::sin(kTwoPi * hz * 1.0015 * t + 0.3) + 0.45 * std::sin(kTwoPi * hz * 2.003 * t);
                str_l += 0.65 * std::sin(kTwoPi * hz * 2.001 * t + 0.1 * n) + 0.35 * std::sin(kTwoPi * hz * 0.999 * t);
                str_r += 0.65 * std::sin(kTwoPi * hz * 1.999 * t + 0.5 + 0.1 * n) + 0.35 * std::sin(kTwoPi * hz * 1.002 * t);
            }
            v[28] = static_cast<float>(0.036 * br_env * br_l);
            v[29] = static_cast<float>(0.036 * br_env * br_r);
            v[30] = static_cast<float>(0.034 * st_env * str_l);
            v[31] = static_cast<float>(0.034 * st_env * str_r);
        }

        for (uint32_t vc = 0; vc < kEnsembleVoices; ++vc) {
            table[static_cast<size_t>(vc) * kEnsembleLoopFrames + f] =
                float_to_i24(static_cast<float>(static_cast<double>(v[vc]) * loop_win));
        }
    }
}

inline bool generate_demo_session(const std::string &session_id, const std::string &title,
                                  uint32_t num_channels, uint32_t duration_sec, SessionMeta &out_meta) {
    num_channels = std::clamp(num_channels, 2U, kMtMaxCh);
    duration_sec = std::clamp(duration_sec, 4U, 120U);
    ::mkdir(kMtRootDir, 0755);
    std::string sdir = std::string(kMtRootDir) + "/" + session_id;
    ::mkdir(sdir.c_str(), 0755);
    std::string lin_path = sdir + "/session_linear.rf64";

    const uint64_t total_frames = static_cast<uint64_t>(duration_sec) * kMtTargetRate;
    int fd = ::open(lin_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (!write_rf64_header(fd, static_cast<uint16_t>(num_channels), kMtTargetRate, total_frames)) {
        ::close(fd);
        return false;
    }

    std::vector<int32_t> ens_table;
    build_musical_ensemble_table(ens_table);

    std::vector<uint32_t> ch_voice(num_channels);
    std::vector<uint32_t> ch_delay(num_channels);
    std::vector<float>    ch_gain(num_channels);
    for (uint32_t c = 0; c < num_channels; ++c) {
        map_ensemble_channel(c, ch_voice[c], ch_delay[c], ch_gain[c]);
    }

    constexpr uint32_t kChunk = 2048U;
    std::vector<uint8_t> out_bytes(static_cast<size_t>(kChunk) * num_channels * 3U);

    uint64_t done = 0;
    while (done < total_frames) {
        uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(kChunk, total_frames - done));
        uint8_t *dst = out_bytes.data();
        for (uint32_t i = 0; i < n; ++i) {
            const uint64_t f = done + i;
            for (uint32_t c = 0; c < num_channels; ++c) {
                const uint32_t lf = static_cast<uint32_t>((f + ch_delay[c]) % kEnsembleLoopFrames);
                const int32_t raw = ens_table[static_cast<size_t>(ch_voice[c]) * kEnsembleLoopFrames + lf];
                const int32_t v   = (ch_gain[c] >= 0.999f)
                    ? raw
                    : clamp_i24(static_cast<int64_t>(std::lrintf(static_cast<float>(raw) * ch_gain[c])));
                dst[0] = static_cast<uint8_t>(v & 0xFF);
                dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                dst[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
                dst += 3;
            }
        }
        if (!write_all_fd(fd, out_bytes.data(), static_cast<size_t>(n) * num_channels * 3U)) {
            ::close(fd);
            return false;
        }
        done += n;
    }
    ::fdatasync(fd);
    ::close(fd);

    out_meta = SessionMeta{};
    out_meta.id           = session_id;
    out_meta.title        = title.empty() ? ("Музичний ансамбль " + std::to_string(num_channels) + " кан.") : title;
    out_meta.linear_path  = lin_path;
    out_meta.source_type  = "demo";
    out_meta.channels     = num_channels;
    out_meta.sample_rate  = kMtTargetRate;
    out_meta.total_frames = total_frames;
    out_meta.bytes        = 80ULL + total_frames * num_channels * 3ULL;
    out_meta.tracks.reserve(num_channels);
    for (uint32_t c = 0; c < num_channels; ++c) {
        out_meta.tracks.emplace_back(demo_track_name(c));
    }
    return write_session_json(sdir, out_meta);
}

/* ============================================================================
 * Finalize Uploaded Stems (WAV/RF64/BW64/TAR -> PolyphaseAsrc 48k -> Linear RF64)
 * ============================================================================ */
inline bool finalize_uploaded_session(const std::string &session_id, const std::string &title, SessionMeta &out_meta) {
    std::string sdir = std::string(kMtRootDir) + "/" + session_id;
    std::string rdir = sdir + "/raw";
    struct stat st{};
    if (::stat(rdir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        rdir = sdir;
    }

    /* 1. Extract any uncompressed .tar archives in raw dir */
    {
        DIR *d = ::opendir(rdir.c_str());
        if (!d) return false;
        std::vector<std::string> tars;
        struct dirent *de;
        while ((de = ::readdir(d)) != nullptr) {
            std::string nm(de->d_name);
            if (nm.size() > 4 && nm.substr(nm.size() - 4) == ".tar") {
                tars.push_back(rdir + "/" + nm);
            }
        }
        ::closedir(d);
        for (const auto &tp : tars) {
            (void)extract_tar_stems(tp, rdir);
        }
    }

    /* 2. Collect all .wav/.rf64/.bw64 stems sorted lexicographically */
    std::vector<std::string> files;
    {
        DIR *d = ::opendir(rdir.c_str());
        if (!d) return false;
        struct dirent *de;
        while ((de = ::readdir(d)) != nullptr) {
            std::string nm(de->d_name);
            if (nm == "session_linear.rf64" || nm.empty() || nm[0] == '.') continue;
            std::string low = nm;
            for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            bool ok_ext = (low.size() > 4 && low.substr(low.size() - 4) == ".wav") ||
                          (low.size() > 5 && (low.substr(low.size() - 5) == ".rf64" ||
                                              low.substr(low.size() - 5) == ".bw64"));
            if (ok_ext) files.push_back(nm);
        }
        ::closedir(d);
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) return false;

    /* Full-range 32-tap Kaiser-Sinc Polyphase Resampler (44.1/88.2/96 -> 48 kHz on CPU 11)
     * powered by ulac::sync::PolyphaseAsrc::convolve_32_simd + kAsrcTable (256 subphases). */
    struct OfflinePolyphaseSrc {
        uint32_t ch = 0;
        uint64_t step_q32 = 1ULL << 32;
        uint64_t phase_q32 = 0;
        std::vector<int32_t> hist; /* ch * 32 */
        std::vector<int32_t> lin;  /* 32 + max_in */

        void init(uint32_t num_ch, uint32_t src_rate, uint32_t dst_rate) {
            ch = num_ch;
            step_q32 = static_cast<uint64_t>(std::llround(
                (static_cast<double>(src_rate) / static_cast<double>(dst_rate)) * 4294967296.0));
            phase_q32 = 0;
            hist.assign(static_cast<size_t>(num_ch) * ulac::sync::kAsrcTaps, 0);
            lin.assign(ulac::sync::kAsrcTaps + 2048U, 0);
        }

        uint32_t process(const int32_t *in_p, uint32_t in_stride, uint32_t in_frames,
                         int32_t *out_p, uint32_t out_stride, uint32_t max_out) {
            constexpr uint32_t kTaps = ulac::sync::kAsrcTaps;
            if (lin.size() < kTaps + in_frames) lin.resize(kTaps + in_frames, 0);
            const uint64_t limit_q32 = static_cast<uint64_t>(in_frames) << 32;
            uint32_t produced = 0;
            const uint64_t start_ph = phase_q32;

            for (uint32_t c = 0; c < ch; ++c) {
                std::memcpy(lin.data(), &hist[static_cast<size_t>(c) * kTaps], sizeof(int32_t) * kTaps);
                std::memcpy(lin.data() + kTaps, &in_p[static_cast<size_t>(c) * in_stride], sizeof(int32_t) * in_frames);
                uint64_t ph = start_ph;
                uint32_t n = 0;
                while (ph < limit_q32 && n < max_out) {
                    const uint32_t ip    = static_cast<uint32_t>(ph >> 32);
                    const uint32_t frac  = static_cast<uint32_t>(ph & 0xFFFFFFFFULL);
                    const uint32_t sub   = frac >> 24; /* 0..255 */
                    const int32_t  alpha = static_cast<int32_t>((frac >> 9) & 0x7FFFU); /* Q15 */
                    out_p[static_cast<size_t>(c) * out_stride + n] =
                        ulac::sync::PolyphaseAsrc::convolve_32_simd(
                            lin.data() + ip,
                            ulac::sync::kAsrcSincQ24[sub],
                            ulac::sync::kAsrcSincQ24[sub + 1U],
                            alpha);
                    ph += step_q32;
                    ++n;
                }
                std::memcpy(&hist[static_cast<size_t>(c) * kTaps],
                            lin.data() + in_frames, sizeof(int32_t) * kTaps);
                if (c == 0U) {
                    produced = n;
                    phase_q32 = ph - limit_q32;
                }
            }
            return produced;
        }
    };

    struct StemJob {
        std::string filename;
        std::string path;
        WavStreamReader reader;
        OfflinePolyphaseSrc asrc;
        bool need_src = false;
        uint32_t out_ch_start = 0;
        uint32_t ch_count = 0;
        uint64_t expected_out_frames = 0;
        std::vector<int32_t> src_in;
        std::vector<int32_t> src_out;
        std::vector<int32_t> fifo; /* Planar per-channel FIFO for SRC output alignment */
        uint32_t fifo_len = 0;
        std::vector<uint8_t> rd_scratch;
        bool eof = false;
    };

    std::vector<std::unique_ptr<StemJob>> stems;
    uint32_t total_ch = 0;
    uint64_t max_out_frames = 0;
    uint32_t resampled_cnt = 0;
    std::vector<std::string> track_names;

    constexpr uint32_t kInChunk = 1024U;
    constexpr uint32_t kOutChunk = 1024U;
    constexpr uint32_t kFifoCap = 8192U;

    for (const auto &fn : files) {
        auto sj = std::make_unique<StemJob>();
        sj->filename = fn;
        sj->path = rdir + "/" + fn;
        if (!sj->reader.open(sj->path)) continue;
        const auto &wi = sj->reader.info();
        if (total_ch + wi.channels > kMtMaxCh) break;

        sj->out_ch_start = total_ch;
        sj->ch_count = wi.channels;
        sj->need_src = (wi.sample_rate != kMtTargetRate);
        if (sj->need_src) {
            ++resampled_cnt;
            sj->asrc.init(wi.channels, wi.sample_rate, kMtTargetRate);
            sj->expected_out_frames = static_cast<uint64_t>(
                std::llround(static_cast<double>(wi.total_frames) * static_cast<double>(kMtTargetRate) /
                             static_cast<double>(wi.sample_rate)));
            sj->src_in.resize(static_cast<size_t>(wi.channels) * kInChunk, 0);
            sj->src_out.resize(static_cast<size_t>(wi.channels) * 4096U, 0);
            sj->fifo.resize(static_cast<size_t>(wi.channels) * kFifoCap, 0);
        } else {
            sj->expected_out_frames = wi.total_frames;
            sj->src_in.resize(static_cast<size_t>(wi.channels) * kOutChunk, 0);
        }

        for (uint32_t c = 0; c < wi.channels; ++c) {
            track_names.push_back(parse_track_name(fn, c, wi.channels));
        }
        total_ch += wi.channels;
        if (sj->expected_out_frames > max_out_frames) max_out_frames = sj->expected_out_frames;
        stems.push_back(std::move(sj));
    }

    if (stems.empty() || total_ch == 0 || max_out_frames == 0) return false;

    std::string lin_path = sdir + "/session_linear.rf64";
    int ofd = ::open(lin_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (ofd < 0) return false;
    if (!write_rf64_header(ofd, static_cast<uint16_t>(total_ch), kMtTargetRate, max_out_frames)) {
        ::close(ofd);
        return false;
    }

    std::vector<int32_t> mix_planar(static_cast<size_t>(total_ch) * kOutChunk, 0);
    std::vector<uint8_t> out_packed(static_cast<size_t>(kOutChunk) * total_ch * 3U, 0);

    uint64_t written_frames = 0;
    while (written_frames < max_out_frames) {
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(kOutChunk, max_out_frames - written_frames));
        std::fill(mix_planar.begin(), mix_planar.end(), 0);

        for (auto &sj : stems) {
            const uint32_t nch = sj->ch_count;
            if (!sj->need_src) {
                /* Bit-exact 48 kHz path */
                uint32_t got = sj->reader.read_planar_i24(sj->src_in.data(), kOutChunk, n, sj->rd_scratch);
                for (uint32_t c = 0; c < nch; ++c) {
                    int32_t *dst_c = &mix_planar[(sj->out_ch_start + c) * kOutChunk];
                    const int32_t *src_c = &sj->src_in[c * kOutChunk];
                    if (got > 0) std::memcpy(dst_c, src_c, sizeof(int32_t) * got);
                }
            } else {
                /* PolyphaseAsrc 44.1 / 88.2 / 96 kHz -> 48 kHz resampling path */
                while (sj->fifo_len < n && !sj->eof) {
                    uint32_t got = sj->reader.read_planar_i24(sj->src_in.data(), kInChunk, kInChunk, sj->rd_scratch);
                    if (got == 0) {
                        sj->eof = true;
                        break;
                    }
                    uint32_t produced = sj->asrc.process(
                        sj->src_in.data(), kInChunk, got,
                        sj->src_out.data(), 4096U, 4096U);
                    uint32_t take = std::min(produced, kFifoCap - sj->fifo_len);
                    for (uint32_t c = 0; c < nch; ++c) {
                        std::memcpy(&sj->fifo[c * kFifoCap + sj->fifo_len],
                                    &sj->src_out[c * 4096U], sizeof(int32_t) * take);
                    }
                    sj->fifo_len += take;
                }
                uint32_t copy_n = std::min(n, sj->fifo_len);
                for (uint32_t c = 0; c < nch; ++c) {
                    int32_t *dst_c = &mix_planar[(sj->out_ch_start + c) * kOutChunk];
                    int32_t *f_c   = &sj->fifo[c * kFifoCap];
                    if (copy_n > 0) {
                        std::memcpy(dst_c, f_c, sizeof(int32_t) * copy_n);
                        uint32_t rem = sj->fifo_len - copy_n;
                        if (rem > 0) std::memmove(f_c, f_c + copy_n, sizeof(int32_t) * rem);
                    }
                }
                sj->fifo_len -= copy_n;
            }
        }

        uint8_t *dst = out_packed.data();
        for (uint32_t i = 0; i < n; ++i) {
            for (uint32_t c = 0; c < total_ch; ++c) {
                int32_t v = mix_planar[c * kOutChunk + i];
                dst[0] = static_cast<uint8_t>(v & 0xFF);
                dst[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
                dst[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
                dst += 3;
            }
        }
        if (!write_all_fd(ofd, out_packed.data(), static_cast<size_t>(n) * total_ch * 3U)) {
            ::close(ofd);
            return false;
        }
        written_frames += n;
    }

    ::fdatasync(ofd);
    ::close(ofd);

    out_meta = SessionMeta{};
    out_meta.id              = session_id;
    out_meta.title           = title.empty() ? session_id : title;
    out_meta.linear_path     = lin_path;
    out_meta.source_type     = "upload";
    out_meta.channels        = total_ch;
    out_meta.sample_rate     = kMtTargetRate;
    out_meta.total_frames    = max_out_frames;
    out_meta.bytes           = 80ULL + max_out_frames * total_ch * 3ULL;
    out_meta.resampled_stems = resampled_cnt;
    out_meta.tracks          = std::move(track_names);
    return write_session_json(sdir, out_meta);
}

inline bool import_vault_session(const std::string &vault_filename, const std::string &session_id,
                                 const std::string &title, SessionMeta &out_meta) {
    std::string safe = sanitize_id(vault_filename);
    if (safe.empty()) return false;
    std::string vpath = "/var/rec/" + safe;
    WavStreamReader rd;
    if (!rd.open(vpath)) return false;
    const auto &wi = rd.info();
    if (wi.sample_rate != kMtTargetRate || wi.channels == 0 || wi.channels > kMtMaxCh) return false;

    ::mkdir(kMtRootDir, 0755);
    std::string sdir = std::string(kMtRootDir) + "/" + session_id;
    ::mkdir(sdir.c_str(), 0755);

    struct stat st{};
    uint64_t fsz = (::stat(vpath.c_str(), &st) == 0) ? static_cast<uint64_t>(st.st_size) : wi.data_bytes;

    out_meta = SessionMeta{};
    out_meta.id           = session_id;
    out_meta.title        = title.empty() ? ("Vault: " + safe) : title;
    out_meta.linear_path  = vpath; /* Zero-copy reference into /var/rec/ */
    out_meta.source_type  = "vault";
    out_meta.channels     = wi.channels;
    out_meta.sample_rate  = wi.sample_rate;
    out_meta.total_frames = wi.total_frames;
    out_meta.bytes        = fsz;
    out_meta.tracks.reserve(wi.channels);
    for (uint32_t c = 0; c < wi.channels; ++c) {
        char buf[24];
        if (c == 256U) std::snprintf(buf, sizeof(buf), "Stage PA.L");
        else if (c == 257U) std::snprintf(buf, sizeof(buf), "Stage PA.R");
        else if (c == 258U) std::snprintf(buf, sizeof(buf), "Cue PFL.L");
        else if (c == 259U) std::snprintf(buf, sizeof(buf), "Cue PFL.R");
        else std::snprintf(buf, sizeof(buf), "Vault Ch %03u", c + 1U);
        out_meta.tracks.emplace_back(buf);
    }
    return write_session_json(sdir, out_meta);
}

/* ============================================================================
 * Hard-RT Multitrack Player (CPU 11 Producer -> SPSC Ring -> CPU 4-9 Consumer)
 * ============================================================================ */
struct alignas(64) MtRingBlock {
    uint64_t frame_pos;
    uint16_t num_ch;
    uint16_t flags; /* bit0 = boundary_xfade (seek / A-B loop wrap / start) */
    uint32_t reserved;
    int32_t  pcm[kMtMaxCh * kMtBlockSamples]; /* Planar [ch * 48 + i], 24-bit signed */
};

class MultitrackPlayer {
public:
    MultitrackPlayer() = default;
    ~MultitrackPlayer() { shutdown(); }
    MultitrackPlayer(const MultitrackPlayer &) = delete;
    MultitrackPlayer &operator=(const MultitrackPlayer &) = delete;

    void init() {
        /* Pre-allocate SPSC ring & RT crossfade buffers ONCE at startup (rt_alloc == 0!) */
        ring_.resize(kMtRingSlots);
        prev_tail_.assign(kMtMaxCh * kMtFadeSamples, 0);
        last_out_.assign(kMtMaxCh, 0);
        last_slope_.assign(kMtMaxCh, 0);
        xfade_base_.assign(kMtMaxCh, 0);
        xfade_slope_.assign(kMtMaxCh, 0);
        for (uint32_t i = 0; i < kMtFadeSamples; ++i) {
            const double ph = 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(kMtFadeSamples);
            fade_lut_[i] = static_cast<float>(0.5 * (1.0 - std::cos(ph)));
        }
        stream_buf_.resize(4U * 1024U * 1024U); /* 4 MiB linear XFS read buffer on CPU 11 */
        stop_req_.store(false, std::memory_order_relaxed);
        worker_ = std::thread([this]() { worker_main(); });
    }

    void shutdown() {
        stop_req_.store(true, std::memory_order_release);
        if (worker_.joinable()) worker_.join();
        if (xfs_fd_ >= 0) { ::close(xfs_fd_); xfs_fd_ = -1; }
    }

    /* Called from RT thread (CPU 4-9) when chrono_remoted sends CHRONO_CMD_MT_LOAD */
    void request_load_from_req_file(uint8_t mode, uint8_t pin_to_ram, uint16_t lan_offset, uint8_t loop_en, bool auto_play = false) noexcept {
        req_mode_.store(mode, std::memory_order_relaxed);
        req_pin_.store(pin_to_ram, std::memory_order_relaxed);
        req_lan_off_.store(lan_offset, std::memory_order_relaxed);
        req_loop_.store(loop_en, std::memory_order_relaxed);
        req_autoplay_.store(auto_play ? 1U : 0U, std::memory_order_relaxed);
        load_seq_.fetch_add(1U, std::memory_order_release);
    }

    /* Instant Zero-Disk-Wait Built-in Musical Ensemble or Phase-Continuous Sine Triad (8..256 ch, rt_alloc == 0!) */
    void request_builtin_ensemble(uint16_t num_ch, uint8_t mode, uint8_t loop_en, bool auto_play, bool sine_triad = false) noexcept {
        req_builtin_ch_.store(static_cast<uint16_t>(std::clamp<uint32_t>(num_ch, 1U, kMtMaxCh)), std::memory_order_relaxed);
        req_builtin_sine_.store(sine_triad ? 1U : 0U, std::memory_order_relaxed);
        req_mode_.store(mode, std::memory_order_relaxed);
        req_loop_.store(loop_en ? 1U : 0U, std::memory_order_relaxed);
        req_autoplay_.store(auto_play ? 1U : 0U, std::memory_order_relaxed);
        builtin_seq_.fetch_add(1U, std::memory_order_release);
    }

    /* Called from RT thread (CPU 4-9) when chrono_remoted sends CHRONO_CMD_MT_JOB */
    void request_ingest_job(uint32_t job_id, uint32_t op, uint32_t ch, uint32_t dur_sec) noexcept {
        job_req_op_.store(op, std::memory_order_relaxed);
        job_req_ch_.store(ch, std::memory_order_relaxed);
        job_req_dur_.store(dur_sec, std::memory_order_relaxed);
        job_req_id_.store(job_id, std::memory_order_release);
    }

    /* Called from RT thread (CPU 4-9) on CHRONO_CMD_MT_TRANSPORT (100% lock-free, 0 allocs) */
    void handle_transport_rt(uint32_t act, uint32_t p1, uint32_t p2, uint32_t p3, int32_t trim_x10) noexcept {
        if (act == 0U) { /* STOP */
            state_.store(MT_STOPPED, std::memory_order_release);
            fade_dir_.store(-1, std::memory_order_relaxed);
            seek_target_.store(0ULL, std::memory_order_relaxed);
            seek_seq_.fetch_add(1U, std::memory_order_release);
        } else if (act == 1U) { /* PLAY */
            if (total_frames_.load(std::memory_order_acquire) > 0ULL) {
                state_.store(MT_PLAYING, std::memory_order_release);
                fade_dir_.store(1, std::memory_order_relaxed);
            }
        } else if (act == 2U) { /* PAUSE */
            state_.store(MT_PAUSED, std::memory_order_release);
            fade_dir_.store(-1, std::memory_order_relaxed);
        } else if (act == 3U) { /* SEEK (p1 = frame_lo, p2 = frame_hi) */
            uint64_t tgt = static_cast<uint64_t>(p1) | (static_cast<uint64_t>(p2) << 32);
            uint64_t tot = total_frames_.load(std::memory_order_acquire);
            if (tot > 0ULL && tgt >= tot) tgt = tot - 1ULL;
            seek_target_.store(tgt, std::memory_order_relaxed);
            seek_seq_.fetch_add(1U, std::memory_order_release);
            xfade_rem_ = kMtFadeSamples; /* 5 ms clickless micro-fade */
        } else if (act == 4U) { /* LOOP: p1=loop_a, p2=loop_b, p3=enable */
            loop_a_.store(p1, std::memory_order_relaxed);
            loop_b_.store(p2, std::memory_order_relaxed);
            loop_en_.store(p3 ? 1U : 0U, std::memory_order_release);
        } else if (act == 5U) { /* TRIM */
            trim_db_x10_.store(static_cast<int16_t>(std::clamp(trim_x10, -240, 120)), std::memory_order_relaxed);
        } else if (act == 6U) { /* MODE: p1=mode, p2=lan_offset, p3=pin_to_ram */
            mode_.store(static_cast<uint8_t>(std::min<uint32_t>(p1, 2U)), std::memory_order_release);
            lan_offset_.store(static_cast<uint16_t>(std::min<uint32_t>(p2, 255U)), std::memory_order_relaxed);
            if (p3 <= 1U && p3 != pin_to_ram_.load(std::memory_order_relaxed)) {
                req_mode_.store(mode_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                req_pin_.store(static_cast<uint8_t>(p3), std::memory_order_relaxed);
                req_lan_off_.store(lan_offset_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                req_loop_.store(loop_en_.load(std::memory_order_relaxed), std::memory_order_relaxed);
                load_seq_.fetch_add(1U, std::memory_order_release);
            }
        }
    }

    /* Called strictly on Hard-RT CPU 4-9 (0 allocs, 0 locks, 0 syscalls!).
     * Fills dst_planar[ch * 48 + i] for ch in [0..out_ch-1] if playing.
     * Returns true if audio was written into dst_planar. */
    bool consume_rt_block(int32_t *dst_planar, uint32_t &out_ch, uint8_t &out_mode, uint16_t &out_lan_off) noexcept {
        out_mode    = mode_.load(std::memory_order_acquire);
        out_lan_off = lan_offset_.load(std::memory_order_relaxed);
        out_ch      = channels_.load(std::memory_order_acquire);
        const uint8_t st = state_.load(std::memory_order_acquire);
        if (out_mode == MT_MODE_OFF || out_ch == 0U || st == MT_LOADING) return false;

        const bool want_play = (st == MT_PLAYING);
        if (!want_play && env_gain_ <= 0.0001f) return false;

        const uint64_t r = ring_r_.load(std::memory_order_relaxed);
        const uint64_t w = ring_w_.load(std::memory_order_acquire);
        if (r == w) {
            if (want_play) underruns_.fetch_add(1U, std::memory_order_relaxed);
            return false;
        }
        const MtRingBlock &blk = ring_[r & (kMtRingSlots - 1U)];
        const uint32_t nch = std::min<uint32_t>(blk.num_ch, kMtMaxCh);
        out_ch = nch;

        if ((blk.flags & 1U) != 0U) {
            /* C1-continuous anchor from the immediately preceding output sample (ZERO 240-sample jump-back!) */
            for (uint32_t c = 0; c < nch; ++c) {
                xfade_base_[c]  = last_out_[c];
                xfade_slope_[c] = std::clamp<int32_t>(last_slope_[c], -65536, 65536);
            }
            xfade_rem_ = kMtFadeSamples;
        }

        const int16_t trim_x10 = trim_db_x10_.load(std::memory_order_relaxed);
        const bool unity_trim  = (trim_x10 == 0);
        const float trim_lin   = unity_trim ? 1.0f : std::pow(10.0f, static_cast<float>(trim_x10) * 0.005f * 2.0f);
        const float env_step   = 1.0f / static_cast<float>(kMtFadeSamples);

        for (uint32_t i = 0; i < kMtBlockSamples; ++i) {
            if (want_play) env_gain_ = std::min(1.0f, env_gain_ + env_step);
            else           env_gain_ = std::max(0.0f, env_gain_ - env_step);

            const bool do_xf = (xfade_rem_ > 0U);
            const uint32_t xf_idx = do_xf ? (kMtFadeSamples - xfade_rem_) : 0U;
            const float xf_in  = do_xf ? fade_lut_[xf_idx] : 1.0f;
            const float xf_out = 1.0f - xf_in;
            const float damp   = do_xf ? (xf_out * xf_out) : 0.0f;
            const bool bit_exact = (unity_trim && !do_xf && env_gain_ >= 0.9999f);

            for (uint32_t c = 0; c < nch; ++c) {
                const int32_t cur = blk.pcm[c * kMtBlockSamples + i];
                int32_t out_v = cur;
                if (!bit_exact) {
                    float vf = static_cast<float>(cur);
                    if (do_xf) {
                        const float extrap = std::clamp(
                            static_cast<float>(xfade_base_[c]) +
                            static_cast<float>(xfade_slope_[c]) * static_cast<float>(xf_idx + 1U) * damp,
                            -8388608.0f, 8388607.0f);
                        vf = vf * xf_in + extrap * xf_out;
                    }
                    vf *= (env_gain_ * trim_lin);
                    out_v = clamp_i24(static_cast<int64_t>(std::lrintf(vf)));
                }
                dst_planar[c * kMtBlockSamples + i] = out_v;
                last_slope_[c] = out_v - last_out_[c];
                last_out_[c]   = out_v;
            }
            if (do_xf) --xfade_rem_;
        }

        pos_frame_.store(blk.frame_pos + kMtBlockSamples, std::memory_order_relaxed);
        ring_r_.store(r + 1ULL, std::memory_order_release);
        return true;
    }

    /* Check if CPU 11 loaded new session track names for CSPL2 publishing */
    uint32_t track_names_gen() const noexcept { return names_gen_.load(std::memory_order_acquire); }
    void copy_track_name(uint32_t ch, char *dst24) const noexcept {
        if (ch < kMtMaxCh) {
            std::memcpy(dst24, track_names_[ch].data(), 24);
            dst24[23] = '\0';
        }
    }

    void publish_telemetry(ChronoAudioState &st) const noexcept {
        st.mt_state        = state_.load(std::memory_order_relaxed);
        st.mt_mode         = mode_.load(std::memory_order_relaxed);
        st.mt_pin_to_ram   = pin_to_ram_.load(std::memory_order_relaxed);
        st.mt_loop_enabled = loop_en_.load(std::memory_order_relaxed);
        st.mt_channels     = channels_.load(std::memory_order_relaxed);
        st.mt_lan_offset   = lan_offset_.load(std::memory_order_relaxed);
        st.mt_trim_db_x10  = trim_db_x10_.load(std::memory_order_relaxed);
        st.mt_sample_rate  = kMtTargetRate;
        st.mt_underruns    = underruns_.load(std::memory_order_relaxed);
        st.mt_job_done_id  = job_done_id_.load(std::memory_order_relaxed);
        st.mt_job_err      = job_done_err_.load(std::memory_order_relaxed);
        st.mt_pos_frame    = pos_frame_.load(std::memory_order_relaxed);
        st.mt_total_frames = total_frames_.load(std::memory_order_relaxed);
        st.mt_loop_a_frame = loop_a_.load(std::memory_order_relaxed);
        st.mt_loop_b_frame = loop_b_.load(std::memory_order_relaxed);
        st.mt_ram_bytes    = ram_bytes_.load(std::memory_order_relaxed);
        std::memcpy(st.mt_session_id, session_id_buf_.data(), sizeof(st.mt_session_id));
        std::memcpy(st.mt_title, title_buf_.data(), sizeof(st.mt_title));
    }

private:
    void pin_cpu11() noexcept {
        cpu_set_t mask;
        CPU_ZERO(&mask);
        CPU_SET(11, &mask);
        ::sched_setaffinity(0, sizeof(mask), &mask);
    }

    void process_ingest_job(uint32_t jid) {
        const uint32_t op  = job_req_op_.load(std::memory_order_relaxed);
        const uint32_t ch  = job_req_ch_.load(std::memory_order_relaxed);
        const uint32_t dur = job_req_dur_.load(std::memory_order_relaxed);

        /* Read request metadata from /run/chrono_mt_job_req.json */
        std::string req_js;
        int rfd = ::open("/run/chrono_mt_job_req.json", O_RDONLY | O_CLOEXEC);
        if (rfd >= 0) {
            char buf[2048];
            ssize_t r = ::read(rfd, buf, sizeof(buf) - 1);
            if (r > 0) req_js.assign(buf, static_cast<size_t>(r));
            ::close(rfd);
        }
        std::string sid   = sanitize_id(extract_json_str(req_js, "session_id"));
        std::string title = extract_json_str(req_js, "title");
        std::string vfile = sanitize_id(extract_json_str(req_js, "vault_file"));
        if (sid.empty()) sid = "session_" + std::to_string(jid);

        SessionMeta meta{};
        bool ok = false;
        if (op == 1U) {
            ok = finalize_uploaded_session(sid, title, meta);
        } else if (op == 2U) {
            ok = generate_demo_session(sid, title, ch ? ch : 32U, dur ? dur : 16U, meta);
        } else if (op == 3U) {
            ok = import_vault_session(vfile, sid, title, meta);
        }

        std::ostringstream res;
        res << "{\"ok\":" << (ok ? "true" : "false")
            << ",\"job_id\":" << jid
            << ",\"session_id\":\"" << json_esc(meta.id.empty() ? sid : meta.id)
            << "\",\"title\":\"" << json_esc(meta.title)
            << "\",\"channels\":" << meta.channels
            << ",\"sample_rate\":" << meta.sample_rate
            << ",\"total_frames\":" << meta.total_frames
            << ",\"bytes\":" << meta.bytes
            << ",\"resampled_stems\":" << meta.resampled_stems
            << ",\"tracks\":[";
        for (size_t i = 0; i < meta.tracks.size(); ++i) {
            if (i) res << ",";
            res << "\"" << json_esc(meta.tracks[i]) << "\"";
        }
        res << "]}";
        int ofd = ::open("/run/chrono_mt_job_res.json.tmp", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (ofd >= 0) {
            std::string s = res.str();
            (void)write_all_fd(ofd, s.data(), s.size());
            ::close(ofd);
            (void)::rename("/run/chrono_mt_job_res.json.tmp", "/run/chrono_mt_job_res.json");
        }
        job_done_err_.store(ok ? 0U : 1U, std::memory_order_relaxed);
        job_done_id_.store(jid, std::memory_order_release);
    }

    bool load_session_on_cpu11() {
        state_.store(MT_LOADING, std::memory_order_release);
        std::string sid;
        int fd = ::open("/run/chrono_mt_load_req.txt", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[128]{};
            ssize_t r = ::read(fd, buf, sizeof(buf) - 1);
            if (r > 0) sid.assign(buf, static_cast<size_t>(r));
            ::close(fd);
        }
        while (!sid.empty() && (sid.back() == '\n' || sid.back() == '\r' || sid.back() == ' ')) sid.pop_back();
        sid = sanitize_id(sid);
        if (sid.empty()) {
            state_.store(MT_STOPPED, std::memory_order_release);
            return false;
        }

        SessionMeta meta{};
        std::string sdir = std::string(kMtRootDir) + "/" + sid;
        if (!load_session_json(sdir, meta)) {
            state_.store(MT_STOPPED, std::memory_order_release);
            return false;
        }

        WavStreamReader probe;
        if (!probe.open(meta.linear_path)) {
            state_.store(MT_STOPPED, std::memory_order_release);
            return false;
        }
        const WavInfo wi = probe.info();
        probe.close();

        if (xfs_fd_ >= 0) { ::close(xfs_fd_); xfs_fd_ = -1; }
        builtin_active_ = false;
        ram_pcm_.clear();
        ram_pcm_.shrink_to_fit();
        ram_bytes_.store(0ULL, std::memory_order_relaxed);

        const uint8_t want_pin = req_pin_.load(std::memory_order_relaxed);
        bool pinned = false;
        if (want_pin && wi.data_bytes <= kMtMaxRamPin && wi.bits_per_smp == 24U && wi.format_tag == 1U) {
            int rfd = ::open(meta.linear_path.c_str(), O_RDONLY | O_CLOEXEC);
            if (rfd >= 0) {
                ram_pcm_.resize(static_cast<size_t>(wi.data_bytes));
                if (pread_all_fd(rfd, ram_pcm_.data(), static_cast<size_t>(wi.data_bytes), wi.data_offset)) {
                    pinned = true;
                    ram_bytes_.store(wi.data_bytes, std::memory_order_relaxed);
                } else {
                    ram_pcm_.clear();
                }
                ::close(rfd);
            }
        }
        if (!pinned) {
            xfs_fd_ = ::open(meta.linear_path.c_str(), O_RDONLY | O_CLOEXEC);
            if (xfs_fd_ < 0) {
                state_.store(MT_STOPPED, std::memory_order_release);
                return false;
            }
        }

        cur_wi_       = wi;
        read_frame_   = 0;
        buf_start_fr_ = 0;
        buf_valid_fr_ = 0;

        for (uint32_t c = 0; c < kMtMaxCh; ++c) {
            std::memset(track_names_[c].data(), 0, 24);
            if (c < meta.tracks.size()) {
                size_t n = std::min<size_t>(23, meta.tracks[c].size());
                std::memcpy(track_names_[c].data(), meta.tracks[c].data(), n);
            } else {
                std::snprintf(track_names_[c].data(), 24, "CH %03u", c + 1U);
            }
        }
        names_gen_.fetch_add(1U, std::memory_order_release);

        std::memset(session_id_buf_.data(), 0, session_id_buf_.size());
        std::memcpy(session_id_buf_.data(), meta.id.data(), std::min(meta.id.size(), session_id_buf_.size() - 1));
        std::memset(title_buf_.data(), 0, title_buf_.size());
        std::memcpy(title_buf_.data(), meta.title.data(), std::min(meta.title.size(), title_buf_.size() - 1));

        channels_.store(static_cast<uint16_t>(wi.channels), std::memory_order_release);
        total_frames_.store(wi.total_frames, std::memory_order_release);
        pos_frame_.store(0ULL, std::memory_order_relaxed);
        loop_a_.store(0ULL, std::memory_order_relaxed);
        loop_b_.store(wi.total_frames, std::memory_order_relaxed);
        loop_en_.store(req_loop_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        pin_to_ram_.store(pinned ? 1U : 0U, std::memory_order_relaxed);
        mode_.store(req_mode_.load(std::memory_order_relaxed), std::memory_order_release);
        lan_offset_.store(req_lan_off_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        underruns_.store(0U, std::memory_order_relaxed);

        /* Reset ring cursors cleanly before entering ready/playing state */
        const uint64_t r = ring_r_.load(std::memory_order_acquire);
        ring_w_.store(r, std::memory_order_release);
        next_boundary_flag_ = 1U;
        if (req_autoplay_.exchange(0U, std::memory_order_acq_rel) != 0U) {
            state_.store(MT_PLAYING, std::memory_order_release);
            fade_dir_.store(1, std::memory_order_relaxed);
        } else {
            state_.store(MT_STOPPED, std::memory_order_release);
        }
        return true;
    }

    void activate_builtin_ensemble_on_cpu11() {
        state_.store(MT_LOADING, std::memory_order_release);
        if (xfs_fd_ >= 0) { ::close(xfs_fd_); xfs_fd_ = -1; }
        ram_pcm_.clear();

        const bool want_sine = (req_builtin_sine_.load(std::memory_order_relaxed) != 0U);
        if (!want_sine && ensemble_table_.empty()) {
            build_musical_ensemble_table(ensemble_table_);
            for (uint32_t c = 0; c < kMtMaxCh; ++c) {
                map_ensemble_channel(c, ens_ch_voice_[c], ens_ch_delay_[c], ens_ch_gain_[c]);
            }
        }
        if (want_sine && sine_triad_table_.empty()) {
            /* Exact integer-period 440 / 550 / 660 Hz sinusoidal triad over 384,000 samples (8.000000 s @ 48 kHz):
               3520, 4400, and 5280 exact cycles -> C-infinity continuous across Loop wraparound (0.000000 seam error)! */
            sine_triad_table_.assign(2U * kEnsembleLoopFrames, 0);
            constexpr double kTwoPi = 6.28318530717958647692;
            constexpr double kInvFs = 1.0 / static_cast<double>(kMtTargetRate);
            for (uint32_t f = 0; f < kEnsembleLoopFrames; ++f) {
                const double t = static_cast<double>(f) * kInvFs;
                const double s_l = 0.085 * std::sin(kTwoPi * 440.0 * t) +
                                   0.065 * std::sin(kTwoPi * 550.0 * t) +
                                   0.050 * std::sin(kTwoPi * 660.0 * t);
                const double s_r = 0.085 * std::sin(kTwoPi * 440.0 * t + 0.5235987756) +
                                   0.065 * std::sin(kTwoPi * 550.0 * t + 1.0471975512) +
                                   0.050 * std::sin(kTwoPi * 660.0 * t + 1.5707963268);
                sine_triad_table_[f]                       = float_to_i24(static_cast<float>(s_l));
                sine_triad_table_[kEnsembleLoopFrames + f] = float_to_i24(static_cast<float>(s_r));
            }
        }

        const uint16_t nch = std::clamp<uint16_t>(req_builtin_ch_.load(std::memory_order_relaxed), 1U, kMtMaxCh);
        builtin_active_    = true;
        builtin_sine_      = want_sine;
        cur_wi_            = WavInfo{};
        cur_wi_.format_tag = 1U;
        cur_wi_.channels   = nch;
        cur_wi_.sample_rate= kMtTargetRate;
        cur_wi_.bits_per_smp = 24U;
        cur_wi_.block_align  = static_cast<uint16_t>(nch * 3U);
        cur_wi_.total_frames = kEnsembleLoopFrames;
        cur_wi_.data_bytes   = static_cast<uint64_t>(kEnsembleLoopFrames) * cur_wi_.block_align;

        const bool keep_pos = !want_sine && (read_frame_ > 0ULL && read_frame_ < kEnsembleLoopFrames);
        if (!keep_pos) read_frame_ = 0ULL;
        buf_start_fr_ = 0ULL;
        buf_valid_fr_ = 0ULL;

        for (uint32_t c = 0; c < kMtMaxCh; ++c) {
            std::memset(track_names_[c].data(), 0, 24);
            if (want_sine) std::snprintf(track_names_[c].data(), 24, "Triad %03u", c + 1U);
            else format_demo_track_name(c, track_names_[c].data());
        }
        names_gen_.fetch_add(1U, std::memory_order_release);

        std::snprintf(session_id_buf_.data(), session_id_buf_.size(), want_sine ? "builtin_sine_triad" : "builtin_ensemble");
        std::snprintf(title_buf_.data(), title_buf_.size(),
                      want_sine ? "Синус-тріада (%u кан.)" : "Музичний ансамбль (%u кан.)",
                      static_cast<unsigned>(nch));

        ram_bytes_.store((want_sine ? sine_triad_table_.size() : ensemble_table_.size()) * sizeof(int32_t), std::memory_order_relaxed);
        channels_.store(nch, std::memory_order_release);
        total_frames_.store(kEnsembleLoopFrames, std::memory_order_release);
        if (!keep_pos) pos_frame_.store(0ULL, std::memory_order_relaxed);
        loop_a_.store(0ULL, std::memory_order_relaxed);
        loop_b_.store(kEnsembleLoopFrames, std::memory_order_relaxed);
        loop_en_.store(req_loop_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        pin_to_ram_.store(1U, std::memory_order_relaxed);
        mode_.store(req_mode_.load(std::memory_order_relaxed), std::memory_order_release);
        lan_offset_.store(0U, std::memory_order_relaxed);
        underruns_.store(0U, std::memory_order_relaxed);

        const uint64_t r = ring_r_.load(std::memory_order_acquire);
        ring_w_.store(r, std::memory_order_release);
        next_boundary_flag_ = 1U;
        if (req_autoplay_.exchange(0U, std::memory_order_acq_rel) != 0U) {
            state_.store(MT_PLAYING, std::memory_order_release);
            fade_dir_.store(1, std::memory_order_relaxed);
        } else {
            state_.store(MT_STOPPED, std::memory_order_release);
        }
    }

    void fill_block_from_source(MtRingBlock &blk, uint64_t frame_pos, uint16_t flags) {
        const uint32_t nch = cur_wi_.channels;
        const uint32_t ba  = cur_wi_.block_align;
        blk.frame_pos = frame_pos;
        blk.num_ch    = static_cast<uint16_t>(nch);
        blk.flags     = flags;
        blk.reserved  = 0;

        const uint64_t avail_tot = (frame_pos < cur_wi_.total_frames) ? (cur_wi_.total_frames - frame_pos) : 0ULL;
        const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(kMtBlockSamples, avail_tot));

        if (builtin_active_ && builtin_sine_ && !sine_triad_table_.empty()) {
            for (uint32_t c = 0; c < nch; ++c) {
                const int32_t *vsrc = sine_triad_table_.data() + ((c & 1U) ? kEnsembleLoopFrames : 0U);
                int32_t *cdst = &blk.pcm[c * kMtBlockSamples];
                for (uint32_t i = 0; i < n; ++i) {
                    cdst[i] = vsrc[(frame_pos + i) % kEnsembleLoopFrames];
                }
                if (n < kMtBlockSamples) {
                    std::memset(&cdst[n], 0, sizeof(int32_t) * (kMtBlockSamples - n));
                }
            }
            return;
        }

        if (builtin_active_ && !ensemble_table_.empty()) {
            for (uint32_t c = 0; c < nch; ++c) {
                const int32_t *vsrc = ensemble_table_.data() + static_cast<size_t>(ens_ch_voice_[c]) * kEnsembleLoopFrames;
                const uint32_t dly  = ens_ch_delay_[c];
                const float    gn   = ens_ch_gain_[c];
                int32_t *cdst       = &blk.pcm[c * kMtBlockSamples];
                if (gn >= 0.999f) {
                    for (uint32_t i = 0; i < n; ++i) {
                        cdst[i] = vsrc[(frame_pos + i + dly) % kEnsembleLoopFrames];
                    }
                } else {
                    for (uint32_t i = 0; i < n; ++i) {
                        const int32_t raw = vsrc[(frame_pos + i + dly) % kEnsembleLoopFrames];
                        cdst[i] = clamp_i24(static_cast<int64_t>(std::lrintf(static_cast<float>(raw) * gn)));
                    }
                }
                if (n < kMtBlockSamples) {
                    std::memset(&cdst[n], 0, sizeof(int32_t) * (kMtBlockSamples - n));
                }
            }
            return;
        }

        const uint8_t *src = nullptr;
        if (!ram_pcm_.empty()) {
            src = ram_pcm_.data() + frame_pos * ba;
        } else if (xfs_fd_ >= 0 && n > 0) {
            if (frame_pos < buf_start_fr_ || frame_pos + n > buf_start_fr_ + buf_valid_fr_) {
                const uint64_t max_fr = stream_buf_.size() / ba;
                const uint64_t want_fr = std::min<uint64_t>(max_fr, cur_wi_.total_frames - frame_pos);
                const size_t rd_bytes = static_cast<size_t>(want_fr * ba);
                if (rd_bytes > 0 && pread_all_fd(xfs_fd_, stream_buf_.data(), rd_bytes, cur_wi_.data_offset + frame_pos * ba)) {
                    buf_start_fr_ = frame_pos;
                    buf_valid_fr_ = want_fr;
                } else {
                    buf_valid_fr_ = 0;
                }
            }
            if (frame_pos >= buf_start_fr_ && frame_pos + n <= buf_start_fr_ + buf_valid_fr_) {
                src = stream_buf_.data() + (frame_pos - buf_start_fr_) * ba;
            }
        }

        if (!src || n == 0) {
            std::memset(blk.pcm, 0, sizeof(int32_t) * nch * kMtBlockSamples);
            return;
        }

        for (uint32_t i = 0; i < n; ++i) {
            const uint8_t *fsrc = src + static_cast<size_t>(i) * ba;
            for (uint32_t c = 0; c < nch; ++c) {
                int32_t v = static_cast<int32_t>(fsrc[0]) |
                            (static_cast<int32_t>(fsrc[1]) << 8) |
                            (static_cast<int32_t>(static_cast<int8_t>(fsrc[2])) << 16);
                blk.pcm[c * kMtBlockSamples + i] = v;
                fsrc += 3;
            }
        }
        if (n < kMtBlockSamples) {
            for (uint32_t c = 0; c < nch; ++c) {
                std::memset(&blk.pcm[c * kMtBlockSamples + n], 0, sizeof(int32_t) * (kMtBlockSamples - n));
            }
        }
    }

    void worker_main() {
        pin_cpu11();
        uint32_t seen_load    = 0;
        uint32_t seen_builtin = 0;
        uint32_t seen_seek    = 0;
        uint32_t seen_job     = 0;

        while (!stop_req_.load(std::memory_order_acquire)) {
            /* 1. Handle CPU-11 ingest / finalize / demo-gen / vault-import jobs */
            const uint32_t jid = job_req_id_.load(std::memory_order_acquire);
            if (jid != seen_job) {
                seen_job = jid;
                process_ingest_job(jid);
            }

            /* 1b. Handle instant zero-disk-wait Builtin Musical Ensemble activation (8..256 ch) */
            const uint32_t bs = builtin_seq_.load(std::memory_order_acquire);
            if (bs != seen_builtin) {
                seen_builtin = bs;
                activate_builtin_ensemble_on_cpu11();
                seen_seek = seek_seq_.load(std::memory_order_acquire);
            }

            /* 2. Handle session load requests */
            const uint32_t ls = load_seq_.load(std::memory_order_acquire);
            if (ls != seen_load) {
                seen_load = ls;
                (void)load_session_on_cpu11();
                seen_seek = seek_seq_.load(std::memory_order_acquire);
            }

            /* 3. Handle seek requests */
            const uint32_t ss = seek_seq_.load(std::memory_order_acquire);
            if (ss != seen_seek) {
                seen_seek = ss;
                read_frame_ = seek_target_.load(std::memory_order_relaxed);
                /* Flush stale ring blocks by jumping write cursor only when stopped,
                 * or mark boundary flag on next block pushed! */
                if (state_.load(std::memory_order_acquire) != MT_PLAYING) {
                    const uint64_t r = ring_r_.load(std::memory_order_acquire);
                    ring_w_.store(r, std::memory_order_release);
                }
                next_boundary_flag_ = 1U;
            }

            /* 4. Pre-fill SPSC ring from ECC RAM or XFS 4 MiB linear buffer */
            const uint64_t tot = total_frames_.load(std::memory_order_acquire);
            if (tot > 0ULL && cur_wi_.channels > 0U && state_.load(std::memory_order_acquire) != MT_LOADING) {
                const uint64_t r = ring_r_.load(std::memory_order_acquire);
                uint64_t w = ring_w_.load(std::memory_order_relaxed);
                const uint64_t target_fill = (state_.load(std::memory_order_acquire) == MT_PLAYING) ? 128ULL : 16ULL;

                while ((w - r) < target_fill && (w - r) < (kMtRingSlots - 2ULL)) {
                    uint64_t la = loop_a_.load(std::memory_order_relaxed);
                    uint64_t lb = loop_b_.load(std::memory_order_relaxed);
                    if (lb == 0ULL || lb > tot) lb = tot;
                    if (la >= lb) la = 0ULL;

                    if (read_frame_ >= lb) {
                        if (loop_en_.load(std::memory_order_relaxed)) {
                            read_frame_ = la;
                            /* Periodic built-in tables (384,000 samples) are already C1/C-inf seamless across 383,999 -> 0! */
                            next_boundary_flag_ = (builtin_active_ && la == 0ULL && lb == kEnsembleLoopFrames) ? 0U : 1U;
                        } else {
                            if (state_.load(std::memory_order_acquire) == MT_PLAYING && r == w) {
                                state_.store(MT_STOPPED, std::memory_order_release);
                            }
                            break;
                        }
                    }

                    MtRingBlock &blk = ring_[w & (kMtRingSlots - 1U)];
                    fill_block_from_source(blk, read_frame_, next_boundary_flag_);
                    next_boundary_flag_ = 0U;
                    read_frame_ += kMtBlockSamples;
                    ++w;
                    ring_w_.store(w, std::memory_order_release);
                }
            }
            ::usleep(1000); /* 1 ms poll on CPU 11 (0% RT impact) */
        }
    }

    std::vector<MtRingBlock> ring_;
    alignas(64) std::atomic<uint64_t> ring_w_{0};
    alignas(64) std::atomic<uint64_t> ring_r_{0};

    /* RT-thread private fade state (CPU 4-9 only) */
    std::vector<int32_t> prev_tail_;
    std::vector<int32_t> last_out_;
    std::vector<int32_t> last_slope_;
    std::vector<int32_t> xfade_base_;
    std::vector<int32_t> xfade_slope_;
    float    fade_lut_[kMtFadeSamples]{};
    float    env_gain_  = 0.0f;
    uint32_t tail_pos_  = 0;
    uint32_t xfade_rem_ = 0;

    /* CPU 11 private I/O & ECC RAM pin state */
    int                  xfs_fd_       = -1;
    WavInfo              cur_wi_{};
    uint64_t             read_frame_   = 0;
    uint64_t             buf_start_fr_ = 0;
    uint64_t             buf_valid_fr_ = 0;
    uint16_t             next_boundary_flag_ = 0;
    bool                 builtin_active_     = false;
    bool                 builtin_sine_       = false;
    std::vector<int32_t> ensemble_table_;
    std::vector<int32_t> sine_triad_table_;
    std::array<uint32_t, kMtMaxCh> ens_ch_voice_{};
    std::array<uint32_t, kMtMaxCh> ens_ch_delay_{};
    std::array<float, kMtMaxCh>    ens_ch_gain_{};
    std::vector<uint8_t> stream_buf_;
    std::vector<uint8_t> ram_pcm_;

    std::atomic<bool>     stop_req_{false};
    std::thread           worker_;

    std::atomic<uint8_t>  state_{MT_STOPPED};
    std::atomic<uint8_t>  mode_{MT_MODE_OFF};
    std::atomic<uint8_t>  pin_to_ram_{0};
    std::atomic<uint8_t>  loop_en_{1};
    std::atomic<uint16_t> channels_{0};
    std::atomic<uint16_t> lan_offset_{0};
    std::atomic<int16_t>  trim_db_x10_{0};
    std::atomic<int8_t>   fade_dir_{0};
    std::atomic<uint32_t> underruns_{0};
    std::atomic<uint64_t> pos_frame_{0};
    std::atomic<uint64_t> total_frames_{0};
    std::atomic<uint64_t> loop_a_{0};
    std::atomic<uint64_t> loop_b_{0};
    std::atomic<uint64_t> ram_bytes_{0};

    std::atomic<uint32_t> load_seq_{0};
    std::atomic<uint32_t> builtin_seq_{0};
    std::atomic<uint16_t> req_builtin_ch_{64};
    std::atomic<uint8_t>  req_builtin_sine_{0};
    std::atomic<uint8_t>  req_autoplay_{0};
    std::atomic<uint8_t>  req_mode_{MT_MODE_VIRTUAL_SOUNDCHECK};
    std::atomic<uint8_t>  req_pin_{0};
    std::atomic<uint16_t> req_lan_off_{0};
    std::atomic<uint8_t>  req_loop_{1};

    std::atomic<uint32_t> seek_seq_{0};
    std::atomic<uint64_t> seek_target_{0};

    std::atomic<uint32_t> job_req_id_{0};
    std::atomic<uint32_t> job_req_op_{0};
    std::atomic<uint32_t> job_req_ch_{32};
    std::atomic<uint32_t> job_req_dur_{16};
    std::atomic<uint32_t> job_done_id_{0};
    std::atomic<uint32_t> job_done_err_{0};

    std::atomic<uint32_t> names_gen_{0};
    std::array<std::array<char, 24>, kMtMaxCh> track_names_{};
    std::array<char, 48> session_id_buf_{};
    std::array<char, 48> title_buf_{};
};

} /* namespace chrono::mt */

#endif /* CHRONO_MULTITRACK_PLAYER_HPP */
