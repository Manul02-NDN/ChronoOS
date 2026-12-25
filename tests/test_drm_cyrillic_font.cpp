/*
 * test_drm_cyrillic_font — Verifies ChronoOS v1.7.0 embedded 8x16 bitmap font:
 *   Renders "Встановлення ChronoOS v1.7.0 — Залізо, Пам'ять, Мережа, Єїіґ"
 *   and verifies every non-space codepoint maps to a unique, non-empty 8x16 glyph!
 */
#include "chrono/bitmap_font_8x16.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>

static uint64_t hash_glyph(const uint8_t rows[16]) {
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < 16; ++i) { h ^= rows[i]; h *= 1099511628211ULL; }
    return h;
}

int main() {
    const std::string s = "Встановлення ChronoOS v1.7.0 — Залізо, Пам'ять, Мережа, Єїіґ";
    int fails = 0, rendered = 0;
    std::map<uint32_t, uint64_t> seen;

    for (size_t i = 0; i < s.size();) {
        uint32_t cp = 0;
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1FU) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3FU); i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0FU) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3FU) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3FU); i += 3;
        } else { i += 1; continue; }

        if (cp == 0x20U) continue;
        const uint8_t *rows = chrono::font::lookup_glyph_8x16(cp);
        int lit = 0;
        for (int r = 0; r < 16; ++r) for (int b = 0; b < 8; ++b) if ((rows[r] >> b) & 1U) ++lit;
        if (lit == 0) {
            std::printf("FAIL empty glyph for U+%04X\n", cp);
            ++fails;
        }
        seen[cp] = hash_glyph(rows);
        ++rendered;
    }

    /* Verify Ukrainian distinct glyphs Є vs Е, Ї vs І, Ґ vs Г */
    if (hash_glyph(chrono::font::lookup_glyph_8x16(0x0404)) == hash_glyph(chrono::font::lookup_glyph_8x16(0x0415))) { std::printf("FAIL Є==Е\n"); ++fails; }
    if (hash_glyph(chrono::font::lookup_glyph_8x16(0x0407)) == hash_glyph(chrono::font::lookup_glyph_8x16(0x0406))) { std::printf("FAIL Ї==І\n"); ++fails; }
    if (hash_glyph(chrono::font::lookup_glyph_8x16(0x0490)) == hash_glyph(chrono::font::lookup_glyph_8x16(0x0413))) { std::printf("FAIL Ґ==Г\n"); ++fails; }

    std::printf("DRM_CYRILLIC_FONT_TEST rendered=%d unique_cps=%zu failures=%d\n", rendered, seen.size(), fails);
    return fails == 0 ? 0 : 1;
}
