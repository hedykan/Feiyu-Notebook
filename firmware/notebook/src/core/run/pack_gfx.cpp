// The gfx pack (D5): M5GFX's drawing, with M5GFX's names, on the console's one frame buffer (D3)
// through an LGFX_Sprite bound to it. Colours are 0xRRGGBB numbers (rgb(r, g, b) makes one).
// Coordinates may be fractional: they are rounded down.
//
// An indexed frame (D144, screen.h) is bound as an 8-bit RGB332 sprite, and each colour is handed
// to M5GFX as the 0xRRGGBB whose RGB332 byte is the colour's index in the screen's table (ink()):
// M5GFX then writes that index, and keeps no palette of its own to keep in step. What M5GFX would
// compute from colours itself (a gradient's blends, reading a pixel back) is done here instead.
#include <math.h>
#include <string.h>

#include <M5GFX.h>

#include "../app/app.h"
#include "../gfx/gfx.h"
#include "../lua/lua.hpp"
#include "run.h"

namespace fy::run {

namespace {

lgfx::LGFX_Sprite *canvas = nullptr;

lgfx::LGFX_Sprite &C() { return *canvas; }

int32_t I(lua_State *L, int i) { return (int32_t)floorf((float)luaL_checknumber(L, i)); }
float real(lua_State *L, int i) { return (float)luaL_checknumber(L, i); }
// colours: M5GFX reads a uint32_t as 0xRRGGBB (an int32_t would be read as RGB565). Not an rgb888_t:
// M5GFX reads that 3-byte struct 4 bytes at a time, one past the temporary (ASan, M7)
uint32_t hexArg(lua_State *L, int i) { return (uint32_t)luaL_checkinteger(L, i) & 0xFFFFFFu; }

// the 0xRRGGBB that M5GFX's RGB332 conversion turns into the byte k
constexpr uint32_t asRgb332(uint8_t k) { return (uint32_t)(k & 0xE0) << 16 | (uint32_t)((k >> 2) & 7) << 13 | (uint32_t)(k & 3) << 6; }
constexpr bool rgb332RoundTrips() {
    for (int k = 0; k < 256; ++k) {
        uint32_t c = asRgb332((uint8_t)k);
        if (lgfx::color332((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c) != k) return false;
    }
    return true;
}
static_assert(rgb332RoundTrips(), "M5GFX's RGB332 conversion is not the one the indexed frame relies on");

// a colour as M5GFX should get it now: itself, or its index in disguise (written before the next call)
uint32_t ink(uint32_t hex) {
    Screen &s = app().screen();
    return s.indexed() ? asRgb332((uint8_t)s.ink(rgb(hex))) : hex;
}
uint32_t col(lua_State *L, int i) { return ink(hexArg(L, i)); }

// the text colours, inked when the text is drawn (an index kept in M5GFX between calls could be freed)
uint32_t textFg = 0xFFFFFFu, textBg = 0;
bool textHasBg = false;

int lRgb(lua_State *L) {
    int r = (int)luaL_checkinteger(L, 1), g = (int)luaL_checkinteger(L, 2), b = (int)luaL_checkinteger(L, 3);
    auto clamp = [](int v) { return v < 0 ? 0 : v > 255 ? 255 : v; };
    lua_pushinteger(L, (lua_Integer)(clamp(r) << 16 | clamp(g) << 8 | clamp(b)));
    return 1;
}
int lWidth(lua_State *L) {
    lua_pushinteger(L, W);
    return 1;
}
int lHeight(lua_State *L) {
    lua_pushinteger(L, H);
    return 1;
}
int lFillScreen(lua_State *L) {
    C().fillScreen(col(L, 1));
    return 0;
}
int lDrawPixel(lua_State *L) {
    C().drawPixel(I(L, 1), I(L, 2), col(L, 3));
    return 0;
}
int lReadPixel(lua_State *L) {
    int x = I(L, 1), y = I(L, 2);
    Screen &s = app().screen();
    if (!s.indexed()) {
        auto c = C().readPixelRGB(x, y);
        lua_pushinteger(L, (lua_Integer)((uint32_t)c.R8() << 16 | (uint32_t)c.G8() << 8 | c.B8()));
        return 1;
    }
    // what M5GFX reads back from a 16-bit sprite: the RGB565 colour widened (0 outside the screen)
    lua_pushinteger(L, (lua_Integer)((unsigned)x < (unsigned)W && (unsigned)y < (unsigned)H ? hexOf(s.get(x, y)) : 0));
    return 1;
}
int lDrawLine(lua_State *L) {
    C().drawLine(I(L, 1), I(L, 2), I(L, 3), I(L, 4), col(L, 5));
    return 0;
}
int lDrawFastHLine(lua_State *L) {
    C().drawFastHLine(I(L, 1), I(L, 2), I(L, 3), col(L, 4));
    return 0;
}
int lDrawFastVLine(lua_State *L) {
    C().drawFastVLine(I(L, 1), I(L, 2), I(L, 3), col(L, 4));
    return 0;
}
int lDrawRect(lua_State *L) {
    C().drawRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4), col(L, 5));
    return 0;
}
int lFillRect(lua_State *L) {
    C().fillRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4), col(L, 5));
    return 0;
}
int lDrawRoundRect(lua_State *L) {
    C().drawRoundRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), col(L, 6));
    return 0;
}
int lFillRoundRect(lua_State *L) {
    C().fillRoundRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), col(L, 6));
    return 0;
}
int lDrawCircle(lua_State *L) {
    C().drawCircle(I(L, 1), I(L, 2), I(L, 3), col(L, 4));
    return 0;
}
int lFillCircle(lua_State *L) {
    C().fillCircle(I(L, 1), I(L, 2), I(L, 3), col(L, 4));
    return 0;
}
int lDrawEllipse(lua_State *L) {
    C().drawEllipse(I(L, 1), I(L, 2), I(L, 3), I(L, 4), col(L, 5));
    return 0;
}
int lFillEllipse(lua_State *L) {
    C().fillEllipse(I(L, 1), I(L, 2), I(L, 3), I(L, 4), col(L, 5));
    return 0;
}
int lDrawTriangle(lua_State *L) {
    C().drawTriangle(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), I(L, 6), col(L, 7));
    return 0;
}
int lFillTriangle(lua_State *L) {
    C().fillTriangle(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), I(L, 6), col(L, 7));
    return 0;
}
int lDrawArc(lua_State *L) {
    C().drawArc(I(L, 1), I(L, 2), I(L, 3), I(L, 4), real(L, 5), real(L, 6), col(L, 7));
    return 0;
}
int lFillArc(lua_State *L) {
    C().fillArc(I(L, 1), I(L, 2), I(L, 3), I(L, 4), real(L, 5), real(L, 6), col(L, 7));
    return 0;
}
int lDrawBezier(lua_State *L) {
    if (lua_gettop(L) >= 9) C().drawBezier(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), I(L, 6), I(L, 7), I(L, 8), col(L, 9));
    else C().drawBezier(I(L, 1), I(L, 2), I(L, 3), I(L, 4), I(L, 5), I(L, 6), col(L, 7));
    return 0;
}
int lFillGradientRect(lua_State *L) {
    const char *dir = luaL_optstring(L, 7, "h");
    lgfx::fill_style_t st = !strcmp(dir, "v") ? lgfx::VLINEAR : lgfx::HLINEAR;
    if (!app().screen().indexed()) {
        C().fillGradientRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4), hexArg(L, 5), hexArg(L, 6), st);
        return 0;
    }
    // indexed: M5GFX's blend (its mapGradient, the same numbers), a line of one colour at a time
    int32_t x = I(L, 1), y = I(L, 2), w = I(L, 3), h = I(L, 4);
    if (w <= 0 || h <= 0) return 0;
    const lgfx::rgb888_t ends[2] = {hexArg(L, 5), hexArg(L, 6)};
    const lgfx::colors_t grad{ends, 2};
    int32_t len = st == lgfx::VLINEAR ? h : w;
    for (int32_t i = 0; i < len; ++i) {
        auto c = C().mapGradient<lgfx::rgb888_t>((float)i, 0, (float)len, grad);
        uint32_t v = ink((uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b);
        if (st == lgfx::VLINEAR) C().drawFastHLine(x, y + i, w, v);
        else C().drawFastVLine(x + i, y, h, v);
    }
    return 0;
}
int lDrawString(lua_State *L) {
    const char *s = luaL_checkstring(L, 1);
    int32_t x = I(L, 2), y = I(L, 3);
    // both colours inked again until neither inking freed indices (the second can free the first's)
    for (int n = 0; n < 4; ++n) {
        uint32_t g = app().screen().gen();
        if (textHasBg) C().setTextColor(ink(textFg), ink(textBg));
        else C().setTextColor(ink(textFg));
        if (app().screen().gen() == g) break;
    }
    lua_pushinteger(L, C().drawString(s, x, y));
    return 1;
}
int lSetTextColor(lua_State *L) {
    textFg = hexArg(L, 1);
    textHasBg = lua_gettop(L) >= 2;
    if (textHasBg) textBg = hexArg(L, 2);
    return 0;
}
int lSetTextSize(lua_State *L) {
    C().setTextSize(real(L, 1));
    return 0;
}
int lSetTextDatum(lua_State *L) {
    C().setTextDatum((uint8_t)luaL_checkinteger(L, 1));
    return 0;
}
int lTextWidth(lua_State *L) {
    lua_pushinteger(L, C().textWidth(luaL_checkstring(L, 1)));
    return 1;
}
int lFontHeight(lua_State *L) {
    lua_pushinteger(L, C().fontHeight());
    return 1;
}
int lSetClipRect(lua_State *L) {
    C().setClipRect(I(L, 1), I(L, 2), I(L, 3), I(L, 4));
    return 0;
}
int lClearClipRect(lua_State *L) {
    C().clearClipRect();
    return 0;
}

