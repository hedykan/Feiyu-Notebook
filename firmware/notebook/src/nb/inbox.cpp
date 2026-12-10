#include "inbox.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/ui/i18n.h"
#include "../core/fs/stream.h"
#include "../core/hal/hal.h"
#include "../core/hal/os.h"

namespace fy::nb::inbox {

namespace {
os::Mutex seqLock;

void kv(char *buf, int cap, int &n, const char *k, const char *v) {
    int w = snprintf(buf + n, cap - n, "%s=%s\n", k, v);
    if (w > 0) n = n + w < cap ? n + w : cap - 1;
}
void kvi(char *buf, int cap, int &n, const char *k, uint32_t v) {
    char s[16];
    snprintf(s, sizeof s, "%u", (unsigned)v);
    kv(buf, cap, n, k, s);
}
}  // namespace

void path(int seq, const char *ext, char *out, int cap) { snprintf(out, cap, "%s/%06d.%s", DIR, seq, ext); }
void segPath(int seq, int k, const char *ext, char *out, int cap) { snprintf(out, cap, "%s/%06d-%d.%s", DIR, seq, k, ext); }

bool readAll(const char *p, char *buf, int cap, int &n) {
    fs::Result r;
    long size = fs::size(sysId(), p, r);
    n = 0;
    if (size < 0 || size >= cap) return false;
    while (n < size) {
        int k = fs::readAt(sysId(), p, (uint32_t)n, buf + n, (int)size - n, r);
        if (k <= 0) return false;
        n += k;
    }
    buf[n] = 0;
    return true;
}

std::atomic<uint32_t> ver{0};
uint32_t version() { return ver; }

bool save(const Entry &e) {
    ++ver;
    char buf[640];
    int n = 0;
    char c[2] = {0, 0};
    kvi(buf, sizeof buf, n, "seq", (uint32_t)e.seq);
    c[0] = e.src, kv(buf, sizeof buf, n, "src", c);
    c[0] = e.state, kv(buf, sizeof buf, n, "state", c);
    kvi(buf, sizeof buf, n, "at", e.at);
    kvi(buf, sizeof buf, n, "up", e.up);
    kvi(buf, sizeof buf, n, "boot", e.boot);
    kvi(buf, sizeof buf, n, "segs", (uint32_t)e.segs);
    kvi(buf, sizeof buf, n, "ms", e.ms);
    kvi(buf, sizeof buf, n, "logged", e.logged);
    kvi(buf, sizeof buf, n, "tries", (uint32_t)e.tries);
    kv(buf, sizeof buf, n, "err", e.err);
    kv(buf, sizeof buf, n, "day", e.day);
    kv(buf, sizeof buf, n, "block", e.block);
    kv(buf, sizeof buf, n, "said", e.said);
    kvi(buf, sizeof buf, n, "her", e.her);
    char p[48];
    path(e.seq, "txt", p, sizeof p);
    return fs::write(sysId(), p, buf, (size_t)n).ok();
}

bool load(int seq, Entry &e) {
    char p[48], buf[640];
    int n;
    path(seq, "txt", p, sizeof p);
    if (!readAll(p, buf, sizeof buf, n)) return false;
    e = Entry{};
    for (char *line = buf; *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = 0;
            const char *k = line, *v = eq + 1;
            uint32_t u = (uint32_t)strtoul(v, nullptr, 10);
            if (!strcmp(k, "seq")) e.seq = (int)u;
            else if (!strcmp(k, "src")) e.src = v[0];
            else if (!strcmp(k, "state")) e.state = v[0];
            else if (!strcmp(k, "at")) e.at = u;
            else if (!strcmp(k, "up")) e.up = u;
            else if (!strcmp(k, "boot")) e.boot = u;
            else if (!strcmp(k, "segs")) e.segs = (int)u;
            else if (!strcmp(k, "ms")) e.ms = u;
            else if (!strcmp(k, "logged")) e.logged = u != 0;
            else if (!strcmp(k, "tries")) e.tries = (int)u;
            else if (!strcmp(k, "err")) snprintf(e.err, sizeof e.err, "%s", v);
            else if (!strcmp(k, "day")) snprintf(e.day, sizeof e.day, "%s", v);
            else if (!strcmp(k, "block")) snprintf(e.block, sizeof e.block, "%s", v);
            else if (!strcmp(k, "said")) snprintf(e.said, sizeof e.said, "%s", v);
            else if (!strcmp(k, "her")) e.her = u != 0;
        }
        if (!end) break;
        line = end + 1;
    }
    // before D39 a dropped entry was only marked by these words in place of what she said
    if (!strcmp(e.said, "对肥鱼说的话，没有记") || !strcmp(e.said, "Said to Feiyu, not taken down")) e.her = true, e.said[0] = 0;
    return e.seq == seq;
}

