// The generated /sys files (FOUNDATION 2.1, D12). Each runs on the front task between frames, so
// it reads one consistent state; the file tree brings calls from other tasks here.
//
// /sys/page            the nodes of every page on screen (App::writePage)
// /sys/screen[?scale=N&x=X&y=Y&w=W&h=H] the frame (or an area of it) as text, N x N pixels per
//                      character (1..16, default 4): a header
//                      line, a legend line, then one line per row of cells. Each cell is the colour
//                      most of its pixels are nearest to, among the 16 theme colours of the legend
//                      (one hex digit each). Lossy for anything drawn outside the theme (M5 adds a
//                      lossless palette mode for cartridges).
// /sys/status          version, language, run state, battery, card, settings, radio, the frame
//                      buffer (D144), then the memory regions exactly as the "mem" command prints them
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../agent/agent.h"
#include "../fs/card.h"
#include "../fs/config.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../look/look.h"
#include "../mem/mem.h"
#include "../net/cartnet.h"
#include "../run/run.h"
#include "../ui/i18n.h"
#include "../ui/theme.h"
#include "../version.h"
#include "app.h"

namespace fy {

namespace {

bool genPage(fs::TextOut &out, const char *query, char *why, int cap) {
    if (*query) {
        snprintf(why, cap, "/sys/page takes no parameters");
        return false;
    }
    app().writePage(out);
    return true;
}

struct Swatch {
    const char *name;
    uint16_t Theme::*c;
};
const Swatch LEGEND[16] = {
    {"bg", &Theme::bg},     {"bg2", &Theme::bg2},   {"bg3", &Theme::bg3},   {"line", &Theme::line},
    {"line2", &Theme::line2}, {"dim", &Theme::dim}, {"text", &Theme::text}, {"hi", &Theme::hi},
    {"acc", &Theme::acc},   {"accD", &Theme::accD}, {"accL", &Theme::accL}, {"sec", &Theme::sec},
    {"secD", &Theme::secD}, {"ok", &Theme::ok},     {"warn", &Theme::warn}, {"err", &Theme::err},
};

// "scale=N&x=X&y=Y&w=W&h=H&mode=auto|nearest|palette|rgb", every part optional and in any order
enum class Mode : uint8_t { Auto, Nearest, Palette, Rgb };
bool screenQuery(const char *q, int &scale, int &x, int &y, int &w, int &h, Mode &mode) {
    while (*q) {
        char key[8];
        int k = 0;
        while (*q && *q != '=' && k < 7) key[k++] = *q++;
        key[k] = 0;
        if (*q++ != '=') return false;
        if (!strcmp(key, "mode")) {
            const char *e = strchr(q, '&');
            size_t n = e ? (size_t)(e - q) : strlen(q);
            if (n == 4 && !strncmp(q, "auto", 4)) mode = Mode::Auto;
            else if (n == 7 && !strncmp(q, "nearest", 7)) mode = Mode::Nearest;
            else if (n == 7 && !strncmp(q, "palette", 7)) mode = Mode::Palette;
            else if (n == 3 && !strncmp(q, "rgb", 3)) mode = Mode::Rgb;
            else return false;
            q += n + (e ? 1 : 0);
            continue;
        }
        char *end;
        long v = strtol(q, &end, 10);
        if (end == q || (*end && *end != '&')) return false;
        q = *end ? end + 1 : end;
        if (!strcmp(key, "scale")) scale = (int)v;
        else if (!strcmp(key, "x")) x = (int)v;
        else if (!strcmp(key, "y")) y = (int)v;
        else if (!strcmp(key, "w")) w = (int)v;
        else if (!strcmp(key, "h")) h = (int)v;
        else return false;
    }
    return scale >= 1 && scale <= 16 && x >= 0 && y >= 0 && x < W && y < H && w >= 1 && h >= 1;
}

bool genScreen(fs::TextOut &out, const char *query, char *why, int cap) {
    int scale = 4, x0 = 0, y0 = 0, w = W, h = H;
    Mode mode = Mode::Auto;
    if (!screenQuery(query, scale, x0, y0, w, h, mode)) {
        snprintf(why, cap,
                 "/sys/screen?scale=N&x=X&y=Y&w=W&h=H&mode=auto|nearest|palette|rgb (each optional; N 1-16; the area inside 240x135)");
        return false;
    }
    int npal = 0;
    const uint16_t *pal = run::screenPalette(npal);
    if (mode == Mode::Palette && !pal) {
        snprintf(why, cap, "mode=palette needs a running cartridge of the pixel kit");
        return false;
    }
    if (mode == Mode::Auto) mode = pal ? Mode::Palette : Mode::Nearest;
    if (x0 + w > W) w = W - x0;
    if (y0 + h > H) h = H - y0;
    App &a = app();
    a.fresh();
    const Screen &fb = a.screen();
    if (mode == Mode::Rgb) {
        // lossless for anything on screen (the seabed, the mascot): each cell is its top-left pixel
        // as 4 hex digits of RGB565 - 960 characters a row at scale 1 (screenshots)
        int cols = (w + scale - 1) / scale, rows = (h + scale - 1) / scale;
        out.fmt("screen w=%d h=%d scale=%d cols=%d rows=%d mode=rgb", W, H, scale, cols, rows);
        if (x0 || y0 || w != W || h != H) out.fmt(" area=%d,%d,%dx%d", x0, y0, w, h);
        out.str("\n");
        static const char HEX[] = "0123456789abcdef";
        char row[4 * W + 2];
        for (int cy = 0; cy < rows; ++cy) {
            int k = 0;
            for (int cx = 0; cx < cols; ++cx) {
                uint16_t c = swap16(fb.get(x0 + cx * scale, y0 + cy * scale));
                row[k++] = HEX[c >> 12], row[k++] = HEX[(c >> 8) & 15], row[k++] = HEX[(c >> 4) & 15], row[k++] = HEX[c & 15];
            }
            row[k++] = '\n';
            out.write(row, (size_t)k);
        }
        return true;
    }
    if (mode == Mode::Palette) {
        // lossless: every cell is the palette index most of its pixels have; '?' (or '??') for a
        // colour that is not in the palette
        int digits = npal <= 16 ? 1 : 2;
        int cols = (w + scale - 1) / scale, rows = (h + scale - 1) / scale;
        out.fmt("screen w=%d h=%d scale=%d cols=%d rows=%d mode=palette colors=%d", W, H, scale, cols, rows, npal);
        if (x0 || y0 || w != W || h != H) out.fmt(" area=%d,%d,%dx%d", x0, y0, w, h);
        out.str("\npalette");
        for (int i = 0; i < npal; ++i) out.fmt(" %x=%06x", i, (unsigned)hexOf(pal[i]));
        out.str("\n");
        char row[2 * W + 2];
        static const char HEX[] = "0123456789abcdef";
        for (int cy = 0; cy < rows; ++cy) {
            int k = 0;
            for (int cx = 0; cx < cols; ++cx) {
                int best = -1, bestN = 0;
                auto indexOf = [&](uint16_t px) {
                    for (int i = 0; i < npal; ++i)
                        if (pal[i] == px) return i;
                    return 256;
                };
                if (scale == 1) best = indexOf(fb.get(x0 + cx, y0 + cy));
                // the majority index of the cell
                int counts[257];
                if (scale > 1) memset(counts, 0, sizeof counts);
                for (int y = y0 + cy * scale; scale > 1 && y < y0 + (cy + 1) * scale && y < y0 + h; ++y)
                    for (int x = x0 + cx * scale; x < x0 + (cx + 1) * scale && x < x0 + w; ++x) {
                        int idx = indexOf(fb.get(x, y));
                        if (++counts[idx] > bestN) bestN = counts[idx], best = idx;
                    }
                if (best == 256 || best < 0) {
                    row[k++] = '?';
                    if (digits == 2) row[k++] = '?';
                } else if (digits == 1) row[k++] = HEX[best];
                else row[k++] = HEX[best >> 4], row[k++] = HEX[best & 15];
            }
            row[k++] = '\n';
            out.write(row, (size_t)k);
        }
        return true;
    }
    int pr[16], pg[16], pb[16];
    for (int i = 0; i < 16; ++i) {
        uint32_t h = hexOf(T.*(LEGEND[i].c));
        pr[i] = (int)(h >> 16), pg[i] = (int)(h >> 8 & 255), pb[i] = (int)(h & 255);
    }
    int cols = (w + scale - 1) / scale, rows = (h + scale - 1) / scale;
    out.fmt("screen w=%d h=%d scale=%d cols=%d rows=%d mode=nearest", W, H, scale, cols, rows);
    if (x0 || y0 || w != W || h != H) out.fmt(" area=%d,%d,%dx%d", x0, y0, w, h);
    out.str("\n");
    out.str("legend");
    for (int i = 0; i < 16; ++i) out.fmt(" %x=%s:%06x", i, LEGEND[i].name, (unsigned)hexOf(T.*(LEGEND[i].c)));
    out.str("\n");
    uint16_t lastPx = 0;
    int lastIdx = -1;
    auto nearest = [&](uint16_t px) {
        if (lastIdx >= 0 && px == lastPx) return lastIdx;
        uint32_t h = hexOf(px);
        int r = (int)(h >> 16), g = (int)(h >> 8 & 255), b = (int)(h & 255), best = 0;
        long bestD = -1;
        for (int i = 0; i < 16; ++i) {
            long dr = r - pr[i], dg = g - pg[i], db = b - pb[i];
            long d = 2 * dr * dr + 4 * dg * dg + 3 * db * db;
            if (bestD < 0 || d < bestD) bestD = d, best = i;
        }
        lastPx = px, lastIdx = best;
        return best;
    };
    char row[W + 2];
    for (int cy = 0; cy < rows; ++cy) {
        for (int cx = 0; cx < cols; ++cx) {
            uint16_t count[16] = {0};
            for (int y = y0 + cy * scale; y < y0 + (cy + 1) * scale && y < y0 + h; ++y)
                for (int x = x0 + cx * scale; x < x0 + (cx + 1) * scale && x < x0 + w; ++x) count[nearest(fb.get(x, y))]++;
            int best = 0;
            for (int i = 1; i < 16; ++i)
                if (count[i] > count[best]) best = i;
            row[cx] = "0123456789abcdef"[best];
        }
        row[cols] = '\n';
        out.write(row, (size_t)cols + 1);
    }
    return true;
}

void memLine(const char *l, void *o) {
    fs::TextOut &out = *static_cast<fs::TextOut *>(o);
    out.str(l);
    out.str("\n");
}

bool genStatus(fs::TextOut &out, const char *query, char *why, int cap) {
    if (*query) {
        snprintf(why, cap, "/sys/status takes no parameters");
        return false;
    }
    App &a = app();
    out.str("version " FY_VERSION "\n");
    out.fmt("lang %s\n", langCode());
    out.str("run ");
    out.str(a.exclusive() ? "exclusive" : "system");
    out.str(" route=");
    out.str(a.route());
    out.str(" base=");
    out.str(a.baseRoute());
    out.str("\n");
    out.fmt("battery %d charging=%s\n", a.status.battery, a.status.charging ? "yes" : "no");
    out.fmt("card %s bytes=%llu kept=%s\n", card::stateName(card::state()), (unsigned long long)card::bytes(),
            hal::keepGet("sdoff", 0) ? "off" : "on");
    out.fmt("config %s%s\n", config::state() == config::State::Ready ? "ready" : "loading", config::dirty() ? " unsaved" : "");
    out.fmt("radio %s wifi=%s\n", hal::radioOn() ? "on" : "off", a.status.wifi ? "connected" : "no");
    out.fmt("logs dropped=%u\n", (unsigned)logs::dropped());
    char cart[220];
    run::statusLine(cart, sizeof cart);
    out.str(cart);
    out.str("\n");
    agent::statusLine(cart, sizeof cart);
    out.str(cart);
    out.str("\n");
    out.fmt("screen %s sleep=%ums frames=%u full=%s\n", a.dark ? "off" : "on", (unsigned)config::sleepMs(), (unsigned)a.framesDrawn,
            fullscreen() ? "on" : "off");
    {   // the frame buffer as this boot has it, and what the setting makes it at the next (D144)
        Screen &fb = a.screen();
        const char *next = hal::keepGet(SCREEN_KEY, 0) ? "indexed" : "rgb565";
        if (fb.indexed()) {
            Screen::Stats st = fb.stats();
            out.fmt("framebuf mode=indexed bytes=%u saved=%u colours=%d/%d peak=%d sweeps=%u misses=%u next=%s\n", (unsigned)fb.bytes(),
                    (unsigned)fb.saved(), st.live, Screen::COLOURS, st.peak, (unsigned)st.sweeps, (unsigned)st.misses, next);
        } else
            out.fmt("framebuf mode=rgb565 bytes=%u saved=0 next=%s\n", (unsigned)fb.bytes(), next);
    }
    out.fmt("keys shakes=%u\n", (unsigned)a.shakes);   // refusals so far (the key walk)
    cartnet::statusLine(cart, sizeof cart);   // a net cartridge's use today (D141)
    out.str(cart);
    out.str("\n");
    look::statusLine(cart, sizeof cart);   // looks today (D145)
    out.str(cart);
    out.str("\n");
    mem::dump(memLine, &out);
    return true;
}

}  // namespace

void registerSysFiles() {
    fs::registerSys("page", genPage,
                    "当前页面与其上浮层的节点树，每行一个 JSON；第一行是路由、语言、运行态与层数，大块内容只给引用和大小");
    fs::registerSys("screen", genScreen,
                    "当前画面的文本网格：?scale=N（1–16，默认 4）每格 N×N 像素；&x=&y=&w=&h= 只看一块区域；mode=palette 在像素卡带运行时按调色板编号逐格输出（无损，auto 时自动选），否则取 16 个主题色中最接近的（有损）");
    fs::registerSys("status", genStatus, "版本、语言、运行态、电量、卡、设置、射频、日志、屏幕缓冲（模式、字节、省下多少），以及与 mem 相同的内存分区各行");
}

}  // namespace fy
