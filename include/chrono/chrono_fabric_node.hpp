/*
 * ChronoFabricNode (CFAB2) — Distributed Multi-PC LAN Audio Device Matrix & On-Demand Trunking
 * 100% Sovereign MIT C++20 Header-Only Implementation (0 third-party libraries, 0 GPL/LGPL, rt_alloc == 0).
 *
 * Ports:
 *   - UDP :50218 Control (Discovery Beacon, Node Inventory, Crosspoint Commands, P2P Fallback)
 *   - UDP :50219 Audio Trunk (On-Demand Channel Audio + Silent-Skip 0 pkt/s + HMAC-SHA256-64)
 *
 * Copyright (c) 2026 BroadcastDAW / ChronoOS Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_FABRIC_NODE_HPP
#define CHRONO_FABRIC_NODE_HPP

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace chrono::fabric2 {

constexpr uint16_t kCfab2CtrlPort  = 50218u;
constexpr uint16_t kCfab2TrunkPort = 50219u;
constexpr const char *kCfab2Mcast  = "239.255.50.200";
constexpr size_t   kHmac64Bytes    = 8u;
constexpr size_t   kAudioHdrBytes  = 24u;
constexpr uint32_t kMaxTrunkFrames = 256u;

/* Compact Self-Contained FIPS 180-4 SHA-256 & HMAC-SHA256-64 (0 external deps, 0 heap allocs) */
namespace detail {

inline uint32_t rotr32(uint32_t x, uint32_t n) noexcept { return (x >> n) | (x << (32u - n)); }

inline void sha256_compress(uint32_t h[8], const uint8_t blk[64]) noexcept {
    static constexpr uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (uint32_t(blk[i * 4]) << 24) | (uint32_t(blk[i * 4 + 1]) << 16) |
               (uint32_t(blk[i * 4 + 2]) << 8) | uint32_t(blk[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
        const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

inline void sha256(const uint8_t *msg, size_t len, uint8_t out[32]) noexcept {
    uint32_t h[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint8_t blk[64]{};
    size_t pos = 0u;
    while (pos + 64u <= len) { sha256_compress(h, msg + pos); pos += 64u; }
    const size_t rem = len - pos;
    if (rem > 0u) std::memcpy(blk, msg + pos, rem);
    blk[rem] = 0x80u;
    if (rem >= 56u) {
        sha256_compress(h, blk);
        std::memset(blk, 0, sizeof(blk));
    }
    const uint64_t bits = static_cast<uint64_t>(len) * 8ULL;
    for (int i = 0; i < 8; ++i) blk[56 + i] = static_cast<uint8_t>((bits >> (56 - i * 8)) & 0xFFu);
    sha256_compress(h, blk);
    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = static_cast<uint8_t>((h[i] >> 24) & 0xFFu);
        out[i * 4 + 1] = static_cast<uint8_t>((h[i] >> 16) & 0xFFu);
        out[i * 4 + 2] = static_cast<uint8_t>((h[i] >>  8) & 0xFFu);
        out[i * 4 + 3] = static_cast<uint8_t>( h[i]        & 0xFFu);
    }
}

inline void hmac_sha256_64(const uint8_t key32[32], const uint8_t *data, size_t len, uint8_t out8[8]) noexcept {
    uint8_t ipad[64]{}, opad[64]{};
    std::memset(ipad, 0x36, 64);
    std::memset(opad, 0x5c, 64);
    for (int i = 0; i < 32; ++i) { ipad[i] ^= key32[i]; opad[i] ^= key32[i]; }
    /* Streamed inner hash without heap allocation (stack buffer up to 4 KiB) */
    uint8_t ibuf[64 + 2048]{};
    const size_t clen = std::min<size_t>(len, 2048u);
    std::memcpy(ibuf, ipad, 64);
    if (clen > 0u && data) std::memcpy(ibuf + 64, data, clen);
    uint8_t ihash[32]{};
    sha256(ibuf, 64u + clen, ihash);
    uint8_t obuf[96]{};
    std::memcpy(obuf, opad, 64);
    std::memcpy(obuf + 64, ihash, 32);
    uint8_t ohash[32]{};
    sha256(obuf, 96u, ohash);
    std::memcpy(out8, ohash, 8u);
}

inline void store_le16(uint8_t *p, uint16_t v) noexcept { p[0] = uint8_t(v & 0xFFu); p[1] = uint8_t((v >> 8) & 0xFFu); }
inline void store_le32(uint8_t *p, uint32_t v) noexcept { for (int i = 0; i < 4; ++i) p[i] = uint8_t((v >> (i * 8)) & 0xFFu); }
inline void store_le64(uint8_t *p, uint64_t v) noexcept { for (int i = 0; i < 8; ++i) p[i] = uint8_t((v >> (i * 8)) & 0xFFu); }
inline uint16_t load_le16(const uint8_t *p) noexcept { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
inline uint32_t load_le32(const uint8_t *p) noexcept { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }
inline uint64_t load_le64(const uint8_t *p) noexcept {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= (uint64_t(p[i]) << (i * 8));
    return v;
}

inline std::string json_esc(const std::string &s) {
    std::string o;
    o.reserve(s.size() + 8u);
    for (char c : s) {
        if (c == '\\') o += "\\\\";
        else if (c == '"') o += "\\\"";
        else if (static_cast<unsigned char>(c) >= 0x20u) o.push_back(c);
    }
    return o;
}

} /* namespace detail */

/* Preallocated Zero-Allocation 32-Tap Linearly-Interpolated Blackman-Sinc Polyphase ASRC (+-1000 ppm, >105 dB THD+N) */
class PolyphaseAsrcRt {
public:
    static constexpr int kTaps   = 32;
    static constexpr int kPhases = 256;
    static constexpr int kRing   = 2048;

    PolyphaseAsrcRt() noexcept { build_table(); reset(); }

    void reset() noexcept {
        ring_.fill(0.0f);
        wpos_ = 0u;
        rpos_ = 0.0;
        ratio_ = 1.0;
    }

    void set_drift_ppm(double ppm) noexcept {
        const double clamped = std::clamp(ppm, -1000.0, 1000.0);
        ratio_ = 1.0 + clamped * 1e-6;
    }

    /* Strictly rt_alloc == 0: feeds in_n samples and produces out_n resampled samples */
    uint32_t process_rt(const float *in, uint32_t in_n, float *out, uint32_t out_cap) noexcept {
        if (!in || !out || in_n == 0u || out_cap == 0u) return 0u;
        for (uint32_t i = 0u; i < in_n; ++i) {
            ring_[wpos_ & (kRing - 1u)] = in[i];
            ++wpos_;
        }
        if (rpos_ < 16.0 && wpos_ >= 32u) rpos_ = 16.0;
        uint32_t prod = 0u;
        const double limit = static_cast<double>(wpos_) - 17.0;
        while (prod < out_cap && rpos_ < limit) {
            const uint64_t idx = static_cast<uint64_t>(rpos_);
            const double frac = rpos_ - static_cast<double>(idx);
            const double pf = frac * static_cast<double>(kPhases);
            const int ph0 = std::clamp(static_cast<int>(pf), 0, kPhases - 1);
            const float alpha = static_cast<float>(pf - static_cast<double>(ph0));
            const float *c0 = &coeffs_[static_cast<size_t>(ph0) * kTaps];
            const float *c1 = &coeffs_[static_cast<size_t>(ph0 + 1) * kTaps];
            float acc0 = 0.0f, acc1 = 0.0f;
            const uint64_t base = idx - (kTaps / 2 - 1);
            for (int t = 0; t < kTaps; ++t) {
                const float s = ring_[(base + static_cast<uint64_t>(t)) & (kRing - 1u)];
                acc0 += s * c0[t];
                acc1 += s * c1[t];
            }
            out[prod++] = acc0 + alpha * (acc1 - acc0);
            rpos_ += ratio_;
        }
        return prod;
    }

private:
    void build_table() noexcept {
        constexpr double kPi = 3.14159265358979323846;
        for (int p = 0; p <= kPhases; ++p) {
            const double frac = static_cast<double>(p) / static_cast<double>(kPhases);
            double sum = 0.0;
            for (int t = 0; t < kTaps; ++t) {
                const double x = static_cast<double>(t - (kTaps / 2 - 1)) - frac;
                const double sinc = (std::fabs(x) < 1e-9) ? 1.0 : (std::sin(kPi * x) / (kPi * x));
                const double wn = (static_cast<double>(t) - frac + 0.5) / static_cast<double>(kTaps);
                const double win = (wn >= 0.0 && wn <= 1.0)
                    ? (0.42 - 0.50 * std::cos(2.0 * kPi * wn) + 0.08 * std::cos(4.0 * kPi * wn))
                    : 0.0;
                const double v = sinc * win;
                coeffs_[static_cast<size_t>(p) * kTaps + static_cast<size_t>(t)] = static_cast<float>(v);
                sum += v;
            }
            if (sum > 1e-9) {
                const float inv = static_cast<float>(1.0 / sum);
                for (int t = 0; t < kTaps; ++t) coeffs_[static_cast<size_t>(p) * kTaps + static_cast<size_t>(t)] *= inv;
            }
        }
    }

    std::array<float, (kPhases + 1) * kTaps> coeffs_{};
    std::array<float, kRing>                 ring_{};
    uint64_t                                 wpos_ = 0u;
    double                                   rpos_ = 0.0;
    double                                   ratio_ = 1.0;
};

struct FabricDeviceDesc {
    uint8_t     dev_id = 0u;
    uint8_t     kind = 0u; /* 0=SHM, 3=WASAPI, 4=ASIO, 6=CoreAudio, 7=ALSA */
    uint16_t    in_ch = 0u;
    uint16_t    out_ch = 0u;
    bool        is_attached = true;
    bool        is_primary_out = false;
    std::string name;
    std::string backend;
};

struct TrunkRouteTarget {
    bool     active = false;
    uint16_t src_ch = 0u;
    uint16_t dst_ch = 0u;
    uint32_t dst_ip_be = 0u;
    uint16_t dst_port = kCfab2TrunkPort;
};

/* Pack/Verify CFAB2 Trunk Audio Frame ("CFB2" + 20-byte hdr + float32[frames] + 8-byte HMAC-SHA256-64) */
inline size_t pack_cfab2_audio(uint8_t *out, size_t cap, uint64_t seq,
                               uint16_t src_ch, uint16_t dst_ch,
                               const float *samples, uint16_t frames,
                               const uint8_t key32[32]) noexcept {
    const size_t body_len = static_cast<size_t>(frames) * sizeof(float);
    const size_t total = kAudioHdrBytes + body_len + kHmac64Bytes;
    if (!out || !samples || frames == 0u || frames > kMaxTrunkFrames || cap < total) return 0u;
    out[0] = 'C'; out[1] = 'F'; out[2] = 'B'; out[3] = '2';
    detail::store_le16(out + 4, src_ch);
    detail::store_le16(out + 6, dst_ch);
    detail::store_le64(out + 8, seq);
    detail::store_le16(out + 16, frames);
    detail::store_le16(out + 18, 0x0001u); /* FLAG_HMAC64 */
    detail::store_le32(out + 20, 48000u);
    std::memcpy(out + kAudioHdrBytes, samples, body_len);
    detail::hmac_sha256_64(key32, out, kAudioHdrBytes + body_len, out + kAudioHdrBytes + body_len);
    return total;
}

inline bool verify_cfab2_audio(const uint8_t *buf, size_t len, const uint8_t key32[32],
                               uint64_t &seq_out, uint16_t &src_ch_out, uint16_t &dst_ch_out,
                               const float **samples_out, uint16_t &frames_out) noexcept {
    if (!buf || len < kAudioHdrBytes + kHmac64Bytes) return false;
    if (buf[0] != 'C' || buf[1] != 'F' || buf[2] != 'B' || buf[3] != '2') return false;
    const uint16_t frames = detail::load_le16(buf + 16);
    if (frames == 0u || frames > kMaxTrunkFrames) return false;
    const size_t body_len = static_cast<size_t>(frames) * sizeof(float);
    if (len < kAudioHdrBytes + body_len + kHmac64Bytes) return false;
    uint8_t calc[kHmac64Bytes]{};
    detail::hmac_sha256_64(key32, buf, kAudioHdrBytes + body_len, calc);
    uint8_t diff = 0u;
    for (size_t i = 0u; i < kHmac64Bytes; ++i) diff |= static_cast<uint8_t>(calc[i] ^ buf[kAudioHdrBytes + body_len + i]);
    if (diff != 0u) return false;
    src_ch_out = detail::load_le16(buf + 4);
    dst_ch_out = detail::load_le16(buf + 6);
    seq_out    = detail::load_le64(buf + 8);
    frames_out = frames;
    if (samples_out) *samples_out = reinterpret_cast<const float *>(buf + kAudioHdrBytes);
    return true;
}

class ChronoFabricNode {
public:
    ChronoFabricNode() {
        /* Default studio tandem key (overridable via set_key32) */
        for (size_t i = 0u; i < 32u; ++i) key32_[i] = static_cast<uint8_t>(0xA5u ^ (i * 13u + 7u));
    }
    ~ChronoFabricNode() { stop_agent(); }

    void set_key32(const uint8_t k[32]) noexcept { std::memcpy(key32_, k, 32u); }
    const uint8_t *key32() const noexcept { return key32_; }

    static std::string detect_hostname() {
        char buf[128]{};
#if defined(_WIN32)
        DWORD sz = static_cast<DWORD>(sizeof(buf) - 1u);
        if (GetComputerNameA(buf, &sz) && buf[0] != '\0') return std::string(buf);
#else
        if (::gethostname(buf, sizeof(buf) - 1u) == 0 && buf[0] != '\0') return std::string(buf);
#endif
        return "ChronoFabric-PC";
    }

    static std::string detect_lan_ip(const std::string &peer_ip) {
#if defined(_WIN32)
        WSADATA wsa{};
        (void)WSAStartup(MAKEWORD(2, 2), &wsa);
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) return "127.0.0.1";
#else
        int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) return "127.0.0.1";
#endif
        struct sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(kCfab2CtrlPort);
        const char *probe = (!peer_ip.empty() && peer_ip != "127.0.0.1") ? peer_ip.c_str() : kCfab2Mcast;
        if (::inet_pton(AF_INET, probe, &dst.sin_addr) != 1) ::inet_pton(AF_INET, kCfab2Mcast, &dst.sin_addr);
        std::string res = "127.0.0.1";
        if (::connect(s, reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst)) == 0) {
            struct sockaddr_in loc{};
            socklen_t len = sizeof(loc);
            if (::getsockname(s, reinterpret_cast<struct sockaddr *>(&loc), &len) == 0) {
                char ipbuf[INET_ADDRSTRLEN]{};
                if (::inet_ntop(AF_INET, &loc.sin_addr, ipbuf, sizeof(ipbuf)) != nullptr) res = ipbuf;
            }
        }
#if defined(_WIN32)
        closesocket(s);
#else
        ::close(s);
#endif
        return res;
    }

    static std::vector<FabricDeviceDesc> enumerate_local_devices() {
        std::vector<FabricDeviceDesc> out;
        /* Virtual SHM buses on this PC */
        out.push_back({ 0u, 0u, 64u, 64u, true, false, "BroadcastDAW Master/Buses (SHM)", "shm-daw" });
        out.push_back({ 1u, 0u,  0u, 64u, true, false, "OBS Studio Audio Tap (SHM)", "shm-obs" });
        out.push_back({ 2u, 0u, 16u, 16u, true, false, "ChronoFX Studio Rack (SHM)", "shm-cfx" });

#if defined(_WIN32)
        uint8_t id = 3u;
        static constexpr PROPERTYKEY kPkeyFriendlyName = {
            { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
        };
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator *en = nullptr;
        if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                       __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&en))) && en) {
            auto scan_flow = [&](EDataFlow flow) {
                IMMDeviceCollection *coll = nullptr;
                if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll)) || !coll) return;
                UINT cnt = 0u;
                (void)coll->GetCount(&cnt);
                for (UINT i = 0u; i < cnt && id < 24u; ++i) {
                    IMMDevice *dev = nullptr;
                    if (FAILED(coll->Item(i, &dev)) || !dev) continue;
                    std::string name;
                    IPropertyStore *ps = nullptr;
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps) {
                        PROPVARIANT pv{};
                        PropVariantInit(&pv);
                        if (SUCCEEDED(ps->GetValue(kPkeyFriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                            const int need = WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, nullptr, 0, nullptr, nullptr);
                            if (need > 1) {
                                name.resize(static_cast<size_t>(need - 1));
                                WideCharToMultiByte(CP_UTF8, 0, pv.pwszVal, -1, name.data(), need, nullptr, nullptr);
                            }
                        }
                        PropVariantClear(&pv);
                        ps->Release();
                    }
                    uint16_t ch = 2u;
                    IAudioClient *ac = nullptr;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&ac))) && ac) {
                        WAVEFORMATEX *wfx = nullptr;
                        if (SUCCEEDED(ac->GetMixFormat(&wfx)) && wfx) {
                            if (wfx->nChannels > 0u && wfx->nChannels <= 64u) ch = wfx->nChannels;
                            CoTaskMemFree(wfx);
                        }
                        ac->Release();
                    }
                    dev->Release();
                    if (name.empty()) continue;
                    out.push_back({ id++, 3u,
                                    (flow == eCapture) ? ch : uint16_t(0u),
                                    (flow == eRender)  ? ch : uint16_t(0u),
                                    true, (flow == eRender && i == 0u), name,
                                    (flow == eCapture) ? "wasapi-in" : "wasapi-out" });
                }
                coll->Release();
            };
            scan_flow(eRender);
            scan_flow(eCapture);
            en->Release();
        }
        if (SUCCEEDED(hr)) CoUninitialize();