bool remove(int seq) {
    ++ver;
    char p[48];
    for (int k = 0; k < MAX_SEGS; ++k) {
        segPath(seq, k, "pcm", p, sizeof p), fs::remove(sysId(), p);
        segPath(seq, k, "txt", p, sizeof p), fs::remove(sysId(), p);
    }
    path(seq, "text", p, sizeof p), fs::remove(sysId(), p);
    path(seq, "notes", p, sizeof p), fs::remove(sysId(), p);
    path(seq, "her", p, sizeof p), fs::remove(sysId(), p);
    path(seq, "txt", p, sizeof p);
    return fs::remove(sysId(), p).ok();
}

int newSeq() {
    os::Lock l(seqLock);
    int s = hal::keepGet("nb.seq", 0) + 1;
    hal::keepSet("nb.seq", s);
    return s;
}

void floorSeq(int seq) {
    os::Lock l(seqLock);
    if (hal::keepGet("nb.seq", 0) < seq) hal::keepSet("nb.seq", seq);
}

uint32_t bootNo() { return (uint32_t)hal::keepGet("nb.boot", 0); }
void countBoot() { hal::keepSet("nb.boot", hal::keepGet("nb.boot", 0) + 1); }

namespace {
// the listing, one "name size" line at a time: entry numbers kept, the latest cap of them
struct Seqs : fs::Sink {
    int *out, cap, n = 0;
    char line[64];
    int len = 0;
    Seqs(int *o, int c) : out(o), cap(c) {}
    void put(const char *s, size_t k, bool eol) override {
        for (size_t i = 0; i < k && len < (int)sizeof line - 1; ++i) line[len++] = s[i];
        if (!eol) return;
        line[len] = 0;
        len = 0;
        // "000012.txt 312"
        if (strlen(line) < 11 || strncmp(line + 6, ".txt ", 5)) return;
        for (int i = 0; i < 6; ++i)
            if (line[i] < '0' || line[i] > '9') return;
        int seq = atoi(line);
        if (n < cap) out[n++] = seq;
        else {   // keep the largest cap: replace the smallest
            int lo = 0;
            for (int i = 1; i < n; ++i)
                if (out[i] < out[lo]) lo = i;
            if (seq > out[lo]) out[lo] = seq;
        }
    }
};
}  // namespace

int list(int *seqs, int cap, bool newestFirst) {
    Seqs s(seqs, cap);
    fs::list(sysId(), DIR, s);
    for (int i = 1; i < s.n; ++i)   // a few dozen: insertion sort
        for (int j = i; j > 0 && (newestFirst ? seqs[j] > seqs[j - 1] : seqs[j] < seqs[j - 1]); --j) {
            int t = seqs[j];
            seqs[j] = seqs[j - 1], seqs[j - 1] = t;
        }
    return s.n;
}

const char *stateName(char s) {
    switch (s) {
    case REC: return tr("录音中", "recording");
    case ASR: return tr("待转写", "to hear");
    case GIVE: return tr("交给肥鱼", "with Feiyu");
    case ORG: return tr("待整理", "to organise");
    case DONE: return tr("已整理", "done");
    case FAIL: return tr("失败", "failed");
    }
    return "?";
}

const char *label(char s, bool her) { return her && s == DONE ? tr("对肥鱼", "to Feiyu") : stateName(s); }

}  // namespace fy::nb::inbox
