// Streaming PNG (pngout.h, D145).
#include "pngout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "screen.h"

namespace fy::png {

namespace {

constexpr uint32_t BLOCK = 65535;   // a stored deflate block's largest
const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
const uint8_t IEND_CHUNK[12] = {0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};

void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

uint32_t rawOf(int w, int h, bool palette) { return (uint32_t)h * (1 + (uint32_t)w * (palette ? 1 : 3)); }
uint32_t zlenOf(uint32_t raw) { return 2 + 5 * ((raw + BLOCK - 1) / BLOCK) + raw + 4; }

}  // namespace

uint32_t crc32(uint32_t crc, const uint8_t *p, size_t n) {
    static const uint32_t T[16] = {0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
                                   0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C, 0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C};
    for (size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        crc = (crc >> 4) ^ T[crc & 15];
        crc = (crc >> 4) ^ T[crc & 15];
    }
    return crc;
}

// ---------------------------------------------------------------- Out

uint32_t Out::sizeOf(int w, int h, bool palette, int npal) {
    return 8 + 25 + (palette ? 12 + 3 * (uint32_t)npal : 0) + 12 + zlenOf(rawOf(w, h, palette)) + 12;
}

bool Out::begin(int w, int h, bool palette, const uint8_t *pal, int npal, RowFn fn, void *ctx) {
    end();
    w_ = w, h_ = h, palette_ = palette, pal_ = pal, npal_ = palette ? npal : 0, fn_ = fn, ctx_ = ctx;
    rowLen_ = 1 + (uint32_t)w * (palette ? 1 : 3);
    raw_ = rawOf(w, h, palette);
    row_ = static_cast<uint8_t *>(malloc(rowLen_));
    restart();
    return row_ != nullptr;
}

void Out::end() {
    free(row_);
    row_ = nullptr;
}

void Out::restart() {
    st_ = START, span_ = nullptr, spanN_ = 0, spanCrc_ = spanRow_ = false;
    crc_ = 0, a1_ = 1, a2_ = 0, rawAt_ = 0, rowAt_ = rowLen_, blockLeft_ = 0, out_ = 0, y_ = 0, failed_ = false;
}

// the next span of bytes; false at the end (or when a row could not be had: failed_)
bool Out::advance() {
    switch (st_) {
    case START:
        set(SIG, 8, false), st_ = IHDR;
        return true;
    case IHDR:
        put32(tmp_, 13), memcpy(tmp_ + 4, "IHDR", 4), put32(tmp_ + 8, (uint32_t)w_), put32(tmp_ + 12, (uint32_t)h_);
        tmp_[16] = 8, tmp_[17] = palette_ ? 3 : 2, tmp_[18] = tmp_[19] = tmp_[20] = 0;   // 8 bits; deflate, filter 0, no interlace
        put32(tmp_ + 21, ~crc32(0xFFFFFFFFu, tmp_ + 4, 17));
        set(tmp_, 25, false), st_ = palette_ ? PLTE_HEAD : IDAT_HEAD;
        return true;
    case PLTE_HEAD:
        put32(tmp_, 3 * (uint32_t)npal_), memcpy(tmp_ + 4, "PLTE", 4);
        crc_ = crc32(0xFFFFFFFFu, tmp_ + 4, 4);
        set(tmp_, 8, false), st_ = PLTE;
        return true;
    case PLTE:
        set(pal_, 3 * (uint32_t)npal_, true), st_ = PLTE_CRC;
        return true;
    case PLTE_CRC:
        put32(tmp_, ~crc_);
        set(tmp_, 4, false), st_ = IDAT_HEAD;
        return true;
    case IDAT_HEAD:
        put32(tmp_, zlenOf(raw_)), memcpy(tmp_ + 4, "IDAT", 4);
        crc_ = crc32(0xFFFFFFFFu, tmp_ + 4, 4);
        set(tmp_, 8, false), st_ = ZHEAD;
        return true;
    case ZHEAD:
        tmp_[0] = 0x78, tmp_[1] = 0x01;   // deflate, 32 KB window, no dictionary, check bits
        set(tmp_, 2, true), st_ = DATA;
        return true;
    case DATA:
        if (rawAt_ == raw_) {
            st_ = ADLER;
            return advance();
        }
        if (!blockLeft_) {   // a stored block's header: final bit, length, its complement
            uint32_t n = raw_ - rawAt_ < BLOCK ? raw_ - rawAt_ : BLOCK;
            tmp_[0] = rawAt_ + n == raw_ ? 1 : 0;
            tmp_[1] = (uint8_t)n, tmp_[2] = (uint8_t)(n >> 8), tmp_[3] = (uint8_t)~n, tmp_[4] = (uint8_t)(~n >> 8);
            blockLeft_ = n;
            set(tmp_, 5, true);
            return true;
        }
        if (rowAt_ == rowLen_) {   // the next row: filter 0 (none), then its bytes
            row_[0] = 0;
            if (!fn_(ctx_, y_, row_ + 1)) {
                failed_ = true;
                return false;
            }
            y_++, rowAt_ = 0;
        }
        set(row_ + rowAt_, rowLen_ - rowAt_ < blockLeft_ ? rowLen_ - rowAt_ : blockLeft_, true);
        spanRow_ = true;
        return true;
    case ADLER:
        put32(tmp_, a2_ << 16 | a1_);
        set(tmp_, 4, true), st_ = IDAT_CRC;
        return true;
    case IDAT_CRC:
        put32(tmp_, ~crc_);
        set(tmp_, 4, false), st_ = IEND;
        return true;
    case IEND:
        set(IEND_CHUNK, 12, false), st_ = END;
        return true;
    case END: return false;
    }
    return false;
}

int Out::next(uint8_t *buf, int cap) {
    if (!row_) return -1;
    int k = 0;
    while (k < cap) {
        if (!spanN_) {
            if (!advance()) {
                if (failed_) return -1;
                break;
            }
            continue;
        }
        uint32_t m = spanN_ < (uint32_t)(cap - k) ? spanN_ : (uint32_t)(cap - k);
        memcpy(buf + k, span_, m);
        if (spanCrc_) crc_ = crc32(crc_, span_, m);
        if (spanRow_) {
            for (uint32_t i = 0; i < m; ++i) {
                a1_ += span_[i];
                if (a1_ >= 65521) a1_ -= 65521;
                a2_ += a1_;
                if (a2_ >= 65521) a2_ -= 65521;
            }
            rowAt_ += m, rawAt_ += m, blockLeft_ -= m;
        }
        span_ += m, spanN_ -= m, k += (int)m;
    }
    out_ += (uint32_t)k;
    return k;
}

// ---------------------------------------------------------------- FrameImage

int FrameImage::find(uint16_t c) const {
    int i = (int)(((uint32_t)c * 40503u) >> 7) & (SLOTS - 1);
    while ((used_[i >> 3] >> (i & 7)) & 1) {
        if (key_[i] == c) return i;
        i = (i + 1) & (SLOTS - 1);
    }
    return i;
}

void FrameImage::scan(const Screen &screen) {
    s = &screen;
    memset(used_, 0, sizeof used_);
    n = 0;
    palette = true;
    for (int i = 0; i < W * H && palette; ++i) {
        uint16_t c = screen.get(i);
        int k = find(c);
        if ((used_[k >> 3] >> (k & 7)) & 1) continue;
        if (n == 256) {   // more colours than a palette holds
            palette = false;
            break;
        }
        used_[k >> 3] |= (uint8_t)(1 << (k & 7));
        key_[k] = c, idx_[k] = (uint8_t)n;
        uint32_t hex = hexOf(c);
        pal[n * 3] = (uint8_t)(hex >> 16), pal[n * 3 + 1] = (uint8_t)(hex >> 8), pal[n * 3 + 2] = (uint8_t)hex;
        n++;
    }
    if (!palette) n = 0;
}

bool FrameImage::row(void *ctx, int y, uint8_t *out) {
    FrameImage &f = *static_cast<FrameImage *>(ctx);
    if (y < 0 || y >= H) return false;
    for (int x = 0; x < W; ++x) {
        uint16_t c = f.s->get(x, y);
        if (f.palette) {
            int k = f.find(c);
            if (!((f.used_[k >> 3] >> (k & 7)) & 1)) return false;   // a colour the scan did not see: the frame changed
            out[x] = f.idx_[k];
        } else {
            uint32_t hex = hexOf(c);
            out[x * 3] = (uint8_t)(hex >> 16), out[x * 3 + 1] = (uint8_t)(hex >> 8), out[x * 3 + 2] = (uint8_t)hex;
        }
    }
    return true;
}

// ---------------------------------------------------------------- FileImage

bool FileImage::open(ReadFn fn, void *c, uint32_t fileBytes, char *why, int cap) {
    read = fn, ctx = c;
    uint8_t h8[8 + 25 + 8];
    auto say = [&](const char *m) {
        snprintf(why, cap, "%s", m);
        return false;
    };
    if (read(ctx, 0, h8, (int)sizeof h8) != (int)sizeof h8) return say("cannot read its header");
    if (memcmp(h8, SIG, 8) || get32(h8 + 8) != 13 || memcmp(h8 + 12, "IHDR", 4)) return say("not a PNG");
    w = (int)get32(h8 + 16), h = (int)get32(h8 + 20);
    uint8_t depth = h8[24], type = h8[25];
    if (w < 1 || h < 1 || w > 4096 || h > 4096 || depth != 8 || (type != 2 && type != 3) || h8[26] || h8[27] || h8[28])
        return say("not a picture look made (8-bit palette or RGB)");
    palette = type == 3;
    uint32_t at = 33;
    n = 0;
    if (palette) {
        uint32_t len = get32(h8 + 33);
        if (memcmp(h8 + 37, "PLTE", 4) || len % 3 || len < 3 || len > 768) return say("its palette is not one look writes");
        n = (int)(len / 3);
        if (read(ctx, 41, pal, (int)len) != (int)len) return say("cannot read its palette");
        at = 41 + len + 4;
    }
    uint8_t idat[8];
    if (read(ctx, at, idat, 8) != 8 || memcmp(idat + 4, "IDAT", 4) || get32(idat) != zlenOf(rawOf(w, h, palette)))
        return say("its pixels are not one stored block stream");
    if (fileBytes != Out::sizeOf(w, h, palette, n)) return say("its size is not what its header says");
    data_ = at + 8 + 2;
    srcY_ = -1;
    return true;
}

bool FileImage::begin(int scaleBy) {
    end();
    scale = scaleBy < 1 ? 1 : scaleBy;
    src_ = static_cast<uint8_t *>(malloc((size_t)w * (palette ? 1 : 3)));
    srcY_ = -1;
    return src_ != nullptr;
}

void FileImage::end() {
    free(src_);
    src_ = nullptr;
}

// n raw (inflated) bytes from raw offset at: around the stored blocks' 5-byte headers
bool FileImage::raw(uint32_t at, uint8_t *buf, uint32_t n) {
    while (n) {
        uint32_t blockEnd = (at / BLOCK + 1) * BLOCK;
        uint32_t m = blockEnd - at < n ? blockEnd - at : n;
        uint32_t off = data_ + 5 * (at / BLOCK + 1) + at;
        if (read(ctx, off, buf, (int)m) != (int)m) return false;
        at += m, buf += m, n -= m;
    }
    return true;
}

bool FileImage::row(void *c, int y, uint8_t *out) {
    FileImage &f = *static_cast<FileImage *>(c);
    int bpp = f.palette ? 1 : 3;
    int sy = y / f.scale;
    if (!f.src_ || sy < 0 || sy >= f.h) return false;
    if (sy != f.srcY_) {
        uint32_t rowLen = 1 + (uint32_t)f.w * (uint32_t)bpp;
        uint8_t filter = 1;
        if (!f.raw((uint32_t)sy * rowLen, &filter, 1) || filter != 0) return false;
        if (!f.raw((uint32_t)sy * rowLen + 1, f.src_, rowLen - 1)) return false;
        f.srcY_ = sy;
    }
    for (int x = 0, ow = f.outW(); x < ow; ++x) memcpy(out + x * bpp, f.src_ + (x / f.scale) * bpp, (size_t)bpp);
    return true;
}

}  // namespace fy::png
