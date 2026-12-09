#include "transcript.h"

#include "../text/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <initializer_list>

#include "../app/app.h"
#include "../clock/clock.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/os.h"
#include "../task/tasks.h"

namespace fy::transcript {

namespace {

constexpr int MAX_LINES = 256;

os::Mutex mu;
// the window: whole lines of the stream from winStart
char win[WINDOW];
int winLen = 0;
uint32_t winStart = 0;
bool winAtEnd = true;
uint16_t lineAt[MAX_LINES];
int nlines = 0;
// lines not on the card yet (they follow the card's bytes in the stream)
char pend[PENDING];
int pendLen = 0;
uint32_t oldSize = 0, curSize = 0;   // the files' bytes (as this module wrote or found them)
std::atomic<uint32_t> ver{1};
std::atomic<int> freshN{0};
std::atomic<bool> busy{false};       // a load or a flush is queued for the storage task
std::atomic<int> stepNow{0};
std::atomic<bool> flushQueued{false};   // a flush job waits for the storage task
bool started = false;

fs::Id sys() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

void reindex() {
    nlines = 0;
    int s = 0;
    for (int i = 0; i < winLen && nlines < MAX_LINES; ++i)
        if (win[i] == '\n') lineAt[nlines++] = (uint16_t)s, s = i + 1;
    ver++;
}

// one escaped field into out (at most cap bytes); bytes written
// p[0..n) escaped into out[cap]: whole characters only; used: the source bytes taken
int escape(const char *p, int n, char *out, int cap, int *used = nullptr) {
    int k = 0, i = 0;
    for (; i < n && p[i]; ++i) {
        char c = p[i], e = 0;
        if (c == '\\') e = '\\';
        else if (c == '\t') e = 't';
        else if (c == '\n') e = 'n';
        else if (c == '\r') continue;
        if (e) {
            if (k + 2 > cap) break;
            out[k++] = '\\', out[k++] = e;
        } else {
            if (k + 1 > cap) break;
            out[k++] = c;
        }
    }
    if (i < n && p[i]) {   // stopped short: not inside a character (escapes are ASCII)
        int w = (int)text::whole(out, (size_t)k);
        i -= k - w, k = w;
    }
    if (used) *used = i;
    return k;
}

int escLen(const char *p, int n) {
    int k = 0;
    for (int i = 0; i < n && p[i]; ++i) k += (p[i] == '\\' || p[i] == '\t' || p[i] == '\n') ? 2 : p[i] == '\r' ? 0 : 1;
    return k;
}

// the window takes a line (at the end of the stream)
void toWindow(const char *line, int n) {
    if (!winAtEnd) {
        freshN++;
        ver++;
        return;
    }
    if (n > WINDOW) return;
    int drop = 0;
    while (winLen - drop + n > WINDOW) {   // whole lines off the top
        const char *nl = (const char *)memchr(win + drop, '\n', (size_t)(winLen - drop));
        drop = nl ? (int)(nl - win) + 1 : winLen;
    }
    if (drop) {
        memmove(win, win + drop, (size_t)(winLen - drop));
        winLen -= drop;
        winStart += (uint32_t)drop;
    }
    memcpy(win + winLen, line, (size_t)n);
    winLen += n;
    reindex();
}

// lock held: pending lines to the card; rotates the file when it is full
void flushLocked() {
    if (!pendLen) return;
    fs::Result r = fs::append(sys(), PATH, pend, (size_t)pendLen);
    if (r.ok()) curSize += (uint32_t)pendLen;
    else logs::put(logs::ERR, "transcript: %s", r.why);   // the lines go: a full card must not stop her
    pendLen = 0;
    if (curSize < ROTATE_AT) return;
    // the file becomes the old one, renamed (11-22: copying 256 KB on the storage task held it past the
    // watchdog and rebooted the console mid-task)
    fs::remove(sys(), OLD_PATH);
    if (!fs::rename(sys(), PATH, OLD_PATH).ok()) {   // could not: start over rather than grow without end
        fs::remove(sys(), PATH);
        curSize = 0, oldSize = 0, winStart = 0, winLen = 0, nlines = 0, winAtEnd = true;
        ver++;
        return;
    }
    uint32_t gone = oldSize;   // the stream loses the old file's bytes
    oldSize = curSize, curSize = 0;
    if (winStart >= gone) winStart -= gone;
    else winStart = 0, winLen = 0, nlines = 0, winAtEnd = true;   // it was in what went: start over at the end
    ver++;
}

// lock held: stream bytes [off, off+cap) from the files (pending must be flushed); bytes read
int readStream(uint32_t off, char *out, int cap) {
    int got = 0;
    fs::Result r;
    while (got < cap) {
        uint32_t at = off + (uint32_t)got;
        int k;
        if (at < oldSize) k = fs::readAt(sys(), OLD_PATH, at, out + got, (int)((oldSize - at) < (uint32_t)(cap - got) ? oldSize - at : (uint32_t)(cap - got)), r);
        else if (at < oldSize + curSize) k = fs::readAt(sys(), PATH, at - oldSize, out + got, cap - got, r);
        else break;
        if (k <= 0) break;
        got += k;
    }
    return got;
}

// lock held, storage task: the window = whole lines of the stream from near `from`
void loadLocked(uint32_t from, bool alignForward) {
    flushLocked();
    uint32_t tot = oldSize + curSize;
    if (from > tot) from = tot;
    int n = readStream(from, win, WINDOW);
    int s = 0;
    if (alignForward && from > 0) {   // from may be inside a line: start at the next one
        const char *nl = (const char *)memchr(win, '\n', (size_t)n);
        s = nl ? (int)(nl - win) + 1 : n;
    }
    int e = n;
    while (e > s && win[e - 1] != '\n') e--;   // a cut line at the end goes
    memmove(win, win + s, (size_t)(e - s));
    winLen = e - s;
    winStart = from + (uint32_t)s;
    winAtEnd = winStart + (uint32_t)winLen >= tot;
    if (winAtEnd) freshN = 0;
    reindex();
}

struct LoadReq {
    uint32_t from;
    bool align;
};
LoadReq req;

void loadJob(const char *) {
    {
        os::Lock l(mu);
        loadLocked(req.from, req.align);
    }
    busy = false;
    app().invalidate();
}

void queueLoad(uint32_t from, bool align) {
    if (busy.exchange(true)) return;
    req = {from, align};
    if (!tasks::storage(loadJob, "")) busy = false;
}

void flushJob(const char *) {
    flushQueued = false;
    os::Lock l(mu);
    flushLocked();
}

void sizesJob(const char *) {
    {
        os::Lock l(mu);
        fs::Result r;
        long o = fs::size(sys(), OLD_PATH, r), c = fs::size(sys(), PATH, r);
        oldSize = o > 0 ? (uint32_t)o : 0;
        curSize = c > 0 ? (uint32_t)c : 0;
        started = true;
        uint32_t tot = oldSize + curSize + (uint32_t)pendLen;
        loadLocked(tot > (uint32_t)WINDOW ? tot - WINDOW : 0, true);
        // lines added before this ran had no flush to go with them (the test that read chat.log
        // right after found them missing, now and then): to the card now
        if (pendLen) flushLocked();
    }
    busy = false;
    app().invalidate();
}

}  // namespace

// ---- writing

void add(Kind k, const Field *f, int n) {
    if (n > FIELDS) {
        logs::put(logs::ERR, "transcript: a %c entry of %d fields, at most %d", (char)k, n, FIELDS);
        return;
    }
    char head[24];
    int hn = snprintf(head, sizeof head, "%c%d\t%u", (char)k, stepNow.load(), (unsigned)clock::now());
    // every field goes in (D125 A19: the line was cut where the room ended, mid-character, and the
    // fields after it - the fixed ones at the end - were lost); a line too long for the pending
    // room has its longest field cut on a whole character and marked "…(+N)"
    int lens[FIELDS], srcN[FIELDS], total = hn + 1, big = 0;
    for (int i = 0; i < n; ++i) {
        const char *p = f[i].p ? f[i].p : "";
        srcN[i] = f[i].n < 0 ? (int)strlen(p) : f[i].n;
        lens[i] = escLen(p, srcN[i]);
        total += 1 + lens[i];
        if (lens[i] > lens[big]) big = i;
    }
    constexpr int MARK_ROOM = 16;   // "…(+NNNNN)"
    int over = total - PENDING;
    if (over > 0 && (n == 0 || lens[big] < over + MARK_ROOM)) {
        logs::put(logs::ERR, "transcript: a %c entry of %d bytes does not fit %d", (char)k, total, PENDING);
        return;
    }
    int need = over > 0 ? PENDING : total;
    bool front = os::isFront(), storage = tasks::onStorage();
    // Only the storage task touches the card while holding the lock (another task waiting on the
    // storage task with the lock held deadlocks against a flush job there): a task with no room asks
    // the storage task to write the pending lines out, without the lock, then goes on
    if (!front && !storage && started) {
        bool full;
        {
            os::Lock l(mu);
            full = PENDING - pendLen < need;
        }
        if (full) tasks::storageWait([](void *) { flush(); }, nullptr);
    }
    os::Lock l(mu);
    if (storage && started && PENDING - pendLen < need) flushLocked();
    int room = PENDING - pendLen;
    if (need > room) {
        logs::put(logs::ERR, "transcript: no room for a %c entry of %d bytes (%d free; the card did not take the waiting lines)", (char)k,
                  need, room);
        return;
    }
    char *line = pend + pendLen;
    int len = hn;
    memcpy(line, head, (size_t)hn);
    for (int i = 0; i < n; ++i) {
        const char *p = f[i].p ? f[i].p : "";
        line[len++] = '\t';
        if (over > 0 && i == big) {
            int used = 0;
            len += escape(p, srcN[i], line + len, lens[i] - over - MARK_ROOM, &used);
            len += snprintf(line + len, MARK_ROOM, "%s(+%d)", text::MARK, srcN[i] - used);
        } else
            len += escape(p, srcN[i], line + len, lens[i]);
    }
    line[len++] = '\n';
    pendLen += len;
    toWindow(line, len);
    // to the card soon, by the storage task (one job queued at a time)
    if (started && !flushQueued.exchange(true) && !tasks::storage(flushJob, "")) flushQueued = false;
    if (!started && !busy) begin();   // its start did not get queued: again
}

void add(Kind k, const char *a, const char *b, const char *c, const char *d) {
    Field f[4];
    int n = 0;
    for (const char *s : {a, b, c, d}) {
        if (!s) break;
        f[n++] = {s, -1};
    }
    add(k, f, n);
}

void setStep(int n) { stepNow = n; }
int step() { return stepNow; }

void flush() {
    if (!tasks::onStorage()) {   // the card is the storage task's: there, without this task holding the lock
        if (!os::isFront()) tasks::storageWait([](void *) { flush(); }, nullptr);
        return;
    }
    os::Lock l(mu);
    if (started) flushLocked();
}

void begin() {
    busy = true;
    if (!tasks::storage(sizesJob, "")) {   // tried again with the next line added
        busy = false;
        logs::put(logs::ERR, "transcript: not started (the storage queue is full); its lines wait in memory");
    }
}

// ---- the window

View::View() { mu.lock(); }
View::~View() { mu.unlock(); }

int count() { return nlines; }

bool at(int i, Entry &e) {
    if (i < 0 || i >= nlines) return false;
    const char *p = win + lineAt[i];
    const char *end = (const char *)memchr(p, '\n', (size_t)(win + winLen - p));
    if (!end) return false;
    e.kind = (Kind)p[0];
    e.step = atoi(p + 1);
    e.off = winStart + lineAt[i];
    e.nf = 0;
    const char *t = (const char *)memchr(p, '\t', (size_t)(end - p));
    e.time = t ? (uint32_t)strtoul(t + 1, nullptr, 10) : 0;
    const char *q = t ? (const char *)memchr(t + 1, '\t', (size_t)(end - t - 1)) : nullptr;
    while (q && q < end && e.nf < FIELDS) {
        const char *s = q + 1;
        const char *nx = (const char *)memchr(s, '\t', (size_t)(end - s));
        const char *fe = nx ? nx : end;
        e.f[e.nf++] = {s, (int)(fe - s)};
        q = nx;
    }
    return true;
}

uint32_t start() { return winStart; }
uint32_t end() { return winStart + (uint32_t)winLen; }
uint32_t total() { return oldSize + curSize + (uint32_t)pendLen; }
bool atEnd() { return winAtEnd; }
bool loading() { return busy; }
int fresh() { return freshN; }
uint32_t version() { return ver; }

void back() {
    if (!winStart) return;
    uint32_t from = winStart > (uint32_t)WINDOW / 2 ? winStart - WINDOW / 2 : 0;
    queueLoad(from, true);
}
void forward() {
    if (winAtEnd) return;
    queueLoad(winStart + (uint32_t)winLen - (winLen > WINDOW / 2 ? WINDOW / 2 : (uint32_t)winLen), true);
}
void jump(uint32_t off) { queueLoad(off, false); }
void toEnd() {
    uint32_t t = total();
    queueLoad(t > (uint32_t)WINDOW ? t - WINDOW : 0, true);
}

int unescape(const char *s, int n, char *out, int cap) {
    int k = 0;
    for (int i = 0; i < n && k < cap - 1; ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < n) {
            char e = s[++i];
            c = e == 't' ? ' ' : e == 'n' ? '\n' : e;
        }
        out[k++] = c;
    }
    out[k] = 0;
    return k;
}

