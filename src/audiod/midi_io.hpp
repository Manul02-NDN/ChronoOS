/*
 * ChronoOS Sovereign RawMIDI (16 USB Ports) + Bidirectional LAN MIDI Hub (LVSP v1 MIDI2)
 * Runs on NIC/IO Plane (Cores 2-3, SCHED_FIFO 86).
 * Zero LGPL libasound, zero heap allocations in RT/IO loops, 0 stuck notes on USB unplug.
 */
#ifndef CHRONO_MIDI_IO_HPP
#define CHRONO_MIDI_IO_HPP

#include "chrono/chrono_midi_net.h"
#include "chrono/chrono_shm.h"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

namespace chrono::audio {

inline uint64_t midi_now_ns() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

/* Timestamped MIDI event passed lock-free between IO Thread (Core 2-3) and RT Audio Thread (Core 4-9) */
struct RtMidiEvent {
    uint64_t mono_ns    = 0;
    uint8_t  status     = 0;
    uint8_t  data1      = 0;
    uint8_t  data2      = 0;
    uint8_t  port_index = 0; /* 0..15 physical USB port, 0xFE = LAN RX */
    uint8_t  from_lan   = 0;
    uint8_t  is_panic   = 0;
    uint16_t reserved   = 0;
};

/* Lock-free SPSC Ring Buffer (power-of-two capacity, 0 heap alloc) */
template <typename T, size_t Capacity>
class MidiSpscRing {
    static_assert((Capacity & (Capacity - 1U)) == 0U, "Capacity must be power of two");
public:
    bool push(const T &item) noexcept {
        const uint32_t w = write_.load(std::memory_order_relaxed);
        const uint32_t r = read_.load(std::memory_order_acquire);
        if ((w - r) >= Capacity) return false;
        buf_[w & (Capacity - 1U)] = item;
        write_.store(w + 1U, std::memory_order_release);
        return true;
    }

    bool pop(T &out) noexcept {
        const uint32_t r = read_.load(std::memory_order_relaxed);
        const uint32_t w = write_.load(std::memory_order_acquire);
        if (r == w) return false;
        out = buf_[r & (Capacity - 1U)];
        read_.store(r + 1U, std::memory_order_release);
        return true;
    }

