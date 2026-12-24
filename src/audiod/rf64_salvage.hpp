/*
 * ChronoOS Crash-Safe RF64 Poly-WAV Journal & Auto-Salvage (Clean-Room C++20)
 * Runs strictly on Core 10 (Async Storage Plane) — zero RT-core interference.
 *
 * When 230V power fails or SIGKILL interrupts a 260-ch RF64 recording before
 * writer.close(), preallocated XFS files still hold all flushed 4 MiB audio
 * blocks but have ds64.dataSize64 == 0 and a preallocated zero tail.
 * salvage_unclosed_rf64() truncates cleanly to the last complete 260-ch frame
 * boundary, patches RF64/ds64 64-bit sizes, fsyncs, and removes the journal.
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace chrono::audio {

struct Rf64SalvageResult {
    uint32_t salvaged_files   = 0;
    uint64_t salvaged_frames  = 0;
    uint64_t salvaged_bytes   = 0;
    char     last_file[64]{};
};

inline void put_le64(uint8_t *p, uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFU);
}

inline uint64_t get_le64(const uint8_t *p) noexcept {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(p[i]) << (i * 8));
    return v;
}

inline bool write_rf64_journal_atomic(const char *rec_dir, const char *filename,
                                      uint64_t data_offset, uint32_t frame_bytes,
                                      uint64_t committed_bytes) noexcept {
    char tmp_path[256], dst_path[256];
    std::snprintf(tmp_path, sizeof(tmp_path), "%s/.chrrec_journal.tmp", rec_dir);
    std::snprintf(dst_path, sizeof(dst_path), "%s/.chrrec_journal", rec_dir);
    int fd = ::open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    char buf[256];
    int n = std::snprintf(buf, sizeof(buf),
                          "FILE=%s\nDATA_OFF=%llu\nFRAME_BYTES=%u\nCOMMITTED_BYTES=%llu\n",
                          filename,
                          static_cast<unsigned long long>(data_offset),
                          frame_bytes,
                          static_cast<unsigned long long>(committed_bytes));
    bool ok = (n > 0 && ::write(fd, buf, static_cast<size_t>(n)) == n);
    if (ok) (void)::fdatasync(fd);
    ::close(fd);
    if (!ok) { ::unlink(tmp_path); return false; }
    return ::rename(tmp_path, dst_path) == 0;
}

inline void remove_rf64_journal(const char *rec_dir) noexcept {
    char dst_path[256];
    std::snprintf(dst_path, sizeof(dst_path), "%s/.chrrec_journal", rec_dir);
    ::unlink(dst_path);
}

inline bool salvage_single_rf64_file(const char *full_path, uint64_t hint_data_off,
                                     uint32_t hint_frame_bytes, uint64_t hint_committed_bytes,
                                     uint64_t &out_frames, uint64_t &out_bytes) noexcept {
    out_frames = 0;
    out_bytes  = 0;
    int fd = ::open(full_path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;

    uint8_t hdr[8192];
    ssize_t hr = ::pread(fd, hdr, sizeof(hdr), 0);
    if (hr < 64 || std::memcmp(hdr, "RF64", 4) != 0 || std::memcmp(hdr + 8, "WAVE", 4) != 0 ||
        std::memcmp(hdr + 12, "ds64", 4) != 0) {
        ::close(fd);
        return false;
    }

    /* Already cleanly closed if ds64.dataSize64 > 0 */
    if (get_le64(hdr + 28) > 0ULL) {
        ::close(fd);
        return false;
    }

    /* Locate "data\xff\xff\xff\xff" chunk header to get exact data_offset */
    uint64_t data_off = hint_data_off;
    for (ssize_t i = 48; i + 8 <= hr; ++i) {
        if (hdr[i] == 'd' && hdr[i + 1] == 'a' && hdr[i + 2] == 't' && hdr[i + 3] == 'a' &&
            hdr[i + 4] == 0xFF && hdr[i + 5] == 0xFF && hdr[i + 6] == 0xFF && hdr[i + 7] == 0xFF) {
            data_off = static_cast<uint64_t>(i + 8);
            break;
        }
    }
    if (data_off < 64ULL || data_off > 65536ULL) data_off = 4096ULL;

    struct stat st{};
    if (::fstat(fd, &st) != 0 || static_cast<uint64_t>(st.st_size) <= data_off) {
        ::close(fd);
        return false;
    }

    uint64_t max_avail = static_cast<uint64_t>(st.st_size) - data_off;
    uint32_t fbytes    = (hint_frame_bytes > 0U) ? hint_frame_bytes : (260U * 3U);
    uint64_t valid_raw = (hint_committed_bytes > 0ULL) ? std::min(hint_committed_bytes, max_avail) : max_avail;
    uint64_t valid_frames = valid_raw / fbytes;
    uint64_t valid_bytes  = valid_frames * fbytes;

    if (valid_frames == 0ULL) {
        ::close(fd);
        return false;
    }

    /* Truncate unused fallocate zero tail cleanly to exact 260-ch frame boundary */
    const uint64_t final_size = data_off + valid_bytes;
    if (::ftruncate(fd, static_cast<off_t>(final_size)) != 0) {
        ::close(fd);
        return false;
    }

    /* Patch RF64 ds64 64-bit sizes (offset 20: riffSize64, 28: dataSize64, 36: sampleCount64) */
    uint8_t ds_patch[24];
    put_le64(ds_patch + 0,  final_size - 8ULL);
    put_le64(ds_patch + 8,  valid_bytes);
    put_le64(ds_patch + 16, valid_frames);
    if (::pwrite(fd, ds_patch, sizeof(ds_patch), 20) != static_cast<ssize_t>(sizeof(ds_patch))) {
        ::close(fd);
        return false;
    }
    (void)::fsync(fd);
    ::close(fd);

    out_frames = valid_frames;
    out_bytes  = valid_bytes;
    return true;
}

