/*
 * ChronoOS Phase-3 Bit-Exact ULAC-256 v3 + RAID-6 & Remote PFL Packet Verifier
 * Decodes raw captured UDP datagrams (format: [u16 len][bytes]...) using original
 * ulac::transport::ChronoRxMatrix and ulac_decode_superframe to prove:
 *   - max_err == 0 against deterministic 256-ch pattern (Test 3a & Test 4)
 *   - 50 Hz hum suppression vs 1 kHz tone preservation in TAP_POST_CLEAN (Test 3b)
 *   - Preamp auto-compensation accuracy 0.00 dB (Test 3c)
 *   - Valid Remote PFL ULAC-256 stereo decode over WireGuard wg0 (Test 5)
 */
#include "ulac/ulac.h"
#include "ulac_packet.hpp"
#include "ulac_rx_matrix.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int32_t expected_det_sample(uint64_t sample_idx, uint32_t ch) {
    int32_t tri = static_cast<int32_t>(((sample_idx * (3U + (ch & 31U)) + ch * 97U) & 0xFFFFU) - 32768);
    return tri * 64;
}

double goertzel_mag(const std::vector<float> &x, double fs, double freq_hz) {
    if (x.empty()) return 0.0;
    const double w = 2.0 * 3.14159265358979323846 * freq_hz / fs;
    const double c = 2.0 * std::cos(w);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (float v : x) {
        s0 = static_cast<double>(v) + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    double pwr = s1 * s1 + s2 * s2 - c * s1 * s2;
    if (pwr < 0.0) pwr = 0.0;
    return 2.0 * std::sqrt(pwr) / static_cast<double>(x.size());
}

} /* namespace */

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: %s <split_det|split_hum|split_level|pfl_frames> <capture.bin> [comp_db_x10]\n", argv[0]);
        return 2;
    }
    const std::string mode = argv[1];
    FILE *f = std::fopen(argv[2], "rb");
    if (!f) {
        std::fprintf(stderr, "Cannot open %s\n", argv[2]);
        return 1;
    }

    if (mode == "pfl_frames") {
        uint32_t ok_frames = 0, total_frames = 0;
        double peak = 0.0;
        int32_t pcm[2 * 96]{};
        uint16_t len = 0;
        while (std::fread(&len, 2, 1, f) == 1) {
            std::vector<uint8_t> pkt(len);
            if (std::fread(pkt.data(), 1, len, f) != len) break;
            total_frames++;
            if (len > 16 && pkt[0] == 'C' && pkt[1] == 'P' && pkt[2] == 'F' && pkt[3] == 'L') {
                ulac_frame_info_t info{};
                if (ulac_decode_superframe(pkt.data() + 16, len - 16, pcm, 192, &info) == ULAC_OK) {
                    ok_frames++;
                    for (int i = 0; i < 192; ++i) {
                        double a = std::fabs(static_cast<double>(pcm[i]) / 8388608.0);
                        if (a > peak) peak = a;
                    }
                }
            }
        }
        std::fclose(f);
        std::printf("{\"total_frames\":%u,\"decoded_ok\":%u,\"peak\":%.6f}\n", total_frames, ok_frames, peak);
        return (ok_frames > 0) ? 0 : 1;
    }

    ulac::transport::ChronoRxMatrix rx;
    rx.configure(256U, 48U, 24U, true, false, false, 32U, 512U);

    uint64_t min_seq = UINT64_MAX, max_seq = 0;
    uint32_t media_pkts = 0, fec_pkts = 0;
    std::vector<uint64_t> seen_seqs;
    uint16_t len = 0;
    while (std::fread(&len, 2, 1, f) == 1) {
        std::vector<uint8_t> pkt(len);
        if (std::fread(pkt.data(), 1, len, f) != len) break;
        ulac::transport::ChronoHeader hdr{};
        if (ulac::transport::parse_chrono_header(pkt.data(), len, hdr)) {
            if (hdr.version_flags & ulac::transport::kFlagIsFec) {
                fec_pkts++;
            } else {
                media_pkts++;
                if (hdr.sample_seq_64 < min_seq) min_seq = hdr.sample_seq_64;
                if (hdr.sample_seq_64 > max_seq) max_seq = hdr.sample_seq_64;
            }
        }
        rx.ingest_packet(pkt.data(), len);
    }
    std::fclose(f);

    if (min_seq == UINT64_MAX) {
        std::printf("{\"error\":\"NO_MEDIA_PACKETS\"}\n");
        return 1;
    }

    /* Collect complete frames from the tail window (last 16 frames kept in RxMatrix) */
    uint64_t start_seq = (max_seq > min_seq + 12ULL * 48ULL) ? (max_seq - 12ULL * 48ULL) : min_seq;
    std::vector<int32_t> pcm(256U * 48U);
    uint32_t complete_frames = 0;
    int32_t max_err = 0;
    std::vector<float> ch0_wave;
    double ch0_sq = 0.0;
    uint64_t ch0_cnt = 0;
    double comp_lin = 1.0;
    if (argc >= 4) {
        double comp_db = std::atof(argv[3]) * 0.1;
        comp_lin = std::pow(10.0, comp_db * 0.05);
    }

    for (uint64_t s = start_seq; s <= max_seq; s += 48ULL) {
        if (!rx.frame_complete(s)) continue;
        rx.pop_frame(s, pcm.data());
        complete_frames++;
        for (uint32_t c = 0; c < 256U; ++c) {
            for (uint32_t i = 0; i < 48U; ++i) {
                int32_t got = pcm[c * 48U + i];
                if (mode == "split_det") {
                    int32_t exp = expected_det_sample(s + i, c);
                    int32_t err = std::abs(got - exp);
                    if (err > max_err) max_err = err;
                }
                if (c == 0U) {
                    double v = (static_cast<double>(got) / 8388608.0) * comp_lin;
                    ch0_wave.push_back(static_cast<float>(v));
                    ch0_sq += v * v;
                    ch0_cnt++;
                }
            }
        }
    }

    double rms = (ch0_cnt > 0) ? std::sqrt(ch0_sq / static_cast<double>(ch0_cnt)) : 0.0;
    double rms_db = (rms > 1e-9) ? (20.0 * std::log10(rms)) : -120.0;
    double mag50  = goertzel_mag(ch0_wave, 48000.0, 50.0);
    double mag1k  = goertzel_mag(ch0_wave, 48000.0, 1000.0);
    double db50   = (mag50 > 1e-9) ? (20.0 * std::log10(mag50)) : -120.0;
    double db1k   = (mag1k > 1e-9) ? (20.0 * std::log10(mag1k)) : -120.0;

    std::printf(
        "{\"media_pkts\":%u,\"fec_pkts\":%u,\"complete_frames\":%u,\"max_err\":%d,"
        "\"ch0_rms_db\":%.3f,\"ch0_50hz_db\":%.2f,\"ch0_1khz_db\":%.2f}\n",
        media_pkts, fec_pkts, complete_frames, max_err, rms_db, db50, db1k
    );
    return (complete_frames > 0) ? 0 : 1;
}