    void clear() noexcept {
        read_.store(write_.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    alignas(64) std::atomic<uint32_t> write_{0};
    alignas(64) std::atomic<uint32_t> read_{0};
    T buf_[Capacity]{};
};

/* Full MIDI 1.0 Byte-Stream State Machine (Running Status, System Real-Time 0xF8..0xFF, SysEx skip) */
class Midi1ByteParser {
public:
    template <typename Callback>
    void feed(uint8_t byte, uint64_t ts_ns, uint8_t port_idx, Callback &&on_msg) noexcept {
        /* System Real-Time (0xF8..0xFF) can appear ANYWHERE without affecting Running Status or SysEx */
        if (byte >= 0xF8U) {
            on_msg(byte, 0U, 0U, ts_ns, port_idx);
            return;
        }

        if (byte & 0x80U) {
            /* Status byte */
            if (byte == 0xF0U) {
                in_sysex_ = true;
                running_status_ = 0U;
                cur_status_ = 0U;
                expected_ = 0U;
                data_idx_ = 0U;
                return;
            }
            if (byte == 0xF7U) {
                in_sysex_ = false;
                return;
            }
            in_sysex_ = false;

            if (byte < 0xF0U) {
                /* Channel Voice Message: update Running Status */
                running_status_ = byte;
                cur_status_ = byte;
                data_idx_ = 0U;
                const uint8_t hi = byte & 0xF0U;
                expected_ = (hi == 0xC0U || hi == 0xD0U) ? 1U : 2U;
                return;
            }

            /* System Common (0xF1..0xF6) clears Running Status */
            running_status_ = 0U;
            cur_status_ = byte;
            data_idx_ = 0U;
            if (byte == 0xF1U || byte == 0xF3U) {
                expected_ = 1U;
            } else if (byte == 0xF2U) {
                expected_ = 2U;
            } else {
                expected_ = 0U;
                if (byte == 0xF6U) {
                    on_msg(byte, 0U, 0U, ts_ns, port_idx);
                }
            }
            return;
        }

        /* Data byte (0x00..0x7F) */
        if (in_sysex_) return;
        if (cur_status_ == 0U) {
            if (running_status_ == 0U) return;
            cur_status_ = running_status_;
            const uint8_t hi = cur_status_ & 0xF0U;
            expected_ = (hi == 0xC0U || hi == 0xD0U) ? 1U : 2U;
            data_idx_ = 0U;
        }

        data_[data_idx_++] = byte;
        if (data_idx_ >= expected_) {
            uint8_t st = cur_status_;
            uint8_t d1 = (expected_ >= 1U) ? data_[0] : 0U;
            uint8_t d2 = (expected_ >= 2U) ? data_[1] : 0U;
            /* Normalize Note On with velocity 0 -> Note Off */
            if ((st & 0xF0U) == 0x90U && d2 == 0U) {
                st = static_cast<uint8_t>(0x80U | (st & 0x0FU));
            }
            on_msg(st, d1, d2, ts_ns, port_idx);
            data_idx_ = 0U;
            if (cur_status_ >= 0xF0U) {
                cur_status_ = 0U;
                expected_ = 0U;
            }
        }
    }

    void reset() noexcept {
        running_status_ = 0U;
        cur_status_     = 0U;
        expected_       = 0U;
        data_idx_       = 0U;
        in_sysex_       = false;
    }

private:
    uint8_t running_status_ = 0U;
    uint8_t cur_status_     = 0U;
    uint8_t expected_       = 0U;
    uint8_t data_idx_       = 0U;
    uint8_t data_[2]{};
    bool    in_sysex_       = false;
};

/* Per-port Active Note & CC64 Sustain Tracker (16 ports x 16 ch x 128 notes) for zero-stuck-note unplug */
class ActiveNoteTracker {
public:
    void track(uint8_t port, uint8_t status, uint8_t d1, uint8_t d2) noexcept {
        if (port >= CHRONO_MAX_MIDI_PORTS) return;
        const uint8_t hi = status & 0xF0U;
        const uint8_t ch = status & 0x0FU;
        if (hi == 0x90U && d2 > 0U) {
            if (!is_on(port, ch, d1)) {
                set_on(port, ch, d1, true);
                ++port_count_[port];
            }
        } else if (hi == 0x80U || (hi == 0x90U && d2 == 0U)) {
            if (is_on(port, ch, d1)) {
                set_on(port, ch, d1, false);
                if (port_count_[port] > 0U) --port_count_[port];
            }
        } else if (hi == 0xB0U) {
            if (d1 == 64U) {
                sustain_[port][ch] = (d2 >= 64U) ? 1U : 0U;
            } else if (d1 == 120U || d1 == 123U) {
                clear_channel(port, ch);
            }
        }
    }

    template <typename EmitFn>
    uint32_t release_port(uint8_t port, EmitFn &&emit) noexcept {
        if (port >= CHRONO_MAX_MIDI_PORTS) return 0U;
        uint32_t released = 0U;
        for (uint8_t ch = 0; ch < 16U; ++ch) {
            if (sustain_[port][ch]) {
                sustain_[port][ch] = 0U;
                emit(static_cast<uint8_t>(0xB0U | ch), 64U, 0U);
            }
            for (uint32_t w = 0; w < 2U; ++w) {
                uint64_t bits = notes_[port][ch][w];
                if (!bits) continue;
                notes_[port][ch][w] = 0ULL;
                for (uint32_t b = 0; b < 64U; ++b) {
                    if (bits & (1ULL << b)) {
                        uint8_t note = static_cast<uint8_t>(w * 64U + b);
                        emit(static_cast<uint8_t>(0x80U | ch), note, 0U);
                        ++released;
                    }
                }
            }
        }
        port_count_[port] = 0U;
        return released;
    }

    template <typename EmitFn>
    uint32_t release_all(EmitFn &&emit) noexcept {
        uint32_t total = 0U;
        for (uint8_t p = 0; p < CHRONO_MAX_MIDI_PORTS; ++p) {
            total += release_port(p, [&](uint8_t st, uint8_t d1, uint8_t d2) {
                emit(p, st, d1, d2);
            });
        }
        return total;
    }

    uint8_t active_count(uint8_t port) const noexcept {
        if (port >= CHRONO_MAX_MIDI_PORTS) return 0U;
        return static_cast<uint8_t>(port_count_[port] > 255U ? 255U : port_count_[port]);
    }

private:
    bool is_on(uint8_t p, uint8_t ch, uint8_t n) const noexcept {
        return (notes_[p][ch][(n >> 6) & 1U] & (1ULL << (n & 63U))) != 0ULL;
    }
    void set_on(uint8_t p, uint8_t ch, uint8_t n, bool on) noexcept {
        uint64_t mask = 1ULL << (n & 63U);
        if (on) notes_[p][ch][(n >> 6) & 1U] |= mask;
        else    notes_[p][ch][(n >> 6) & 1U] &= ~mask;
    }
    void clear_channel(uint8_t p, uint8_t ch) noexcept {
        for (uint32_t w = 0; w < 2U; ++w) {
            uint64_t bits = notes_[p][ch][w];
            while (bits) {
                bits &= (bits - 1ULL);
                if (port_count_[p] > 0U) --port_count_[p];
            }
            notes_[p][ch][w] = 0ULL;
        }
        sustain_[p][ch] = 0U;
    }

    uint64_t notes_[CHRONO_MAX_MIDI_PORTS][16][2]{};
    uint8_t  sustain_[CHRONO_MAX_MIDI_PORTS][16]{};
    uint32_t port_count_[CHRONO_MAX_MIDI_PORTS]{};
};

/* Main RawMIDI + LAN MIDI Hub Manager (Core 2-3 IO thread) */
class MidiIoAndLanHub {
public:
    struct RawPort {
        int             fd       = -1;
        int             card     = -1;
        int             dev      = -1;
        bool            present  = false;
        bool            lan_fwd  = true;
        uint32_t        rx_cnt   = 0;
        uint32_t        tx_cnt   = 0;
        uint64_t        last_ms  = 0;
        char            path[40]{};
        char            hw_uid[32]{};
        char            name[32]{};
        Midi1ByteParser parser{};
    };

    struct LanPeer {
        bool     active          = false;
        bool     is_dynamic      = false;
        uint8_t  sync_mode       = 0; /* 0=Direct, 1=Audio-Synced */
        uint8_t  direction_flags = 3; /* bit0=TX, bit1=RX */
        uint16_t udp_port        = chrono::midi_net::kLanMidiPort;
        uint16_t port_mask       = 0xFFFFU;
        uint16_t ch_mask         = 0xFFFFU;
        uint32_t ipv4_be         = 0;
        uint32_t client_id       = 0;
        uint32_t tx_packets      = 0;
        uint32_t rx_packets      = 0;
        uint64_t last_seen_ms    = 0;
        char     ip_str[20]{};
        char     name[20]{};
        chrono::midi_net::LvspMidiRedundancyTx peer_tx{};
        chrono::midi_net::LvspMidiDedupRx      peer_rx{};
    };

    bool init(uint32_t stream_id = 0x43484D31U) noexcept {
        epfd_ = ::epoll_create1(EPOLL_CLOEXEC);
        if (epfd_ < 0) return false;

        tx_ring_.set_stream_id(stream_id ? stream_id : 0x43484D31U);

        /* Open bidirectional UDP :50215 socket with DSCP 46 EF (0xB8) & 2 MiB buffers */
        udp_fd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (udp_fd_ >= 0) {
            int one = 1;
            int tos = chrono::midi_net::kDscpEfTos;
            int buf = static_cast<int>(chrono::midi_net::kLanMidiSockBufBytes);
            int ttl = 2;
            int loop = 0;
            ::setsockopt(udp_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            ::setsockopt(udp_fd_, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
            ::setsockopt(udp_fd_, SOL_SOCKET, SO_SNDBUF, &buf, sizeof(buf));
            ::setsockopt(udp_fd_, SOL_SOCKET, SO_RCVBUF, &buf, sizeof(buf));
            ::setsockopt(udp_fd_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
            ::setsockopt(udp_fd_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

            struct sockaddr_in bind_addr{};
            bind_addr.sin_family      = AF_INET;
            bind_addr.sin_addr.s_addr = INADDR_ANY;
            bind_addr.sin_port        = htons(chrono::midi_net::kLanMidiPort);
            if (::bind(udp_fd_, reinterpret_cast<struct sockaddr *>(&bind_addr), sizeof(bind_addr)) == 0) {
                /* Join multicast group 239.255.50.215 so LAN peers sending to group also reach Xeon */
                struct ip_mreq mreq{};
                mreq.imr_multiaddr.s_addr = htonl(chrono::midi_net::kLanMidiMulticastIpv4Host);
                mreq.imr_interface.s_addr = INADDR_ANY;
                (void)::setsockopt(udp_fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));

                struct epoll_event ev{};
                ev.events   = EPOLLIN;
                ev.data.u32 = 0xFFFFU; /* Sentinel for UDP socket */
                (void)::epoll_ctl(epfd_, EPOLL_CTL_ADD, udp_fd_, &ev);
            }
        }

        mcast_addr_.sin_family      = AF_INET;
        mcast_addr_.sin_addr.s_addr = htonl(chrono::midi_net::kLanMidiMulticastIpv4Host);
        mcast_addr_.sin_port        = htons(chrono::midi_net::kLanMidiPort);

        scan_rawmidi_devices();
        return true;
    }

    void close_all() noexcept {
        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
            if (ports_[i].fd >= 0) {
                ::close(ports_[i].fd);
                ports_[i].fd = -1;
            }
            ports_[i].present = false;
        }
        if (udp_fd_ >= 0) { ::close(udp_fd_); udp_fd_ = -1; }
        if (epfd_ >= 0)   { ::close(epfd_);   epfd_   = -1; }
    }

    /* Discover /dev/snd/midiC*D* and attach new ports to epoll (called periodically on Core 2-3) */
    void scan_rawmidi_devices() noexcept {
        DIR *d = ::opendir("/dev/snd");
        if (!d) return;
        struct dirent *ent = nullptr;
        while ((ent = ::readdir(d)) != nullptr) {
            int card = -1, dev = -1;
            if (std::sscanf(ent->d_name, "midiC%dD%d", &card, &dev) != 2) continue;
            if (card < 0 || dev < 0) continue;

            /* Already open? */
            bool found = false;
            for (uint32_t i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
                if (ports_[i].present && ports_[i].card == card && ports_[i].dev == dev) {
                    found = true;
                    break;
                }
            }
            if (found) continue;

            /* Find free slot */
            int slot = -1;
            for (uint32_t i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
                if (!ports_[i].present) { slot = static_cast<int>(i); break; }
            }
            if (slot < 0) break;

            char dev_path[40];
            std::snprintf(dev_path, sizeof(dev_path), "/dev/snd/midiC%dD%d", card, dev);
            int fd = ::open(dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                fd = ::open(dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            }
            if (fd < 0) continue;

            RawPort &rp = ports_[slot];
            rp = RawPort{};
            rp.fd      = fd;
            rp.card    = card;
            rp.dev     = dev;
            rp.present = true;
            rp.lan_fwd = true;
            std::snprintf(rp.path, sizeof(rp.path), "%s", dev_path);
            read_sysfs_identity(card, dev, rp.hw_uid, sizeof(rp.hw_uid), rp.name, sizeof(rp.name));

            struct epoll_event ev{};
            ev.events   = EPOLLIN | EPOLLERR | EPOLLHUP;
            ev.data.u32 = static_cast<uint32_t>(slot);
            (void)::epoll_ctl(epfd_, EPOLL_CTL_ADD, fd, &ev);
        }
        ::closedir(d);
    }

    /* One iteration of Core 2-3 epoll loop (timeout_ms = 1 ms for sub-ms MIDI latency) */
    void poll_once(int timeout_ms = 1) noexcept {
        if (epfd_ < 0) return;

        /* Drain any injected test raw MIDI bytes or outbound clock/panic from RT thread */
        RtMidiEvent out_ev{};
        bool need_tx_flush = false;
        while (rt_to_io_ring_.pop(out_ev)) {
            if (out_ev.is_panic == 1U) {
                /* Global panic: broadcast CC123/CC120 + release all active notes */
                const uint64_t now_us = midi_now_ns() / 1000ULL;
                tracker_.release_all([&](uint8_t port, uint8_t st, uint8_t d1, uint8_t d2) {
                    tx_ring_.push_event(now_us, st, d1, d2, port);
                    write_physical_midi_out(port, st, d1, d2);
                    need_tx_flush = true;
                });
                for (uint8_t ch = 0; ch < 16U; ++ch) {
                    tx_ring_.push_event(now_us, static_cast<uint8_t>(0xB0U | ch), 123U, 0U, 0U);
                    tx_ring_.push_event(now_us, static_cast<uint8_t>(0xB0U | ch), 120U, 0U, 0U);
                }
                need_tx_flush = true;
            } else if (out_ev.is_panic == 2U) {
                /* Simulated USB-MIDI cable unplug on out_ev.port_index */
                handle_port_unplug(out_ev.port_index);
                need_tx_flush = true;
            } else if (out_ev.is_panic == 3U) {
                /* Injected raw MIDI byte stream (status/d1/d2 carries 1..3 raw bytes; reserved = len) */
                const uint8_t p = out_ev.port_index & 0x0FU;
                uint8_t raw[3] = {out_ev.status, out_ev.data1, out_ev.data2};
                const uint16_t n = (out_ev.reserved >= 1U && out_ev.reserved <= 3U) ? out_ev.reserved : 3U;
                for (uint16_t i = 0; i < n; ++i) {
                    feed_physical_byte(p, raw[i], out_ev.mono_ns);
                }
                need_tx_flush = true;
            } else {
                /* Outbound MIDI Clock or LAN TX event */
                tx_ring_.push_event(out_ev.mono_ns / 1000ULL, out_ev.status, out_ev.data1, out_ev.data2, out_ev.port_index);
                need_tx_flush = true;
            }
        }

        struct epoll_event evs[16];
        const int n = ::epoll_wait(epfd_, evs, 16, timeout_ms);
        const uint64_t now_ns = midi_now_ns();
        const uint64_t now_ms = now_ns / 1000000ULL;

        for (int i = 0; i < n; ++i) {
            const uint32_t tag = evs[i].data.u32;
            if (tag == 0xFFFFU) {
                drain_udp_rx(now_ns);
            } else if (tag < CHRONO_MAX_MIDI_PORTS) {
                if (evs[i].events & (EPOLLHUP | EPOLLERR)) {
                    handle_port_unplug(static_cast<uint8_t>(tag));
                    need_tx_flush = true;
                    continue;
                }
                if (evs[i].events & EPOLLIN) {
                    uint8_t buf[64];
                    ssize_t r = ::read(ports_[tag].fd, buf, sizeof(buf));
                    if (r > 0) {
                        for (ssize_t k = 0; k < r; ++k) {
                            feed_physical_byte(static_cast<uint8_t>(tag), buf[k], now_ns);
                        }
                        need_tx_flush = true;
                    } else if (r == 0 || (r < 0 && (errno == ENODEV || errno == EIO))) {
                        handle_port_unplug(static_cast<uint8_t>(tag));
                        need_tx_flush = true;
                    }
                }
            }
        }

        /* Flush redundancy packets immediately when new events arrive, or 25 ms heartbeat */
        if (need_tx_flush) {
            flush_lan_tx(now_ns / 1000ULL, false);
            last_tx_ms_ = now_ms;
        } else if (any_pending_retransmit() && (now_ms - last_tx_ms_) >= 2ULL) {
            flush_lan_tx(now_ns / 1000ULL, false);
            last_tx_ms_ = now_ms;
        } else if ((now_ms - last_hb_ms_) >= chrono::midi_net::kHeartbeatIntervalMs) {
            flush_lan_tx(now_ns / 1000ULL, true);
            last_hb_ms_ = now_ms;
        }

        /* Periodic rescan of /dev/snd/midiC*D* every 1000 ms + expire stale dynamic peers (10 s) */
        if ((now_ms - last_scan_ms_) >= 1000ULL) {
            scan_rawmidi_devices();
            expire_dynamic_peers(now_ms);
            last_scan_ms_ = now_ms;
        }
    }

    /* Queue API used by RT Audio Thread (Core 4-9) */
    bool pop_for_rt(RtMidiEvent &out) noexcept { return io_to_rt_ring_.pop(out); }
    bool push_from_rt(const RtMidiEvent &ev) noexcept { return rt_to_io_ring_.push(ev); }

    /* Control Plane configuration (safe from Core 4 command handler) */
    void set_lan_config(bool mcast_on, uint16_t fwd_mask, bool tx_clock, uint8_t sim_loss_pct) noexcept {
        mcast_enabled_.store(mcast_on ? 1U : 0U, std::memory_order_relaxed);
        fwd_port_mask_.store(fwd_mask, std::memory_order_relaxed);
        tx_clock_.store(tx_clock ? 1U : 0U, std::memory_order_relaxed);
        sim_loss_pct_.store(sim_loss_pct > 50U ? 50U : sim_loss_pct, std::memory_order_relaxed);
    }

    void set_hmac_security(const uint8_t *key32, bool hmac_required) noexcept {
        if (key32 != nullptr) {
            std::memcpy(hmac_key_, key32, 32U);
            hmac_key_valid_ = true;
            if (hmac_required) {
                tx_ring_.set_auth_key(hmac_key_);
                for (auto &p : peers_) p.peer_tx.set_auth_key(hmac_key_);
            } else {
                tx_ring_.clear_auth_key();
                for (auto &p : peers_) p.peer_tx.clear_auth_key();
            }
        } else {
            hmac_key_valid_ = false;
            tx_ring_.clear_auth_key();
            for (auto &p : peers_) p.peer_tx.clear_auth_key();
        }
        hmac_required_.store(hmac_required ? 1U : 0U, std::memory_order_release);
    }

    uint64_t auth_rejected() const noexcept {
        return auth_rejected_.load(std::memory_order_relaxed);
    }

    bool add_or_remove_static_peer(bool add, uint32_t ipv4_be, uint16_t port,
                                   uint16_t port_mask, uint8_t dir_flags) noexcept {
        if (port == 0U) port = chrono::midi_net::kLanMidiPort;
        if (!add) {
            for (auto &p : peers_) {
                if (p.active && p.ipv4_be == ipv4_be && p.udp_port == port) {
                    p.active = false;
                    return true;
                }
            }
            return false;
        }
        /* Update existing or allocate free slot */
        int free_slot = -1;
        for (int i = 0; i < CHRONO_MAX_LAN_MIDI_PEER; ++i) {
            if (peers_[i].active && peers_[i].ipv4_be == ipv4_be && peers_[i].udp_port == port) {
                peers_[i].port_mask       = port_mask ? port_mask : 0xFFFFU;
                peers_[i].direction_flags = dir_flags ? dir_flags : 3U;
                peers_[i].is_dynamic      = false;
                return true;
            }
            if (!peers_[i].active && free_slot < 0) free_slot = i;
        }
        if (free_slot < 0) return false;
        LanPeer &lp = peers_[free_slot];
        lp = LanPeer{};
        lp.active          = true;
        lp.is_dynamic      = false;
        lp.udp_port        = port;
        lp.port_mask       = port_mask ? port_mask : 0xFFFFU;
        lp.direction_flags = dir_flags ? dir_flags : 3U;
        lp.ipv4_be         = ipv4_be;
        if (hmac_key_valid_ && hmac_required_.load(std::memory_order_relaxed)) lp.peer_tx.set_auth_key(hmac_key_);
        struct in_addr ia{};
        ia.s_addr = ipv4_be;
        ::inet_ntop(AF_INET, &ia, lp.ip_str, sizeof(lp.ip_str));
        std::snprintf(lp.name, sizeof(lp.name), "StaticPeer-%d", free_slot + 1);
        return true;
    }

    /* Export snapshot into ChronoAudioState (lock-free best-effort telemetry) */
    void export_telemetry(ChronoAudioState &st) const noexcept {
        st.lan_midi_mcast_on       = mcast_enabled_.load(std::memory_order_relaxed);
        st.lan_midi_tx_clock       = tx_clock_.load(std::memory_order_relaxed);
        st.lan_midi_tx_pkts        = lan_tx_pkts_.load(std::memory_order_relaxed);
        st.lan_midi_tx_events      = lan_tx_events_.load(std::memory_order_relaxed);
        st.lan_midi_rx_pkts        = lan_rx_pkts_.load(std::memory_order_relaxed);
        st.lan_midi_rx_events      = lan_rx_events_.load(std::memory_order_relaxed);
        uint64_t tot_dedup = dedup_rx_.deduped();
        uint32_t tot_resets = dedup_rx_.epoch_resets();
        for (const auto &p : peers_) {
            tot_dedup += p.peer_rx.deduped();
            tot_resets += p.peer_rx.epoch_resets();
        }
        st.lan_midi_rx_deduped     = tot_dedup;
        st.lan_midi_epoch_resets   = tot_resets;
        st.midi_unplug_panic_count = unplug_panics_.load(std::memory_order_relaxed);

        for (uint32_t i = 0; i < CHRONO_MAX_MIDI_PORTS; ++i) {
            auto &dst = st.midi_ports[i];
            const auto &src = ports_[i];
            dst.present          = src.present ? 1U : 0U;
            dst.port_index       = static_cast<uint8_t>(i);
            dst.lan_fwd_enabled  = src.lan_fwd ? 1U : 0U;
            dst.active_notes     = tracker_.active_count(static_cast<uint8_t>(i));
            dst.rx_events        = src.rx_cnt;
            dst.tx_events        = src.tx_cnt;
            dst.last_activity_ms = src.last_ms;
            std::memcpy(dst.hw_uid, src.hw_uid, sizeof(dst.hw_uid));
            std::memcpy(dst.name, src.name, sizeof(dst.name));
        }

        for (uint32_t i = 0; i < CHRONO_MAX_LAN_MIDI_PEER; ++i) {
            auto &dst = st.lan_midi_peers[i];
            const auto &src = peers_[i];
            dst.active          = src.active ? 1U : 0U;
            dst.is_dynamic      = src.is_dynamic ? 1U : 0U;
            dst.sync_mode       = src.sync_mode;
            dst.direction_flags = src.direction_flags;
            dst.udp_port        = src.udp_port;
            dst.port_mask       = src.port_mask;
            dst.ipv4_be         = src.ipv4_be;
            dst.tx_packets      = src.tx_packets;
            dst.rx_packets      = src.rx_packets;
            std::memcpy(dst.ip_str, src.ip_str, sizeof(dst.ip_str));
            std::memcpy(dst.name, src.name, sizeof(dst.name));
        }
    }

private:
    static void read_sysfs_identity(int card, int dev, char *uid_out, size_t uid_cap,
                                    char *name_out, size_t name_cap) noexcept {
        char path[128];
        char buf[64]{};
        std::snprintf(path, sizeof(path), "/sys/class/sound/card%d/id", card);
        int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ssize_t r = ::read(fd, buf, sizeof(buf) - 1U);
            ::close(fd);
            if (r > 0) {
                while (r > 0 && (buf[r - 1] == '\n' || buf[r - 1] == '\r')) --r;
                buf[r] = '\0';
            }
        }
        std::snprintf(name_out, name_cap, "%s", buf[0] ? buf : "USB-MIDI");
        std::snprintf(uid_out, uid_cap, "rawmidi:c%dd%d:%s", card, dev, buf[0] ? buf : "usb");
    }

    void feed_physical_byte(uint8_t port, uint8_t byte, uint64_t ts_ns) noexcept {
        auto &rp = ports_[port];
        rp.parser.feed(byte, ts_ns, port, [&](uint8_t st, uint8_t d1, uint8_t d2, uint64_t t_ns, uint8_t p) {
            ++rp.rx_cnt;
            rp.last_ms = t_ns / 1000000ULL;
            tracker_.track(p, st, d1, d2);

            RtMidiEvent ev{};
            ev.mono_ns    = t_ns;
            ev.status     = st;
            ev.data1      = d1;
            ev.data2      = d2;
            ev.port_index = p;
            ev.from_lan   = 0U;
            (void)io_to_rt_ring_.push(ev);

            if (rp.lan_fwd && ((fwd_port_mask_.load(std::memory_order_relaxed) >> p) & 1U)) {
                tx_ring_.push_event(t_ns / 1000ULL, st, d1, d2, p);
                for (auto &lp : peers_) {
                    if (lp.active && (lp.direction_flags & 1U)) lp.peer_tx.push_event(t_ns / 1000ULL, st, d1, d2, p);
                }
                lan_tx_events_.fetch_add(1ULL, std::memory_order_relaxed);
            }
        });
    }

    void handle_port_unplug(uint8_t port) noexcept {
        if (port >= CHRONO_MAX_MIDI_PORTS) return;
        auto &rp = ports_[port];
        if (rp.fd >= 0) {
            (void)::epoll_ctl(epfd_, EPOLL_CTL_DEL, rp.fd, nullptr);
            ::close(rp.fd);
            rp.fd = -1;
        }
        rp.present = false;
        rp.parser.reset();

        const uint64_t now_ns = midi_now_ns();
        const uint64_t now_us = now_ns / 1000ULL;
        const uint32_t released = tracker_.release_port(port, [&](uint8_t st, uint8_t d1, uint8_t d2) {
            RtMidiEvent ev{};
            ev.mono_ns    = now_ns;
            ev.status     = st;
            ev.data1      = d1;
            ev.data2      = d2;
            ev.port_index = port;
            ev.from_lan   = 0U;
            (void)io_to_rt_ring_.push(ev);

            tx_ring_.push_event(now_us, st, d1, d2, port);
            for (auto &lp : peers_) {
                if (lp.active && (lp.direction_flags & 1U)) lp.peer_tx.push_event(now_us, st, d1, d2, port);
            }
            lan_tx_events_.fetch_add(1ULL, std::memory_order_relaxed);
        });
        if (released > 0U) {
            unplug_panics_.fetch_add(1U, std::memory_order_relaxed);
        }
    }

    void write_physical_midi_out(uint8_t port, uint8_t st, uint8_t d1, uint8_t d2) noexcept {
        if (port >= CHRONO_MAX_MIDI_PORTS || !ports_[port].present || ports_[port].fd < 0) return;
        uint8_t msg[3] = {st, d1, d2};
        size_t len = 3U;
        if (st >= 0xF8U || st == 0xF6U) len = 1U;
        else if ((st & 0xF0U) == 0xC0U || (st & 0xF0U) == 0xD0U || st == 0xF1U || st == 0xF3U) len = 2U;
        if (::write(ports_[port].fd, msg, len) > 0) {
            ++ports_[port].tx_cnt;
        }
    }

    bool any_pending_retransmit() const noexcept {
        if (tx_ring_.has_pending_retransmit()) return true;
        for (const auto &p : peers_) {
            if (p.active && (p.direction_flags & 1U) && p.peer_tx.has_pending_retransmit()) return true;
        }
        return false;
    }

    void flush_lan_tx(uint64_t now_us, bool is_heartbeat) noexcept {
        if (udp_fd_ < 0) return;
        uint8_t pkt[1024];

        /* Optional test-only simulated UDP loss (for Test 5 redundancy verification) */
        const uint8_t loss_pct = sim_loss_pct_.load(std::memory_order_relaxed);
        auto drop_sim = [&]() noexcept -> bool {
            if (loss_pct == 0U || is_heartbeat) return false;
            loss_rng_ = loss_rng_ * 1664525U + 1013904223U;
            return (((loss_rng_ >> 16) % 100U) < loss_pct);
        };

        if (mcast_enabled_.load(std::memory_order_relaxed)) {
            if (is_heartbeat || tx_ring_.has_pending_retransmit()) {
                const size_t n = tx_ring_.build_datagram(pkt, sizeof(pkt), now_us, is_heartbeat);
                if (n > 0U && !drop_sim()) {
                    (void)::sendto(udp_fd_, pkt, n, MSG_DONTWAIT,
                                   reinterpret_cast<const struct sockaddr *>(&mcast_addr_), sizeof(mcast_addr_));
                    lan_tx_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
                }
            }
        }

        for (auto &p : peers_) {
            if (!p.active || !(p.direction_flags & 1U)) continue;
            if (!is_heartbeat && !p.peer_tx.has_pending_retransmit()) continue;
            const size_t pn = p.peer_tx.build_datagram(pkt, sizeof(pkt), now_us, is_heartbeat);
            if (pn == 0U || drop_sim()) continue;
            struct sockaddr_in dst{};
            dst.sin_family      = AF_INET;
            dst.sin_addr.s_addr = p.ipv4_be;
            dst.sin_port        = htons(p.udp_port);
            if (::sendto(udp_fd_, pkt, pn, MSG_DONTWAIT,
                         reinterpret_cast<const struct sockaddr *>(&dst), sizeof(dst)) > 0) {
                ++p.tx_packets;
                lan_tx_pkts_.fetch_add(1ULL, std::memory_order_relaxed);
            }
        }
    }

    void drain_udp_rx(uint64_t now_ns) noexcept {
        if (udp_fd_ < 0) return;
        uint8_t buf[1500];
        struct sockaddr_in src{};
        socklen_t slen = sizeof(src);
        for (int iter = 0; iter < 32; ++iter) {
            ssize_t r = ::recvfrom(udp_fd_, buf, sizeof(buf), MSG_DONTWAIT,
                                   reinterpret_cast<struct sockaddr *>(&src), &slen);
            if (r <= 0) break;
            const size_t pkt_len = static_cast<size_t>(r);
            const bool req_auth  = (hmac_required_.load(std::memory_order_acquire) != 0U);
            const uint8_t *kptr  = hmac_key_valid_ ? hmac_key_ : nullptr;

            /* 1) Check dynamic CMID Subscribe / Unsubscribe */
            if (pkt_len >= 4U && std::memcmp(buf, "CMID", 4U) == 0) {
                chrono::midi_net::SubPacket sp{};
                if (!chrono::midi_net::parse_sub_packet(buf, pkt_len, sp, kptr, req_auth)) {
                    auth_rejected_.fetch_add(1ULL, std::memory_order_relaxed);
                    continue;
                }
                handle_sub_packet(src, sp, now_ns / 1000000ULL);
                continue;
            }

            /* 2) Parse LVSP v1 MIDI2 (0x8) or CrossLink (0x5) incoming MIDI frame */
            chrono::midi_net::MidiFrameHeader hdr{};
            chrono::midi_net::MidiEventPacket evs[chrono::midi_net::kMaxEventsPerPacket]{};
            if (!chrono::midi_net::parse_lvsp_midi_datagram(buf, pkt_len, hdr,
                                                            evs, chrono::midi_net::kMaxEventsPerPacket,
                                                            nullptr, kptr, req_auth)) {
                if (req_auth && pkt_len >= 4U &&
                    ((buf[0] == 'L' && buf[1] == 'V') || (buf[0] == 'C' && buf[1] == 'L'))) {
                    auth_rejected_.fetch_add(1ULL, std::memory_order_relaxed);
                }
                continue;
            }
            lan_rx_pkts_.fetch_add(1ULL, std::memory_order_relaxed);

            /* Locate sender peer slot (for per-peer deduplication & zero-self-echo Any-to-Any LAN relay) */
            int sender_slot = -1;
            for (int pi = 0; pi < CHRONO_MAX_LAN_MIDI_PEER; ++pi) {
                auto &p = peers_[pi];
                if (p.active && (p.client_id == hdr.stream_id ||
                                 (p.ipv4_be == src.sin_addr.s_addr && p.udp_port == ntohs(src.sin_port)))) {
                    ++p.rx_packets;
                    p.last_seen_ms = now_ns / 1000000ULL;
                    sender_slot = pi;
                    break;
                }
            }

            chrono::midi_net::LvspMidiDedupRx &dedup = (sender_slot >= 0) ? peers_[sender_slot].peer_rx : dedup_rx_;
            bool relayed_any = false;
            const uint64_t now_us = now_ns / 1000ULL;
            for (uint16_t i = 0; i < hdr.event_count; ++i) {
                bool epoch_reset = false;
                if (!dedup.accept(hdr.stream_id, evs[i].event_seq, &epoch_reset)) {
                    continue;
                }
                lan_rx_events_.fetch_add(1ULL, std::memory_order_relaxed);

                RtMidiEvent rev{};
                rev.mono_ns    = now_ns;
                rev.status     = evs[i].status;
                rev.data1      = evs[i].data1;
                rev.data2      = evs[i].data2;
                rev.port_index = evs[i].port_index & 0x0FU;
                rev.from_lan   = 1U;
                (void)io_to_rt_ring_.push(rev);

                /* Forward LAN -> Xeon into physical USB-MIDI OUT + Multicast + all OTHER subscribed LAN peers! */
                write_physical_midi_out(rev.port_index, rev.status, rev.data1, rev.data2);
                tx_ring_.push_event(now_us, rev.status, rev.data1, rev.data2, rev.port_index);
                for (int pi = 0; pi < CHRONO_MAX_LAN_MIDI_PEER; ++pi) {
                    if (pi != sender_slot && peers_[pi].active && (peers_[pi].direction_flags & 1U)) {
                        peers_[pi].peer_tx.push_event(now_us, rev.status, rev.data1, rev.data2, rev.port_index);
                        relayed_any = true;
                    }
                }
                lan_tx_events_.fetch_add(1ULL, std::memory_order_relaxed);
            }
            if (relayed_any) {
                flush_lan_tx(now_us, false);
                last_tx_ms_ = now_ns / 1000000ULL;
            }
        }
    }

    void handle_sub_packet(const struct sockaddr_in &src, const chrono::midi_net::SubPacket &sp, uint64_t now_ms) noexcept {
        const uint16_t target_port = sp.listen_port ? sp.listen_port : ntohs(src.sin_port);
        if (sp.op == chrono::midi_net::kSubOpUnsubscribe) {
            for (auto &p : peers_) {
                if (p.active && p.is_dynamic && p.ipv4_be == src.sin_addr.s_addr && p.udp_port == target_port) {
                    p.active = false;
                }
            }
            return;
        }
        if (sp.op == chrono::midi_net::kSubOpHello) {
            int slot = -1;
            int free_slot = -1;
            for (int i = 0; i < CHRONO_MAX_LAN_MIDI_PEER; ++i) {
                if (peers_[i].active && peers_[i].ipv4_be == src.sin_addr.s_addr && peers_[i].udp_port == target_port) {
                    slot = i;
                    break;
                }
                if (!peers_[i].active && free_slot < 0) free_slot = i;
            }
            if (slot < 0) slot = free_slot;
            if (slot >= 0) {
                LanPeer &lp = peers_[slot];
                if (!lp.active) lp = LanPeer{};
                lp.active          = true;
                lp.is_dynamic      = true;
                lp.sync_mode       = (sp.flags & chrono::midi_net::kSubFlagAudioSynced) ? 1U : 0U;
                lp.direction_flags = static_cast<uint8_t>(1U | ((sp.flags & chrono::midi_net::kSubFlagSendToXeon) ? 2U : 0U));
                lp.udp_port        = target_port;
                lp.port_mask       = sp.port_mask ? sp.port_mask : 0xFFFFU;
                lp.ch_mask         = sp.ch_mask ? sp.ch_mask : 0xFFFFU;
                lp.ipv4_be         = src.sin_addr.s_addr;
                lp.client_id       = sp.client_id;
                lp.last_seen_ms    = now_ms;
                if (hmac_key_valid_ && hmac_required_.load(std::memory_order_relaxed)) lp.peer_tx.set_auth_key(hmac_key_);
                else lp.peer_tx.clear_auth_key();
                ::inet_ntop(AF_INET, &src.sin_addr, lp.ip_str, sizeof(lp.ip_str));
                std::snprintf(lp.name, sizeof(lp.name), "%s", sp.name[0] ? sp.name : "LAN-Client");

                /* Reply with ACK */
                chrono::midi_net::SubPacket ack{};
                ack.op        = chrono::midi_net::kSubOpAck;
                ack.flags     = sp.flags;
                ack.port_mask = lp.port_mask;
                ack.ch_mask   = lp.ch_mask;
                ack.client_id = sp.client_id;
                std::snprintf(ack.name, sizeof(ack.name), "ChronoOS-Hub");
                uint8_t ack_buf[chrono::midi_net::kSubPacketSize];
                const uint8_t *kptr = (hmac_key_valid_ && hmac_required_.load(std::memory_order_relaxed))
                                          ? hmac_key_ : nullptr;
                size_t an = chrono::midi_net::write_sub_packet(ack_buf, sizeof(ack_buf), ack, kptr);
                (void)::sendto(udp_fd_, ack_buf, an, MSG_DONTWAIT,
                               reinterpret_cast<const struct sockaddr *>(&src), sizeof(src));
            }
        }
    }

    void expire_dynamic_peers(uint64_t now_ms) noexcept {
        for (auto &p : peers_) {
            if (p.active && p.is_dynamic && (now_ms - p.last_seen_ms) > 10000ULL) {
                p.active = false;
            }
        }
    }

    int epfd_   = -1;
    int udp_fd_ = -1;
    struct sockaddr_in mcast_addr_{};

    RawPort           ports_[CHRONO_MAX_MIDI_PORTS]{};
    LanPeer           peers_[CHRONO_MAX_LAN_MIDI_PEER]{};
    ActiveNoteTracker tracker_{};

    chrono::midi_net::LvspMidiRedundancyTx tx_ring_{};
    chrono::midi_net::LvspMidiDedupRx      dedup_rx_{};

    MidiSpscRing<RtMidiEvent, 1024> io_to_rt_ring_{};
    MidiSpscRing<RtMidiEvent, 1024> rt_to_io_ring_{};

    std::atomic<uint8_t>  mcast_enabled_{1U};
    std::atomic<uint16_t> fwd_port_mask_{0xFFFFU};
    std::atomic<uint8_t>  tx_clock_{1U};
    std::atomic<uint8_t>  sim_loss_pct_{0U};
    uint32_t              loss_rng_ = 0x13579BDFU;

    std::atomic<uint64_t> lan_tx_pkts_{0};
    std::atomic<uint64_t> lan_tx_events_{0};
    std::atomic<uint64_t> lan_rx_pkts_{0};
    std::atomic<uint64_t> lan_rx_events_{0};
    std::atomic<uint64_t> auth_rejected_{0};
    std::atomic<uint32_t> unplug_panics_{0};
    std::atomic<uint8_t>  hmac_required_{0};
    bool                  hmac_key_valid_ = false;
    uint8_t               hmac_key_[32]{};

    uint64_t last_tx_ms_   = 0;
    uint64_t last_hb_ms_   = 0;
    uint64_t last_scan_ms_ = 0;
};

} /* namespace chrono::audio */

#endif /* CHRONO_MIDI_IO_HPP */
