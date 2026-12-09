#include "keys.h"

#include "../gfx/screen.h"

#include <stdio.h>
#include <string.h>

#include "../ui/i18n.h"

namespace fy {

namespace {
char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }
}  // namespace

namespace {
const KeyBind MENU_V_B[] = {
    {K_UP, 0, FN_ANY, 0, ";.", "选择", "Move", KB_BAR},  {K_OK, 0, FN_NO, 0, "ENT", "确认", "OK", KB_BAR},
    {K_BACK, 0, FN_NO, 0, "`", "返回", "Back", KB_BAR}, {K_TAB, 0, FN_NO, 0, "TAB", "问肥鱼", "Ask", KB_BAR},
};
const KeyBind MENU_H_B[] = {
    {K_LEFT, 0, FN_ANY, 0, "<>", "选择", "Move", KB_BAR}, {K_OK, 0, FN_NO, 0, "ENT", "确认", "OK", KB_BAR},
    {K_BACK, 0, FN_NO, 0, "`", "返回", "Back", KB_BAR},   {K_TAB, 0, FN_NO, 0, "TAB", "问肥鱼", "Ask", KB_BAR},
};
}  // namespace
const KeyTable MENU_V = {MENU_V_B, 4}, MENU_H = {MENU_H_B, 4};

bool keyMatches(const KeyBind &b, const KeyEvent &k, char ch2) {
    if (b.fn == FN_NO && k.fn) return false;
    if (b.fn == FN_YES && !k.fn) return false;
    if (b.code != k.code) return false;
    if (b.code != K_CHAR) return true;
    if (b.flags & KB_RANGE) return k.ch >= b.ch && k.ch <= ch2;
    return lower(b.ch) == lower(k.ch);
}

const KeyBind *keyFind(const KeyTable &t, const KeyEvent &k) {
    for (int i = 0; i < t.n; ++i)
        if (keyMatches(t.b[i], k, t.ch2)) return &t.b[i];
    return nullptr;
}

// The bar (D110): what moves, Enter and Tab first on every page (the keys used all the time, so
// they are always where the eye expects them), then the page's own keys (KB_TOP first); the drawing
// leaves out what does not fit from the end.
int keyBar(const KeyTable &t, char *out, int cap) {
    int n = 0;
    out[0] = 0;
    bool used[64] = {};
    auto add = [&](const char *c, const char *zh, const char *en) {
        n += snprintf(out + n, cap > n ? cap - n : 0, "%s%s|%s", n ? "|" : "", c, tr(zh, en));
    };
    auto first = [&](bool (*is)(const KeyBind &)) {
        for (int i = 0; i < t.n && i < 64; ++i)
            if (t.b[i].cap && t.b[i].zh && is(t.b[i])) {
                used[i] = true;
                add(t.b[i].cap, t.b[i].zh, t.b[i].en);
                return true;
            }
        return false;
    };
    // the moves: the plain ones, else with Fn (the code editor, where the plain keys type)
    if (!first([](const KeyBind &b) { return (b.code == K_UP || b.code == K_DOWN || b.code == K_LEFT || b.code == K_RIGHT) && b.fn != FN_YES; }))
        first([](const KeyBind &b) { return b.code == K_UP || b.code == K_DOWN || b.code == K_LEFT || b.code == K_RIGHT; });
    first([](const KeyBind &b) { return b.code == K_OK && b.fn != FN_YES; });
    if (!first([](const KeyBind &b) { return b.code == K_TAB; })) add("TAB", "问肥鱼", "Ask");   // every page: a system key
    for (int pass = 0; pass < 2; ++pass)   // KB_TOP ones first
        for (int i = 0; i < t.n; ++i) {
            const KeyBind &b = t.b[i];
            if ((i < 64 && used[i]) || !(b.flags & KB_BAR) || !b.cap) continue;
            if ((pass == 0) != ((b.flags & KB_TOP) != 0)) continue;
            add(b.cap, b.zh, b.en);
        }
    return n;
}

