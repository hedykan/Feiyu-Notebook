// Reading JSON as it arrives (D139). A state machine over the bytes, in whatever pieces they come:
// the path is kept like walk() builds it, strings are decoded into a small buffer and handed over
// whenever it fills (never splitting a UTF-8 character) and at their end.
#include <stdio.h>
#include <string.h>

#include "json.h"

namespace fy::json {

namespace {

bool isWs(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

void Stream::begin(Piece f, void *ctx) {
    f_ = f, ctx_ = ctx;
    state_ = VALUE;
    depth_ = 0;
    plen_ = 0, path_[0] = 0;
    blen_ = 0, llen_ = 0;
    u_ = 0, un_ = 0, hi_ = 0;
    any_ = false;
}

void Stream::pathAppend(char c) {
    if (plen_ < PATH - 2) path_[plen_++] = c;
    else path_[PATH - 2] = '~', plen_ = PATH - 1;   // too long: marked, so it matches nothing
    path_[plen_] = 0;
}

void Stream::member() {   // a key starts: the path is the container's and a dot
    plen_ = lv_[depth_ - 1].base;
    if (plen_) pathAppend('.');
    path_[plen_] = 0;
}

void Stream::element() {   // an array's element: the container's path and its index
    Level &l = lv_[depth_ - 1];
    plen_ = l.base;
    if (plen_) pathAppend('.');
    char d[8];
    int k = snprintf(d, sizeof d, "%u", (unsigned)l.index);
    for (int i = 0; i < k; ++i) pathAppend(d[i]);
}

bool Stream::push(bool arr) {
    if (depth_ == DEPTH) return false;
    lv_[depth_].arr = arr;
    lv_[depth_].base = plen_;
    lv_[depth_].index = 0;
    depth_++;
    return true;
}

void Stream::done() {   // a value ended
    state_ = depth_ ? AFTER : END;
}

void Stream::close() {
    depth_--;
    plen_ = lv_[depth_].base;
    path_[plen_] = 0;
    done();
}

void Stream::flush(bool more) {
    if (!f_) {
        blen_ = 0;
        return;
    }
    if (!more) {
        f_(ctx_, path_, 's', buf_, blen_, false);
        blen_ = 0;
        return;
    }
    // full: hand over up to the last whole UTF-8 character, keep its unfinished end for the next piece
    int cut = blen_;
    int j = blen_;
    while (j > 0 && ((unsigned char)buf_[j - 1] & 0xC0) == 0x80) j--;
    if (j > 0 && (unsigned char)buf_[j - 1] >= 0xC0) {
        unsigned char lead = (unsigned char)buf_[j - 1];
        int need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
        if (blen_ - (j - 1) < need) cut = j - 1;
    }
    if (cut == 0) cut = blen_;   // nothing whole (cannot happen with PIECE >= 4): hand it over anyway
    f_(ctx_, path_, 's', buf_, (size_t)cut, true);
    memmove(buf_, buf_ + cut, (size_t)(blen_ - cut));
    blen_ -= cut;
}

void Stream::put(char c) {
    if (blen_ == PIECE) flush(true);
    buf_[blen_++] = c;
}

void Stream::putCp(uint32_t cp) {
    char t[4];
    int n;
    if (cp < 0x80) t[0] = (char)cp, n = 1;
    else if (cp < 0x800) t[0] = (char)(0xC0 | (cp >> 6)), t[1] = (char)(0x80 | (cp & 0x3F)), n = 2;
    else if (cp < 0x10000)
        t[0] = (char)(0xE0 | (cp >> 12)), t[1] = (char)(0x80 | ((cp >> 6) & 0x3F)), t[2] = (char)(0x80 | (cp & 0x3F)), n = 3;
    else
        t[0] = (char)(0xF0 | (cp >> 18)), t[1] = (char)(0x80 | ((cp >> 12) & 0x3F)), t[2] = (char)(0x80 | ((cp >> 6) & 0x3F)),
        t[3] = (char)(0x80 | (cp & 0x3F)), n = 4;
    for (int i = 0; i < n; ++i) put(t[i]);
}

void Stream::literal() {
    lit_[llen_] = 0;
    char kind;
    if (!strcmp(lit_, "true") || !strcmp(lit_, "false")) kind = 'b';
    else if (!strcmp(lit_, "null")) kind = 'z';
    else if (lit_[0] == '-' || (lit_[0] >= '0' && lit_[0] <= '9')) kind = 'n';
    else {
        state_ = BAD;
        return;
    }
    if (f_) f_(ctx_, path_, kind, lit_, llen_, false);
    llen_ = 0;
    done();
}

// one byte; false when it is malformed
bool Stream::step(char c) {
    switch (state_) {
    case VALUE:
        if (isWs(c)) return true;
        any_ = true;
        if (c == '{') {
            if (!push(false)) return false;
            state_ = KEY_OR_CLOSE;
        } else if (c == '[') {
            if (!push(true)) return false;
            state_ = ELEM_OR_CLOSE;
        } else if (c == '"') {
            state_ = STR, blen_ = 0, hi_ = 0;
        } else if (c == '-' || (c >= '0' && c <= '9') || c == 't' || c == 'f' || c == 'n') {
            state_ = LITERAL, lit_[0] = c, llen_ = 1;
        } else
            return false;
        return true;
    case KEY_OR_CLOSE:
        if (isWs(c)) return true;
        if (c == '}') return close(), true;
        if (c != '"') return false;
        member();
        state_ = KEY;
        return true;
    case ELEM_OR_CLOSE:
        if (isWs(c)) return true;
        if (c == ']') return close(), true;
        element();
        state_ = VALUE;
        return step(c);
    case KEY:
        if (c == '"') state_ = COLON;
        else if (c == '\\') state_ = KEY_ESC;
        else pathAppend(c);
        return true;
    case KEY_ESC:   // keys are plain names: an escape is kept as the character it stands for (\u as '?')
        if (c == 'u') state_ = KEY_U, un_ = 0;
        else pathAppend(c == 'n' ? '\n' : c == 't' ? '\t' : c), state_ = KEY;
        return true;
    case KEY_U:
        if (hexVal(c) < 0) return false;
        if (++un_ == 4) pathAppend('?'), state_ = KEY;
        return true;
    case COLON:
        if (isWs(c)) return true;
        if (c != ':') return false;
        state_ = VALUE;
        return true;
    case STR:
        if (c == '"') {
            if (hi_) putCp(0xFFFD), hi_ = 0;
            flush(false);
            done();
        } else if (c == '\\') {
            state_ = STR_ESC;
        } else {
            if (hi_) putCp(0xFFFD), hi_ = 0;   // a high surrogate left alone
            put(c);
        }
        return true;
    case STR_ESC: {
        char m;
        switch (c) {
        case '"': m = '"'; break;
        case '\\': m = '\\'; break;
        case '/': m = '/'; break;
        case 'b': m = '\b'; break;
        case 'f': m = '\f'; break;
        case 'n': m = '\n'; break;
        case 'r': m = '\r'; break;
        case 't': m = '\t'; break;
        case 'u': state_ = STR_U, u_ = 0, un_ = 0; return true;
        default: return false;
        }
        if (hi_) putCp(0xFFFD), hi_ = 0;
        put(m);
        state_ = STR;
        return true;
    }
    case STR_U: {
        int v = hexVal(c);
        if (v < 0) return false;
        u_ = (u_ << 4) | (uint32_t)v;
        if (++un_ < 4) return true;
        state_ = STR;
        uint32_t cp = u_;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (hi_) putCp(0xFFFD);
            hi_ = (uint16_t)cp;
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            if (hi_) putCp(0x10000 + (((uint32_t)hi_ - 0xD800) << 10) + (cp - 0xDC00)), hi_ = 0;
            else putCp(0xFFFD);
        } else {
            if (hi_) putCp(0xFFFD), hi_ = 0;
            putCp(cp);
        }
        return true;
    }
    case LITERAL:
        if (isWs(c) || c == ',' || c == '}' || c == ']') {
            literal();
            if (state_ == BAD) return false;
            return state_ == END ? true : step(c);
        }
        if (llen_ == LIT) return false;
        lit_[llen_++] = c;
        return true;
    case AFTER: {
        if (isWs(c)) return true;
        Level &l = lv_[depth_ - 1];
        if (c == ',') {
            if (l.arr) {
                l.index++;
                element();
                state_ = VALUE;
            } else
                state_ = KEY_OR_CLOSE;
            return true;
        }
        if ((c == '}' && !l.arr) || (c == ']' && l.arr)) return close(), true;
        return false;
    }
    case END:
        return true;   // what follows one whole value is not read
    case BAD:
        return false;
    }
    return false;
}

bool Stream::feed(const char *p, size_t n) {
    for (size_t i = 0; i < n && state_ != BAD; ++i)
        if (!step(p[i])) state_ = BAD;
    return state_ != BAD;
}

}  // namespace fy::json
