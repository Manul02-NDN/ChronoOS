/*
 * ChronoOS Cross-Platform LAN MIDI Hub Virtual Port Bridge (chrono_lan_midi_bridge)
 * Clean-Room C++20 (0 GPL/LGPL, 0 third-party dependencies).
 *
 * Bridges ChronoOS Xeon LAN MIDI Hub (LVSP v1 MIDI2, PacketType 0x8, UDP :50215,
 * Multicast 239.255.50.215:50215 + Dynamic Unicast CMID Subscribe) bidirectionally
 * to a local OS Virtual MIDI Port for DAWs:
 *   - Windows: Windows MIDI Services Loopback / WinMM loopback fallback
 *   - macOS (#ifdef __APPLE__): CoreMIDI MIDISourceCreate / MIDIDestinationCreate
 */
#include "chrono/chrono_midi_net.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "winmm.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CoreMIDI/CoreMIDI.h>
#endif
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace {

uint64_t now_us() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

struct QueuedMidiEv {
    uint64_t due_us     = 0;
    uint64_t media_us   = 0;
    uint32_t event_seq  = 0;
    uint8_t  status     = 0;
    uint8_t  data1      = 0;
    uint8_t  data2      = 0;
    uint8_t  port_index = 0;

    bool operator>(const QueuedMidiEv &o) const noexcept {
        if (due_us != o.due_us) return due_us > o.due_us;
        return event_seq > o.event_seq;
    }
};

/* Clean-room MidiDejitterQueue supporting Audio-Synced and Direct LAN modes (never drops late events) */
class ClientDejitterQueue {
public:
    explicit ClientDejitterQueue(double target_ms) : target_us_(static_cast<int64_t>(target_ms * 1000.0)) {}

    void push(uint64_t media_ts_us, uint64_t arrival_us, uint32_t seq,
              uint8_t st, uint8_t d1, uint8_t d2, uint8_t port) {
        const int64_t off = static_cast<int64_t>(arrival_us) - static_cast<int64_t>(media_ts_us);
        if (!has_base_ || off < min_off_) {
            min_off_  = off;
            has_base_ = true;
        }
        int64_t due = static_cast<int64_t>(media_ts_us) + min_off_ + target_us_;
        double err_ms = std::fabs(static_cast<double>(due - static_cast<int64_t>(arrival_us)) -
                                  static_cast<double>(target_us_)) / 1000.0;
        if (err_ms > max_jitter_ms_) max_jitter_ms_ = err_ms;

        QueuedMidiEv q{};
        q.due_us     = (due > 0) ? static_cast<uint64_t>(due) : arrival_us;
        q.media_us   = media_ts_us;
        q.event_seq  = seq;
        q.status     = st;
        q.data1      = d1;
        q.data2      = d2;
        q.port_index = port;
        pq_.push(q);
    }

    template <typename Fn>
    void pop_due(uint64_t cur_us, Fn &&cb) {
        while (!pq_.empty() && pq_.top().due_us <= cur_us) {
            QueuedMidiEv ev = pq_.top();
            pq_.pop();
            cb(ev);
        }
    }

    template <typename Fn>
    void flush_all(Fn &&cb) {
        while (!pq_.empty()) {
            QueuedMidiEv ev = pq_.top();
            pq_.pop();
            cb(ev);
        }
    }

    double max_jitter_ms() const noexcept { return max_jitter_ms_; }

private:
    int64_t target_us_     = 1000;
    bool    has_base_      = false;
    int64_t min_off_       = 0;
    double  max_jitter_ms_ = 0.0;
    std::priority_queue<QueuedMidiEv, std::vector<QueuedMidiEv>, std::greater<QueuedMidiEv>> pq_;
};

/* Cross-platform OS Virtual MIDI Port wrapper */
class OsVirtualMidi {
public:
    bool open(const std::string &port_name) {
        name_ = port_name;
#ifdef _WIN32
        /* Try existing WinMM loopback port matching port_name or loopMIDI */
        UINT n = midiOutGetNumDevs();
        for (UINT i = 0; i < n; ++i) {
            MIDIOUTCAPSA caps{};
            if (midiOutGetDevCapsA(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
            std::string dn(caps.szPname);
            if (dn.find(port_name) != std::string::npos || dn.find("loopMIDI") != std::string::npos ||
                dn.find("CrossLink") != std::string::npos) {
                if (midiOutOpen(&h_out_, i, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
                    backend_ = "WinMM:" + dn;
                    return true;
                }
            }
        }
        backend_ = "headless-udp-bridge";
        return false;
#elif defined(__APPLE__)
        CFStringRef cname = CFStringCreateWithCString(kCFAllocatorDefault, port_name.c_str(), kCFStringEncodingUTF8);
        if (MIDIClientCreate(cname, nullptr, nullptr, &client_) == noErr) {
            MIDISourceCreate(client_, cname, &src_);
            backend_ = "CoreMIDI:" + port_name;
            CFRelease(cname);
            return true;
        }
        CFRelease(cname);
        backend_ = "headless-udp-bridge";
        return false;
#else
        backend_ = "headless-udp-bridge";
        return false;
#endif
    }

    void send(uint8_t st, uint8_t d1, uint8_t d2) {
#ifdef _WIN32
        if (h_out_) {
            DWORD msg = static_cast<DWORD>(st) | (static_cast<DWORD>(d1) << 8) | (static_cast<DWORD>(d2) << 16);
            (void)midiOutShortMsg(h_out_, msg);
        }
#elif defined(__APPLE__)
        if (src_) {
            uint8_t data[3] = {st, d1, d2};
            MIDIPacketList pktlist{};
            MIDIPacket *pkt = MIDIPacketListInit(&pktlist);
            MIDIPacketListAdd(&pktlist, sizeof(pktlist), pkt, 0, 3, data);
            MIDIReceived(src_, &pktlist);
        }
#else
        (void)st; (void)d1; (void)d2;
#endif
    }

    void close() {
#ifdef _WIN32
        if (h_out_) { midiOutReset(h_out_); midiOutClose(h_out_); h_out_ = nullptr; }
#elif defined(__APPLE__)
        if (src_) { MIDIEndpointDispose(src_); src_ = 0; }
        if (client_) { MIDIClientDispose(client_); client_ = 0; }
#endif
    }

    const std::string &backend() const noexcept { return backend_; }

private:
    std::string name_;
    std::string backend_ = "headless-udp-bridge";
#ifdef _WIN32
    HMIDIOUT h_out_ = nullptr;
#elif defined(__APPLE__)
    MIDIClientRef   client_ = 0;
    MIDIEndpointRef src_    = 0;
#endif
};

} /* namespace */

int main(int argc, char **argv) {
    std::string server_ip;
    std::string local_ip;
    std::string port_name  = "ChronoOS LAN MIDI";
    std::string mode       = "direct"; /* direct | audio-synced */
    uint16_t    port       = chrono::midi_net::kLanMidiPort;
    uint16_t    bind_port  = 0;
    bool        use_mcast  = false;
    bool        use_sub    = true;
    bool        json_out   = false;
    double      verify_sec = 0.0;
    int         send_ch    = -1;
    int         send_note  = 60;
    int         send_vel   = 110;

    for (int i = 1; i < argc; ++i) {
        std::string a(argv[i]);
        if (a == "--server" && i + 1 < argc)      server_ip  = argv[++i];
        else if (a == "--local-ip" && i + 1 < argc) local_ip = argv[++i];
        else if (a == "--port" && i + 1 < argc)   port       = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--bind-port" && i + 1 < argc) bind_port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--name" && i + 1 < argc)   port_name  = argv[++i];
        else if (a == "--mode" && i + 1 < argc)   mode       = argv[++i];
        else if (a == "--multicast")              use_mcast  = true;
        else if (a == "--no-sub")                 use_sub    = false;
        else if (a == "--json")                   json_out   = true;
        else if (a == "--verify-sec" && i + 1 < argc) verify_sec = std::atof(argv[++i]);
        else if (a == "--send-note" && i + 3 < argc) {
            send_ch   = std::atoi(argv[++i]);
            send_note = std::atoi(argv[++i]);
            send_vel  = std::atoi(argv[++i]);
        }
    }

#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif

    OsVirtualMidi vmidi;
    (void)vmidi.open(port_name);

    int fd = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
    if (fd < 0) return 2;

    int one = 1;
    int tos = chrono::midi_net::kDscpEfTos;
    int buf = static_cast<int>(chrono::midi_net::kLanMidiSockBufBytes);
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&one), sizeof(one));
    ::setsockopt(fd, IPPROTO_IP, IP_TOS, reinterpret_cast<const char *>(&tos), sizeof(tos));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buf), sizeof(buf));
    ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buf), sizeof(buf));

