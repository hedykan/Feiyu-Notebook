#include "spool.h"

#include <stdio.h>
#include <string.h>

#include "../fs/fs.h"

namespace fy::net {

namespace {

fs::Id sys() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

int b64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;   // '=' padding, line breaks: ignored
}

}  // namespace

Spool::Spool(const char *jsonPath, const char *dir) {
    snprintf(json_, sizeof json_, "%s", jsonPath);
    snprintf(dir_, sizeof dir_, "%s", dir);
    reset();
}

void Spool::path(int n, char *out, int cap) const { snprintf(out, cap, "%s/%d.png", dir_, n); }

void Spool::reset() {   // a retry starts the files over
    jn_ = pn_ = n_ = st_ = bits_ = 0;
    acc_ = 0;
    jsonBytes_ = 0;
    tail_[0] = 0;
    prefix_ = escaped_ = false;
    ok_ = true;
    why_[0] = 0;
    fs::Result r = fs::write(sys(), json_, "", 0);
    if (!r.ok()) ok_ = false, snprintf(why_, sizeof why_, "%s", r.why);
}

void Spool::begin(int status) { status_ = status; }

bool Spool::flushJson() {
    if (!jn_ || !ok_) return ok_;
    fs::Result r = fs::append(sys(), json_, jbuf_, (size_t)jn_);
    jsonBytes_ += (uint32_t)jn_;
    jn_ = 0;
    if (!r.ok()) ok_ = false, snprintf(why_, sizeof why_, "%s", r.why);
    return ok_;
}

bool Spool::flushPic() {
    if (!pn_ || !ok_) return ok_;
    char p[120];
    path(n_, p, sizeof p);
    fs::Result r = fs::append(sys(), p, pbuf_, (size_t)pn_);
    pn_ = 0;
    if (!r.ok()) ok_ = false, snprintf(why_, sizeof why_, "%s", r.why);
    return ok_;
}

void Spool::put(char c) {
    if (jn_ == (int)sizeof jbuf_) flushJson();
    jbuf_[jn_++] = c;
    if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
        size_t l = strlen(tail_);
        if (l == sizeof tail_ - 1) memmove(tail_, tail_ + 1, l--);
        tail_[l] = c, tail_[l + 1] = 0;
    }
}

void Spool::picByte(uint8_t b) {
    if (pn_ == (int)sizeof pbuf_) flushPic();
    pbuf_[pn_++] = (char)b;
}

bool Spool::data(const char *p, size_t n) {
    for (size_t i = 0; i < n && ok_; ++i) {
        char c = p[i];
        if (st_ == 2) {   // inside a picture: decode until the closing quote
            if (escaped_) {
                escaped_ = false;
            } else if (c == '\\') {
                escaped_ = true;
                continue;
            } else if (c == '"') {
                flushPic();
                put('"');
                n_++, st_ = 0, bits_ = 0, acc_ = 0;
                continue;
            }
            // a PNG's base64 starts with 'i' (its signature); a data: URL with 'd': skip to the comma
            if (first_) {
                first_ = false;
                if (c == 'd') prefix_ = true;
            }
            if (prefix_) {
                if (c == ',') prefix_ = false;
                continue;
            }
            int v = b64(c);
            if (v < 0) continue;
            acc_ = acc_ << 6 | (uint32_t)v, bits_ += 6;
            if (bits_ >= 8) bits_ -= 8, picByte((uint8_t)(acc_ >> bits_));
            continue;
        }
        if (st_ == 1) {   // after "base64": wait for the opening quote
            if (c == '"') {
                put('"');
                char at[12];
                int k = snprintf(at, sizeof at, "@%d", n_);
                for (int j = 0; j < k; ++j) put(at[j]);
                char pth[120];
                path(n_, pth, sizeof pth);
                fs::Result r = fs::write(sys(), pth, "", 0);
                if (!r.ok()) {
                    ok_ = false;
                    snprintf(why_, sizeof why_, "%s", r.why);
                    break;
                }
                st_ = 2, first_ = true, prefix_ = false, escaped_ = false;
                continue;
            }
            put(c);
            if (c != ' ' && c != '\n' && c != '\r' && c != '\t') st_ = 0;
            continue;
        }
        put(c);
        size_t l = strlen(tail_);
        if (l >= 9 && !strcmp(tail_ + l - 9, "\"base64\":")) st_ = 1;
    }
    return ok_;
}

bool Spool::finish() {
    flushPic();
    flushJson();
    return ok_;
}

}  // namespace fy::net