namespace {
const KeyBind SYS[] = {
    {K_BACK, 0, FN_NO, SK_BACK, "`", "返回上一层", "Back one level", 0},
    {K_TAB, 0, FN_ANY, SK_ASK, "TAB", "问肥鱼 · 按住说话", "Ask Feiyu · hold to talk", 0},
    {K_BACK, 0, FN_YES, SK_PAUSE, "Fn+`", "暂停 / 继续肥鱼", "Pause / resume her", 0},
    {K_CHAR, '`', FN_YES, SK_PAUSE, nullptr, nullptr, nullptr, 0},   // the same key, as some keyboards send it
    {K_CHAR, 'h', FN_YES, SK_HELP, "Fn+H", "本页按键（这一页能按什么）", "These keys", 0},
    {K_CHAR, 'm', FN_YES, SK_HOME, "Fn+M", "回首页", "Home", 0},
    {K_CHAR, 'h', FN_NO, SK_HOME, "H", "回首页", "Home", 0},   // D36: one key home (not on a typing page)
    {K_CHAR, 'H', FN_NO, SK_HOME, nullptr, nullptr, nullptr, 0},
    {K_CHAR, 'f', FN_YES, SK_FULL, "Fn+F", "全屏 / 恢复", "Full screen", 0},
    {K_CHAR, 's', FN_YES, SK_SETTINGS, "Fn+S", "设置", "Settings", 0},   // D30: no page here searched (page search had it)
    {K_CHAR, 'j', FN_YES, SK_FOCUS, "Fn+J", "输入栏 / 列表", "Input / list", 0},
    {K_CHAR, 'r', FN_YES, SK_TURN, "Fn+R", "横屏 / 竖屏，锁定方向", "Portrait / landscape, locked", 0},
};
}  // namespace
const KeyTable SYSTEM_KEYS{SYS, sizeof SYS / sizeof SYS[0]};

bool systemKey(const KeyEvent &k) { return keyFind(SYSTEM_KEYS, k) != nullptr; }

KeyEvent turned(const KeyEvent &k, bool textMode) {
    if (!portrait()) return k;
    KeyEvent t = k;
    if (!textMode && k.code == K_CHAR && k.ch == '\'') return t.code = K_TAB, t.ch = 0, t;
    if (!textMode && k.code == K_DEL) return t.code = K_BACK, t;
    switch (k.code) {
    case K_UP: t.code = K_LEFT; break;
    case K_DOWN: t.code = K_RIGHT; break;
    case K_LEFT: t.code = K_DOWN; break;
    case K_RIGHT: t.code = K_UP; break;
    default: break;
    }
    return t;
}

const char *keyName(const char *cap) {
    if (!portrait()) return cap;
    if (!strcmp(cap, "TAB")) return "'";
    if (!strcmp(cap, "`")) return "DEL";
    if (!strcmp(cap, ";.")) return "/,";   // up / down are the right-hand arrows turned
    if (!strcmp(cap, ",/")) return ";.";
    return cap;
}

// ---- held keys

bool KeyRepeat::repeats(const KeyEvent &k) {
    if (k.code == K_CHAR) return k.ch == ';' || k.ch == '.' || k.ch == ',' || k.ch == '/';   // the arrows of a text page
    return k.code == K_UP || k.code == K_DOWN || k.code == K_LEFT || k.code == K_RIGHT || k.code == K_DEL;
}

void KeyRepeat::press(const KeyEvent &k, uint32_t now) {
    on = repeats(k);
    held = k;
    since = last = now;
}

void KeyRepeat::release() { on = false; }

bool KeyRepeat::due(uint32_t now, KeyEvent &out) {
    uint32_t every = now - since >= REPEAT_FAST_AFTER_MS ? REPEAT_EVERY_MS / 2 : REPEAT_EVERY_MS;
    if (!on || now - since < REPEAT_DELAY_MS || now - last < every) return false;
    last = now;
    out = held;
    return true;
}

}  // namespace fy
