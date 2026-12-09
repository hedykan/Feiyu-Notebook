#include "png.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ARDUINO
#include "../mem/mem.h"
#include "miniz.h"   // the ESP32-S3 ROM's inflate (esp_rom/include)
#else
#include <zlib.h>
#endif

namespace fy::png {

namespace {

uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// a zlib stream into dst, all of it (dst holds the whole result); the size, or -1
long inflateAll(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
#ifdef ARDUINO
    // ~11 KB in one piece: on the workbench the heap often has no piece that big (11-26: the asset
    // tab's previews were never decoded on the device); then a piece of the game block, lent for
    // the moment (D79; none while a cartridge runs or a connection holds it)
    bool lent = false;
    tinfl_decompressor *d = static_cast<tinfl_decompressor *>(malloc(sizeof(tinfl_decompressor)));
    if (!d && (d = static_cast<tinfl_decompressor *>(mem::borrow(sizeof(tinfl_decompressor))))) lent = true;
    if (!d) return -2;
    tinfl_init(d);
    size_t in = n, out = cap;
    tinfl_status st = tinfl_decompress(d, src, &in, dst, dst, &out,
                                       TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (lent)
        mem::giveBack(d);
    else
        free(d);
    return st == TINFL_STATUS_DONE ? (long)out : -1;
#else
    uLongf out = cap;
    return uncompress(dst, &out, src, n) == Z_OK ? (long)out : -1;
#endif
}

struct Lab {
    float L, a, b;
};

Lab lab(uint32_t rgb) {
    auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); };
    float r = lin((rgb >> 16 & 255) / 255.f), g = lin((rgb >> 8 & 255) / 255.f), b = lin((rgb & 255) / 255.f);
    float x = (r * 0.4124f + g * 0.3576f + b * 0.1805f) / 0.95047f, y = r * 0.2126f + g * 0.7152f + b * 0.0722f,
          z = (r * 0.0193f + g * 0.1192f + b * 0.9505f) / 1.08883f;
    auto f = [](float t) { return t > 0.008856f ? cbrtf(t) : 7.787f * t + 16.f / 116.f; };
    return {116 * f(y) - 16, 500 * (f(x) - f(y)), 200 * (f(y) - f(z))};
}

int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

}  // namespace

