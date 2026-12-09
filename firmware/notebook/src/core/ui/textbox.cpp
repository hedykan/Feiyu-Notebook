#include "textbox.h"

#include <stdio.h>
#include <string.h>

#include "kit.h"

namespace fy {

namespace {

bool zh = false;

size_t utf8Back(const char *s, size_t n) {   // the start of the last character of s[0..n)
    while (n && ((unsigned char)s[n - 1] & 0xC0) == 0x80) n--;
    return n ? n - 1 : 0;
}

// Chinese punctuation for the keys that have it, while pinyin is on
const char *fullWidth(char c) {
    switch (c) {
    case ',': return "，";
    case '.': return "。";
    case '?': return "？";
    case '!': return "！";
    case ':': return "：";
    case ';': return "；";
    default: return nullptr;
    }
}

}  // namespace

bool TextBox::chinese() { return zh; }
void TextBox::setChinese(bool on) { zh = on; }

void TextBox::clear() {
    text_[0] = letters_[0] = 0;
    page_ = 0;
}

bool TextBox::insert(const char *s) {
    size_t have = strlen(text_), add = strlen(s);
    if (have + add > sizeof text_ - 1) return false;   // D125 A13: was cut, and sent cut
    memcpy(text_ + have, s, add);
    text_[have + add] = 0;
    return true;
}

void TextBox::pick(int i) {
    pinyin::Cand c[1];
    if (pinyin::candidates(letters_, c, 1, i) != 1) return;
    insert(c[0].text);
    memmove(letters_, letters_ + c[0].letters, strlen(letters_ + c[0].letters) + 1);
    page_ = 0;
}

TextBox::Act TextBox::key(const KeyEvent &k) {
    if (k.code == K_IME) {
        zh = !zh;
        if (letters_[0]) insert(letters_), letters_[0] = 0;
        return TOOK;
    }
    if (letters_[0]) {   // composing: the keys work the candidates
        if (k.code == K_CHAR && k.ch >= 'a' && k.ch <= 'z') {
            size_t l = strlen(letters_);
            if (l < sizeof letters_ - 1) {
                letters_[l] = k.ch, letters_[l + 1] = 0;
                if (!pinyin::possible(letters_)) letters_[l] = 0;   // leads nowhere: not taken
                page_ = 0;
            }
        } else if (k.code == K_CHAR && k.ch >= '1' && k.ch <= '0' + PAGE) pick(page_ * PAGE + k.ch - '1');
        else if (k.code == K_CHAR && k.ch == ' ') pick(page_ * PAGE);
        else if ((k.code == K_CHAR && k.ch == '=') || k.code == K_RIGHT || k.code == K_DOWN) {
            pinyin::Cand c[1];
            if (pinyin::candidates(letters_, c, 1, (page_ + 1) * PAGE)) page_++;
        } else if ((k.code == K_CHAR && k.ch == '-') || k.code == K_LEFT || k.code == K_UP) {
            if (page_) page_--;
        } else if (k.code == K_DEL) {
            letters_[strlen(letters_) - 1] = 0;
            page_ = 0;
        } else if (k.code == K_OK) insert(letters_), letters_[0] = 0;
        else if (k.code == K_BACK) letters_[0] = 0, page_ = 0;
        else if (k.code == K_CHAR && fullWidth(k.ch)) {   // punctuation: the first candidate, then it
            while (letters_[0]) {
                size_t before = strlen(letters_);
                pick(page_ * PAGE);
                if (strlen(letters_) == before) letters_[0] = 0;
            }
            insert(fullWidth(k.ch));
        }
        return TOOK;   // nothing else gets through while letters are up
    }
    if (k.code == K_CHAR) {
        if (zh && k.ch >= 'a' && k.ch <= 'z') {
            letters_[0] = k.ch, letters_[1] = 0;
            if (!pinyin::possible(letters_)) {   // no syllable starts so (v, i, u): the letter itself
                letters_[0] = 0;
                char one[2] = {k.ch, 0};
                insert(one);
            }
            page_ = 0;
            return TOOK;
        }
        const char *p = zh ? fullWidth(k.ch) : nullptr;
        char one[2] = {k.ch, 0};
        insert(p ? p : one);
        return TOOK;
    }
    if (k.code == K_DEL) {
        if (!text_[0]) return IGNORED;
        text_[utf8Back(text_, strlen(text_))] = 0;
        return TOOK;
    }
    if (k.code == K_OK) return text_[0] ? SUBMIT : IGNORED;
    return IGNORED;
}

void TextBox::drawLine(Gfx &g, int x, int y, int w, uint32_t now, const char *placeholder) const {
    const char *mode = zh ? "中" : "EN";
    int mw = Gfx::textW(FONT8, mode);
    g.text(FONT8, mode, x + w - mw, y + 2, zh ? T.acc : T.dim);
    w -= mw + 4;
    int lw = letters_[0] ? Gfx::textW(FONT12, letters_) + 2 : 0;
    const char *s = text_;   // the end of a long text: drop characters from the front until it fits
    while (*s && Gfx::textW(FONT12, s) > w - lw - 3) {
        s++;
        while (((unsigned char)*s & 0xC0) == 0x80) s++;
    }
    int tw = g.text(FONT12, s, x, y, T.text);
    if (letters_[0]) {
        g.text(FONT12, letters_, x + tw + 1, y, T.acc);
        g.hline(x + tw + 1, y + 11, lw - 2, T.acc);
        tw += lw;
    }
    if ((now / 500) % 2) g.fill(x + tw + 1, y + 1, 1, 9, T.text);
    if (!text_[0] && !letters_[0] && placeholder) g.text(FONT12, placeholder, x + 4, y, T.dim);
}

void TextBox::drawBar(Gfx &g, int x, int y, int w) const {
    if (!letters_[0]) return;
    pinyin::Cand c[PAGE];
    int n = pinyin::candidates(letters_, c, PAGE, page_ * PAGE);
    int h = 14;
    g.rrect(x, y - h, w, h, T.bg2, RADIUS);
    g.rrect(x, y - h, w, h, T.acc, RADIUS, false);
    int cx = x + 4;
    for (int i = 0; i < n; ++i) {
        char num[2] = {(char)('1' + i), 0};
        int cw = Gfx::textW(FONT8, num) + 1 + Gfx::textW(FONT12, c[i].text);
        if (cx + cw > x + w - 14) break;
        cx += g.text(FONT8, num, cx, y - h + 4, T.dim) + 1;
        cx += g.text(FONT12, c[i].text, cx, y - h + 1, i == 0 ? T.acc : T.text) + 6;
    }
    pinyin::Cand more[1];
    if (page_ || pinyin::candidates(letters_, more, 1, (page_ + 1) * PAGE)) g.text(FONT8, "-=", x + w - 4, y - h + 4, T.dim, AL_R);
}

void TextBox::value(char *out, int cap) const {
    if (letters_[0]) snprintf(out, cap, "%s|%s", text_, letters_);
    else snprintf(out, cap, "%s", text_);
}

void TextBox::candidates(char *out, int cap) const {
    out[0] = 0;
    pinyin::Cand c[PAGE];
    int n = pinyin::candidates(letters_, c, PAGE, page_ * PAGE), at = 0;
    for (int i = 0; i < n && at < cap; ++i) at += snprintf(out + at, cap - at, "%s%d%s", i ? " " : "", i + 1, c[i].text);
}

bool TextBox::back() {
    if (!composing()) return false;
    letters_[0] = 0, page_ = 0;
    return true;
}

}  // namespace fy
