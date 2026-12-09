#include "stream.h"
#include "../text/text.h"
#include <stdlib.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace fy::fs {

void TextOut::str(const char *s) {
    if (s) write(s, strlen(s));
}

// whole, however long (D125: past 160 bytes the rest was dropped, mid-character, and a manual read
// "map.tx## 内存"): a longer text is formatted again in a block of its size; with no memory for that,
// cut on a whole character and marked
void TextOut::fmt(const char *f, ...) {
    char b[160];
    va_list ap, again;
    va_start(ap, f);
    va_copy(again, ap);
    int n = vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    if (n < (int)sizeof b) {
        va_end(again);
        if (n > 0) write(b, (size_t)n);
        return;
    }
    char *big = static_cast<char *>(malloc((size_t)n + 1));
    if (big) {
        vsnprintf(big, (size_t)n + 1, f, again);
        write(big, (size_t)n);
        free(big);
    } else {
        text::markCut(b, sizeof b, (size_t)n);
        write(b, strlen(b));
    }
    va_end(again);
}

void TextOut::json(const char *s) {
    write("\"", 1);
    if (!s) s = "";
    const char *run = s;
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        if (s > run) write(run, (size_t)(s - run));
        char e[8];
        switch (c) {
        case '"': write("\\\"", 2); break;
        case '\\': write("\\\\", 2); break;
        case '\n': write("\\n", 2); break;
        case '\r': write("\\r", 2); break;
        case '\t': write("\\t", 2); break;
        default:
            snprintf(e, sizeof e, "\\u%04x", c);
            write(e, 6);
        }
        run = s + 1;
    }
    if (s > run) write(run, (size_t)(s - run));
    write("\"", 1);
}

LineWindow::LineWindow(Sink &sink, int start, int count) : sink_(sink), start_(start < 1 ? 1 : start), count_(count < 0 ? 0 : count) {
    if (count_ > 1000000000 - start_) count_ = 1000000000 - start_;
}

void LineWindow::write(const char *s, size_t n) {
    while (n) {
        const char *nl = (const char *)memchr(s, '\n', n);
        size_t seg = nl ? (size_t)(nl - s) : n;
        if (line_ >= start_ && line_ < start_ + count_) {
            if (seg || nl) sink_.put(s, seg, nl != nullptr);
            if (nl) {
                delivered_++;
                partial_ = false;
            } else if (seg)
                partial_ = true;
        } else if (line_ >= start_ + count_)
            after_ += (uint32_t)(seg + (nl ? 1 : 0));
        if (nl) {
            line_++;
            midLine_ = false;
            s += seg + 1;
            n -= seg + 1;
        } else {
            if (seg) midLine_ = true;
            n = 0;
        }
    }
}

void LineWindow::finish() {
    if (!midLine_) return;
    if (line_ >= start_ && line_ < start_ + count_) {
        sink_.put("", 0, true);
        delivered_++;
        partial_ = false;
    }
    line_++;
    midLine_ = false;
}

}  // namespace fy::fs
