/*
 * ChronoOS LVSP v1 MIDI2 Wire Protocol, 16-Event Redundancy Ring,
 * 1024-Event Sliding-Window Deduplicator & Dynamic LAN MIDI Hub Protocol.
 *
 * Clean-Room C++20 Header (0 external dependencies, 0 GPL/LGPL, 0 RT heap allocations).
 * Wire-compatible with LVSP v1 PacketHeader ('L','V', 28 bytes, PacketType::kMidiFrame = 0x8,
 * Castagnoli CRC32C 0x82F63B78) + 20-byte MidiFrameHeader + 12-byte MidiEventPacket array.
 * Also transparently accepts CrossLink v1 ('C','L', 24 bytes, type 0x5) on RX.
 */
#ifndef CHRONO_MIDI_NET_H
#define CHRONO_MIDI_NET_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace chrono::midi_net {

/* Default LAN MIDI Hub network parameters */
constexpr uint16_t kLanMidiPort          = 50215U;
constexpr uint8_t  kDscpEfTos            = 0xB8U; /* DSCP 46 Expedited Forwarding (WMM AC_VO) */
constexpr uint32_t kLanMidiSockBufBytes  = 2U * 1024U * 1024U; /* 2 MiB */
constexpr uint8_t  kMaxMidiPorts         = 16U;
constexpr uint16_t kMaxEventsPerPacket   = 64U;
constexpr uint32_t kRedundancyRingSize   = 16U;
constexpr uint32_t kDedupWindowSize      = 1024U;
constexpr uint32_t kHeartbeatIntervalMs  = 25U;

/* Multicast group 239.255.50.215 in host-order uint32_t (0xEFFF32D7) */
constexpr uint32_t kLanMidiMulticastIpv4Host = (239U << 24) | (255U << 16) | (50U << 8) | 215U;

/* LVSP v1 28-byte outer header constants */
constexpr uint8_t  kLvspMagic0           = 0x4CU; /* 'L' */
constexpr uint8_t  kLvspMagic1           = 0x56U; /* 'V' */
constexpr uint8_t  kLvspVersion          = 1U;
constexpr uint8_t  kLvspTypeMidiFrame    = 0x8U;  /* PacketType::kMidiFrame */
constexpr uint8_t  kLvspFlagHasCrc       = 0x01U;
constexpr size_t   kLvspHeaderSize       = 28U;

/* CrossLink v1 24-byte outer header constants (accepted on RX for interoperability) */
constexpr uint8_t  kClMagic0             = 0x43U; /* 'C' */
constexpr uint8_t  kClMagic1             = 0x4CU; /* 'L' */
constexpr uint8_t  kClTypeMidiFrame      = 0x5U;
constexpr size_t   kClHeaderSize         = 24U;

/* MIDI2 inner payload constants */
constexpr size_t   kMidiFrameHeaderSize  = 20U;
constexpr size_t   kMidiEventPacketSize  = 12U;

enum MidiFrameFlags : uint16_t {
    kMidiFlagRedundant = 0x0001U,
    kMidiFlagHeartbeat = 0x0002U,
};

/* Dynamic Client Subscribe / Unsubscribe Packet ("CMID", 32 bytes) */
constexpr size_t   kSubPacketSize        = 32U;
enum SubOp : uint8_t {
    kSubOpHello       = 1U, /* Subscribe / keep-alive */
    kSubOpUnsubscribe = 2U, /* Graceful leave */
    kSubOpAck         = 3U, /* Server acknowledgement */
};
enum SubFlags : uint8_t {
    kSubFlagAudioSynced   = 0x01U, /* Lock client dejitter queue to audio buffer */
    kSubFlagDirectLowLat  = 0x02U, /* Direct ultra-low-latency (0..1.5 ms) */
    kSubFlagSendToXeon    = 0x04U, /* Client will also send LAN -> Xeon MIDI */
};