bool size(const uint8_t *p, size_t n, Image &im) {
    static const uint8_t SIG[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (n < 33 || memcmp(p, SIG, 8) || memcmp(p + 12, "IHDR", 4)) return false;
    im.w = (int)be32(p + 16), im.h = (int)be32(p + 20);
    return true;
}

bool toPalette(const uint8_t *p, size_t n, const Palette &pal, uint8_t *out, size_t cap, Image &im, char *why, int whyCap) {
    auto fail = [&](const char *m) {
        snprintf(why, whyCap, "%s", m);
        return false;
    };
    if (!size(p, n, im)) return fail("not a PNG");
    int depth = p[24], type = p[25], interlace = p[28];
    if (im.w < 1 || im.h < 1 || im.w > MAX || im.h > MAX) {
        snprintf(why, whyCap, "%dx%d: pictures up to %dx%d", im.w, im.h, MAX, MAX);
        return false;
    }
    if ((size_t)im.w * im.h > cap) return fail("the output is too small");
    if (interlace) return fail("interlaced PNGs are not supported");
    int channels = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
    if (!channels || (type != 3 && depth != 8) || (type == 3 && depth > 8)) {
        snprintf(why, whyCap, "PNG colour type %d depth %d is not supported", type, depth);
        return false;
    }
    // tables on the heap, not the stack (the storage task's stack is 8 KB)
    struct Work {
        uint32_t plte[256];
        uint8_t trns[256];
        Lab labs[256];
    };
    Work *w = static_cast<Work *>(calloc(1, sizeof(Work)));
    if (!w) return fail("not enough memory to decode");
    uint32_t *plte = w->plte;
    uint8_t *trns = w->trns;
    memset(trns, 255, 256);
    int nplte = 0;
    size_t zsize = 0;
    for (size_t at = 8; at + 12 <= n;) {
        uint32_t len = be32(p + at);
        const uint8_t *t = p + at + 4, *d = p + at + 8;
        if (at + 12 + len > n) {
            free(w);
            return fail("a chunk runs past the end");
        }
        if (!memcmp(t, "PLTE", 4)) {
            nplte = (int)(len / 3 > 256 ? 256 : len / 3);
            for (int i = 0; i < nplte; ++i) plte[i] = (uint32_t)d[3 * i] << 16 | (uint32_t)d[3 * i + 1] << 8 | d[3 * i + 2];
        } else if (!memcmp(t, "tRNS", 4) && type == 3) {
            memcpy(trns, d, len > 256 ? 256 : len);
        } else if (!memcmp(t, "IDAT", 4)) {
            zsize += len;
        } else if (!memcmp(t, "IEND", 4)) {
            break;
        }
        at += 12 + len;
    }
    if (!zsize) {
        free(w);
        return fail("no image data");
    }
    int bpp = type == 3 ? 1 : channels;                           // bytes per pixel, for the filters
    size_t stride = type == 3 ? ((size_t)im.w * depth + 7) / 8 : (size_t)im.w * channels;
    size_t raw = (stride + 1) * im.h;
    uint8_t *z = static_cast<uint8_t *>(malloc(zsize)), *r = static_cast<uint8_t *>(malloc(raw));
    if (!z || !r) {
        free(z), free(r), free(w);
        return fail("not enough memory to decode");
    }
    size_t zn = 0;
    for (size_t at = 8; at + 12 <= n;) {
        uint32_t len = be32(p + at);
        if (!memcmp(p + at + 4, "IDAT", 4)) memcpy(z + zn, p + at + 8, len), zn += len;
        at += 12 + len;
    }
    long got = inflateAll(z, zn, r, raw);
    free(z);
    if (got != (long)raw) {
        free(r), free(w);
        return fail(got == -2 ? "not enough memory to decode" : "the image data is damaged");
    }
    // the palette's colours in L*a*b*, once
    Lab *labs = w->labs;
    int np = pal.n > 256 ? 256 : pal.n;
    for (int i = 0; i < np; ++i) labs[i] = lab(pal.rgb[i]);
    auto nearest = [&](uint32_t rgb) {
        Lab c = lab(rgb);
        int best = pal.first;
        float bd = 1e30f;
        for (int i = pal.first; i < np; ++i) {
            float dL = labs[i].L - c.L, da = labs[i].a - c.a, db = labs[i].b - c.b, d = dL * dL + da * da + db * db;
            if (d < bd) bd = d, best = i;
        }
        return best;
    };
    // unfilter in place, row by row (each row needs only the one above), then map
    for (int y = 0; y < im.h; ++y) {
        uint8_t *row = r + y * (stride + 1), f = row[0];
        uint8_t *cur = row + 1, *up = y ? r + (y - 1) * (stride + 1) + 1 : nullptr;
        for (size_t i = 0; i < stride; ++i) {
            int a = i >= (size_t)bpp ? cur[i - bpp] : 0, b = up ? up[i] : 0, c = (up && i >= (size_t)bpp) ? up[i - bpp] : 0;
            int v = cur[i];
            if (f == 1) v += a;
            else if (f == 2) v += b;
            else if (f == 3) v += (a + b) / 2;
            else if (f == 4) v += paeth(a, b, c);
            else if (f != 0) {
                free(r), free(w);
                return fail("unknown PNG filter");
            }
            cur[i] = (uint8_t)v;
        }
        for (int x = 0; x < im.w; ++x) {
            uint32_t rgb;
            int alpha = 255;
            if (type == 3) {
                int bit = x * depth, v = (cur[bit / 8] >> (8 - depth - bit % 8)) & ((1 << depth) - 1);
                rgb = v < nplte ? plte[v] : 0;
                alpha = trns[v];
            } else {
                const uint8_t *q = cur + (size_t)x * channels;
                if (channels <= 2) rgb = (uint32_t)q[0] * 0x010101u, alpha = channels == 2 ? q[1] : 255;
                else rgb = (uint32_t)q[0] << 16 | (uint32_t)q[1] << 8 | q[2], alpha = channels == 4 ? q[3] : 255;
            }
            out[y * im.w + x] = (uint8_t)(alpha < 128 ? pal.clear : nearest(rgb));
        }
    }
    free(r), free(w);
    return true;
}

namespace {
uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}
void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
}  // namespace

