#include "gfx.h"

#include <stdlib.h>

namespace fy {

static const uint8_t BAYER[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
int bayer(int x, int y) { return BAYER[((y & 3) << 2) | (x & 3)]; }

// ---------------------------------------------------------------- fonts

const uint8_t *glyph(const Font &f, uint32_t cp) {
    int lo = 0, hi = f.n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        uint32_t c = f.codes[mid];
        if (c == cp) return f.data + f.offs[mid];
        if (c < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return nullptr;
}

uint32_t utf8Next(const char *&s) {
    const uint8_t *p = (const uint8_t *)s;
    uint32_t c = *p;
    int n = 0;
    if (c < 0x80) n = 0;
    else if ((c & 0xE0) == 0xC0) c &= 0x1F, n = 1;
    else if ((c & 0xF0) == 0xE0) c &= 0x0F, n = 2;
    else if ((c & 0xF8) == 0xF0) c &= 0x07, n = 3;
    ++p;
    for (int i = 0; i < n && (*p & 0xC0) == 0x80; ++i) c = (c << 6) | (*p++ & 0x3F);
    s = (const char *)p;
    return c;
}

// ---------------------------------------------------------------- shapes

void Gfx::clip(int x, int y, int w, int h) {
    cx0_ = x < rx0_ ? rx0_ : x;
    cy0_ = y < 0 ? 0 : y;
    cx1_ = x + w > rx1_ ? rx1_ : x + w;
    cy1_ = y + h > H ? H : y + h;
}

void Gfx::px(int x, int y, uint16_t c) {
    if (x + ox < cx0_ || x + ox >= cx1_ || y + oy < cy0_ || y + oy >= cy1_) return;   // off: no index taken
    pxv(x, y, s_.ink(c));
}

void Gfx::pxv(int x, int y, uint16_t v) {
    x += ox, y += oy;
    if (x < cx0_ || x >= cx1_ || y < cy0_ || y >= cy1_) return;
    if (mask < 16 && bayer(x, y) >= mask) return;
    s_.put(y * W + x, v);
}

void Gfx::fill(int x, int y, int w, int h, uint16_t c) {
    int x0 = x + ox < cx0_ ? cx0_ : x + ox, x1 = x + ox + w > cx1_ ? cx1_ : x + ox + w;
    int y0 = y + oy < cy0_ ? cy0_ : y + oy, y1 = y + oy + h > cy1_ ? cy1_ : y + oy + h;
    if (x0 >= x1 || y0 >= y1) return;
    fillv(x, y, w, h, s_.ink(c));
}

void Gfx::fillv(int x, int y, int w, int h, uint16_t v) {
    x += ox, y += oy;
    int x0 = x < cx0_ ? cx0_ : x, y0 = y < cy0_ ? cy0_ : y;
    int x1 = x + w > cx1_ ? cx1_ : x + w, y1 = y + h > cy1_ ? cy1_ : y + h;
    for (int yy = y0; yy < y1; ++yy) {
        if (mask >= 16) {
            if (x1 > x0) s_.putRun(yy * W + x0, x1 - x0, v);
        } else
            for (int xx = x0; xx < x1; ++xx)
                if (bayer(xx, yy) < mask) s_.put(yy * W + xx, v);
    }
}

void Gfx::rect(int x, int y, int w, int h, uint16_t c) {
    uint16_t v = s_.ink(c);
    fillv(x, y, w, 1, v);
    fillv(x, y + h - 1, w, 1, v);
    fillv(x, y, 1, h, v);
    fillv(x + w - 1, y, 1, h, v);
}

// how far each corner row is inset, per radius: shaped like a quarter circle, not a 45-degree cut
static const uint8_t CORNER[7][6] = {{0}, {1}, {2, 1}, {3, 1, 1}, {4, 2, 1, 1}, {5, 3, 2, 1, 1}, {6, 4, 3, 2, 1, 1}};

void Gfx::rrect(int x, int y, int w, int h, uint16_t c, int r, bool filled) {
    if (r > 6) r = 6;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    const uint8_t *in = CORNER[r];
    uint16_t v = s_.ink(c);
    if (filled) {
        for (int j = 0; j < h; ++j) {
            int k = j < r ? in[j] : j >= h - r ? in[h - 1 - j] : 0;
            fillv(x + k, y + j, w - 2 * k, 1, v);
        }
        return;
    }
    fillv(x + in[0], y, w - 2 * in[0], 1, v);
    fillv(x + in[0], y + h - 1, w - 2 * in[0], 1, v);
    fillv(x, y + r, 1, h - 2 * r, v);
    fillv(x + w - 1, y + r, 1, h - 2 * r, v);
    for (int j = 1; j < r; ++j) {   // the curve: from this row's inset to just short of the row above
        int a = in[j], b = in[j - 1] - 1 > a ? in[j - 1] - 1 : a;
        for (int k = a; k <= b; ++k) {
            pxv(x + k, y + j, v), pxv(x + w - 1 - k, y + j, v);
            pxv(x + k, y + h - 1 - j, v), pxv(x + w - 1 - k, y + h - 1 - j, v);
        }
    }
}

void Gfx::dfill(int x, int y, int w, int h, uint16_t c, int level) {
    if (level <= 0 || w <= 0 || h <= 0) return;
    uint16_t v = s_.ink(c);
    for (int yy = y; yy < y + h; ++yy)
        for (int xx = x; xx < x + w; ++xx)
            if (bayer(xx, yy) < level) pxv(xx, yy, v);
}

void Gfx::checker(int x, int y, int w, int h, uint16_t c, int phase) {
    if (w <= 0 || h <= 0) return;
    uint16_t v = s_.ink(c);
    for (int yy = y; yy < y + h; ++yy)
        for (int xx = x; xx < x + w; ++xx)
            if (((xx + yy + phase) & 1) == 0) pxv(xx, yy, v);
}

// Each colour of the picture is inked the first time one of its pixels is drawn, then written at
// once: an index taken here is in the frame before the next is asked for (screen.h)
void Gfx::image8(const Image8 &im, int x, int y, bool keyed, bool flip) {
    uint16_t ink[256];
    uint32_t has[8] = {};
    x += ox, y += oy;
    for (int r = 0; r < im.h; ++r) {
        int yy = y + r;
        if (yy < cy0_ || yy >= cy1_) continue;
        const uint8_t *src = im.px + r * im.w;
        for (int q = 0; q < im.w; ++q) {
            int xx = x + q;
            uint8_t k = src[flip ? im.w - 1 - q : q];
            if ((keyed && !k) || xx < cx0_ || xx >= cx1_ || k >= im.ncol) continue;
            if (mask < 16 && bayer(xx, yy) >= mask) continue;
            if (!(has[k >> 5] & (1u << (k & 31)))) has[k >> 5] |= 1u << (k & 31), ink[k] = s_.ink(rgb(im.pal[k]));
            s_.put(yy * W + xx, ink[k]);
        }
    }
}

void Gfx::tint(int x, int y, int w, int h, uint16_t c, int a) {
    uint16_t t = swap16(c);
    int tr = t >> 11, tg = (t >> 5) & 63, tb = t & 31;
    x += ox, y += oy;
    int x0 = x < cx0_ ? cx0_ : x, x1 = x + w > cx1_ ? cx1_ : x + w;
    int y0 = y < cy0_ ? cy0_ : y, y1 = y + h > cy1_ ? cy1_ : y + h;
    auto blend = [&](uint16_t px) {
        uint16_t p = swap16(px);
        int r = p >> 11, g = (p >> 5) & 63, b = p & 31;
        r += (tr - r) * a / 16, g += (tg - g) * a / 16, b += (tb - b) * a / 16;
        return swap16((uint16_t)(r << 11 | g << 5 | b));
    };
    if (!s_.indexed()) {
        for (int yy = y0; yy < y1; ++yy)
            for (int xx = x0; xx < x1; ++xx) s_.put(yy * W + xx, blend(s_.raw(yy * W + xx)));
        return;
    }
    // indexed: each index blended once a call; what it became is in the frame from its first pixel on
    uint8_t to[256];
    uint32_t has[8] = {};
    for (int yy = y0; yy < y1; ++yy)
        for (int xx = x0; xx < x1; ++xx) {
            int i = yy * W + xx;
            uint8_t k = (uint8_t)s_.raw(i);
            if (!(has[k >> 5] & (1u << (k & 31)))) has[k >> 5] |= 1u << (k & 31), to[k] = (uint8_t)s_.ink(blend(s_.colourOf(k)));
            s_.put(i, to[k]);
        }
}

void Gfx::line(int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
    uint16_t v = s_.ink(c);
    for (;;) {
        pxv(x0, y0, v);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) err += dy, x0 += sx;
        if (e2 <= dx) err += dx, y0 += sy;
    }
}

// ---------------------------------------------------------------- text

int Gfx::glyphAt(const Font &f, uint32_t cp, int x, int y, uint16_t v, int scale) {
    const uint8_t *g = glyph(f, cp);
    if (!g) g = glyph(f, '?');
    if (!g) return 0;
    int adv = g[0], w = g[1], rb = (w + 7) / 8;
    const uint8_t *rows = g + 2;
    for (int r = 0; r < f.h; ++r)
        for (int cx = 0; cx < w; ++cx)
            if (rows[r * rb + cx / 8] & (0x80 >> (cx & 7))) {
                if (scale == 1) pxv(x + cx, y + r, v);
                else fillv(x + cx * scale, y + r * scale, scale, scale, v);
            }
    return adv * scale;
}

int Gfx::textW(const Font &f, const char *s, int scale) {
    int w = 0;
    while (s && *s) {
        uint32_t cp = utf8Next(s);
        const uint8_t *g = glyph(f, cp);
        if (!g) g = glyph(f, '?');
        if (g) w += g[0] * scale;
    }
    return w;
}

int Gfx::text(const Font &f, const char *s, int x, int y, uint16_t c, Align a, int maxw, int scale) {
    if (!s) return 0;
    int w = textW(f, s, scale);
    bool cut = maxw > 0 && w > maxw;
    int dotsW = cut ? textW(f, "..", scale) : 0;
    int drawW = cut ? maxw : w;
    if (a == AL_C) x -= drawW / 2;
    else if (a == AL_R) x -= drawW;
    int cx = x;
    uint16_t v = s_.ink(c);
    while (*s) {
        const char *before = s;
        uint32_t cp = utf8Next(s);
        if (cut) {
            const uint8_t *g = glyph(f, cp);
            int adv = g ? g[0] * scale : 0;
            if (cx - x + adv > maxw - dotsW) {
                cx += glyphAt(f, '.', cx, y, v, scale);
                cx += glyphAt(f, '.', cx, y, v, scale);
                break;
            }
        }
        (void)before;
        cx += glyphAt(f, cp, cx, y, v, scale);
    }
    return cx - x;
}

}  // namespace fy