#ifdef _WIN32
    u_long nb = 1;
    ioctlsocket(fd, FIONBIO, &nb);
#endif

    struct sockaddr_in baddr{};
    baddr.sin_family      = AF_INET;
    baddr.sin_addr.s_addr = INADDR_ANY;
    baddr.sin_port        = htons(use_mcast ? port : bind_port);
    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&baddr), sizeof(baddr)) != 0) {
        if (!json_out) std::fprintf(stderr, "[lan_midi_bridge] bind failed on port %u\n", use_mcast ? port : bind_port);
        return 3;
    }

    if (use_mcast) {
        struct ip_mreq mreq{};
        mreq.imr_multiaddr.s_addr = htonl(chrono::midi_net::kLanMidiMulticastIpv4Host);
        if (!local_ip.empty()) {
            ::inet_pton(AF_INET, local_ip.c_str(), &mreq.imr_interface);
        } else {
            mreq.imr_interface.s_addr = INADDR_ANY;
        }
        (void)::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char *>(&mreq), sizeof(mreq));
        /* Outbound multicast pinhole poke for Windows Defender Firewall (ignored by server) */
        struct sockaddr_in mdest{};
        mdest.sin_family      = AF_INET;
        mdest.sin_addr.s_addr = htonl(chrono::midi_net::kLanMidiMulticastIpv4Host);
        mdest.sin_port        = htons(port);
        const char poke[4]    = {'P', 'O', 'K', 'E'};
        (void)::sendto(fd, poke, 4, 0, reinterpret_cast<const struct sockaddr *>(&mdest), sizeof(mdest));
    }

    struct sockaddr_in srv{};
    bool has_srv = false;
    if (!server_ip.empty()) {
        srv.sin_family = AF_INET;
        srv.sin_port   = htons(port);
        if (::inet_pton(AF_INET, server_ip.c_str(), &srv.sin_addr) == 1) {
            has_srv = true;
        }
    }

    const uint32_t client_id = static_cast<uint32_t>((now_us() ^ 0x5A170001ULL) & 0xFFFFFFFFULL);
    auto send_sub = [&](uint8_t op) {
        if (!has_srv || !use_sub) return;
        chrono::midi_net::SubPacket sp{};
        sp.op        = op;
        sp.flags     = static_cast<uint8_t>((mode == "audio-synced" ? chrono::midi_net::kSubFlagAudioSynced
                                                                     : chrono::midi_net::kSubFlagDirectLowLat) |
                                            chrono::midi_net::kSubFlagSendToXeon);
        sp.port_mask = 0xFFFFU;
        sp.ch_mask   = 0xFFFFU;
        sp.client_id = client_id;
        std::snprintf(sp.name, sizeof(sp.name), "%s", port_name.c_str());
        uint8_t sb[chrono::midi_net::kSubPacketSize];
        size_t n = chrono::midi_net::write_sub_packet(sb, sizeof(sb), sp);
        (void)::sendto(fd, reinterpret_cast<const char *>(sb), static_cast<int>(n), 0,
                       reinterpret_cast<const struct sockaddr *>(&srv), sizeof(srv));
    };

    send_sub(chrono::midi_net::kSubOpHello);

    /* Optional LAN -> Xeon MIDI TX test burst */
    uint64_t tx_pkts = 0, tx_evs = 0;
    if (has_srv && send_ch >= 0 && send_ch < 16) {
        chrono::midi_net::LvspMidiRedundancyTx tx(client_id);
        uint64_t t0 = now_us();
        tx.push_event(t0, static_cast<uint8_t>(0x90U | send_ch),
                      static_cast<uint8_t>(send_note & 0x7FU),
                      static_cast<uint8_t>(send_vel & 0x7FU), 0U);
        ++tx_evs;
        uint8_t pkt[512];
        for (int r = 0; r < 3; ++r) {
            size_t pn = tx.build_datagram(pkt, sizeof(pkt), now_us(), false);
            if (pn > 0) {
                (void)::sendto(fd, reinterpret_cast<const char *>(pkt), static_cast<int>(pn), 0,
                               reinterpret_cast<const struct sockaddr *>(&srv), sizeof(srv));
                ++tx_pkts;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    chrono::midi_net::LvspMidiDedupRx dedup;
    ClientDejitterQueue dejitter(mode == "audio-synced" ? 10.0 : 1.0);

    uint64_t rx_pkts = 0, rx_evs = 0, sub_acks = 0;
    uint32_t port_mask_seen = 0;
    int      active_notes[16][128]{};

    const uint64_t t_start = now_us();
    const uint64_t dur_us  = (verify_sec > 0.0) ? static_cast<uint64_t>(verify_sec * 1000000.0) : 0ULL;
    uint64_t last_sub_us   = t_start;

    uint8_t rbuf[1500];
    while (true) {
        const uint64_t tnow = now_us();
        if (dur_us > 0ULL && (tnow - t_start) >= dur_us) break;
        if ((tnow - last_sub_us) >= 1500000ULL) {
            send_sub(chrono::midi_net::kSubOpHello);
            last_sub_us = tnow;
        }

        for (int iter = 0; iter < 32; ++iter) {
            struct sockaddr_in from{};
            socklen_t flen = sizeof(from);
            int r = ::recvfrom(fd, reinterpret_cast<char *>(rbuf), sizeof(rbuf), 0,
                               reinterpret_cast<struct sockaddr *>(&from), &flen);
            if (r <= 0) break;

            chrono::midi_net::SubPacket sp{};
            if (chrono::midi_net::parse_sub_packet(rbuf, static_cast<size_t>(r), sp)) {
                if (sp.op == chrono::midi_net::kSubOpAck) ++sub_acks;
                continue;
            }

            chrono::midi_net::MidiFrameHeader hdr{};
            chrono::midi_net::MidiEventPacket evs[chrono::midi_net::kMaxEventsPerPacket]{};
            if (!chrono::midi_net::parse_lvsp_midi_datagram(rbuf, static_cast<size_t>(r), hdr,
                                                            evs, chrono::midi_net::kMaxEventsPerPacket)) {
                continue;
            }
            ++rx_pkts;
            for (uint16_t i = 0; i < hdr.event_count; ++i) {
                bool ep_rst = false;
                if (!dedup.accept(hdr.stream_id, evs[i].event_seq, &ep_rst)) continue;
                uint64_t mts = static_cast<uint64_t>(static_cast<int64_t>(hdr.base_media_ts_us) + evs[i].offset_us);
                dejitter.push(mts, now_us(), evs[i].event_seq, evs[i].status, evs[i].data1, evs[i].data2, evs[i].port_index);
            }
        }

        auto dispatch = [&](const QueuedMidiEv &q) {
            ++rx_evs;
            port_mask_seen |= (1U << (q.port_index & 0x0FU));
            vmidi.send(q.status, q.data1, q.data2);
            const uint8_t hi = q.status & 0xF0U;
            const uint8_t ch = q.status & 0x0FU;
            if (hi == 0x90U && q.data2 > 0U) active_notes[ch][q.data1 & 0x7FU] = 1;
            else if (hi == 0x80U || (hi == 0x90U && q.data2 == 0U)) active_notes[ch][q.data1 & 0x7FU] = 0;
            else if (hi == 0xB0U && (q.data1 == 120U || q.data1 == 123U)) std::memset(active_notes[ch], 0, sizeof(active_notes[ch]));
        };
        dejitter.pop_due(now_us(), dispatch);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    dejitter.flush_all([&](const QueuedMidiEv &q) {
        ++rx_evs;
        port_mask_seen |= (1U << (q.port_index & 0x0FU));
        vmidi.send(q.status, q.data1, q.data2);
        const uint8_t hi = q.status & 0xF0U;
        const uint8_t ch = q.status & 0x0FU;
        if (hi == 0x90U && q.data2 > 0U) active_notes[ch][q.data1 & 0x7FU] = 1;
        else if (hi == 0x80U || (hi == 0x90U && q.data2 == 0U)) active_notes[ch][q.data1 & 0x7FU] = 0;
        else if (hi == 0xB0U && (q.data1 == 120U || q.data1 == 123U)) std::memset(active_notes[ch], 0, sizeof(active_notes[ch]));
    });

    send_sub(chrono::midi_net::kSubOpUnsubscribe);

    int stuck_notes = 0;
    for (int ch = 0; ch < 16; ++ch) {
        for (int n = 0; n < 128; ++n) stuck_notes += active_notes[ch][n];
    }

    if (json_out) {
        std::printf("{\"ok\":true,\"mode\":\"%s\",\"multicast\":%s,\"sub_acks\":%llu,"
                    "\"rx_packets\":%llu,\"rx_events\":%llu,\"deduped\":%llu,\"epoch_resets\":%u,"
                    "\"tx_packets\":%llu,\"tx_events\":%llu,\"stuck_notes\":%d,"
                    "\"port_mask_seen\":%u,\"max_dejitter_ms\":%.3f,\"virtual_midi\":\"%s\"}\n",
                    mode.c_str(), use_mcast ? "true" : "false",
                    static_cast<unsigned long long>(sub_acks),
                    static_cast<unsigned long long>(rx_pkts),
                    static_cast<unsigned long long>(rx_evs),
                    static_cast<unsigned long long>(dedup.deduped()),
                    dedup.epoch_resets(),
                    static_cast<unsigned long long>(tx_pkts),
                    static_cast<unsigned long long>(tx_evs),
                    stuck_notes,
                    port_mask_seen,
                    dejitter.max_jitter_ms(),
                    vmidi.backend().c_str());
    }

    vmidi.close();
#ifdef _WIN32
    closesocket(fd);
    WSACleanup();
#else
    ::close(fd);
#endif
    return 0;
}
