// A PNG decoder for the desktop tests (D145, look): checks every chunk's CRC and the zlib stream
// (inflated by zlib), and gives the pixels as 0xRRGGBB. 8-bit palette, RGB and RGBA; filter 0 only
// (what core/gfx/pngout writes), anything else is reported, not guessed.
#pragma once
#include <stdint.h>
#include <string.h>
#include <zlib.h>

#include <string>
#include <vector>

namespace pngdec {

struct Image {
    int w = 0, h = 0;
    bool palette = false;
    int colours = 0;              // palette entries
    std::vector<uint32_t> px;     // 0xRRGGBB, row after row
    std::string err;
};

inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

inline bool decode(const uint8_t *p, size_t n, Image &im) {
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (n < 8 || memcmp(p, SIG, 8)) return im.err = "no PNG signature", false;
    std::vector<uint8_t> z, pal;
    int depth = 0, type = -1;
    bool end = false;
    for (size_t at = 8; at + 12 <= n && !end;) {
        uint32_t len = be32(p + at);
        if (at + 12 + len > n) return im.err = "a chunk runs past the end", false;
        const uint8_t *type4 = p + at + 4, *data = p + at + 8;
        uint32_t crc = (uint32_t)crc32(0, type4, 4 + len);
        if (crc != be32(data + len)) return im.err = std::string("bad CRC in ") + std::string((const char *)type4, 4), false;
        if (!memcmp(type4, "IHDR", 4)) {
            im.w = (int)be32(data), im.h = (int)be32(data + 4), depth = data[8], type = data[9];
            if (data[12]) return im.err = "interlaced", false;
        } else if (!memcmp(type4, "PLTE", 4)) pal.assign(data, data + len);
        else if (!memcmp(type4, "IDAT", 4)) z.insert(z.end(), data, data + len);
        else if (!memcmp(type4, "IEND", 4)) end = true;
        at += 12 + len;
    }
    if (!end) return im.err = "no IEND", false;
    if (depth != 8 || (type != 2 && type != 3 && type != 6)) return im.err = "not 8-bit palette / RGB / RGBA", false;
    int bpp = type == 3 ? 1 : type == 2 ? 3 : 4;
    im.palette = type == 3;
    im.colours = (int)pal.size() / 3;
    std::vector<uint8_t> raw((size_t)im.h * (1 + (size_t)im.w * bpp));
    uLongf rl = (uLongf)raw.size();
    if (uncompress(raw.data(), &rl, z.data(), (uLong)z.size()) != Z_OK || rl != raw.size()) return im.err = "the zlib stream does not inflate to the rows", false;
    im.px.resize((size_t)im.w * im.h);
    for (int y = 0; y < im.h; ++y) {
        const uint8_t *r = raw.data() + (size_t)y * (1 + (size_t)im.w * bpp);
        if (r[0]) return im.err = "a row filter other than 0", false;
        for (int x = 0; x < im.w; ++x) {
            const uint8_t *q = r + 1 + (size_t)x * bpp;
            uint32_t c;
            if (bpp == 1) {
                if ((size_t)q[0] * 3 + 2 >= pal.size()) return im.err = "an index past the palette", false;
                c = (uint32_t)pal[q[0] * 3] << 16 | (uint32_t)pal[q[0] * 3 + 1] << 8 | pal[q[0] * 3 + 2];
            } else
                c = (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2];
            im.px[(size_t)y * im.w + x] = c;
        }
    }
    return true;
}

}  // namespace pngdec