// ---- history

int history(Question *out, int cap) {
    flush();
    uint32_t o, c;
    {
        os::Lock l(mu);
        o = oldSize, c = curSize;
    }
    int n = 0, first = 0;   // a ring of the newest cap questions
    char buf[512];
    char head[96];          // the start of the line being read
    int hk = 0;
    bool lineStart = true;
    uint32_t lineOff = 0;
    Question *cur = nullptr;
    auto finishHead = [&]() {   // a line's start is known: a question, or a step of the one before
        if (!hk) return;
        head[hk] = 0;
        if (head[0] == 'Q') {
            Question &q = out[(first + (n < cap ? n : 0)) % cap];
            if (n < cap) n++;
            else first = (first + 1) % cap;
            cur = &q;
            q.off = lineOff;
            q.steps = 0;
            const char *t = strchr(head, '\t');
            q.time = t ? (uint32_t)strtoul(t + 1, nullptr, 10) : 0;
            const char *x = t ? strchr(t + 1, '\t') : nullptr;
            q.text[0] = 0;
            if (x) {
                int tn = unescape(x + 1, (int)strlen(x + 1), q.text, (int)sizeof q.text);
                // a character cut at the end goes: find the last lead byte, see if all of it is there
                int lead = tn;
                while (lead > 0 && ((unsigned char)q.text[lead - 1] & 0xC0) == 0x80) lead--;
                if (lead > 0) {
                    unsigned char c = (unsigned char)q.text[lead - 1];
                    int need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
                    if (tn - (lead - 1) < need) q.text[lead - 1] = 0;
                }
            }
        } else if (cur) {
            int st = atoi(head + 1);
            if (st > cur->steps) cur->steps = st;
            if (!cur->time) {   // asked before the clock was known (no reply yet): its first step's time
                const char *t = strchr(head, '\t');
                cur->time = t ? (uint32_t)strtoul(t + 1, nullptr, 10) : 0;
            }
        }
        hk = 0;
    };
    fs::Result r;
    for (int file = 0; file < 2; ++file) {
        const char *path = file ? PATH : OLD_PATH;
        uint32_t size = file ? c : o, base = file ? o : 0;
        for (uint32_t off = 0, chunks = 0; off < size; ++chunks) {
            if (chunks % 16 == 15) os::sleepMs(1);   // a long scan lets the core's idle task run (its watchdog)
            int k = fs::readAt(sys(), path, off, buf, (int)sizeof buf, r);
            if (k <= 0) break;
            for (int i = 0; i < k; ++i) {
                if (lineStart) lineOff = base + off + (uint32_t)i, lineStart = false, hk = 0;
                if (buf[i] == '\n') {
                    finishHead();
                    lineStart = true;
                } else if (hk < (int)sizeof head - 1)
                    head[hk++] = buf[i];
            }
            off += (uint32_t)k;
        }
    }
    // newest first (out is a ring from `first`, oldest first)
    if (n > 1) {
        Question *t = static_cast<Question *>(malloc(sizeof(Question) * (size_t)n));
        if (t) {
            for (int i = 0; i < n; ++i) t[i] = out[(first + n - 1 - i) % cap];
            memcpy(out, t, sizeof(Question) * (size_t)n);
            free(t);
        }
    }
    return n;
}

void resetForTest() {
    os::Lock l(mu);
    winLen = nlines = pendLen = 0;
    winStart = oldSize = curSize = 0;
    winAtEnd = true;
    freshN = 0;
    stepNow = 0;
    started = false;
    ver++;
}

}  // namespace fy::transcript
