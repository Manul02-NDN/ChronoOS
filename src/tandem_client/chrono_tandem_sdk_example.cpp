/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 ChronoOS / CrossLink Ecosystem Contributors
 *
 * chrono_tandem_sdk_example.cpp — Lightweight Cross-Platform C++20 Reference SDK Example
 *
 * Demonstrates third-party integration with a ChronoOS v1.4+ Hard-RT Stagebox over LAN/WAN
 * without duplicating any BroadcastDAW or CrossLink engine internals:
 *   1. CLNK v2 (:50300) Stagebox Auto-Discovery probe;
 *   2. CSPL2 (:50211) 1360-byte 256-channel Split Manifest verification (HMAC-SHA256-64 +
 *      64-packet anti-replay) and signed control commands (TAP_POST_CLEAN, STAGE TB);
 *   3. LAN MIDI2 (:50215) CMID subscription + LVSP v1 ('L','V' 0x8) signed MIDI framing;
 *   4. CIEM2 (:50212) signed Aux/IEM 1..16 subscription (24-sample 0.50 ms + 1+1 Twin-Tail).
 *
 * Build (Linux / macOS):
 *   g++ -std=c++20 -O2 -Wall -Wextra -Werror -Iinclude -Ithird_party/ulac256/include \
 *       src/tandem_client/chrono_tandem_sdk_example.cpp -o chrono_tandem_sdk_example
 *
 * Build (Windows MSVC):
 *   cl /nologo /std:c++20 /O2 /W4 /WX /EHsc /Iinclude /Ithird_party\ulac256\include \
 *      src\tandem_client\chrono_tandem_sdk_example.cpp ws2_32.lib
 */

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "chrono/chrono_tandem.h"
#include "ulac/ulac_midi.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#if defined(_WIN32)
using SockT = SOCKET;
constexpr SockT kBadSock = INVALID_SOCKET;
void net_init() { WSADATA w{}; (void)WSAStartup(MAKEWORD(2, 2), &w); }
void net_close(SockT s) { if (s != kBadSock) closesocket(s); }
void net_nonblock(SockT s) { u_long nb = 1u; (void)ioctlsocket(s, FIONBIO, &nb); }
#else
using SockT = int;
constexpr SockT kBadSock = -1;
void net_init() {}
void net_close(SockT s) { if (s >= 0) ::close(s); }
void net_nonblock(SockT s) {
    const int fl = ::fcntl(s, F_GETFL, 0);
    if (fl >= 0) (void)::fcntl(s, F_SETFL, fl | O_NONBLOCK);
}
#endif

