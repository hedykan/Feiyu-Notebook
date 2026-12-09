#include "kit.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../app/app.h"
#include "../hal/hal.h"
#include "../net/wifi.h"
#include "../voice/voice.h"
#include "art.h"
#include <lgfx/utility/lgfx_qrcode.h>

namespace fy {

// OCEAN (2026-11-20, the user: brighter, like the sea): deep-sea blue surfaces, sea-green accent,
// coral second accent - the scene colours of STYLE.md, around the seabed and 大肥鱼's blue hair
Theme T = {
    "OCEAN",
    rgb(0x0f2747), rgb(0x17365e), rgb(0x20497a),
    rgb(0x2f5f94), rgb(0x4d82c0),
    rgb(0x8fb4d8), rgb(0xe6f4ff), rgb(0xffffff),
    rgb(0x30e1b9), rgb(0x0eaf9b), rgb(0x8ff8e2), rgb(0x0b2a3a),
    rgb(0xff8a7a), rgb(0xc95a55),
    rgb(0x6dffb4), rgb(0xffcc55), rgb(0xff5a6a),
    rgb(0x0a1d36), rgb(0x12304f), rgb(0x1d4570),
    rgb(0xffffff),
};

int statusCluster(Gfx &g, int xr, int y, const hal::Status &st) {
    int x = xr - 11;
    if (st.battery >= 0) {
        bool low = st.battery <= 15;
        uint16_t bc = low ? T.err : T.dim;
        g.rect(x, y, 10, 6, bc);
        g.fill(x + 10, y + 2, 1, 2, bc);
        int fw = (8 * st.battery + 50) / 100;
        g.fill(x + 1, y + 1, fw, 4, low ? T.err : st.charging ? T.ok : T.text);
        char ps[8];
        snprintf(ps, sizeof ps, "%d%%", st.battery);
        int pw = Gfx::textW(FONT8, ps);
        x -= pw + 2;
        g.text(FONT8, ps, x, y, low ? T.err : T.dim);
    }
    wifi::State ws = wifi::state();   // connected; joining (blinking); failed (red); none saved: no icon
    bool blinkOff = ws == wifi::State::Connecting && (hal::ms() / 500) % 2;
    if (st.wifi || (ws == wifi::State::Connecting && !blinkOff) || ws == wifi::State::Failed) {
        x -= 10;
        uint16_t c = st.wifi ? T.text : ws == wifi::State::Failed ? T.err : T.dim;
        icon(g, IC_WIFI, x, y - 1, c, c);
    } else if (blinkOff)
        x -= 10;   // the place stays while it blinks
    return x;
}

namespace {
bool full = false;
uint32_t fullAt = 0;
}  // namespace
void setFullscreen(bool on, uint32_t now) { full = on, fullAt = on ? now : 0; }
bool fullscreen() { return full; }
bool fullscreenBadge(Gfx &g, uint32_t now) {
    if (!full || now - fullAt > 1000) return false;
    const char *t = tr("全屏", "FULL");
    int w = Gfx::textW(FONT8, t) + 8;
    g.rrect(W - w - 2, 2, w, 11, T.acc, RADIUS);
    g.text(FONT8, t, W - w + 2, 3, T.onAcc);
    return true;
}

void header(Gfx &g, uint8_t ic, const char *title, const char *crumb, const hal::Status &st, bool bg) {
    if (full) return;
    if (bg) g.fill(0, 0, W, HDR_H, T.bg);
    else glass(g, 0, HDR_H);   // over the seabed: the sea shows through
    int x = 4;
    if (ic == IC_FISH) {   // the console's own mark is 大肥鱼 herself (docs/MASCOT.md), her 10 px head
        mascotHead(g, Mood::Neutral, x - 1, 1, true);
        x += 11;
    } else if (ic != IC_NONE) {
        icon(g, ic, x, 2, T.acc, T.sec);
        x += 11;
    }
    x += g.text(FONT8, title, x, 3, T.text);
    int tabEnd = x + 3;
    if (crumb && *crumb) {
        x += 3;
        g.text(FONT8, "/", x, 3, T.line2);
        x += 6;
        g.text(FONT8, crumb, x, 3, bg ? T.dim : T.text, AL_L, 110);
    }
    if (bg) g.hline(0, HDR_H - 1, W, T.line);
    g.hline(2, HDR_H - 1, tabEnd - 2, T.acc);
    statusCluster(g, W - 3, 3, st);
}

int keycap(Gfx &g, const char *k, int x, int y, bool hot) {
    int w = Gfx::textW(FONT8, k) + 4;
    g.rrect(x, y, w, KEYCAP_H, hot ? T.acc : T.bg3, KEYCAP_R);
    g.text(FONT8, k, x + 2, y + 1, hot ? T.onAcc : T.text);
    return w;
}

void hints(Gfx &g, const char *items, bool over, int right) {
    if (full) return;
    int x = 4, y = FOOT_Y + 1;
    const bool coloured = T.bar != 0;   // a bar of its own colour (the notebook's: VS Code's purple)
    if (coloured) g.fill(0, FOOT_Y, W, H - FOOT_Y, T.bar);
    else if (!over) {
        g.hline(0, FOOT_Y, W, T.line);
        g.fill(0, FOOT_Y + 1, W, H - FOOT_Y - 1, T.bg);
    } else
        glass(g, FOOT_Y, H - FOOT_Y);   // over the seabed: the sea shows through
    const uint16_t words = coloured ? T.onBar : over ? T.text : T.dim;
    auto cap = [&](const char *k, int cx) {
        if (!coloured) return keycap(g, k, cx, y);
        int w = Gfx::textW(FONT8, k) + 4;
        g.rrect(cx, y, w, KEYCAP_H, T.barKey, KEYCAP_R);
        g.text(FONT8, k, cx + 2, y + 1, T.onBar);
        return w;
    };
    char buf[160];
    strncpy(buf, items, sizeof buf - 1);
    buf[sizeof buf - 1] = 0;
    {   // the help, always at the right end (D129): what else this page can do
        const char *hl = tr("按键", "keys");
        int hw = Gfx::textW(FONT8, "Fn+H") + 6 + Gfx::textW(FONT8, hl);
        int hx = W - right - hw - 2;
        hx += cap("Fn+H", hx) + 3;
        g.text(FONT8, hl, hx, y + 1, words);
        right += hw + 8;
    }
    char *save = nullptr;
    char *k = strtok_r(buf, "|", &save);
    while (k) {
        char *label = strtok_r(nullptr, "|", &save);
        if (!label) break;
        if (x + Gfx::textW(FONT8, k) + 7 + Gfx::textW(FONT8, label) > W - right) break;   // whole items only
        x += cap(keyName(k), x) + 3;
        x += g.text(FONT8, label, x, y + 1, words) + 7;   // over the glass: brighter
        k = strtok_r(nullptr, "|", &save);
    }
}

void hints(Gfx &g, const KeyTable &t, bool over, int right) {
    char bar[200];
    keyBar(t, bar, sizeof bar);
    hints(g, bar, over, right);
}

void section(Gfx &g, int x, int y, const char *label) { g.text(FONT8, label, x, y + 2, T.dim); }

void row(Gfx &g, int x, int y, int w, int h, const char *label, const char *right, uint8_t ic, bool sel, bool danger, int ctrlW) {
    uint16_t fg = sel ? T.onAcc : danger ? T.err : T.text;
    if (sel) g.fill(x, y, w, h, T.acc);
    int tx = x + PAD;
    if (ic != IC_NONE) {
        icon(g, ic, tx, y + (h - 8) / 2, sel ? T.onAcc : T.acc, sel ? T.accD : T.sec);
        tx += 12;
    }
    int room = w - (tx - x) - PAD - ctrlW - (right && *right ? Gfx::textW(FONT8, right) + 2 * PAD : 0);
    g.text(FONT12, label, tx, y + (h - 12) / 2, fg, AL_L, room);
    if (right && *right) g.text(FONT8, right, x + w - PAD - ctrlW, y + (h - 7) / 2, sel ? T.onAcc : T.dim, AL_R);
}

void toggle(Gfx &g, int x, int y, bool on, bool sel) {
    uint16_t fg = sel ? T.onAcc : on ? T.acc : T.line2;
    g.rrect(x, y, TOGGLE_W, TOGGLE_H, fg, 2, on);
    if (!on) g.rrect(x, y, TOGGLE_W, TOGGLE_H, fg, 2, false);
    int kx = on ? x + 9 : x + 2;
    g.fill(kx, y + 2, 4, 4, on ? (sel ? T.acc : T.onAcc) : (sel ? T.onAcc : T.dim));
}

void miniBar(Gfx &g, int x, int y, int w, float frac, bool sel) {
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    g.fill(x, y, w, 3, sel ? T.accD : T.line);
    g.fill(x, y, (int)(w * frac + 0.5f), 3, sel ? T.onAcc : T.acc);
}

void segBar(Gfx &g, int x, int y, int w, int h, float frac, uint16_t c) {
    const int seg = 3, gap = 1, n = (w + gap) / (seg + gap);
    int filled = (int)(frac * n + 0.5f);
    for (int i = 0; i < n; ++i) g.fill(x + i * (seg + gap), y, seg, h, i < filled ? c : T.line);
}

void panel(Gfx &g, int x, int y, int w, int h, const char *title) {
    g.rrect(x, y, w, h, T.bg2, RADIUS);
    g.rrect(x, y, w, h, T.line2, RADIUS, false);
    if (title) {
        g.text(FONT8, title, x + PAD + 1, y + 3, T.acc);
        g.hline(x + 1, y + PANEL_TITLE_H, w - 2, T.line);
    }
}

void corners(Gfx &g, int x, int y, int w, int h, uint16_t c, int len) {
    g.hline(x, y, len, c), g.vline(x, y, len, c);
    g.hline(x + w - len, y, len, c), g.vline(x + w - 1, y, len, c);
    g.hline(x, y + h - 1, len, c), g.vline(x, y + h - len, len, c);
    g.hline(x + w - len, y + h - 1, len, c), g.vline(x + w - 1, y + h - len, len, c);
}

void spinner(Gfx &g, int x, int y, uint16_t c, uint32_t t) {
    static const int8_t pts[8][2] = {{1, 0}, {2, 0}, {3, 1}, {3, 2}, {2, 3}, {1, 3}, {0, 2}, {0, 1}};
    int head = (t / 90) % 8;
    for (int i = 0; i < 8; ++i) {
        int age = (head - i + 8) % 8;
        if (age < 4) g.px(x + pts[i][0], y + pts[i][1], age == 0 ? c : age < 2 ? T.dim : T.line2);
    }
}

// the scrim under an overlay: what is behind, pulled toward the deep navy (STYLE.md: no
// translucent dither; a blend keeps the pixels clean)
void backdrop(Gfx &g) { g.tint(0, 0, W, H, rgb(0x0f1738), 9); }

// The daytime seabed, put together every frame (D81): the base, then the surface's ripples, the
// light shafts swaying from the surface and breathing, the seaweed swaying from its roots, bubbles.
void seabed(Gfx &g, uint32_t now) {
    using namespace art;
    const Image8 &b = BG_HOME;
    uint16_t pal[64];
    for (int i = 0; i < b.ncol && i < 64; ++i) pal[i] = rgb(b.pal[i]);
    float t = now / 1000.0f;
    // the base below the surface
    g.clip(0, BG_SURFACE, W, H - BG_SURFACE);
    g.image8(b, 0, 0, false);
    g.noClip();
    // the surface: each row shifted (wrapping), a slow wave running along it
    for (int y = 0; y < BG_SURFACE; ++y) {
        int dx = (int)lroundf(wave(t * 1.3f + y * 0.7f) * 1.5f);
        const uint8_t *row = b.px + y * b.w;
        for (int x = 0; x < W; ++x) g.px(x, y, pal[row[((x - dx) % W + W) % W]]);
    }
    // the shafts: pivoting on the surface (more sway further down), lit in four steps by a light
    // that runs along them; a step down blends a shaft colour toward the water around it
    static const uint32_t WATER = 0x4d9be6;
    uint16_t lit[4][64];
    for (int k = 0; k < 4; ++k)
        for (int i = 0; i < b.ncol && i < 64; ++i) {
            uint32_t c = b.pal[i];
            int r = c >> 16, gg = (c >> 8) & 255, bb = c & 255;
            int wr = WATER >> 16, wg = (WATER >> 8) & 255, wb = WATER & 255, a = k * 5;   // 0, 5, 10, 15 of 32
            lit[k][i] = rgb((uint32_t)((r + (wr - r) * a / 32) << 16 | (gg + (wg - gg) * a / 32) << 8 | (bb + (wb - bb) * a / 32)));
        }
    const Image8 &rays = BG_RAYS;
    float sway = wave(t * 0.45f) * 3.0f;
    for (int r = 0; r < rays.h; ++r) {
        int dx = (int)lroundf(sway * (BG_RAYS_Y + r) / 95.0f);
        const uint8_t *row = rays.px + r * rays.w;
        for (int q = 0; q < rays.w; ++q) {
            uint8_t k = row[q];
            if (!k) continue;
            int x = BG_RAYS_X + q;
            float light = wave(t * 0.9f - x * 0.035f + r * 0.02f);   // the light running across
            int step = light > 0.6f ? 0 : light > 0.0f ? 1 : light > -0.6f ? 2 : 3;
            g.px(x + dx, BG_RAYS_Y + r, lit[step][k]);
        }
    }
    // the seaweed: rooted at the bottom, the higher the more it sways; neighbouring rows a little
    // behind each other, so a wave climbs up the blade
    const Image8 &wd = BG_WEED;
    for (int r = 0; r < wd.h; ++r) {
        int y = BG_WEED_Y + r;
        float amp = (H - y) / 40.0f;
        int dx = (int)lroundf(wave(t * 1.6f - y * 0.12f) * amp);
        const uint8_t *row = wd.px + r * wd.w;
        for (int q = 0; q < wd.w; ++q)
            if (uint8_t k = row[q]) g.px(BG_WEED_X + q + dx, y, pal[k]);
    }
    // bubbles: a few rising from the sand, wobbling
    static const uint8_t LANE[] = {18, 47, 96, 151, 196, 226};
    uint16_t ring = rgb(0xc7dcd0), shine = rgb(0xffffff);
    for (int i = 0; i < 6; ++i) {
        int span = 110, y = 122 - (int)((now / (28 + i * 5) + i * 37) % span);
        int x = LANE[i] + (int)lroundf(wave(t * 2.0f + i) * 1.5f);
        if (y < BG_SURFACE + 2) continue;
        g.px(x, y - 1, ring), g.px(x - 1, y, ring), g.px(x + 1, y, ring), g.px(x, y + 1, ring);
        g.px(x - 1, y - 1, shine);
    }
}

void glass(Gfx &g, int y, int h) { g.tint(0, y, W, h, rgb(0x1c2954), 12); }

int shadowText(Gfx &g, const Font &f, const char *s, int x, int y, uint16_t c, Align a, int maxw) {
    g.text(f, s, x, y + 1, rgb(0x0f1738), a, maxw);
    return g.text(f, s, x, y, c, a, maxw);
}

void mascot(Gfx &g, Pose p, int x, int y, uint32_t now, bool flip) {
    g.image8(art::MASCOT[(int)p][(now / 160) % 6], x, y, true, flip);   // about 6 frames a second
}

void mascotHead(Gfx &g, Mood m, int x, int y, bool small) {
    g.image8((small ? art::MASCOT_HEAD_SMALL : art::MASCOT_HEAD)[(int)m], x, y, true);
}


namespace {
// one laid-out line; with a link colour, [[wiki links]] in it in that colour and underlined (`in`: inside one, across lines)
// (`nth`: links begun so far; the one numbered `pick` in `pickC`)
void runs(Gfx &g, const Font &f, const char *line, int x, int y, uint16_t c, uint16_t linkC, bool &in, int &nth, int pick, uint16_t pickC) {
    char seg[128];
    int n = 0;
    auto flush = [&](bool link) {
        if (!n) return;
        seg[n] = 0;
        uint16_t lc = nth - 1 == pick ? pickC : linkC;
        int w = g.text(f, seg, x, y, link ? lc : c);
        if (link) g.fill(x, y + f.h, w, 1, lc);
        x += w, n = 0;
    };
    for (const char *p = line; *p;) {
        if (!in && p[0] == '[' && p[1] == '[') flush(false), in = true, ++nth;
        bool close = in && p[0] == ']' && p[1] == ']';
        int k = close ? 2 : 1;
        if (n + k < (int)sizeof seg) memcpy(seg + n, p, (size_t)k), n += k;
        p += k;
        if (close) flush(true), in = false;
    }
    flush(in);
}

// lays the text out line by line; draws lines skip.. skip+maxLines-1 when g is set; returns all lines
int layout(Gfx *g, const Font &f, const char *s, int x, int y, int w, int maxLines, uint16_t c, int lineH, int skip, int *drawn, uint16_t linkC = 0, bool links = false, int len = -1, int pick = -1, uint16_t pickC = 0) {
    char line[128];
    int lines = 0, shown = 0, nth = 0;
    bool in = false;
    const char *end = s && len >= 0 ? s + len : nullptr;   // len: the text is that long (no terminator needed)
    while (s && *s && (!end || s < end)) {
        int n = 0, width = 0;
        const char *p = s;
        while (*p && (!end || p < end)) {
            const char *q = p;
            uint32_t cp = utf8Next(q);
            if (cp == '\n') {
                p = q;
                break;
            }
            const uint8_t *gl = glyph(f, cp);
            int adv = gl ? gl[0] : 0;
            if (width + adv > w || n + (q - p) >= (int)sizeof line - 1) break;
            memcpy(line + n, p, q - p);
            n += q - p;
            width += adv;
            p = q;
        }
        line[n] = 0;
        if (!n && *p && p == s) utf8Next(p);   // a glyph wider than the box: skip it
        if (links) {   // where the links are, on the lines skipped too
            if (g && lines >= skip && shown < maxLines) runs(*g, f, line, x, y + (shown++) * lineH, c, linkC, in, nth, pick, pickC);
            else
                for (const char *t = line; *t; ++t)
                    if (!in && t[0] == '[' && t[1] == '[') in = true, ++nth, ++t;
                    else if (in && t[0] == ']' && t[1] == ']') in = false, ++t;
        } else if (g && lines >= skip && shown < maxLines) g->text(f, line, x, y + (shown++) * lineH, c);
        lines++;
        s = p;
        if (g && shown >= maxLines) break;
    }
    if (drawn) *drawn = shown;
    return lines;
}
}  // namespace

int paragraph(Gfx &g, const Font &f, const char *s, int x, int y, int w, int maxLines, uint16_t c, int lineH, int skip, int len) {
    int drawn = 0;
    layout(&g, f, s, x, y, w, maxLines, c, lineH, skip, &drawn, 0, false, len);
    return drawn;
}

int paragraphLinked(Gfx &g, const Font &f, const char *s, int x, int y, int w, int maxLines, uint16_t c, uint16_t linkC, int lineH, int skip, int len, int pick, uint16_t pickC) {
    int drawn = 0;
    layout(&g, f, s, x, y, w, maxLines, c, lineH, skip, &drawn, linkC, true, len, pick, pickC);
    return drawn;
}

int paragraphLines(const Font &f, const char *s, int w, int len) { return layout(nullptr, f, s, 0, 0, w, 0, 0, 0, 0, nullptr, 0, false, len); }

void scrollMarks(Gfx &g, int x, int top, int bottom, bool up, bool down) {
    for (int i = 0; i < 3; ++i) {   // 5-pixel triangles
        if (up) g.fill(x + 2 - i, top + i, 1 + 2 * i, 1, T.dim);
        if (down) g.fill(x + 2 - i, bottom - i, 1 + 2 * i, 1, T.dim);
    }
}

namespace {
bool working(const App &a) { return strstr(a.progress, " · ") && !strstr(a.progress, "思考"); }   // a tool runs
bool justSaid(const App &a, uint32_t ms) { return a.reply[0] && a.now - a.replyAt < ms; }
}  // namespace

// idle, she changes what she does every IDLE_SLOT_MS; three slots make a group, and on a page that
// moves her about 2 groups in 5 are a walk across the sand and back (the whole group); otherwise one
// slot in three just standing, the others sit / wave / hop / float, and rice now and then; asleep
// after SLEEP_MS with nothing pressed. Chosen from the time (no state: a desktop run draws the same)
constexpr uint32_t IDLE_SLOT_MS = 5000, WALK_MS = 3 * IDLE_SLOT_MS, SLEEP_MS = 120000;
uint32_t mix32(uint32_t v) {
    v *= 2654435761u;
    return v ^ (v >> 15);
}
bool walkGroup(uint32_t group) { return mix32(group * 7 + 3) % 5 < 2; }
Pose idlePose(const App &a, bool walk) {
    if (a.lastInput && a.now - a.lastInput > SLEEP_MS) return Pose::Sleep;
    uint32_t slot = a.now / IDLE_SLOT_MS;
    if (walk && walkGroup(a.now / WALK_MS)) return Pose::Walk;
    if (slot % 3 == 0) return Pose::Idle;
    switch (mix32(slot) % 20) {
    case 0: case 1: case 2: return Pose::Rice;   // about once a minute and a half
    case 3: case 4: case 5: case 6: return Pose::Sit;
    case 7: case 8: case 9: case 10: return Pose::Wave;
    case 11: case 12: case 13: case 14: case 15: return Pose::Hop;
    default: return Pose::Float;
    }
}

Pose mascotPose(const App &a, bool walk) {
    if (voice::state() != voice::State::Idle) return Pose::Listen;
    if (a.waiting) {   // what her step is: "第 N 步 · read /carts/…", "… · sh run x --ticks 30"
        const char *d = strstr(a.progress, " · ");
        if (d) d += strlen(" · ");
        if (strstr(a.progress, "已暂停")) return Pose::Sit;
        if (d && !strncmp(d, "read ", 5)) return Pose::Read;
        if (d && (strstr(d, "--ticks") || !strncmp(d, "sh test", 7))) return Pose::Test;
        return working(a) ? Pose::Work : Pose::Think;
    }
    if (a.replyFailed && justSaid(a, ERROR_MS)) return Pose::Error;
    if (justSaid(a, HAPPY_MS)) return Pose::Happy;
    return idlePose(a, walk);
}

float idleWalk(const App &a) { return (float)(a.now % WALK_MS) / WALK_MS; }

const char *poseName(Pose p) {
    static const char *const N[] = {"idle", "listen", "think", "work", "error", "read", "test", "happy", "sleep", "rice", "walk", "sit",
                                    "wave", "float", "hop"};
    static_assert(sizeof N / sizeof N[0] == art::MASCOT_POSES, "a name for each pose");
    return N[(int)p];
}

Mood mascotMood(const App &a) {
    if (a.waiting || voice::state() != voice::State::Idle) return Mood::Think;
    if (a.replyFailed && justSaid(a, ERROR_MS)) return Mood::Worried;
    if (justSaid(a, HAPPY_MS)) return Mood::Happy;
    return Mood::Neutral;
}

bool qr(Gfx &g, const char *text, int x, int y, int side, float sx) {
    constexpr int MAX_VERSION = 10;   // 57 x 57 modules: a URL or a Wi-Fi join string fits in far less
    static uint8_t modules[(57 * 57 + 7) / 8 + 8];
    static QRCode code;
    static char shown[200] = "";
    static bool ok = false;
    if (strcmp(shown, text)) {   // encoded once a text
        snprintf(shown, sizeof shown, "%s", text);
        ok = false;
        for (int v = 1; v <= MAX_VERSION && !ok; ++v)
            ok = lgfx_qrcode_initText(&code, modules, (uint8_t)v, 0, text) == 0;
    }
    g.fill(x, y, side, side, 0xFFFF);
    if (!ok) return false;
    int n = code.size, quiet = 2, m = side / (n + 2 * quiet);
    if (m < 1) return false;
    int ox = x + (side - n * m) / 2, oy = y + (side - n * m) / 2;
    if (sx < 0.999f) {   // squeezed about its middle (a flip): the white square too
        int w = (int)lroundf(side * sx), cx = x + side / 2;
        g.fill(x, y, side, side, T.bg);
        g.fill(cx - w / 2, y, w, side, 0xFFFF);
        for (int r = 0; r < n; ++r)
            for (int c = 0; c < n; ++c)
                if (lgfx_qrcode_getModule(&code, (uint_fast8_t)c, (uint_fast8_t)r)) {
                    int x0 = cx + (int)lroundf((ox + c * m - cx) * sx), x1 = cx + (int)lroundf((ox + (c + 1) * m - cx) * sx);
                    if (x1 > x0) g.fill(x0, oy + r * m, x1 - x0, m, 0x0000);
                }
        return true;
    }
    for (int r = 0; r < n; ++r)
        for (int c = 0; c < n; ++c)
            if (lgfx_qrcode_getModule(&code, (uint_fast8_t)c, (uint_fast8_t)r)) g.fill(ox + c * m, oy + r * m, m, m, 0x0000);
    return true;
}

int drawThought(Gfx &g, const App &a, int x, int y, int w) {
    if (!a.waiting || !a.thought[0]) return 0;
    const char *s = a.thought;
    int n = (int)strlen(s), keep = w / 4 * 2;   // about two lines' worth, from a whole character
    if (n > keep) {
        s += n - keep;
        while (*s && ((unsigned char)*s & 0xC0) == 0x80) s++;
    }
    return paragraph(g, FONT8, s, x, y, w, 2, T.line2, 10) * 10;
}

float phase(uint32_t since, uint32_t now, uint32_t ms) {
    if (!ms || now - since >= ms) return 1.0f;
    return (float)(now - since) / (float)ms;
}

float wave(float x) {
    constexpr float TWO_PI = 6.28318531f;
    x -= TWO_PI * floorf(x * (1.0f / TWO_PI) + 0.5f);
    return sinf(x);
}

float ease(float t) {   // ease-out-back (overshoot ~10%)
    const float c1 = 1.70158f, c3 = c1 + 1;
    t -= 1;
    return 1 + c3 * t * t * t + c1 * t * t;
}

float easeIn(float t) { return t * t * t; }

int mix(int from, int to, float t) { return from + (int)lroundf((float)(to - from) * t); }

}  // namespace fy
