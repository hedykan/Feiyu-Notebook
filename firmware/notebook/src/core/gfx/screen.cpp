#include "screen.h"

#include <string.h>

#include "../hal/hal.h"

namespace fy {

bool Screen::begin(bool indexed) {
    if (ready()) return false;
    // indexed: the pixels, the table, a row for the panel, the lookup and its bits (each part's
    // size a multiple of 8: the block is 8-byte aligned and so is every part)
    uint32_t px = (uint32_t)W * H, tbl = COLOURS * 2, rowB = W * 2, occB = SLOTS / 8;
    uint32_t n = indexed ? px + tbl + rowB + SLOTS + occB : RGB_BYTES;
    uint8_t *b = static_cast<uint8_t *>(hal::allocRegion(n));
    if (!b) return false;
    memset(b, 0, n);   // black, as the static frame was
    bytes_ = n;
    if (!indexed) {
        fb16_ = reinterpret_cast<uint16_t *>(b);
        return true;
    }
    fb8_ = b;
    pal_ = reinterpret_cast<uint16_t *>(b + px);
    row_ = reinterpret_cast<uint16_t *>(b + px + tbl);
    slot_ = b + px + tbl + rowB;
    occ_ = b + px + tbl + rowB + SLOTS;
    // index 0 is black: every pixel holds it now
    int s;
    find(0, s);
    insert(s, 0);
    taken_[0] = 1;
    live_ = peak_ = 1;
    return true;
}

void Screen::putRun(int i, int n, uint16_t v) {
    if (fb8_) memset(fb8_ + i, (uint8_t)v, (size_t)n);
    else
        for (uint16_t *p = fb16_ + i, *e = p + n; p < e; ++p) *p = v;
}

const uint16_t *Screen::row(int y, uint16_t *tmp) const {
    if (!fb8_) return fb16_ + y * W;
    const uint8_t *s = fb8_ + y * W;
    for (int x = 0; x < W; ++x) tmp[x] = pal_[s[x]];
    return tmp;
}

int Screen::find(uint16_t c, int &slot) const {
    int h = hash(c);
    while (occ_[h >> 3] & (1 << (h & 7))) {
        if (pal_[slot_[h]] == c) return slot_[h];
        h = (h + 1) & (SLOTS - 1);
    }
    slot = h;
    return -1;
}

void Screen::insert(int slot, uint8_t k) {
    slot_[slot] = k;
    occ_[slot >> 3] |= (uint8_t)(1 << (slot & 7));
}

uint8_t Screen::index(uint16_t c) {
    int s, k = find(c, s);
    if (k >= 0) return (uint8_t)k;
    if (live_ == COLOURS) {
        if (!sweep()) return nearest(c);
        find(c, s);   // the lookup was rebuilt
    }
    int w = 0;
    while (taken_[w] == 0xFFFFFFFFu) ++w;
    k = w * 32 + __builtin_ctz(~taken_[w]);
    taken_[w] |= 1u << (k & 31);
    pal_[k] = c;
    insert(s, (uint8_t)k);
    if (++live_ > peak_) peak_ = live_;
    return (uint8_t)k;
}

// Every index the frame holds stays; the others are freed and the lookup is built again. A sweep
// that frees less than a sixteenth is the last one until the frame has gone out: a screen of
// close to 256 colours would otherwise sweep at every new colour.
bool Screen::sweep() {
    if (sweptOut_) return false;
    uint32_t held[COLOURS / 32] = {};
    for (int i = 0; i < W * H; ++i) held[fb8_[i] >> 5] |= 1u << (fb8_[i] & 31);
    int live = 0;
    for (int w = 0; w < COLOURS / 32; ++w) live += __builtin_popcount(held[w]);
    int freed = live_ - live;
    if (freed < COLOURS / 16) sweptOut_ = true;
    if (freed <= 0) return false;
    memcpy(taken_, held, sizeof taken_);
    live_ = live;
    memset(occ_, 0, SLOTS / 8);
    for (int k = 0; k < COLOURS; ++k)
        if (taken_[k >> 5] & (1u << (k & 31))) {
            int s;
            find(pal_[k], s);
            insert(s, (uint8_t)k);
        }
    gen_++;
    sweeps_++;
    return true;
}

// 256 colours on the screen at once: the nearest of them (weighted like the eye, as /sys/screen does)
uint8_t Screen::nearest(uint16_t c) {
    misses_++;
    uint32_t h = hexOf(c);
    int r = (int)(h >> 16), g = (int)(h >> 8 & 255), b = (int)(h & 255), best = 0;
    long bestD = -1;
    for (int k = 0; k < COLOURS; ++k) {
        uint32_t p = hexOf(pal_[k]);
        long dr = r - (int)(p >> 16), dg = g - (int)(p >> 8 & 255), db = b - (int)(p & 255);
        long d = 2 * dr * dr + 4 * dg * dg + 3 * db * db;
        if (bestD < 0 || d < bestD) bestD = d, best = k;
    }
    return (uint8_t)best;
}

}  // namespace fy
