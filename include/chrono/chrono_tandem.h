/*
 * ChronoOS Tandem Hub & ULAC-IEM Network Protocol Contract (v0.4.0-tandem-hub)
 * Clean-Room C++20 / C99 header shared between Xeon (Linux musl) and Windows/macOS Studio Clients.
 *
 * UDP Port Allocation:
 *   :50210  Primary Path A 256-ch ULAC-256 v3 + RAID-6 Split TX (Xeon -> Studio) & PTP-Lite
 *   :50211  60 Hz Tandem Split Manifest (CSPL1 JSON)
 *   :50212  16x Stereo ULAC-IEM Mobile Streams (CIEM1 subscribe + 1+1 Twin-Tail audio frames)
 *   :50214  Primary Path A 256-ch ULAC-256 v3 + RAID-6 Studio Return RX (Studio -> Xeon)
 *   :50216  Secondary Path B SMPTE 2022-7 Redundant Split TX (Xeon -> Studio)
 *   :50218  Secondary Path B SMPTE 2022-7 Redundant Return RX (Studio -> Xeon)
 */
#ifndef CHRONO_TANDEM_H
#define CHRONO_TANDEM_H

#include <stdint.h>
#include <stddef.h>

#define CHRONO_PORT_SPLIT_TX_A    50210U
#define CHRONO_PORT_MANIFEST      50211U
#define CHRONO_PORT_ULAC_IEM      50212U
#define CHRONO_PORT_RETURN_RX_A   50214U
#define CHRONO_PORT_SPLIT_TX_B    50216U
#define CHRONO_PORT_RETURN_RX_B   50218U

#define CHRONO_MATRIX_DIM         512U   /* 256 Stage Physical + 256 AoIP Return RX */
#define CHRONO_MAX_SCENES         64U
#define CHRONO_SHOW_MAGIC         0x4348534857303430ULL /* "CHSHW040" */

/* Binary Header for ULAC-IEM 1+1 Twin-Tail Packet (16 bytes, Little-Endian) */
#define CHRONO_IEM_MAGIC_0 'C'
#define CHRONO_IEM_MAGIC_1 'I'
#define CHRONO_IEM_MAGIC_2 'E'
#define CHRONO_IEM_MAGIC_3 'M'
#define CHRONO_IEM_FLAG_TWIN_TAIL 0x01U

#ifdef __cplusplus
#include <cstring>

namespace chrono::tandem {

struct IemPacketHeader {
    uint8_t  magic[4];      /* "CIEM" */
    uint8_t  aux_bus;       /* 1..16 */
    uint8_t  frame_samples; /* 24 (0.50 ms) or 48 (1.00 ms) */
    uint8_t  profile;       /* 0=L0, 1=L1, 2=L2 */
    uint8_t  flags;         /* bit 0 = 1+1 Twin-Tail present */
    uint32_t seq;           /* Monotonic frame sequence */
    uint16_t cur_len;       /* Encoded bytes of frame(seq) */
    uint16_t prev_len;      /* Encoded bytes of frame(seq-1), 0 if none */
};
static_assert(sizeof(IemPacketHeader) == 16, "IemPacketHeader must be 16 bytes");

/* Lock-free 256-slot SMPTE 2022-7 Dual-Path Hitless Deduplication Window.
 * Tracks (sample_seq_64, slice_id) across Path A & Path B with 0 heap allocations. */
class Smpte20227Dedup {
public:
    static constexpr uint32_t kSlots = 256U;

    void reset() noexcept {
        for (uint32_t i = 0; i < kSlots; ++i) {
            slots_[i].valid = false;
            slots_[i].sample_seq = 0;
            slots_[i].slice_mask[0] = 0;
            slots_[i].slice_mask[1] = 0;
        }
        accepted_a_ = 0;
        accepted_b_ = 0;
        duplicates_dropped_ = 0;
    }

    /* Returns true if (sample_seq, slice_id) is NEW (accept into RxMatrix), false if duplicate from other path! */
    bool accept(uint64_t sample_seq, uint8_t slice_id, bool is_path_b) noexcept {
        const uint32_t idx = static_cast<uint32_t>((sample_seq / 48ULL) & (kSlots - 1U));
        Slot &s = slots_[idx];
        if (!s.valid || s.sample_seq != sample_seq) {
            s.valid = true;
            s.sample_seq = sample_seq;
            s.slice_mask[0] = 0;
            s.slice_mask[1] = 0;
        }
        const uint32_t bit = static_cast<uint32_t>(slice_id & 127U);
        const uint64_t mask = 1ULL << (bit & 63U);
        uint64_t &word = s.slice_mask[bit >> 6];
        if ((word & mask) != 0ULL) {
            duplicates_dropped_++;
            return false;
        }
        word |= mask;
        if (is_path_b) accepted_b_++; else accepted_a_++;
        return true;
    }

    uint64_t accepted_a() const noexcept { return accepted_a_; }
    uint64_t accepted_b() const noexcept { return accepted_b_; }
    uint64_t duplicates_dropped() const noexcept { return duplicates_dropped_; }

private:
    struct Slot {
        bool     valid = false;
        uint64_t sample_seq = 0;
        uint64_t slice_mask[2]{0, 0};
    };
    Slot     slots_[kSlots]{};
    uint64_t accepted_a_ = 0;
    uint64_t accepted_b_ = 0;
    uint64_t duplicates_dropped_ = 0;
};

} /* namespace chrono::tandem */
#endif /* __cplusplus */

#endif /* CHRONO_TANDEM_H */
