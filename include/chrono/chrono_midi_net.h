/*
 * ChronoOS LVSP v1 MIDI2 Wire Protocol Adapter -> Canonical Ecosystem `ulac/ulac_midi.h`
 *
 * Unifies ChronoOS (`midi_io.hpp`, `chrono_lan_midi_bridge`, `test_wraparound_64`) onto the
 * single ecosystem-wide `libulac256 v1.9.0-unified` MIDI2 implementation (`ulac::midi`),
 * supporting LVSP v1 ('L','V' type=0x8, 28B + CRC32C), CrossLink v1 ('C','L' type=0x5, 24B + CRC32C),
 * optional HMAC-SHA256-64 authentication, 16-event redundancy ring, and 1024-event sliding-window dedup.
 */
#ifndef CHRONO_MIDI_NET_H
#define CHRONO_MIDI_NET_H

#if defined(__has_include)
#if __has_include("ulac/ulac_midi.h")
#include "ulac/ulac_midi.h"
#else
#include "../../third_party/ulac256/include/ulac/ulac_midi.h"
#endif
#else
#include "ulac/ulac_midi.h"
#endif

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace chrono::midi_net {

/* Default LAN MIDI Hub network parameters (canonicalized via ulac::midi) */
constexpr uint16_t kLanMidiPort              = ulac::midi::kDefaultPort;
constexpr uint8_t  kDscpEfTos                = 0xB8U; /* DSCP 46 Expedited Forwarding (WMM AC_VO) */
constexpr uint32_t kLanMidiSockBufBytes      = 2U * 1024U * 1024U; /* 2 MiB */
constexpr uint8_t  kMaxMidiPorts             = ulac::midi::kMaxMidiPorts;
constexpr uint16_t kMaxEventsPerPacket       = ulac::midi::kMaxEventsPerPacket;
constexpr uint32_t kRedundancyRingSize       = ulac::midi::kRedundancyRingSize;
constexpr uint32_t kDedupWindowSize          = ulac::midi::kDedupWindowSize;
constexpr uint32_t kHeartbeatIntervalMs      = ulac::midi::kHeartbeatIntervalMs;
constexpr uint32_t kLanMidiMulticastIpv4Host = ulac::midi::kMulticastIpv4Host;

constexpr uint8_t  kLvspMagic0               = ULAC_MIDI_LVSP_MAGIC0;
constexpr uint8_t  kLvspMagic1               = ULAC_MIDI_LVSP_MAGIC1;
constexpr uint8_t  kLvspVersion              = ULAC_MIDI_LVSP_VERSION;
constexpr uint8_t  kLvspTypeMidiFrame        = ULAC_MIDI_LVSP_TYPE_MIDI2;
constexpr uint8_t  kLvspFlagHasCrc           = ULAC_MIDI_PKT_FLAG_HAS_CRC;
constexpr size_t   kLvspHeaderSize           = ULAC_MIDI_LVSP_HEADER_BYTES;

constexpr uint8_t  kClMagic0                 = ULAC_MIDI_CL_MAGIC0;
constexpr uint8_t  kClMagic1                 = ULAC_MIDI_CL_MAGIC1;
constexpr uint8_t  kClTypeMidiFrame          = ULAC_MIDI_CL_TYPE_MIDI2;
constexpr size_t   kClHeaderSize             = ULAC_MIDI_CL_HEADER_BYTES;

constexpr size_t   kMidiFrameHeaderSize      = ULAC_MIDI_FRAME_HDR_BYTES;
constexpr size_t   kMidiEventPacketSize      = ULAC_MIDI_EVENT_WIRE_BYTES;
constexpr size_t   kSubPacketSize            = ULAC_MIDI_SUB_PKT_BYTES;

enum MidiFrameFlags : uint16_t {
    kMidiFlagRedundant = ULAC_MIDI_FLAG_REDUNDANT,
    kMidiFlagHeartbeat = ULAC_MIDI_FLAG_HEARTBEAT,
    kMidiFlagHmac64    = ULAC_MIDI_FLAG_HMAC64,
};

enum SubOp : uint8_t {
    kSubOpHello       = ulac::midi::kSubOpHello,
    kSubOpUnsubscribe = ulac::midi::kSubOpUnsubscribe,
    kSubOpAck         = ulac::midi::kSubOpAck,
};

enum SubFlags : uint8_t {
    kSubFlagAudioSynced  = ulac::midi::kSubFlagAudioSynced,
    kSubFlagDirectLowLat = ulac::midi::kSubFlagDirectLowLat,
    kSubFlagSendToXeon   = ulac::midi::kSubFlagSendToHub,
    kSubFlagHmac64       = ulac::midi::kSubFlagHmac64,
};

using ulac::midi::store_le16;
using ulac::midi::store_le32;
using ulac::midi::store_le64;
using ulac::midi::load_le16;
using ulac::midi::load_le32;
using ulac::midi::load_le64;
using ulac::midi::crc32c_update;

using MidiFrameHeader = ulac::midi::UlacMidiFrameHeader;
using MidiEventPacket = ulac::midi::UlacMidiEventWire;
using SubPacket       = ulac::midi::UlacMidiSubPacket;

inline size_t write_sub_packet(uint8_t *out, size_t cap, const SubPacket &sp,
                               const uint8_t *auth_key32 = nullptr) noexcept {
    return ulac::midi::write_sub_packet(out, cap, sp, auth_key32);
}

inline bool parse_sub_packet(const uint8_t *in, size_t len, SubPacket &sp,
                             const uint8_t *auth_key32 = nullptr, bool require_auth = false) noexcept {
    return ulac::midi::parse_sub_packet(in, len, sp, auth_key32, require_auth);
}

inline size_t write_lvsp_midi_datagram(uint8_t *out, size_t cap,
                                       const MidiFrameHeader &hdr,
                                       const MidiEventPacket *events,
                                       uint16_t count,
                                       uint32_t wallclock_us,
                                       const uint8_t *auth_key32 = nullptr) noexcept {
    return ulac::midi::write_lvsp_midi_datagram(out, cap, hdr, events, count, wallclock_us, auth_key32);
}

inline bool parse_lvsp_midi_datagram(const uint8_t *in, size_t len,
                                     MidiFrameHeader &hdr,
                                     MidiEventPacket *out_events,
                                     uint16_t max_events,
                                     uint32_t *out_wallclock_us = nullptr,
                                     const uint8_t *auth_key32 = nullptr,
                                     bool require_auth = false) noexcept {
    return ulac::midi::parse_midi_datagram(in, len, hdr, out_events, max_events,
                                           out_wallclock_us, nullptr, auth_key32, require_auth, nullptr);
}

/* Canonical 16-Event Redundancy Ring TX Encoder delegated to ulac::midi::UlacMidiTx */
class LvspMidiRedundancyTx {
public:
    explicit LvspMidiRedundancyTx(uint32_t stream_id = 0x43484D31U) noexcept : tx_(stream_id) {}

    void set_stream_id(uint32_t sid) noexcept { tx_.set_stream_id(sid); }
    uint32_t stream_id() const noexcept { return tx_.stream_id(); }
    void set_auth_key(const uint8_t key[ULAC_MIDI_KEY_BYTES]) noexcept { tx_.set_auth_key(key); }
    void clear_auth_key() noexcept { tx_.clear_auth_key(); }

    uint32_t push_event(uint64_t media_ts_us, uint8_t status, uint8_t d1, uint8_t d2, uint8_t port_idx) noexcept {
        return tx_.push_event(media_ts_us, status, d1, d2, port_idx);
    }

    size_t build_datagram(uint8_t *out, size_t cap, uint64_t now_us, bool is_heartbeat) noexcept {
        return tx_.build_datagram(out, cap, now_us, is_heartbeat, /*use_cl_v1=*/false);
    }

    bool has_pending_retransmit() const noexcept { return tx_.has_pending_retransmit(); }

private:
    ulac::midi::UlacMidiTx tx_;
};

/* Canonical 1024-Event Sliding-Window Deduplicator delegated to ulac::midi::UlacMidiRx */
class LvspMidiDedupRx {
public:
    void reset() noexcept { rx_.reset(); }

    bool accept(uint32_t stream_id, uint32_t event_seq, bool *out_epoch_reset = nullptr) noexcept {
        return rx_.accept_event(stream_id, event_seq, out_epoch_reset);
    }

    uint64_t accepted()     const noexcept { return rx_.accepted(); }
    uint64_t deduped()      const noexcept { return rx_.duplicates(); }
    uint32_t epoch_resets() const noexcept { return static_cast<uint32_t>(rx_.epoch_resets()); }

private:
    ulac::midi::UlacMidiRx rx_;
};

} /* namespace chrono::midi_net */

#endif /* CHRONO_MIDI_NET_H */