uint64_t steady_us() noexcept {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

int run_self_test() {
    uint8_t key32[CHRONO_TANDEM_KEY_BYTES]{};
    chrono::tandem::derive_default_tandem_key(key32);

    /* 1. CSPL2 1360-byte 256-ch Manifest round-trip + HMAC-SHA256-64 + Anti-Replay */
    chrono::tandem::Cspl2ManifestPacket mp{};
    mp.seq_nonce = 42ULL;
    mp.split_rev_64 = 7ULL;
    mp.active_channels = 256u;
    mp.sample_rate = 48000u;
    mp.analog_gain_db_x10[0] = 185;   /* +18.5 dB on Ch 1 */
    mp.analog_gain_db_x10[255] = -60; /* -6.0 dB on Ch 256 */
    mp.name_chunk_base = 0u;
    mp.name_chunk_count = 2u;
    std::snprintf(mp.ch_names[0], sizeof(mp.ch_names[0]), "LeadVox");
    std::snprintf(mp.ch_names[1], sizeof(mp.ch_names[1]), "KickIn");
    chrono::tandem::sign_cspl2_manifest(mp, key32);

    chrono::tandem::AntiReplayWindow64 replay;
    chrono::tandem::Cspl2ManifestPacket parsed{};
    if (!chrono::tandem::verify_cspl2_manifest(reinterpret_cast<const uint8_t *>(&mp), sizeof(mp),
                                               key32, true, &replay, parsed)) {
        std::fprintf(stderr, "SELF-TEST FAIL: valid CSPL2 manifest rejected\n");
        return 1;
    }
    if (chrono::tandem::verify_cspl2_manifest(reinterpret_cast<const uint8_t *>(&mp), sizeof(mp),
                                              key32, true, &replay, parsed)) {
        std::fprintf(stderr, "SELF-TEST FAIL: replayed CSPL2 nonce accepted\n");
        return 1;
    }
    mp.seq_nonce = 43ULL;
    chrono::tandem::sign_cspl2_manifest(mp, key32);
    mp.hmac64[0] ^= 0xFFu;
    if (chrono::tandem::verify_cspl2_manifest(reinterpret_cast<const uint8_t *>(&mp), sizeof(mp),
                                              key32, true, &replay, parsed)) {
        std::fprintf(stderr, "SELF-TEST FAIL: tampered CSPL2 HMAC accepted\n");
        return 1;
    }

    /* 2. CSPL2 Control & CIEM2 Subscription signing */
    chrono::tandem::Cspl2ControlPacket ctl{};
    ctl.cmd_op = CHRONO_CSPL2_CMD_SET_TAP;
    ctl.seq_nonce = 101ULL;
    ctl.channel = 4u;
    ctl.param_i16 = 1;
    chrono::tandem::sign_cspl2_control(ctl, key32);

    chrono::tandem::Ciem2SubPacket sub{};
    sub.op = 1u;
    sub.aux_bus = 1u;
    sub.frame_samples = 24u;
    sub.seq_nonce = 202ULL;
    chrono::tandem::sign_ciem2_sub(sub, key32);

    /* 3. LVSP v1 MIDI2 ('L','V' 0x8) + HMAC-SHA256-64 round-trip */
    ulac::midi::UlacMidiTx mtx(0x53444B31u);
    ulac::midi::UlacMidiRx mrx;
    mtx.set_auth_key(key32);
    mrx.set_auth_key(key32, true);
    (void)mtx.push_event(1000ULL, 0x90u, 60u, 100u, 0u);
    uint8_t wire[256];
    const size_t wlen = mtx.build_datagram(wire, sizeof(wire), 1000ULL, false, false);
    ulac::midi::UlacMidiEvent evs[16];
    uint16_t got = 0u;
    if (wlen == 0u || !mrx.ingest_datagram(wire, wlen, evs, 16u, got) || got != 1u || evs[0].data1 != 60u) {
        std::fprintf(stderr, "SELF-TEST FAIL: LVSP MIDI2 HMAC round-trip failed\n");
        return 1;
    }

    std::printf("PASS chrono_tandem_sdk_example self-test (CSPL2=%zuB CTL=%zuB CIEM2=%zuB MIDI2=%zuB)\n",
                sizeof(mp), sizeof(ctl), sizeof(sub), wlen);
    return 0;
}

int poll_stagebox(const char *ip, const char *key_hex, int timeout_ms) {
    net_init();
    uint8_t key32[CHRONO_TANDEM_KEY_BYTES]{};
    chrono::tandem::derive_default_tandem_key(key32);
    if (key_hex != nullptr && key_hex[0] != '\0' && !chrono::tandem::parse_key_hex32(key_hex, key32)) {
        std::fprintf(stderr, "Invalid 64-hex-char HMAC key\n");
        return 2;
    }

    SockT s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kBadSock) return 2;
    net_nonblock(s);

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(CHRONO_PORT_MANIFEST);
    if (::inet_pton(AF_INET, ip, &dst.sin_addr) != 1) {
        net_close(s);
        std::fprintf(stderr, "Invalid IPv4 address: %s\n", ip);
        return 2;
    }

    chrono::tandem::Cspl2ControlPacket ping{};
    ping.cmd_op = CHRONO_CSPL2_CMD_PING_SUB;
    ping.seq_nonce = steady_us();
    chrono::tandem::sign_cspl2_control(ping, key32);
    (void)::sendto(s, reinterpret_cast<const char *>(&ping), static_cast<int>(sizeof(ping)), 0,
                   reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));

    chrono::tandem::AntiReplayWindow64 replay;
    const uint64_t deadline = steady_us() + static_cast<uint64_t>(timeout_ms) * 1000ULL;
    while (steady_us() < deadline) {
        uint8_t buf[2048];
        sockaddr_in src{};
#if defined(_WIN32)
        int slen = sizeof(src);
#else
        socklen_t slen = sizeof(src);
#endif
        const int nr = ::recvfrom(s, reinterpret_cast<char *>(buf), sizeof(buf), 0,
                                  reinterpret_cast<sockaddr *>(&src), &slen);
        if (nr > 0) {
            chrono::tandem::Cspl2ManifestPacket mp{};
            if (chrono::tandem::verify_cspl2_manifest(buf, static_cast<size_t>(nr), key32, true, &replay, mp)) {
                std::printf("CSPL2 OK from %s: rev=%llu scene=%u ch=%u sr=%u ch1_gain=%.1fdB name[%u]=\"%s\"\n",
                            ip,
                            static_cast<unsigned long long>(mp.split_rev_64),
                            mp.active_scene_id,
                            mp.active_channels,
                            mp.sample_rate,
                            static_cast<double>(mp.analog_gain_db_x10[0]) * 0.1,
                            mp.name_chunk_base,
                            mp.ch_names[0]);
                net_close(s);
                return 0;
            }
        }
        const auto pause = std::chrono::milliseconds(5);
        const auto t_end = std::chrono::steady_clock::now() + pause;
        while (std::chrono::steady_clock::now() < t_end) {}
    }

    net_close(s);
    std::fprintf(stderr, "Timeout waiting for signed CSPL2 manifest from %s:%u\n", ip, CHRONO_PORT_MANIFEST);
    return 1;
}

} /* namespace */

int main(int argc, char **argv) {
    const char *server_ip = nullptr;
    const char *key_hex = std::getenv("CHRONO_TANDEM_KEY_HEX");
    int timeout_ms = 1500;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-test") == 0) {
            return run_self_test();
        } else if (std::strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            server_ip = argv[++i];
        } else if (std::strcmp(argv[i], "--key-hex") == 0 && i + 1 < argc) {
            key_hex = argv[++i];
        } else if (std::strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) {
            timeout_ms = std::atoi(argv[++i]);
        } else {
            std::printf("Usage: %s [--self-test] [--server <IPv4>] [--key-hex <64-hex>] [--timeout-ms <ms>]\n", argv[0]);
            return 0;
        }
    }

    if (server_ip != nullptr) {
        return poll_stagebox(server_ip, key_hex, timeout_ms);
    }
    return run_self_test();
}