const Fn GFX[] = {
    {"rgb", lRgb, "rgb(r, g, b)", "把 0–255 的红绿蓝合成一个颜色（0xRRGGBB 数字），gfx 的函数都用这种颜色。", "local coral = rgb(255, 107, 125)"},
    {"width", lWidth, "width()", "屏幕宽度（240）。", "local cx = width() / 2"},
    {"height", lHeight, "height()", "屏幕高度（135）。", "local cy = height() / 2"},
    {"fillScreen", lFillScreen, "fillScreen(color)", "整屏填成一个颜色。", "fillScreen(rgb(11, 13, 26))"},
    {"drawPixel", lDrawPixel, "drawPixel(x, y, color)", "画一个点。", "drawPixel(10, 10, rgb(255, 255, 255))"},
    {"readPixel", lReadPixel, "readPixel(x, y)", "读回一个点的颜色（0xRRGGBB）。", "local c = readPixel(10, 10)"},
    {"drawLine", lDrawLine, "drawLine(x0, y0, x1, y1, color)", "画一条线段。", "drawLine(0, 0, 239, 134, rgb(255, 0, 0))"},
    {"drawFastHLine", lDrawFastHLine, "drawFastHLine(x, y, w, color)", "画一条水平线（比 drawLine 快）。", "drawFastHLine(0, 100, 240, rgb(60, 70, 140))"},
    {"drawFastVLine", lDrawFastVLine, "drawFastVLine(x, y, h, color)", "画一条竖线。", "drawFastVLine(120, 0, 135, rgb(60, 70, 140))"},
    {"drawRect", lDrawRect, "drawRect(x, y, w, h, color)", "画矩形边框。", "drawRect(10, 10, 50, 20, rgb(255, 255, 255))"},
    {"fillRect", lFillRect, "fillRect(x, y, w, h, color)", "画实心矩形。", "fillRect(10, 10, 50, 20, rgb(255, 107, 125))"},
    {"drawRoundRect", lDrawRoundRect, "drawRoundRect(x, y, w, h, r, color)", "画圆角矩形边框，r 是圆角半径。", "drawRoundRect(10, 10, 60, 30, 5, rgb(143, 160, 255))"},
    {"fillRoundRect", lFillRoundRect, "fillRoundRect(x, y, w, h, r, color)", "画实心圆角矩形。", "fillRoundRect(10, 10, 60, 30, 5, rgb(143, 160, 255))"},
    {"drawCircle", lDrawCircle, "drawCircle(x, y, r, color)", "画圆周。", "drawCircle(120, 67, 30, rgb(255, 255, 255))"},
    {"fillCircle", lFillCircle, "fillCircle(x, y, r, color)", "画实心圆。", "fillCircle(120, 67, 30, rgb(255, 107, 125))"},
    {"drawEllipse", lDrawEllipse, "drawEllipse(x, y, rx, ry, color)", "画椭圆周，rx ry 是横竖半径。", "drawEllipse(120, 67, 40, 20, rgb(255, 255, 255))"},
    {"fillEllipse", lFillEllipse, "fillEllipse(x, y, rx, ry, color)", "画实心椭圆。", "fillEllipse(120, 67, 40, 20, rgb(109, 255, 180))"},
    {"drawTriangle", lDrawTriangle, "drawTriangle(x0, y0, x1, y1, x2, y2, color)", "画三角形边框。", "drawTriangle(100, 110, 130, 80, 150, 125, rgb(255, 255, 255))"},
    {"fillTriangle", lFillTriangle, "fillTriangle(x0, y0, x1, y1, x2, y2, color)", "画实心三角形。", "fillTriangle(100, 110, 130, 80, 150, 125, rgb(109, 255, 180))"},
    {"drawArc", lDrawArc, "drawArc(x, y, r0, r1, a0, a1, color)",
     "画圆弧的边框：r0 r1 是内外半径，a0 a1 是起止角度（度，0 在右边，顺时针）。", "drawArc(60, 60, 20, 14, 0, 270, rgb(143, 160, 255))"},
    {"fillArc", lFillArc, "fillArc(x, y, r0, r1, a0, a1, color)", "画实心圆弧（扇环）。参数同 drawArc。", "fillArc(60, 60, 20, 14, 0, 270, rgb(143, 160, 255))"},
    {"drawBezier", lDrawBezier, "drawBezier(x0, y0, x1, y1, x2, y2, [x3, y3,] color)", "画贝塞尔曲线：三个点是二次，四个点是三次。",
     "drawBezier(10, 20, 80, 0, 160, 40, rgb(255, 255, 255))"},
    {"fillGradientRect", lFillGradientRect, "fillGradientRect(x, y, w, h, color1, color2, [dir])",
     "画渐变矩形，dir 是 \"h\"（左到右，缺省）或 \"v\"（上到下）。", "fillGradientRect(0, 0, 240, 40, rgb(27, 30, 76), rgb(11, 13, 38), \"v\")"},
    {"drawString", lDrawString, "drawString(text, x, y)", "用当前文字颜色和大小写一行字（M5GFX 的默认字体只有英文字母和数字），返回宽度。",
     "drawString(\"Hello\", 10, 10)"},
    {"setTextColor", lSetTextColor, "setTextColor(color, [background])", "设定文字颜色；给出背景色时字底下先填背景。", "setTextColor(rgb(255, 255, 255))"},
    {"setTextSize", lSetTextSize, "setTextSize(n)", "文字放大倍数（1 是原大，可以是小数）。", "setTextSize(2)"},
    {"setTextDatum", lSetTextDatum, "setTextDatum(d)", "文字的对齐点：0 左上，1 上中，2 右上，3 左中，4 正中，5 右中，6 左下，7 下中，8 右下。", "setTextDatum(4)"},
    {"textWidth", lTextWidth, "textWidth(text)", "这行字画出来有多宽（像素）。", "local w = textWidth(\"Hello\")"},
    {"fontHeight", lFontHeight, "fontHeight()", "当前字体的行高（像素）。", "local h = fontHeight()"},
    {"setClipRect", lSetClipRect, "setClipRect(x, y, w, h)", "之后只画在这个矩形里。", "setClipRect(0, 20, 240, 100)"},
    {"clearClipRect", lClearClipRect, "clearClipRect()", "取消 setClipRect。", "clearClipRect()"},
};

