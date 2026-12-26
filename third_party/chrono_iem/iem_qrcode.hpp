/*
 * ChronoIEM v2.0 — Clean-Room MIT ISO/IEC 18004 QR Code Generator (Byte Mode, ECC-M, Versions 1..6)
 * Encodes chronoiem://<ip>:50220?ctrl=50221&bus=<1..16>&key=<hex>&profile=turbo5 into a scannable matrix.
 * 100% Sovereign MIT C++20. Zero external dependencies (no ZXing/qrencode).
 * Copyright (c) 2026 ChronoIEM / LanVid Contributors. Licensed under the MIT License.
 */
#ifndef CHRONO_IEM_QRCODE_HPP
#define CHRONO_IEM_QRCODE_HPP

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace chrono::iem {

struct QrMatrix {
    int size = 0; /* 21, 25, 29, 33, 37, 41 for Versions 1..6 */
    int version = 0;
    std::vector<uint8_t> modules; /* 0 = light, 1 = dark */

    bool at(int x, int y) const noexcept {
        if (x < 0 || y < 0 || x >= size || y >= size) return false;
        return modules[static_cast<size_t>(y * size + x)] != 0u;
    }
};

class QrEncoder {
public:
    /* Generate ISO/IEC 18004 Byte-mode ECC-M QR Code (Versions 1..6, up to 106 bytes) */
    static QrMatrix encode_utf8(const std::string &text) {
        /* Version 1..6 ECC-M parameters: { total_codewords, data_codewords, ec_codewords_per_block, num_blocks } */
        struct VerSpec { int ver; int size; int data_cw; int ec_cw; int blocks; int align_pos; };
        static constexpr VerSpec kSpecs[6] = {
            { 1, 21,  16, 10, 1,  0 },
            { 2, 25,  28, 16, 1, 18 },
            { 3, 29,  44, 26, 1, 22 },
            { 4, 33,  64, 18, 2, 26 },
            { 5, 37,  86, 24, 2, 30 },
            { 6, 41, 108, 16, 4, 34 }
        };

        const size_t payload_len = text.size();
        const VerSpec *sp = nullptr;
        for (const auto &v : kSpecs) {
            if (payload_len + 2u <= static_cast<size_t>(v.data_cw)) { sp = &v; break; }
        }
        if (!sp) sp = &kSpecs[5];

        /* 1. Build Byte-Mode bitstream: [0100][8-bit len][bytes][0000 terminator][pad 0xEC/0x11] */
        std::vector<uint8_t> bits;
        auto push_bits = [&](uint32_t val, int n) {
            for (int i = n - 1; i >= 0; --i) bits.push_back(static_cast<uint8_t>((val >> i) & 1u));
        };
        const size_t max_bytes = static_cast<size_t>(sp->data_cw - 2);
        const size_t nbytes = std::min(payload_len, max_bytes);
        push_bits(0x4u, 4); /* Byte mode */
        push_bits(static_cast<uint32_t>(nbytes), 8);
        for (size_t i = 0; i < nbytes; ++i) push_bits(static_cast<uint8_t>(text[i]), 8);
        const size_t cap_bits = static_cast<size_t>(sp->data_cw) * 8u;
        const int term = static_cast<int>(std::min<size_t>(4u, cap_bits - bits.size()));
        push_bits(0u, term);
        while ((bits.size() & 7u) != 0u) bits.push_back(0u);

        std::vector<uint8_t> data_cw;
        data_cw.reserve(static_cast<size_t>(sp->data_cw));
        for (size_t i = 0; i < bits.size(); i += 8u) {
            uint8_t b = 0u;
            for (int k = 0; k < 8; ++k) b = static_cast<uint8_t>((b << 1) | bits[i + static_cast<size_t>(k)]);
            data_cw.push_back(b);
        }
        const uint8_t pad[2] = { 0xECu, 0x11u };
        int pi = 0;
        while (static_cast<int>(data_cw.size()) < sp->data_cw) data_cw.push_back(pad[(pi++) & 1]);

        /* 2. Reed-Solomon GF(256) poly=0x11D ECC generation & block interleaving */
        const int blk_data = sp->data_cw / sp->blocks;
        std::vector<std::vector<uint8_t>> dblocks(static_cast<size_t>(sp->blocks));
        std::vector<std::vector<uint8_t>> eblocks(static_cast<size_t>(sp->blocks));
        const auto gen = rs_generator(sp->ec_cw);
        for (int b = 0; b < sp->blocks; ++b) {
            dblocks[static_cast<size_t>(b)].assign(
                data_cw.begin() + b * blk_data,
                data_cw.begin() + (b + 1) * blk_data);
            eblocks[static_cast<size_t>(b)] = rs_remainder(dblocks[static_cast<size_t>(b)], gen);
        }

        std::vector<uint8_t> all_cw;
        for (int i = 0; i < blk_data; ++i)
            for (int b = 0; b < sp->blocks; ++b) all_cw.push_back(dblocks[static_cast<size_t>(b)][static_cast<size_t>(i)]);
        for (int i = 0; i < sp->ec_cw; ++i)
            for (int b = 0; b < sp->blocks; ++b) all_cw.push_back(eblocks[static_cast<size_t>(b)][static_cast<size_t>(i)]);

        /* 3. Place function patterns (Finder 7x7, Separators, Timing, Alignment, Dark Module, Format) */
        QrMatrix qr{};
        qr.size    = sp->size;
        qr.version = sp->ver;
        qr.modules.assign(static_cast<size_t>(qr.size * qr.size), 0u);
        std::vector<uint8_t> is_func(static_cast<size_t>(qr.size * qr.size), 0u);

        auto set_func = [&](int x, int y, bool dark) {
            if (x < 0 || y < 0 || x >= qr.size || y >= qr.size) return;
            const size_t idx = static_cast<size_t>(y * qr.size + x);
            qr.modules[idx] = dark ? 1u : 0u;
            is_func[idx]    = 1u;
        };

        auto draw_finder = [&](int cx, int cy) {
            for (int dy = -4; dy <= 4; ++dy) {
                for (int dx = -4; dx <= 4; ++dx) {
                    const int d = std::max(std::abs(dx), std::abs(dy));
                    set_func(cx + dx, cy + dy, (d != 2 && d != 4));
                }
            }
        };
        draw_finder(3, 3);
        draw_finder(qr.size - 4, 3);
        draw_finder(3, qr.size - 4);

        /* Timing patterns */
        for (int i = 8; i < qr.size - 8; ++i) {
            set_func(i, 6, (i & 1) == 0);
            set_func(6, i, (i & 1) == 0);
        }
        /* Alignment pattern (Versions 2..6) */
        if (sp->align_pos > 0) {
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int d = std::max(std::abs(dx), std::abs(dy));
                    set_func(sp->align_pos + dx, sp->align_pos + dy, d != 1);
                }
            }
        }
        /* Dark module & Format info (ECC-M = 00, Mask 0 = 000 -> format bits = 0x5412) */
        set_func(8, qr.size - 8, true);
        const uint32_t fmt = 0x5412u; /* Precomputed BCH(15,5) + XOR 0x5412 for ECC-M, Mask 0 */
        for (int i = 0; i <= 5; ++i) set_func(8, i, ((fmt >> i) & 1u) != 0u);
        set_func(8, 7, ((fmt >> 6) & 1u) != 0u);
        set_func(8, 8, ((fmt >> 7) & 1u) != 0u);
        set_func(7, 8, ((fmt >> 8) & 1u) != 0u);
        for (int i = 9; i < 15; ++i) set_func(14 - i, 8, ((fmt >> i) & 1u) != 0u);
        for (int i = 0; i < 8; ++i) set_func(qr.size - 1 - i, 8, ((fmt >> i) & 1u) != 0u);
        for (int i = 8; i < 15; ++i) set_func(8, qr.size - 15 + i, ((fmt >> i) & 1u) != 0u);

        /* 4. Zigzag data placement with Mask 0 ((x + y) % 2 == 0) */
        size_t bit_idx = 0u;
        const size_t total_bits = all_cw.size() * 8u;
        for (int right = qr.size - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vert = 0; vert < qr.size; ++vert) {
                const int y = (((right + 1) & 2) == 0) ? (qr.size - 1 - vert) : vert;
                for (int j = 0; j < 2; ++j) {
                    const int x = right - j;
                    const size_t idx = static_cast<size_t>(y * qr.size + x);
                    if (is_func[idx]) continue;
                    bool dark = false;
                    if (bit_idx < total_bits) {
                        dark = ((all_cw[bit_idx >> 3] >> (7u - (bit_idx & 7u))) & 1u) != 0u;
                        ++bit_idx;
                    }
                    if (((x + y) & 1) == 0) dark = !dark; /* Mask 0 */
                    qr.modules[idx] = dark ? 1u : 0u;
                }
            }
        }
        return qr;
    }