/* Little-endian helpers */
inline void store_le16(uint8_t *p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
}
inline void store_le32(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xFFU);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFU);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFU);
}
inline void store_le64(uint8_t *p, uint64_t v) noexcept {
    store_le32(p, static_cast<uint32_t>(v & 0xFFFFFFFFULL));
    store_le32(p + 4, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}
inline uint16_t load_le16(const uint8_t *p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
inline uint32_t load_le32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t load_le64(const uint8_t *p) noexcept {
    return static_cast<uint64_t>(load_le32(p)) |
           (static_cast<uint64_t>(load_le32(p + 4)) << 32);
}

/* Castagnoli CRC32C (polynomial 0x82F63B78, 100% compatible with LVSP/CrossLink) */
inline uint32_t crc32c_update(uint32_t crc, const uint8_t *data, size_t len) noexcept {
    static const auto table = []() constexpr {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256U; ++i) {
            uint32_t c = i;
            for (int b = 0; b < 8; ++b) {
                c = (c & 1U) ? (0x82F63B78U ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; ++i) {
        c = table[(c ^ data[i]) & 0xFFU] ^ (c >> 8);
    }
    return ~c;
}

struct MidiFrameHeader {
    uint32_t stream_id        = 0;
    uint32_t batch_seq        = 0;
    uint64_t base_media_ts_us = 0;
    uint16_t event_count      = 0;
    uint16_t flags            = 0;
};

struct MidiEventPacket {
    uint32_t event_seq  = 0;
    int32_t  offset_us  = 0;
    uint8_t  status     = 0;
    uint8_t  data1      = 0;
    uint8_t  data2      = 0;
    uint8_t  port_index = 0;
};

struct SubPacket {
    uint8_t  op          = kSubOpHello;
    uint8_t  flags       = kSubFlagDirectLowLat;
    uint16_t port_mask   = 0xFFFFU;
    uint16_t ch_mask     = 0xFFFFU;
    uint16_t listen_port = 0; /* 0 = reply to UDP source port */
    uint32_t client_id   = 0;
    char     name[16]{};
};

inline size_t write_sub_packet(uint8_t *out, size_t cap, const SubPacket &sp) noexcept {
    if (!out || cap < kSubPacketSize) return 0;
    std::memset(out, 0, kSubPacketSize);
    out[0] = 'C'; out[1] = 'M'; out[2] = 'I'; out[3] = 'D';
    out[4] = sp.op;
    out[5] = sp.flags;
    store_le16(out + 6, sp.port_mask);
    store_le16(out + 8, sp.ch_mask);
    store_le16(out + 10, sp.listen_port);
    store_le32(out + 12, sp.client_id);
    std::memcpy(out + 16, sp.name, 16);
    out[31] = '\0';
    return kSubPacketSize;
}

inline bool parse_sub_packet(const uint8_t *in, size_t len, SubPacket &sp) noexcept {
    if (!in || len < kSubPacketSize) return false;
    if (in[0] != 'C' || in[1] != 'M' || in[2] != 'I' || in[3] != 'D') return false;
    sp.op          = in[4];
    sp.flags       = in[5];
    sp.port_mask   = load_le16(in + 6);
    sp.ch_mask     = load_le16(in + 8);
    sp.listen_port = load_le16(in + 10);
    sp.client_id   = load_le32(in + 12);
    std::memcpy(sp.name, in + 16, 16);
    sp.name[15] = '\0';
    return (sp.op >= kSubOpHello && sp.op <= kSubOpAck);
}

/* Serialize complete LVSP v1 MIDI2 datagram (28B PacketHeader + 20B MidiFrameHeader + 12B*count) */
inline size_t write_lvsp_midi_datagram(uint8_t *out, size_t cap,
                                       const MidiFrameHeader &hdr,
                                       const MidiEventPacket *events,
                                       uint16_t count,
                                       uint32_t wallclock_us) noexcept {
    if (!out || count > kMaxEventsPerPacket) return 0;
    const size_t payload_len = kMidiFrameHeaderSize + static_cast<size_t>(count) * kMidiEventPacketSize;
    const size_t total_len   = kLvspHeaderSize + payload_len;
    if (cap < total_len || payload_len > 0xFFFFU) return 0;

    /* 28-byte LVSP PacketHeader */
    out[0] = kLvspMagic0;
    out[1] = kLvspMagic1;
    out[2] = static_cast<uint8_t>(((kLvspVersion & 0x0FU) << 4) | (kLvspTypeMidiFrame & 0x0FU));
    out[3] = kLvspFlagHasCrc;
    store_le32(out + 4, hdr.batch_seq);
    store_le32(out + 8, wallclock_us);
    store_le16(out + 12, 0U); /* slice_id */
    store_le16(out + 14, 1U); /* total_slices */
    store_le16(out + 16, 0U); /* frag_index */
    store_le16(out + 18, 1U); /* frag_count */
    store_le16(out + 20, static_cast<uint16_t>(payload_len));
    store_le16(out + 22, static_cast<uint16_t>(hdr.batch_seq & 0xFFFFU));

    /* 20-byte MidiFrameHeader */
    uint8_t *pl = out + kLvspHeaderSize;
    store_le32(pl + 0, hdr.stream_id);
    store_le32(pl + 4, hdr.batch_seq);
    store_le64(pl + 8, hdr.base_media_ts_us);
    store_le16(pl + 16, count);
    store_le16(pl + 18, hdr.flags);

    /* 12-byte MidiEventPacket array */
    for (uint16_t i = 0; i < count; ++i) {
        uint8_t *ep = pl + kMidiFrameHeaderSize + static_cast<size_t>(i) * kMidiEventPacketSize;
        store_le32(ep + 0, events[i].event_seq);
        store_le32(ep + 4, static_cast<uint32_t>(events[i].offset_us));
        ep[8]  = events[i].status;
        ep[9]  = events[i].data1;
        ep[10] = events[i].data2;
        ep[11] = events[i].port_index & 0x0FU;
    }

    uint32_t crc = crc32c_update(0U, out, 24U);
    crc = crc32c_update(crc, pl, payload_len);
    store_le32(out + 24, crc);
    return total_len;
}

/* Parse incoming LVSP v1 ('L','V', type 0x8) OR CrossLink v1 ('C','L', type 0x5) MIDI2 datagram */
inline bool parse_lvsp_midi_datagram(const uint8_t *in, size_t len,
                                     MidiFrameHeader &hdr,
                                     MidiEventPacket *out_events,
                                     uint16_t max_events,
                                     uint32_t *out_wallclock_us = nullptr) noexcept {
    if (!in || len < kClHeaderSize + kMidiFrameHeaderSize) return false;
    const uint8_t *pl = nullptr;
    size_t pl_len = 0;

    if (in[0] == kLvspMagic0 && in[1] == kLvspMagic1) {
        if (len < kLvspHeaderSize + kMidiFrameHeaderSize) return false;
        const uint8_t ver  = static_cast<uint8_t>(in[2] >> 4);
        const uint8_t type = static_cast<uint8_t>(in[2] & 0x0FU);
        if (ver != kLvspVersion || type != kLvspTypeMidiFrame) return false;
        const uint8_t flags = in[3];
        if (out_wallclock_us) *out_wallclock_us = load_le32(in + 8);
        pl_len = load_le16(in + 20);
        if (kLvspHeaderSize + pl_len > len || pl_len < kMidiFrameHeaderSize) return false;
        pl = in + kLvspHeaderSize;
        if (flags & kLvspFlagHasCrc) {
            uint32_t wire_crc = load_le32(in + 24);
            uint32_t calc = crc32c_update(0U, in, 24U);
            calc = crc32c_update(calc, pl, pl_len);
            if (calc != wire_crc) return false;
        }
    } else if (in[0] == kClMagic0 && in[1] == kClMagic1) {
        const uint8_t ver  = static_cast<uint8_t>(in[2] >> 4);
        const uint8_t type = static_cast<uint8_t>(in[2] & 0x0FU);
        if (ver != 1U || type != kClTypeMidiFrame) return false;
        const uint8_t flags = in[3];
        if (out_wallclock_us) *out_wallclock_us = load_le32(in + 8);
        pl_len = load_le16(in + 16);
        if (kClHeaderSize + pl_len > len || pl_len < kMidiFrameHeaderSize) return false;
        pl = in + kClHeaderSize;
        if (flags & kLvspFlagHasCrc) {
            uint32_t wire_crc = load_le32(in + 20);
            uint32_t calc = crc32c_update(0U, in, 20U);
            calc = crc32c_update(calc, pl, pl_len);
            if (calc != wire_crc) return false;
        }
    } else {
        return false;
    }

    hdr.stream_id        = load_le32(pl + 0);
    hdr.batch_seq        = load_le32(pl + 4);
    hdr.base_media_ts_us = load_le64(pl + 8);
    hdr.event_count      = load_le16(pl + 16);
    hdr.flags            = load_le16(pl + 18);
    if (hdr.event_count > kMaxEventsPerPacket) return false;
    const size_t need = kMidiFrameHeaderSize + static_cast<size_t>(hdr.event_count) * kMidiEventPacketSize;
    if (pl_len < need) return false;

    if (out_events) {
        const uint16_t n = std::min<uint16_t>(hdr.event_count, max_events);
        for (uint16_t i = 0; i < n; ++i) {
            const uint8_t *ep = pl + kMidiFrameHeaderSize + static_cast<size_t>(i) * kMidiEventPacketSize;
            out_events[i].event_seq  = load_le32(ep + 0);
            out_events[i].offset_us  = static_cast<int32_t>(load_le32(ep + 4));
            out_events[i].status     = ep[8];
            out_events[i].data1      = ep[9];
            out_events[i].data2      = ep[10];
            out_events[i].port_index = ep[11];
            if (out_events[i].port_index >= kMaxMidiPorts) return false;
        }
        hdr.event_count = n;
    }
    return true;
}

/*
 * 16-Event Redundancy Ring TX Encoder (0 heap allocations)
 * Every new event is emitted immediately and re-sent in the next 2 packets + 25 ms heartbeats.
 */
class LvspMidiRedundancyTx {
public:
    struct RingEntry {
        uint64_t media_ts_us = 0;
        uint32_t event_seq   = 0;
        uint8_t  status      = 0;
        uint8_t  data1       = 0;
        uint8_t  data2       = 0;
        uint8_t  port_index  = 0;
        uint8_t  tx_copies   = 0; /* Number of times transmitted (repeat until >= 3) */
        bool     valid       = false;
    };

    explicit LvspMidiRedundancyTx(uint32_t stream_id = 0x43484D31U) noexcept
        : stream_id_(stream_id ? stream_id : 0x43484D31U) {}

    void set_stream_id(uint32_t sid) noexcept {
        stream_id_ = sid ? sid : 0x43484D31U;
        next_event_seq_ = 1U;
        batch_seq_ = 0U;
        ring_head_ = 0U;
        ring_count_ = 0U;
        for (auto &e : ring_) e.valid = false;
    }

    uint32_t stream_id() const noexcept { return stream_id_; }

    /* Push one MIDI event into the redundancy ring */
    uint32_t push_event(uint64_t media_ts_us, uint8_t status, uint8_t d1, uint8_t d2, uint8_t port_idx) noexcept {
        uint32_t seq = next_event_seq_++;
        RingEntry &e = ring_[ring_head_];
        e.media_ts_us = media_ts_us;
        e.event_seq   = seq;
        e.status      = status;
        e.data1       = d1;
        e.data2       = d2;
        e.port_index  = port_idx & 0x0FU;
        e.tx_copies   = 0U;
        e.valid       = true;
        ring_head_ = (ring_head_ + 1U) % kRedundancyRingSize;
        if (ring_count_ < kRedundancyRingSize) ++ring_count_;
        return seq;
    }

    /* Build a wire datagram carrying all un-repeated events + recent redundancy tail */
    size_t build_datagram(uint8_t *out, size_t cap, uint64_t now_us, bool is_heartbeat) noexcept {
        MidiEventPacket evs[kRedundancyRingSize]{};
        uint16_t cnt = 0;
        bool has_redundant = false;

        /* Walk ring from oldest to newest so event_seq is strictly ascending */
        const uint32_t start = (ring_count_ == kRedundancyRingSize) ? ring_head_ : 0U;
        for (uint32_t i = 0; i < ring_count_; ++i) {
            RingEntry &e = ring_[(start + i) % kRedundancyRingSize];
            if (!e.valid) continue;
            /* Include in normal packet if tx_copies < 3; in heartbeat include recent ring tail */
            if (!is_heartbeat && e.tx_copies >= 3U) continue;
            if (is_heartbeat && e.tx_copies >= 6U && (now_us - e.media_ts_us) > 500000ULL) continue;
            if (e.tx_copies > 0U) has_redundant = true;
            int64_t diff = static_cast<int64_t>(e.media_ts_us) - static_cast<int64_t>(now_us);
            if (diff > 2000000LL) diff = 2000000LL;
            if (diff < -2000000LL) diff = -2000000LL;
            evs[cnt].event_seq  = e.event_seq;
            evs[cnt].offset_us  = static_cast<int32_t>(diff);
            evs[cnt].status     = e.status;
            evs[cnt].data1      = e.data1;
            evs[cnt].data2      = e.data2;
            evs[cnt].port_index = e.port_index;
            if (e.tx_copies < 255U) ++e.tx_copies;
            ++cnt;
        }
        if (cnt == 0 && !is_heartbeat) return 0;

        MidiFrameHeader hdr{};
        hdr.stream_id        = stream_id_;
        hdr.batch_seq        = ++batch_seq_;
        hdr.base_media_ts_us = now_us;
        hdr.event_count      = cnt;
        hdr.flags            = static_cast<uint16_t>((has_redundant ? static_cast<uint16_t>(kMidiFlagRedundant) : static_cast<uint16_t>(0U)) |
                                                     (is_heartbeat  ? static_cast<uint16_t>(kMidiFlagHeartbeat) : static_cast<uint16_t>(0U)));
        return write_lvsp_midi_datagram(out, cap, hdr, evs, cnt, static_cast<uint32_t>(now_us & 0xFFFFFFFFULL));
    }

    bool has_pending_retransmit() const noexcept {
        for (uint32_t i = 0; i < ring_count_; ++i) {
            if (ring_[i].valid && ring_[i].tx_copies < 3U) return true;
        }
        return false;
    }

private:
    uint32_t stream_id_      = 0x43484D31U;
    uint32_t next_event_seq_ = 1U;
    uint32_t batch_seq_      = 0U;
    uint32_t ring_head_      = 0U;
    uint32_t ring_count_     = 0U;
    RingEntry ring_[kRedundancyRingSize]{};
};

/*
 * 1024-Event Sliding-Window Deduplicator + Stream Epoch Reset (RFC 1982 wrap-safe, 0 heap alloc)
 */
class LvspMidiDedupRx {
public:
    void reset() noexcept {
        has_stream_ = false;
        stream_id_  = 0U;
        max_seq_    = 0U;
        std::memset(seen_bitmap_, 0, sizeof(seen_bitmap_));
    }

    /* Returns true if this event is NEW (should be delivered), false if duplicate/stale */
    bool accept(uint32_t stream_id, uint32_t event_seq, bool *out_epoch_reset = nullptr) noexcept {
        if (out_epoch_reset) *out_epoch_reset = false;
        if (!has_stream_ || stream_id != stream_id_) {
            if (has_stream_ && out_epoch_reset) *out_epoch_reset = true;
            has_stream_ = true;
            stream_id_  = stream_id;
            max_seq_    = event_seq;
            std::memset(seen_bitmap_, 0, sizeof(seen_bitmap_));
            set_bit(event_seq);
            ++accepted_;
            if (out_epoch_reset && *out_epoch_reset) ++epoch_resets_;
            return true;
        }

        const int32_t diff = static_cast<int32_t>(event_seq - max_seq_);
        if (diff > 0) {
            if (static_cast<uint32_t>(diff) >= kDedupWindowSize) {
                std::memset(seen_bitmap_, 0, sizeof(seen_bitmap_));
            } else {
                for (int32_t step = 1; step <= diff; ++step) {
                    clear_bit(max_seq_ + static_cast<uint32_t>(step));
                }
            }
            max_seq_ = event_seq;
            set_bit(event_seq);
            ++accepted_;
            return true;
        }

        const uint32_t age = static_cast<uint32_t>(-diff);
        if (age >= kDedupWindowSize) {
            ++deduped_;
            return false; /* Too old */
        }
        if (get_bit(event_seq)) {
            ++deduped_;
            return false; /* Duplicate */
        }
        set_bit(event_seq);
        ++accepted_;
        return true;
    }

    uint64_t accepted()     const noexcept { return accepted_; }
    uint64_t deduped()      const noexcept { return deduped_; }
    uint32_t epoch_resets() const noexcept { return epoch_resets_; }

private:
    void set_bit(uint32_t seq) noexcept {
        uint32_t idx = seq & (kDedupWindowSize - 1U);
        seen_bitmap_[idx >> 6] |= (1ULL << (idx & 63U));
    }
    void clear_bit(uint32_t seq) noexcept {
        uint32_t idx = seq & (kDedupWindowSize - 1U);
        seen_bitmap_[idx >> 6] &= ~(1ULL << (idx & 63U));
    }
    bool get_bit(uint32_t seq) const noexcept {
        uint32_t idx = seq & (kDedupWindowSize - 1U);
        return (seen_bitmap_[idx >> 6] & (1ULL << (idx & 63U))) != 0ULL;
    }

    bool     has_stream_   = false;
    uint32_t stream_id_    = 0U;
    uint32_t max_seq_      = 0U;
    uint64_t seen_bitmap_[kDedupWindowSize / 64U]{};
    uint64_t accepted_     = 0ULL;
    uint64_t deduped_      = 0ULL;
    uint32_t epoch_resets_ = 0U;
};

} /* namespace chrono::midi_net */

#endif /* CHRONO_MIDI_NET_H */