bool open(lua_State *, char *why, int cap) {
    static lgfx::LGFX_Sprite sprite;
    canvas = &sprite;
    // the console's frame buffer: RGB565 in the byte order LGFX sprites keep (gfx.h), or its indices
    // (the depth is the sprite's panel's too; set with no buffer bound, or M5GFX would allocate a
    // sprite of that depth first)
    Screen &s = app().screen();
    sprite.deleteSprite();
    sprite.setColorDepth((uint8_t)(s.indexed() ? 8 : 16));
    if (s.indexed()) sprite.setBuffer(s.indices(), W, H, 8);
    else sprite.setBuffer(s.rgb565s(), W, H, 16);
    sprite.clearClipRect();
    textFg = 0xFFFFFFu, textBg = 0, textHasBg = false;
    sprite.setTextSize(1);
    sprite.setTextDatum(0);
    sprite.setFont(&fonts::Font0);
    return true;
}

}  // namespace

extern const Pack GFX_PACK;
const Pack GFX_PACK = {"gfx", "绘图（M5GFX）",
                       "每张卡带都有。M5GFX 的绘图函数，名字和参数与 M5GFX 相同，画在 240×135 的屏幕上；颜色是 0xRRGGBB 数字，用 rgb() 合成。"
                       "设置里开了「省内存屏幕（256 色）」时，同一画面上最多 256 种颜色，再多的用画面上最接近的颜色（/sys/status 的 framebuf 行记 misses）。",
                       GFX, sizeof GFX / sizeof GFX[0], true, open, nullptr};

}  // namespace fy::run
