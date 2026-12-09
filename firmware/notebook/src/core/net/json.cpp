#include "json.h"

#include <stdint.h>
#include <string.h>

namespace fy::json {

namespace {

constexpr int PATH = 160, DEPTH = 12;

struct W {
    char *p, *end;
    Visit visit;
    void *ctx;
    char path[PATH];
    int len = 0;
    int depth = 0;

    void ws() {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
    }
    // append ".part" (or "part" at the root) to the path; returns the old length to restore
    int push(const char *s, size_t n) {
        int old = len;
        if (len && len < PATH - 1) path[len++] = '.';
        for (size_t i = 0; i < n && len < PATH - 1; ++i) path[len++] = s[i];
        path[len] = 0;
        return old;
    }
    void pop(int old) {
        len = old;
        path[len] = 0;
    }

    static int hex(char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    }
    bool hex4(const char *q, uint32_t &v) {
        v = 0;
        for (int i = 0; i < 4; ++i) {
            if (q + i >= end || hex(q[i]) < 0) return false;
            v = v << 4 | (uint32_t)hex(q[i]);
        }
        return true;
    }

    // a string at p (just past its opening quote): unescaped in place; out/n the result
    bool str(char *&out, size_t &n) {
        char *w = p;
        out = p;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c != '\\') {
                *w++ = c;
                continue;
            }
            if (p >= end) return false;
            char e = *p++;
            switch (e) {
            case 'n': *w++ = '\n'; break;
            case 't': *w++ = '\t'; break;
            case 'r': *w++ = '\r'; break;
            case 'b': *w++ = '\b'; break;
            case 'f': *w++ = '\f'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(p, cp)) return false;
                p += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= end && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo;
                    if (hex4(p + 2, lo) && lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                if (cp < 0x80) *w++ = (char)cp;
                else if (cp < 0x800) *w++ = (char)(0xC0 | cp >> 6), *w++ = (char)(0x80 | (cp & 63));
                else if (cp < 0x10000) *w++ = (char)(0xE0 | cp >> 12), *w++ = (char)(0x80 | (cp >> 6 & 63)), *w++ = (char)(0x80 | (cp & 63));
                else
                    *w++ = (char)(0xF0 | cp >> 18), *w++ = (char)(0x80 | (cp >> 12 & 63)), *w++ = (char)(0x80 | (cp >> 6 & 63)),
                    *w++ = (char)(0x80 | (cp & 63));
                break;
            }
            default: *w++ = e;   // \" \\ \/
            }
        }
        if (p >= end) return false;
        n = (size_t)(w - out);
        p++;   // the closing quote
        return true;
    }

    bool value() {
        ws();
        if (p >= end) return false;
        if (*p == '{') {
            if (++depth > DEPTH) return false;
            p++;
            ws();
            if (p < end && *p == '}') {
                p++, depth--;
                return true;
            }
            for (;;) {
                ws();
                if (p >= end || *p != '"') return false;
                p++;
                char *k;
                size_t kn;
                if (!str(k, kn)) return false;
                // the key is copied into the path before the value may overwrite it
                int old = push(k, kn);
                ws();
                if (p >= end || *p != ':') return false;
                p++;
                if (!value()) return false;
                pop(old);
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') {
                    p++, depth--;
                    return true;
                }
                return false;
            }
        }
        if (*p == '[') {
            if (++depth > DEPTH) return false;
            p++;
            ws();
            if (p < end && *p == ']') {
                p++, depth--;
                return true;
            }
            for (int i = 0;; ++i) {
                char idx[12];
                int k = 0, v = i;
                char rev[12];
                do rev[k++] = (char)('0' + v % 10), v /= 10;
                while (v);
                for (int j = 0; j < k; ++j) idx[j] = rev[k - 1 - j];
                int old = push(idx, (size_t)k);
                if (!value()) return false;
                pop(old);
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') {
                    p++, depth--;
                    return true;
                }
                return false;
            }
        }
        if (*p == '"') {
            p++;
            char *s;
            size_t n;
            if (!str(s, n)) return false;
            visit(ctx, path, 's', s, n);
            return true;
        }
        if (end - p >= 4 && !strncmp(p, "true", 4)) {
            visit(ctx, path, 'b', p, 4);
            p += 4;
            return true;
        }
        if (end - p >= 5 && !strncmp(p, "false", 5)) {
            visit(ctx, path, 'b', p, 5);
            p += 5;
            return true;
        }
        if (end - p >= 4 && !strncmp(p, "null", 4)) {
            visit(ctx, path, 'z', p, 4);
            p += 4;
            return true;
        }
        char *b = p;
        while (p < end && (*p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E' || (*p >= '0' && *p <= '9'))) p++;
        if (p == b) return false;
        visit(ctx, path, 'n', b, (size_t)(p - b));
        return true;
    }
};

}  // namespace

bool walk(char *buf, size_t n, Visit visit, void *ctx) {
    W w;
    w.p = buf, w.end = buf + n, w.visit = visit, w.ctx = ctx;
    w.path[0] = 0;
    if (!w.value()) return false;
    w.ws();
    return w.p == w.end;
}

}  // namespace fy::json
