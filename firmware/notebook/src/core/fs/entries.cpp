#include "entries.h"

#include <new>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../text/text.h"

namespace fy::fs {

void Entries::fail(const char *fmt, ...) {
    if (err[0]) return;   // the first reason
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, sizeof err, fmt, ap);
    va_end(ap);
}

void Entries::put(const char *s, size_t n, bool eol) {
    if (failed()) return;
    size_t room = sizeof line_ - 1 - len_;
    if (n > room) n = room, long_ = true;
    memcpy(line_ + len_, s, n);
    len_ += n;
    if (!eol) return;
    line_[len_] = 0;
    bool cut = long_;
    len_ = 0, long_ = false;
    if (!line_[0]) return;
    bool dir = false;
    uint32_t size = 0;
    size_t l = strlen(line_);
    if (line_[l - 1] == '/') {
        dir = true;
        line_[l - 1] = 0;
    } else if (char *sp = strrchr(line_, ' ')) {
        size = (uint32_t)strtoul(sp + 1, nullptr, 10);
        *sp = 0;
    }
    if (cut || strlen(line_) >= NAME_LEN) {
        char head[24];
        text::copyN(head, sizeof head, line_, text::whole(line_, 16));
        tooLong(head, dir);
        return;
    }
    entry(line_, dir, size);
}

bool Entries::tooLong(const char *head, bool) {
    fail("a name in the folder is longer than %u bytes (\"%s...\")", (unsigned)NAME_LEN - 1, head);
    return false;
}

bool Folder::entry(const char *name, bool dir, uint32_t size) {
    if (n >= cap) {
        fail("more than %d entries (at most %d are read here)", cap, cap);
        return false;
    }
    text::copy(e[n].name, sizeof e[n].name, name);
    e[n].dir = dir, e[n].size = size;
    n++;
    return true;
}

Result listAll(const Id &id, const char *path, Entries &sink) {
    Result r = list(id, path, sink);
    if (r.ok() && sink.failed()) {
        r.err = Err::IO;
        snprintf(r.why, sizeof r.why, "%s: %s", path, sink.err);
    }
    return r;
}

}  // namespace fy::fs
