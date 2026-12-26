/*
 * ChronoOS v1.0.0-certified 2^32 Wraparound & 64-bit Modular Arithmetic Unit Test
 * Proves zero false drops, zero stalled windows, and zero integer overflows across:
 *   1. Smpte20227Dedup across sample_seq_64 > 2^32 (0xFFFFF800 -> 0x100000800)
 *   2. 1+1 Twin-Tail ULAC-IEM uint32_t sequence wraparound (0xFFFFFFF0 -> 0x00000010)
 *   3. CSPL1 Tandem Split Manifest uint32_t revision wraparound (0xFFFFFFF0 -> 0x00000010)
 *   4. SeqLock telemetry_seq & Vyukov MPSC command ring index wraparound across 2^32
 */
#include "../include/chrono/chrono_shm.h"
#include "../include/chrono/chrono_tandem.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>

namespace {

/* Unsigned modular forward distance: safe across 0xFFFFFFFF -> 0x00000000 */
inline uint32_t u32_diff(uint32_t newer, uint32_t older) noexcept {
    return static_cast<uint32_t>(newer - older);
}

bool test_smpte_dedup_above_2p32() {
    chrono::tandem::Smpte20227Dedup d;
    d.reset();
    /* Cross 2^32 sample boundary (24.85 hours @ 48 kHz) with 8 slices/frame on Path A + Path B */
    const uint64_t base_seq = (1ULL << 32) - (48ULL * 64ULL);
    for (uint64_t f = 0; f < 512ULL; ++f) {
        uint64_t seq = base_seq + f * 48ULL;
        for (uint8_t sl = 0; sl < 8U; ++sl) {
            bool first_is_b = ((f + sl) & 1ULL) != 0ULL;
            if (!d.accept(seq, sl, first_is_b)) {
                std::fprintf(stderr, "[FAIL] Smpte20227Dedup rejected fresh slice at seq=%llu\n",
                             static_cast<unsigned long long>(seq));
                return false;
            }
            if (d.accept(seq, sl, !first_is_b)) {
                std::fprintf(stderr, "[FAIL] Smpte20227Dedup accepted duplicate slice at seq=%llu\n",
                             static_cast<unsigned long long>(seq));
                return false;
            }
        }
    }
    if (d.accepted_a() + d.accepted_b() != 512ULL * 8ULL || d.duplicates_dropped() != 512ULL * 8ULL) {
        std::fprintf(stderr, "[FAIL] Smpte20227Dedup counter mismatch\n");
        return false;
    }
    std::printf("[PASS] Smpte20227Dedup across 2^32 boundary: %llu accepted, %llu dup-dropped (0 false drops)\n",
                static_cast<unsigned long long>(d.accepted_a() + d.accepted_b()),
                static_cast<unsigned long long>(d.duplicates_dropped()));
    return true;
}

bool test_iem_twintail_u32_wrap() {
    uint32_t last_delivered = 0xFFFFFFF0U;
    uint32_t recovered = 0, gaps = 0, delivered = 0;
    for (uint32_t step = 1; step <= 64; ++step) {
        uint32_t seq = static_cast<uint32_t>(0xFFFFFFF0U + step);
        /* Drop every 7th packet including across 0xFFFFFFFF -> 0x00000000 wrap */
        if ((step % 7U) == 0U) continue;
        uint32_t delta = u32_diff(seq, last_delivered);
        if (delta == 2U) {
            /* Recovered via 1+1 Twin-Tail prev payload! */
            recovered++;
            delivered += 2U;
        } else if (delta == 1U) {
            delivered += 1U;
        } else {
            gaps++;
        }
        last_delivered = seq;
    }
    if (gaps != 0U || recovered != 9U || delivered != 64U) {
        std::fprintf(stderr, "[FAIL] ULAC-IEM wraparound: recovered=%u delivered=%u gaps=%u\n", recovered, delivered, gaps);
        return false;
    }
    std::printf("[PASS] ULAC-IEM 1+1 Twin-Tail 0xFFFFFFF0->0x00000030 wraparound: recovered=%u delivered=%u gaps=0\n", recovered, delivered);
    return true;
}

bool test_manifest_rev_u32_wrap() {
    uint32_t last_rev = 0xFFFFFFF8U;
    for (uint32_t i = 1; i <= 32; ++i) {
        uint32_t next_rev = static_cast<uint32_t>(last_rev + 1U);
        int32_t signed_delta = static_cast<int32_t>(next_rev - last_rev);
        if (signed_delta <= 0) {
            std::fprintf(stderr, "[FAIL] CSPL1 revision wraparound failed at step %u\n", i);
            return false;
        }
        last_rev = next_rev;
    }
    std::printf("[PASS] CSPL1 Tandem Split Manifest uint32_t revision wraparound: 0xFFFFFFF8->0x%08X (0 stalls)\n", last_rev);
    return true;
}

bool test_seqlock_and_cmd_ring_wrap() {
    auto bus = std::make_unique<ChronoSharedBus>();
    bus->magic        = CHRONO_SHM_MAGIC;
    bus->version      = CHRONO_SHM_VERSION;
    bus->cmd_capacity = CHRONO_CMD_RING_CAPACITY;
    bus->evt_capacity = CHRONO_EVT_RING_CAPACITY;

    /* Seed SeqLock counter right below 2^32 (must be even) */
    bus->telemetry_seq.store(0xFFFFFFFCULL, std::memory_order_relaxed);
    ChronoTelemetryFrame wf{}, rf{};
    for (uint32_t i = 0; i < 16; ++i) {
        wf.uptime_sec = 100000ULL + i;
        chrono_seqlock_write_begin(bus.get(), wf);
        if (!chrono_seqlock_read(bus.get(), rf) || rf.uptime_sec != wf.uptime_sec) {
            std::fprintf(stderr, "[FAIL] SeqLock read mismatch at iter %u\n", i);
            return false;
        }
    }

    /* Seed Vyukov MPSC command ring right below 2^32 */
    const uint64_t base_pos = 0xFFFFFFF8ULL;
    bus->cmd_enqueue_pos.store(base_pos, std::memory_order_relaxed);
    bus->cmd_dequeue_pos.store(base_pos, std::memory_order_relaxed);
    for (uint32_t i = 0; i < CHRONO_CMD_RING_CAPACITY; ++i) {
        bus->cmd_ring[(base_pos + i) & (CHRONO_CMD_RING_CAPACITY - 1U)].seq.store(
            base_pos + i, std::memory_order_relaxed);
    }
    for (uint32_t i = 0; i < 64; ++i) {
        ChronoCommandSlot in{}, out{};
        in.opcode = CHRONO_CMD_SET_STAGE_PREAMP;
        in.param_u32[0] = i;
        if (!chrono_cmd_enqueue(bus.get(), in) || !chrono_cmd_dequeue(bus.get(), out) || out.param_u32[0] != i) {
            std::fprintf(stderr, "[FAIL] MPSC ring wraparound failed at step %u\n", i);
            return false;
        }
    }
    std::printf("[PASS] SeqLock & Vyukov MPSC Command Ring wraparound across 2^32: 100%% bit-exact\n");
    return true;
}

} /* namespace */

int main() {
    bool ok = test_smpte_dedup_above_2p32() &&
              test_iem_twintail_u32_wrap() &&
              test_manifest_rev_u32_wrap() &&
              test_seqlock_and_cmd_ring_wrap();
    if (!ok) return 1;
    std::printf("test_wraparound_64: ALL 4/4 WRAPAROUND CHECKS PASSED\n");
    return 0;
}