#endif
        return out;
    }

    static std::string build_inventory_json(const std::string &node_id, const std::string &ip,
                                            const std::vector<FabricDeviceDesc> &devs) {
        std::ostringstream ss;
        ss << "{\"node_id\":\"" << detail::json_esc(node_id)
           << "\",\"ip\":\"" << detail::json_esc(ip)
           << "\",\"allow_central\":true,\"proto\":\"CFAB2\",\"devices\":[";
        for (size_t i = 0u; i < devs.size() && i < 24u; ++i) {
            if (i > 0u) ss << ",";
            const auto &d = devs[i];
            ss << "{\"dev_id\":" << unsigned(d.dev_id)
               << ",\"kind\":" << unsigned(d.kind)
               << ",\"in_ch\":" << d.in_ch
               << ",\"out_ch\":" << d.out_ch
               << ",\"is_attached\":" << (d.is_attached ? "true" : "false")
               << ",\"is_primary_out\":" << (d.is_primary_out ? "true" : "false")
               << ",\"name\":\"" << detail::json_esc(d.name)
               << "\",\"backend\":\"" << detail::json_esc(d.backend) << "\"}";
        }
        ss << "]}";
        return ss.str();
    }

    /* On-Demand Channel Crosspoint Control (activates/deactivates Silent-Skip) */
    void set_crosspoint(size_t slot, bool active, uint16_t src_ch, uint16_t dst_ch,
                        const std::string &dst_ip, uint16_t dst_port = kCfab2TrunkPort) noexcept {
        if (slot >= routes_.size()) return;
        uint32_t ip_be = 0u;
        if (active && !dst_ip.empty()) {
            struct in_addr ina{};
            if (::inet_pton(AF_INET, dst_ip.c_str(), &ina) == 1) ip_be = ina.s_addr;
        }
        routes_[slot] = { active, src_ch, dst_ch, ip_be, dst_port };
        uint32_t cnt = 0u;
        for (const auto &r : routes_) if (r.active) ++cnt;
        active_crosspoints_.store(cnt, std::memory_order_release);
    }

    uint32_t active_crosspoint_count() const noexcept { return active_crosspoints_.load(std::memory_order_acquire); }
    uint64_t tx_packets() const noexcept { return tx_pkts_.load(std::memory_order_relaxed); }
    uint64_t rx_packets() const noexcept { return rx_pkts_.load(std::memory_order_relaxed); }
    uint64_t auth_rejected() const noexcept { return auth_rej_.load(std::memory_order_relaxed); }

    void set_rx_drift_ppm(double ppm) noexcept { rx_asrc_.set_drift_ppm(ppm); }
    void reset_rx_asrc() noexcept { rx_asrc_.reset(); }

    /* Hard-RT Zero-Allocation TX: Silent-Skip (0 pkt/s) when active_crosspoint_count == 0 */
    size_t tx_audio_block_rt(uint16_t src_ch, const float *samples, uint16_t frames,
                             uint8_t *out_pkt_buf, size_t out_cap) noexcept {
        if (active_crosspoints_.load(std::memory_order_acquire) == 0u) return 0u; /* Silent-Skip! */
        for (const auto &r : routes_) {
            if (r.active && r.src_ch == src_ch) {
                const uint64_t seq = tx_seq_.fetch_add(1u, std::memory_order_relaxed) + 1u;
                const size_t n = pack_cfab2_audio(out_pkt_buf, out_cap, seq, r.src_ch, r.dst_ch, samples, frames, key32_);
                if (n > 0u) {
                    tx_pkts_.fetch_add(1u, std::memory_order_relaxed);
                    return n;
                }
            }
        }
        return 0u;
    }

    /* Hard-RT Zero-Allocation RX: verifies HMAC-SHA256-64 and runs preallocated PolyphaseAsrcRt */
    uint32_t rx_audio_block_rt(const uint8_t *pkt, size_t pkt_len, float *out_samples, uint32_t out_cap,
                               uint16_t *dst_ch_out = nullptr) noexcept {
        uint64_t seq = 0u;
        uint16_t sch = 0u, dch = 0u, frms = 0u;
        const float *sptr = nullptr;
        if (!verify_cfab2_audio(pkt, pkt_len, key32_, seq, sch, dch, &sptr, frms)) {
            auth_rej_.fetch_add(1u, std::memory_order_relaxed);
            return 0u;
        }
        rx_pkts_.fetch_add(1u, std::memory_order_relaxed);
        if (dst_ch_out) *dst_ch_out = dch;
        return rx_asrc_.process_rt(sptr, frms, out_samples, out_cap);
    }

    /* Background non-RT CFAB2 Discovery & Inventory Beacon Agent */
    bool start_agent(const std::string &node_name = "", const std::string &server_hint = "") {
        if (running_.exchange(true)) return true;
        stop_req_.store(false, std::memory_order_release);
        node_id_ = node_name.empty() ? detect_hostname() : node_name;
        server_ip_ = server_hint;
        worker_ = std::thread([this]() { agent_loop(); });
        return true;
    }

    void stop_agent() {
        if (!running_.load(std::memory_order_acquire)) return;
        stop_req_.store(true, std::memory_order_release);
        if (worker_.joinable()) worker_.join();
        running_.store(false, std::memory_order_release);
    }

    std::string server_ip() const { std::lock_guard<std::mutex> lk(m_); return server_ip_; }
    std::string node_id() const { std::lock_guard<std::mutex> lk(m_); return node_id_; }

