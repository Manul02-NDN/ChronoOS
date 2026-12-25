/*
 * ChronoOS Non-Volatile Show Auto-Save & 64-Scene Snapshot / Morph Engine
 * Clean-Room C++20 (0 GPL/LGPL, atomic tmp->fsync->rename persistence with SHA-256 integrity).
 */
#ifndef CHRONO_SHOW_SCENES_HPP
#define CHRONO_SHOW_SCENES_HPP

#include "chrono/chrono_shm.h"
#include "chrono/chrono_tandem.h"
#include "../remoted/crypto_primitives.hpp"

#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace chrono::audio {

struct SceneSnapshot {
    uint64_t magic = CHRONO_SHOW_MAGIC;
    uint32_t version = 2U;
    uint32_t scene_id = 0U;
    int16_t  preamp_db_x10[CHRONO_MAX_AUDIO_CH]{};
    int16_t  fader_db_x10[CHRONO_MAX_AUDIO_CH]{};
    uint8_t  tap_mode[CHRONO_MAX_AUDIO_CH]{};
    uint8_t  muted[CHRONO_MAX_AUDIO_CH]{};
    uint8_t  hot_spare_b[CHRONO_MAX_AUDIO_CH]{};
    uint8_t  recall_safe[CHRONO_MAX_AUDIO_CH]{};
    int16_t  eq_gain_x10[64][8]{};
    int16_t  aux_master_x10[CHRONO_MAX_AUX_BUSES]{};
    int16_t  aux_send_x10[CHRONO_MAX_AUX_BUSES][CHRONO_AUX_QUICK_STEMS]{};
    uint16_t matrix_src[CHRONO_MATRIX_DIM]{};
    int16_t  matrix_gain_x10[CHRONO_MATRIX_DIM]{};
    uint8_t  sha256[32]{};
};

inline void compute_snapshot_sha256(SceneSnapshot &snap, uint8_t out[32]) {
    const size_t body_len = offsetof(SceneSnapshot, sha256);
    auto dig = chrono::crypto::sha256(reinterpret_cast<const uint8_t *>(&snap), body_len);
    std::memcpy(out, dig.data(), 32);
}

inline bool save_snapshot_atomic(const char *path, SceneSnapshot &snap) {
    snap.magic   = CHRONO_SHOW_MAGIC;
    snap.version = 2U;
    compute_snapshot_sha256(snap, snap.sha256);

    char tmp_path[256];
    std::snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    int fd = ::open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&snap);
    size_t rem = sizeof(SceneSnapshot);
    while (rem > 0) {
        ssize_t w = ::write(fd, p, rem);
        if (w <= 0) { ::close(fd); ::unlink(tmp_path); return false; }
        p += w;
        rem -= static_cast<size_t>(w);
    }
    (void)::fsync(fd);
    ::close(fd);
    return (::rename(tmp_path, path) == 0);
}

inline bool load_snapshot_verified(const char *path, SceneSnapshot &snap) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t *p = reinterpret_cast<uint8_t *>(&snap);
    size_t rem = sizeof(SceneSnapshot);
    while (rem > 0) {
        ssize_t r = ::read(fd, p, rem);
        if (r <= 0) { ::close(fd); return false; }
        p += r;
        rem -= static_cast<size_t>(r);
    }
    ::close(fd);
    if (snap.magic != CHRONO_SHOW_MAGIC || snap.version != 2U) return false;
    uint8_t expected[32]{};
    compute_snapshot_sha256(snap, expected);
    return chrono::crypto::ct_memeq(expected, snap.sha256, 32);
}

inline uint64_t scan_saved_scenes_mask() {
    uint64_t mask = 0;
    for (uint32_t s = 0; s < CHRONO_MAX_SCENES; ++s) {
        char p[128];
        std::snprintf(p, sizeof(p), "/etc/chrono/scenes/scene_%02u.chrscene", s);
        if (::access(p, R_OK) == 0) {
            mask |= (1ULL << s);
        }
    }
    return mask;
}

} /* namespace chrono::audio */

#endif /* CHRONO_SHOW_SCENES_HPP */
