// The frame buffer (D144): one block taken at boot, before the memory regions are carved, and never
// freed (like the static array it replaced, it never fragments the heap). Two layouts, chosen at boot
// by the "low-memory screen" setting (kept in NVS: it is needed before the card is read):
//   RGB565   a colour a pixel, 240x135x2 = 64,800 bytes (the default)
//   indexed  a byte a pixel, 32,400 bytes, an index into a table of 256 RGB565 colours. A colour
//            gets an index the first time it is drawn; when all 256 are taken, the indices no
//            pixel holds any more are freed (a sweep of the frame) and taken again. Only when 256
//            colours are on the screen at once does a new one get the nearest colour there (a miss,
//            counted in /sys/status). The panel gets each changed row converted through the table.
// Everything that draws goes through ink() / put(); everything that reads gets RGB565 back
// (get(), row()), so pages, screenshots and digests never see the layout. docs/DESIGN-screen.md.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy {

// The screen's size now: 240x135 landscape, or 135x240 portrait (the notebook's portrait mode, D24:
// the same frame buffer, its rows read the other way). Changed only by setPortrait(), on the front
// task between frames; everything that lays out reads W and H as they are now.
constexpr int LONG = 240, SHORT = 135, PIXELS = LONG * SHORT;
inline int W = LONG, H = SHORT;
inline bool portrait() { return W < H; }

// Pixels are RGB565 stored byte-swapped (high byte first in memory), the order the panel takes
// and the order a 16-bit LGFX_Sprite keeps, so a sprite can draw into the same frame buffer
// (D23). Every colour goes through rgb(); nothing else needs to know the order.
constexpr uint16_t swap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
constexpr uint16_t rgb565(uint32_t hex) {
    return (uint16_t)((((hex >> 16) & 0xF8) << 8) | (((hex >> 8) & 0xFC) << 3) | ((hex & 0xFF) >> 3));
}
constexpr uint16_t rgb(uint32_t hex) { return swap16(rgb565(hex)); }
constexpr uint32_t hexOf(uint16_t px) {   // a frame pixel back to 0xRRGGBB (low bits replicated)
    uint16_t c = swap16(px);
    uint32_t r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    return ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

constexpr const char *SCREEN_KEY = "screen8";   // in NVS (hal::keepGet): indexed (1, the default since docs/11: half the bytes) or RGB565 (0) from the next boot

class Screen {
public:
    static constexpr int COLOURS = 256;
    static constexpr uint32_t RGB_BYTES = (uint32_t)PIXELS * 2;

    // once, at boot; false: the block could not be had (nothing can be drawn then)
    bool begin(bool indexed);
    bool ready() const { return fb16_ || fb8_; }
    bool indexed() const { return fb8_ != nullptr; }
    uint32_t bytes() const { return bytes_; }   // the whole block (indexed: with the table, its lookup and a row)
    uint32_t saved() const { return ready() && fb8_ ? RGB_BYTES - bytes_ : 0; }

    // The value stored for the colour c (RGB565 as rgb() makes it): c itself, or its index.
    // An index must reach the frame before the next ink() call, or be asked for again once gen()
    // has changed: a sweep frees the indices the frame does not hold.
    uint16_t ink(uint16_t c) { return fb8_ ? index(c) : c; }
    void put(int i, uint16_t v) {
        if (fb8_) fb8_[i] = (uint8_t)v;
        else fb16_[i] = v;
    }
    void putRun(int i, int n, uint16_t v);   // n pixels from i
    uint16_t raw(int i) const { return fb8_ ? fb8_[i] : fb16_[i]; }   // the stored value
    uint16_t colourOf(uint16_t v) const { return fb8_ ? pal_[v & 255] : v; }   // a stored value's colour
    uint16_t get(int i) const { return fb8_ ? pal_[fb8_[i]] : fb16_[i]; }     // RGB565 (rgb() order)
    uint16_t get(int x, int y) const { return get(y * W + x); }
    // a row as RGB565: the frame's own row, or converted into tmp (W pixels)
    const uint16_t *row(int y, uint16_t *tmp) const;
    void clear(uint16_t c) { putRun(0, W * H, ink(c)); }
    uint16_t *rowBuffer() { return row_; }   // indexed: one row's room, in DMA-capable RAM (the panel's)
    uint8_t *indices() { return fb8_; }      // indexed only (LGFX draws into it)
    uint16_t *rgb565s() { return fb16_; }    // RGB565 only

    uint32_t gen() const { return gen_; }   // changes when indices were freed
    void frameDone() { sweptOut_ = false; }   // a frame went out: a full table may be swept again

    struct Stats {
        int live, peak;           // indices taken now, the most at once
        uint32_t sweeps, misses;  // sweeps that freed some; colours that got the nearest one
    };
    Stats stats() const { return {live_, peak_, sweeps_, misses_}; }

private:
    static constexpr int SLOTS = 512;   // the colour -> index lookup, at most half full
    uint16_t *fb16_ = nullptr;
    uint8_t *fb8_ = nullptr;
    uint16_t *pal_ = nullptr;   // COLOURS
    uint8_t *slot_ = nullptr;   // SLOTS indices, open addressing
    uint8_t *occ_ = nullptr;    // SLOTS bits: the slot holds one
    uint16_t *row_ = nullptr;   // W
    uint32_t taken_[COLOURS / 32] = {};
    uint32_t bytes_ = 0, gen_ = 0, sweeps_ = 0, misses_ = 0;
    int live_ = 0, peak_ = 0;
    bool sweptOut_ = false;   // a sweep freed too little: none again until the frame is out

    uint8_t index(uint16_t c);
    int find(uint16_t c, int &slot) const;   // the index, or -1 and the empty slot it would go in
    void insert(int slot, uint8_t k);
    bool sweep();
    uint8_t nearest(uint16_t c);
    static int hash(uint16_t c) { return (int)(((uint32_t)c * 40503u) >> 7) & (SLOTS - 1); }
};

}  // namespace fy