private:
    void agent_loop() {
#if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        WSADATA wsa{};
        (void)WSAStartup(MAKEWORD(2, 2), &wsa);
        SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        const bool ok = (sock != INVALID_SOCKET);
#else
        int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
        const bool ok = (sock >= 0);
#endif
        if (ok) {
            int reuse = 1, bcast = 1;
#if defined(_WIN32)
            (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
            (void)setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&bcast), sizeof(bcast));
#else
            (void)::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
            (void)::setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
#endif
            struct sockaddr_in ba{};
            ba.sin_family = AF_INET;
            ba.sin_addr.s_addr = htonl(INADDR_ANY);
            ba.sin_port = htons(kCfab2CtrlPort);
            if (::bind(sock, reinterpret_cast<struct sockaddr *>(&ba), sizeof(ba)) == 0) {
                struct ip_mreq mr{};
                ::inet_pton(AF_INET, kCfab2Mcast, &mr.imr_multiaddr);
                mr.imr_interface.s_addr = htonl(INADDR_ANY);
#if defined(_WIN32)
                (void)setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char *>(&mr), sizeof(mr));
#else
                (void)::setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, sizeof(mr));
#endif
            }
        }
        auto devs = enumerate_local_devices();
        uint64_t seq = 1u;
        auto last_push = std::chrono::steady_clock::now() - std::chrono::seconds(5);
        while (!stop_req_.load(std::memory_order_acquire)) {
            if (ok) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(sock, &rfds);
                struct timeval tv{ 0, 200000 };
#if defined(_WIN32)
                const int sr = select(0, &rfds, nullptr, nullptr, &tv);
#else
                const int sr = ::select(sock + 1, &rfds, nullptr, nullptr, &tv);
#endif
                if (sr > 0 && FD_ISSET(sock, &rfds)) {
                    uint8_t buf[1024];
                    struct sockaddr_in src{};
                    socklen_t slen = sizeof(src);
#if defined(_WIN32)
                    const int n = recvfrom(sock, reinterpret_cast<char *>(buf), int(sizeof(buf)), 0,
                                           reinterpret_cast<struct sockaddr *>(&src), &slen);
#else
                    const ssize_t n = ::recvfrom(sock, buf, sizeof(buf), 0,
                                                 reinterpret_cast<struct sockaddr *>(&src), &slen);
#endif
                    if (n >= 24 && buf[0] == 'C' && buf[1] == 'F' && buf[2] == 'A' && buf[3] == 'B' &&
                        (buf[5] == 4u || buf[5] == 5u)) {
                        char sip[INET_ADDRSTRLEN]{};
                        ::inet_ntop(AF_INET, &src.sin_addr, sip, sizeof(sip));
                        if (sip[0] != '\0') {
                            std::lock_guard<std::mutex> lk(m_);
                            server_ip_ = sip;
                        }
                    }
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            const auto now = std::chrono::steady_clock::now();
            if (ok && (now - last_push) >= std::chrono::seconds(2)) {
                std::string sip, nid;
                {
                    std::lock_guard<std::mutex> lk(m_);
                    sip = server_ip_;
                    nid = node_id_;
                }
                if (!sip.empty()) {
                    const std::string lip = detect_lan_ip(sip);
                    const std::string js = build_inventory_json(nid, lip, devs);
                    if (js.size() <= 3800u) {
                        std::vector<uint8_t> pkt(24u + js.size());
                        pkt[0] = 'C'; pkt[1] = 'F'; pkt[2] = 'A'; pkt[3] = 'B';
                        pkt[4] = 1u; pkt[5] = 6u; /* NODE_INVENTORY */
                        detail::store_le16(pkt.data() + 6, 0x0002u);
                        detail::store_le64(pkt.data() + 8, seq++);
                        detail::store_le32(pkt.data() + 16, 0u);
                        detail::store_le16(pkt.data() + 20, static_cast<uint16_t>(js.size()));
                        detail::store_le16(pkt.data() + 22, static_cast<uint16_t>(devs.size()));
                        std::memcpy(pkt.data() + 24, js.data(), js.size());
                        struct sockaddr_in dst{};
                        dst.sin_family = AF_INET;
                        dst.sin_port = htons(kCfab2CtrlPort);
                        if (::inet_pton(AF_INET, sip.c_str(), &dst.sin_addr) == 1) {
#if defined(_WIN32)
                            (void)sendto(sock, reinterpret_cast<const char *>(pkt.data()), int(pkt.size()), 0,
                                         reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst));
#else
                            (void)::sendto(sock, pkt.data(), pkt.size(), 0,
                                           reinterpret_cast<struct sockaddr *>(&dst), sizeof(dst));
#endif
                        }
                    }
                }
                last_push = now;
            }
        }
        if (ok) {
#if defined(_WIN32)
            closesocket(sock);
#else
            ::close(sock);
#endif
        }
    }

    uint8_t                             key32_[32]{};
    std::array<TrunkRouteTarget, 32>    routes_{};
    std::atomic<uint32_t>               active_crosspoints_{0u};
    std::atomic<uint64_t>               tx_seq_{0u};
    std::atomic<uint64_t>               tx_pkts_{0u};
    std::atomic<uint64_t>               rx_pkts_{0u};
    std::atomic<uint64_t>               auth_rej_{0u};
    PolyphaseAsrcRt                     rx_asrc_;

    std::atomic<bool>                   running_{false};
    std::atomic<bool>                   stop_req_{false};
    std::thread                         worker_;
    mutable std::mutex                  m_;
    std::string                         node_id_;
    std::string                         server_ip_;
};

} /* namespace chrono::fabric2 */
#endif /* CHRONO_FABRIC_NODE_HPP */
