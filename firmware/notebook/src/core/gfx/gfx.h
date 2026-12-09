// Raster core: drawing on the frame (screen.h: RGB565 or indexed), clipping, flat shapes, Bayer
// dithering, bitmap text. Colours are RGB565 as rgb() makes them, whichever the frame keeps.
#pragma once
#include <stdint.h>

#include "font.h"
#include "screen.h"

namespace fy {

enum Align : uint8_t { AL_L, AL_C, AL_R };

// a picture of one byte per pixel into its own palette (0xRRGGBB); for a keyed one index 0 is transparent
struct Image8 {
    uint16_t w, h;
    uint8_t ncol;
    const uint32_t *pal;
    const uint8_t *px;
};

class Gfx {
public:
    explicit Gfx(Screen &s) : s_(s) {}
    Screen &screen() { return s_; }

    // the region bounds every clip (a wipe transition draws two pages side by side)
    void region(int x0, int x1) { rx0_ = x0, rx1_ = x1, noClip(); }
    void clip(int x, int y, int w, int h);
    void noClip() { cx0_ = rx0_, cy0_ = 0, cx1_ = rx1_, cy1_ = H; }

    // dissolve: write only where bayer(x, y) < mask (16 = everything); ox/oy shift all drawing (shake)
    uint8_t mask = 16;
    int ox = 0, oy = 0;

    void px(int x, int y, uint16_t c);
    void fill(int x, int y, int w, int h, uint16_t c);
    void clear(uint16_t c) { fill(0, 0, W, H, c); }
    void hline(int x, int y, int w, uint16_t c) { fill(x, y, w, 1, c); }
    void vline(int x, int y, int h, uint16_t c) { fill(x, y, 1, h, c); }
    void rect(int x, int y, int w, int h, uint16_t c);
    // rounded box, corner radius 0..6 px; filled or outline only
    void rrect(int x, int y, int w, int h, uint16_t c, int r = 1, bool filled = true);
    // 4x4 Bayer dither: level 0..16 = how many of 16 pixels get c
    void dfill(int x, int y, int w, int h, uint16_t c, int level);
    void checker(int x, int y, int w, int h, uint16_t c, int phase = 0);
    void line(int x0, int y0, int x1, int y1, uint16_t c);
    // a picture at (x, y); keyed: index 0 is not drawn
    void image8(const Image8 &im, int x, int y, bool keyed, bool flip = false);   // flip: mirrored left to right
    // the pixels already there pulled toward c by a/16 (a real blend, not a dither): the glass bars
    // over the seabed, a dimmed card, the scrim under an overlay
    void tint(int x, int y, int w, int h, uint16_t c, int a);

    // UTF-8 text; returns the width drawn. maxw > 0 cuts the text (with "..") to fit.
    int text(const Font &f, const char *s, int x, int y, uint16_t c, Align a = AL_L, int maxw = 0, int scale = 1);
    static int textW(const Font &f, const char *s, int scale = 1);

private:
    Screen &s_;
    int rx0_ = 0, rx1_ = W;
    int cx0_ = 0, cy0_ = 0, cx1_ = W, cy1_ = H;
    // v: a value ink() gave (the colour resolved once a shape, not once a pixel)
    void pxv(int x, int y, uint16_t v);
    void fillv(int x, int y, int w, int h, uint16_t v);
    int glyphAt(const Font &f, uint32_t cp, int x, int y, uint16_t v, int scale);
};

int bayer(int x, int y);

}  // namespace fy
