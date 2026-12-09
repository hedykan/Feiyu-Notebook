#include "text.h"

#include <stdio.h>
#include <string.h>

namespace fy::text {

bool copyN(char *out, size_t cap, const char *s, size_t n) {
    if (!out || !cap) return false;
    out[0] = 0;
    if (!s) s = "";
    if (n >= cap) return false;
    memcpy(out, s, n);
    out[n] = 0;
    return true;
}

bool copy(char *out, size_t cap, const char *s) { return copyN(out, cap, s, s ? strlen(s) : 0); }

bool vformat(char *out, size_t cap, const char *fmt, va_list ap) {
    if (!out || !cap) return false;
    int n = vsnprintf(out, cap, fmt, ap);
    if (n < 0 || (size_t)n >= cap) {
        out[0] = 0;
        return false;
    }
    return true;
}

bool format(char *out, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    bool ok = vformat(out, cap, fmt, ap);
    va_end(ap);
    return ok;
}

size_t whole(const char *s, size_t n) {
    size_t i = n;
    while (i > 0 && ((unsigned char)s[i - 1] & 0xC0) == 0x80) i--;   // back over continuation bytes
    if (i == 0) return n;                                              // no lead byte: leave it
    unsigned char lead = (unsigned char)s[i - 1];
    size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    return n - (i - 1) >= need ? n : i - 1;
}

bool shown(char *out, size_t cap, const char *s) {
    if (!out || !cap) return false;
    if (!s) s = "";
    size_t n = strlen(s);
    if (n < cap) {
        memcpy(out, s, n + 1);
        return false;
    }
    size_t mark = strlen(MARK);
    if (cap <= mark) {   // no room even for the mark
        out[0] = 0;
        return true;
    }
    size_t k = whole(s, cap - 1 - mark);
    memcpy(out, s, k);
    memcpy(out + k, MARK, mark + 1);
    return true;
}

void markCut(char *out, size_t cap, size_t full) {
    if (full < cap || cap < 24) return;
    char tail[24];
    // the kept part is known only after the tail's length is: the tail is sized for the most it can say
    int room = snprintf(tail, sizeof tail, "%s(+%u)", MARK, (unsigned)full);
    size_t keep = whole(out, cap - 1 - (size_t)room);
    snprintf(tail, sizeof tail, "%s(+%u)", MARK, (unsigned)(full - keep));
    memcpy(out + keep, tail, strlen(tail) + 1);
}

size_t vline(char *out, size_t cap, const char *fmt, va_list ap) {
    int n = vsnprintf(out, cap, fmt, ap);
    if (n < 0) return out[0] = 0, 0;
    markCut(out, cap, (size_t)n);
    return (size_t)n;
}

size_t line(char *out, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    size_t n = vline(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

}  // namespace fy::text