inline Rf64SalvageResult salvage_unclosed_rf64(const char *rec_dir) noexcept {
    Rf64SalvageResult res{};

    /* 1. First inspect explicit crash journal if present */
    char jpath[256];
    std::snprintf(jpath, sizeof(jpath), "%s/.chrrec_journal", rec_dir);
    FILE *jf = std::fopen(jpath, "r");
    if (jf) {
        char fname[128]{};
        unsigned long long data_off = 4096ULL, committed = 0ULL;
        unsigned frame_bytes = 260U * 3U;
        char line[256];
        while (std::fgets(line, sizeof(line), jf)) {
            if (std::strncmp(line, "FILE=", 5) == 0) {
                std::sscanf(line + 5, "%127s", fname);
            } else if (std::strncmp(line, "DATA_OFF=", 9) == 0) {
                std::sscanf(line + 9, "%llu", &data_off);
            } else if (std::strncmp(line, "FRAME_BYTES=", 12) == 0) {
                std::sscanf(line + 12, "%u", &frame_bytes);
            } else if (std::strncmp(line, "COMMITTED_BYTES=", 16) == 0) {
                std::sscanf(line + 16, "%llu", &committed);
            }
        }
        std::fclose(jf);
        if (fname[0] != '\0') {
            char fpath[384];
            std::snprintf(fpath, sizeof(fpath), "%s/%s", rec_dir, fname);
            uint64_t fr = 0, by = 0;
            if (salvage_single_rf64_file(fpath, data_off, frame_bytes, committed, fr, by)) {
                res.salvaged_files++;
                res.salvaged_frames += fr;
                res.salvaged_bytes  += by;
                std::snprintf(res.last_file, sizeof(res.last_file), "%s", fname);
            }
        }
        ::unlink(jpath);
    }

    /* 2. Sweep directory for any other unclosed RF64 files with ds64.dataSize64 == 0 */
    DIR *d = ::opendir(rec_dir);
    if (d) {
        struct dirent *de;
        while ((de = ::readdir(d)) != nullptr) {
            size_t len = std::strlen(de->d_name);
            if (len < 5 || std::strcmp(de->d_name + len - 4, ".wav") != 0) continue;
            char fpath[384];
            std::snprintf(fpath, sizeof(fpath), "%s/%s", rec_dir, de->d_name);
            uint64_t fr = 0, by = 0;
            if (salvage_single_rf64_file(fpath, 4096ULL, 260U * 3U, 0ULL, fr, by)) {
                res.salvaged_files++;
                res.salvaged_frames += fr;
                res.salvaged_bytes  += by;
                std::snprintf(res.last_file, sizeof(res.last_file), "%s", de->d_name);
            }
        }
        ::closedir(d);
    }
    return res;
}

} /* namespace chrono::audio */