size_t strip(const uint32_t *rgb, int n, uint8_t *out, size_t cap) {
    size_t raw = 1 + (size_t)n * 3;                  // filter byte + the pixels
    size_t zlen = 2 + 5 + raw + 4;                   // zlib header, one stored block, adler32
    size_t total = 8 + 25 + 12 + zlen + 12;
    if (n < 1 || raw > 65535 || total > cap) return 0;
    static const uint8_t SIG[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t *p = out;
    memcpy(p, SIG, 8), p += 8;
    put32(p, 13), memcpy(p + 4, "IHDR", 4);
    put32(p + 8, (uint32_t)n), put32(p + 12, 1);
    p[16] = 8, p[17] = 2, p[18] = 0, p[19] = 0, p[20] = 0;
    put32(p + 21, crc32(p + 4, 17)), p += 25;
    put32(p, (uint32_t)zlen), memcpy(p + 4, "IDAT", 4);
    uint8_t *z = p + 8;
    z[0] = 0x78, z[1] = 0x01;                        // deflate, no preset dictionary, fastest
    z[2] = 1;                                        // the final block, stored
    z[3] = (uint8_t)raw, z[4] = (uint8_t)(raw >> 8), z[5] = (uint8_t)~raw, z[6] = (uint8_t)(~raw >> 8);
    uint8_t *d = z + 7;
    d[0] = 0;
    for (int i = 0; i < n; ++i) d[1 + 3 * i] = (uint8_t)(rgb[i] >> 16), d[2 + 3 * i] = (uint8_t)(rgb[i] >> 8), d[3 + 3 * i] = (uint8_t)rgb[i];
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw; ++i) a = (a + d[i]) % 65521, b = (b + a) % 65521;
    put32(d + raw, b << 16 | a);
    put32(p + 8 + zlen, crc32(p + 4, 4 + zlen)), p += 12 + zlen;
    put32(p, 0), memcpy(p + 4, "IEND", 4), put32(p + 8, crc32(p + 4, 4)), p += 12;
    return (size_t)(p - out);
}

size_t rgbaBytes(int w, int h) { return 8 + 25 + 12 + 2 + 5 + (size_t)h * (1 + (size_t)w * 4) + 4 + 12; }

size_t rgba(const uint8_t *px, int w, int h, uint8_t *out, size_t cap) {
    size_t raw = (size_t)h * (1 + (size_t)w * 4);   // a filter byte, then the row's pixels
    if (w < 1 || h < 1 || raw > 65535 || rgbaBytes(w, h) > cap) return 0;   // one stored block
    size_t zlen = 2 + 5 + raw + 4;
    static const uint8_t SIG[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t *p = out;
    memcpy(p, SIG, 8), p += 8;
    put32(p, 13), memcpy(p + 4, "IHDR", 4);
    put32(p + 8, (uint32_t)w), put32(p + 12, (uint32_t)h);
    p[16] = 8, p[17] = 6, p[18] = 0, p[19] = 0, p[20] = 0;   // 8 bits, RGBA
    put32(p + 21, crc32(p + 4, 17)), p += 25;
    put32(p, (uint32_t)zlen), memcpy(p + 4, "IDAT", 4);
    uint8_t *z = p + 8;
    z[0] = 0x78, z[1] = 0x01, z[2] = 1;   // zlib, one final stored block
    z[3] = (uint8_t)raw, z[4] = (uint8_t)(raw >> 8), z[5] = (uint8_t)~raw, z[6] = (uint8_t)(~raw >> 8);
    uint8_t *d = z + 7;
    for (int y = 0; y < h; ++y) {
        uint8_t *r = d + (size_t)y * (1 + w * 4);
        r[0] = 0;
        memcpy(r + 1, px + (size_t)y * w * 4, (size_t)w * 4);
    }
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw; ++i) a = (a + d[i]) % 65521, b = (b + a) % 65521;
    put32(d + raw, b << 16 | a);
    put32(p + 8 + zlen, crc32(p + 4, 4 + zlen)), p += 12 + zlen;
    put32(p, 0), memcpy(p + 4, "IEND", 4), put32(p + 8, crc32(p + 4, 4)), p += 12;
    return (size_t)(p - out);
}

}  // namespace fy::png
