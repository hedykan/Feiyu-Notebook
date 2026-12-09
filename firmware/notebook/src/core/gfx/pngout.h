// PNG made a few bytes at a time (D145, look): the screen's frame onto the card, and from there to a
// vision model, without the picture ever held in memory. Deflate's stored blocks (no compression):
// the size is known before the first byte (a request's Content-Length), and the same rows give the
// same bytes every time (a request sent again on a retry).
//
//   Out         the PNG of rows asked for one at a time (8-bit palette or 8-bit RGB), next() fills
//               a buffer; holds one row
//   FrameImage  the frame buffer's rows: up to 256 colours a palette PNG, otherwise RGB
//   FileImage   a PNG Out wrote (one IDAT of stored blocks) read back a row at a time from wherever
//               its bytes are (the card), optionally scaled up by whole pixels
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy {
class Screen;
}

namespace fy::png {

// out gets row y (w * 1 bytes of palette indices, or w * 3 bytes r g b); false: it could not be had
using RowFn = bool (*)(void *ctx, int y, uint8_t *out);

class Out {
public:
    ~Out() { end(); }
    // pal: npal colours as r g b (palette only; kept by the caller until end). false: no memory for a row
    bool begin(int w, int h, bool palette, const uint8_t *pal, int npal, RowFn fn, void *ctx);
    void end();
    void restart();                  // from the first byte again
    uint32_t size() const { return sizeOf(w_, h_, palette_, npal_); }
    static uint32_t sizeOf(int w, int h, bool palette, int npal);
    int next(uint8_t *buf, int cap);   // bytes written; 0 at the end; -1 when a row could not be had
    uint32_t done() const { return out_; }   // bytes given so far

private:
    enum St : uint8_t { START, IHDR, PLTE_HEAD, PLTE, PLTE_CRC, IDAT_HEAD, ZHEAD, DATA, ADLER, IDAT_CRC, IEND, END };
    int w_ = 0, h_ = 0, npal_ = 0;
    bool palette_ = true;
    const uint8_t *pal_ = nullptr;
    RowFn fn_ = nullptr;
    void *ctx_ = nullptr;
    uint8_t *row_ = nullptr;   // filter byte + a row
    uint32_t rowLen_ = 0, raw_ = 0;
    St st_ = START;
    uint8_t tmp_[32];
    const uint8_t *span_ = nullptr;
    uint32_t spanN_ = 0;
    bool spanCrc_ = false, spanRow_ = false;
    uint32_t crc_ = 0, a1_ = 1, a2_ = 0;
    uint32_t rawAt_ = 0, rowAt_ = 0, blockLeft_ = 0, out_ = 0;
    int y_ = 0;
    bool failed_ = false;
    bool advance();
    void set(const uint8_t *p, uint32_t n, bool crc) { span_ = p, spanN_ = n, spanCrc_ = crc, spanRow_ = false; }
};

uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n);   // running: start with 0xFFFFFFFF, finish with ~

// The frame (any task while nothing draws into it, App::hold): scan() counts its colours; up to 256
// it is a palette image (pal / n), more an RGB one. row() is an Out's RowFn (ctx: the FrameImage).
// About 2.3 KB: on the heap, not a task's stack.
struct FrameImage {
    const Screen *s = nullptr;
    bool palette = false;
    int n = 0;                 // colours in the palette
    uint8_t pal[256 * 3];
    void scan(const Screen &screen);
    static bool row(void *ctx, int y, uint8_t *out);

private:
    static constexpr int SLOTS = 512;
    uint16_t key_[SLOTS];
    uint8_t idx_[SLOTS];
    uint8_t used_[SLOTS / 8];
    int find(uint16_t c) const;   // the slot holding c, or the empty one it would go in
};

// A PNG written by Out read back (D145: the 1x capture on the card sent at 2x). read(ctx, off, buf, n):
// n bytes at off, the count read (< n: an error). open() checks the layout Out writes and that the
// file is exactly as long as it should be; row() is an Out's RowFn for the image scale times larger.
struct FileImage {
    using ReadFn = int (*)(void *ctx, uint32_t off, uint8_t *buf, int n);
    ReadFn read = nullptr;
    void *ctx = nullptr;
    int w = 0, h = 0, n = 0, scale = 1;
    bool palette = false;
    uint8_t pal[256 * 3];
    bool open(ReadFn fn, void *c, uint32_t fileBytes, char *why, int cap);
    bool begin(int scaleBy);     // the source row's buffer (w * 3 at most); false: no memory
    void end();
    ~FileImage() { end(); }
    int outW() const { return w * scale; }
    int outH() const { return h * scale; }
    static bool row(void *ctx, int y, uint8_t *out);

private:
    uint8_t *src_ = nullptr;
    int srcY_ = -1;
    uint32_t data_ = 0;   // where the deflate stream's first block header is
    bool raw(uint32_t at, uint8_t *buf, uint32_t n);
};

}  // namespace fy::png
