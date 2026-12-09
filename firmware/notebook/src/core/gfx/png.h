// PNG pictures onto a palette (D27 import, M7 pix): a PNG held in memory becomes one byte per pixel,
// the index of the nearest palette colour in L*a*b* (what the eye sees: a dark green lands on a
// green, not on black), or `clear` where the pixel is transparent (alpha < 128).
//
// Accepted: 8-bit RGB / RGBA / grey / grey+alpha, palette images of 1-8 bits (with tRNS), not
// interlaced, up to MAX x MAX. While it runs it takes the inflate state (~11 KB on the device) and
// the raw scanlines (h * (1 + w * bytes per pixel)) from the heap, and gives them back.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::png {

constexpr int MAX = 64;

struct Palette {
    const uint32_t *rgb;   // 0xRRGGBB
    int n;
    int first = 1;         // the first index a pixel may map to (0: the transparent key)
    int clear = 0;         // what a transparent pixel becomes
};

struct Image {
    int w = 0, h = 0;
};

// out: at least w * h bytes (cap); row after row
bool toPalette(const uint8_t *png, size_t n, const Palette &pal, uint8_t *out, size_t cap, Image &im, char *why, int whyCap);

// the size alone (from the IHDR chunk); false when it is not a PNG
bool size(const uint8_t *png, size_t n, Image &im);

// a 1-pixel-high RGB PNG of the colours (a palette strip to hand a generator: "use these colours"),
// stored without compression; the bytes written, or 0 when cap is too small (n * 3 + 70 is enough)
size_t strip(const uint32_t *rgb, int n, uint8_t *out, size_t cap);
// a w x h RGBA PNG (px: 4 bytes a pixel, row after row), stored without compression in one block
// (up to about 127 x 127; a style reference for a generator, D107); the bytes written, or 0 when
// it is too big or cap is too small (rgbaBytes says how many it takes)
size_t rgba(const uint8_t *px, int w, int h, uint8_t *out, size_t cap);
size_t rgbaBytes(int w, int h);

}  // namespace fy::png