private:
    static uint8_t gf_mul(uint8_t x, uint8_t y) noexcept {
        uint8_t z = 0u;
        for (int i = 7; i >= 0; --i) {
            z = static_cast<uint8_t>((z << 1) ^ ((z >> 7) * 0x1Du));
            z ^= static_cast<uint8_t>(((y >> i) & 1u) * x);
        }
        return z;
    }

    static std::vector<uint8_t> rs_generator(int degree) {
        std::vector<uint8_t> res(static_cast<size_t>(degree), 0u);
        res.back() = 1u;
        uint8_t root = 1u;
        for (int i = 0; i < degree; ++i) {
            for (int j = 0; j < degree; ++j) {
                res[static_cast<size_t>(j)] = gf_mul(res[static_cast<size_t>(j)], root);
                if (j + 1 < degree) res[static_cast<size_t>(j)] ^= res[static_cast<size_t>(j + 1)];
            }
            root = gf_mul(root, 0x02u);
        }
        return res;
    }

    static std::vector<uint8_t> rs_remainder(const std::vector<uint8_t> &data, const std::vector<uint8_t> &gen) {
        std::vector<uint8_t> rem(gen.size(), 0u);
        for (uint8_t b : data) {
            const uint8_t factor = b ^ rem[0];
            rem.erase(rem.begin());
            rem.push_back(0u);
            for (size_t i = 0; i < gen.size(); ++i) rem[i] ^= gf_mul(gen[i], factor);
        }
        return rem;
    }
};

} /* namespace chrono::iem */

#endif /* CHRONO_IEM_QRCODE_HPP */
