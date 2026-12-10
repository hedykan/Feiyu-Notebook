#include "log.h"

#include "../text/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../hal/hal.h"
#include "../hal/os.h"
#include "../task/tasks.h"
#include "card.h"

namespace fy::logs {

namespace {

char outBuf[RAM_BYTES[OUT]], errBuf[RAM_BYTES[ERR]], bootBuf[RAM_BYTES[BOOT]];
struct Ring {
    char *buf;
    int cap;
    int len;
    uint32_t dropped;
};
Ring rings[STREAMS] = {{outBuf, RAM_BYTES[OUT], 0, 0}, {errBuf, RAM_BYTES[ERR], 0, 0}, {bootBuf, RAM_BYTES[BOOT], 0, 0}};
os::Mutex m;
bool flushQueued = false;   // guarded by m
uint32_t lastFlush = 0, droppedTotal = 0;
const char *const NAMES[STREAMS] = {"out", "err", "boot"};
const char *const PATHS[STREAMS] = {"/feiyu-notebook/log/out", "/feiyu-notebook/log/err", "/feiyu-notebook/log/boot"};

void flushJob(const char *) { flush(); }

}  // namespace

const char *name(Stream s) { return NAMES[s]; }
const char *cardPath(Stream s) { return PATHS[s]; }

bool byName(const char *n, Stream &out) {
    for (int i = 0; i < STREAMS; ++i)
        if (!strcmp(n, NAMES[i])) {
            out = (Stream)i;
            return true;
        }
    return false;
}

// a log line: past LINE bytes cut on a whole character and marked "…(+N)" (D125 R6, A22: cut at
// 160, mid-character, unmarked)
void put(Stream s, const char *f, ...) {
    char line[LINE + 1];   // and its line break
    int n = snprintf(line, LINE, "[%u] ", (unsigned)hal::ms());
    va_list ap;
    va_start(ap, f);
    text::vline(line + n, (size_t)(LINE - n), f, ap);
    va_end(ap);
    n = (int)strlen(line);
    line[n++] = '\n';
    os::Lock g(m);
    Ring &r = rings[s];
    if (r.len + n > r.cap) {
        r.dropped++;
        droppedTotal++;
        return;
    }
    memcpy(r.buf + r.len, line, n);
    r.len += n;
}

void poll(uint32_t now) {
    if (card::state() != card::State::Mounted) return;
    bool due = false;
    {
        os::Lock g(m);
        if (flushQueued) return;
        for (auto &r : rings)
            if (r.len || r.dropped) due = due || now - lastFlush >= FLUSH_MS || r.len > r.cap / 2;
        if (!due) return;
        flushQueued = true;
        lastFlush = now;
    }
    if (!tasks::storage(flushJob, "")) {
        os::Lock g(m);
        flushQueued = false;
    }
}

void flush() {
    char copy[RAM_BYTES[OUT] + 48];
    for (int i = 0; i < STREAMS; ++i) {
        int taken, n;
        uint32_t lost;
        {
            os::Lock g(m);
            taken = rings[i].len;
            lost = rings[i].dropped;
            memcpy(copy, rings[i].buf, taken);
        }
        n = taken;
        if (lost) n += snprintf(copy + n, sizeof copy - n, "(%u lines dropped: log buffer full)\n", (unsigned)lost);
        if (!n) continue;
        fs::Result r;
        if (!card::usable(r)) break;   // no card: the lines stay in RAM
        r = card::append(PATHS[i], copy, (size_t)n, CAP_BYTES[i]);
        if (!r.ok()) break;
        os::Lock g(m);   // lines added meanwhile stay; the ones written go
        memmove(rings[i].buf, rings[i].buf + taken, rings[i].len - taken);
        rings[i].len -= taken;
        rings[i].dropped -= lost;
    }
    os::Lock g(m);
    flushQueued = false;
}

void bootRecord(const char *version, const char *reset, const char *cardState) {
    put(BOOT, "boot version=%s reset=%s card=%s", version, reset, cardState);
    flush();
}

void ram(Stream s, fs::TextOut &out) {
    char copy[RAM_BYTES[OUT]];
    int n;
    {
        os::Lock g(m);
        n = rings[s].len;
        memcpy(copy, rings[s].buf, n);
    }
    out.write(copy, (size_t)n);
}

uint32_t dropped() {
    os::Lock g(m);
    return droppedTotal;
}

}  // namespace fy::logs
