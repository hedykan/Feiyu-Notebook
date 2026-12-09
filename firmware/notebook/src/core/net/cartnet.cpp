#include "cartnet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../clock/clock.h"
#include "../fs/config.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../limits.h"
#include "../task/tasks.h"
#include "json.h"
#include "net.h"
#include "services.h"

namespace fy::cartnet {

const char *stName(St s) {
    static const char *const N[] = {"wait", "run", "search", "done", "fail"};
    return N[(int)s];
}

namespace {

const fs::Id SYS{fs::Who::System, nullptr};

// A request in flight. The front task gives it out and lets it go (used, gen); the worker (the
// feiyu task, or the storage task for a script) fills its queue and its result under fifoM. The
// request's text (url, headers, body) is the cartridge's Lua strings: the worker reads them only
// under reqM while attached, and the front detaches them before Lua may free them.
struct Slot {
    os::Mutex fifoM, reqM;
    bool used = false;           // front
    bool queued = false;         // front: put on a task (false: waiting for the person's answer)
    Req req{};
    bool attached = false;       // under reqM
    uint32_t gen = 0;            // under fifoM: changes when the slot is let go
    char *fifo = nullptr;        // under fifoM
    uint32_t n = 0;
    int32_t lastText = -1;       // the last record when it is text (more text joins it), -1 otherwise
    St st = St::Wait;
    char err[16] = "";
    int status = 0;
    bool finished = false;
    std::atomic<bool> inNet{false};   // the worker's exchange is on the network now (cancel() reaches it)
};
Slot slots[SLOTS];

Setup S;
bool running = false;
char *scratch = nullptr;   // the front's copy of a queue while it is handed to Lua

// the last requests' times (ms of the run), for PER_MINUTE; kept across runs of the same cartridge
uint32_t times[PER_MINUTE];
int ntimes = 0;
char timesCart[24] = "";

// a day's use (net.log): one line a day, the newest last
os::Mutex useM;
constexpr int USE_TEXT = 320;
char useOld[USE_TEXT] = "";   // the lines of the other days
char today[12] = "";          // "2026-12-02" ("" unknown)
int chatsToday = 0, requestsToday = 0;

// a test run's clock (D24)
std::atomic<uint32_t> datePending{0};
uint32_t testDate = 0, testBase = 0;
uint32_t runMsNow = 0;

std::atomic<int> scriptN{0};
std::atomic<int> jobsNow{0};

int dayLimit() { return config::getInt("netchats", CHATS_A_DAY); }

bool hostListed(const char *host) {
    size_t hl = strlen(host);
    for (const char *p = S.hosts; *p;) {
        while (*p == ' ') p++;
        const char *e = p;
        while (*e && *e != ' ') e++;
        if ((size_t)(e - p) == hl && !strncasecmp(p, host, hl)) return true;
        p = e;
    }
    return false;
}

// ---- the day's use

void dayOf(uint32_t t, char *out, int cap) {
    clock::Local l = clock::local(t);
    snprintf(out, cap, "%04d-%02d-%02d", l.y, l.mo, l.d);
}

// net.log's lines into useOld and today's counts (the line of today, or of the last day when the
// time is not known yet: counted against, not forgiven)
void readUsage(const char *text) {
    os::Lock g(useM);
    useOld[0] = 0;
    chatsToday = requestsToday = 0;
    char day[12] = "";
    if (clock::now()) dayOf(clock::now(), day, sizeof day);
    // the last line's day when the time is unknown
    const char *last = nullptr;
    for (const char *p = text; *p;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= 10) last = p;
        p += n + (nl ? 1 : 0);
    }
    if (!day[0] && last) snprintf(day, sizeof day, "%.10s", last);
    snprintf(today, sizeof today, "%s", day);
    size_t used = 0;
    for (const char *p = text; *p;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n >= 10 && day[0] && !strncmp(p, day, 10)) {
            const char *c = strstr(p, "chats="), *r = strstr(p, "requests=");
            if (c && c < p + n) chatsToday = atoi(c + 6);
            if (r && r < p + n) requestsToday = atoi(r + 9);
        } else if (n >= 10 && n < 64 && used + n + 2 < sizeof useOld) {
            memcpy(useOld + used, p, n);
            used += n;
            useOld[used++] = '\n';
            useOld[used] = 0;
        }
        p += n + (nl ? 1 : 0);
    }
    // only the last 6 other days are kept
    int lines = 0;
    for (const char *q = useOld; *q; ++q) lines += *q == '\n';
    char *q = useOld;
    while (lines > 6) {
        q = strchr(q, '\n') + 1;
        lines--;
    }
    if (q != useOld) memmove(useOld, q, strlen(q) + 1);
}

void writeUsageJob(const char *cartId) {
    char text[USE_TEXT + 48];
    {
        os::Lock g(useM);
        snprintf(text, sizeof text, "%s%s chats=%d requests=%d\n", useOld, today[0] ? today : "unknown", chatsToday, requestsToday);
    }
    char path[fs::PATH_LEN];
    snprintf(path, sizeof path, "/saves/%s/net.log", cartId);
    fs::Result r = fs::write(SYS, path, text, strlen(text));
    if (!r.ok()) logs::put(logs::ERR, "cart %s: net.log: %s", cartId, r.why);
}

// one more request (front task): today's counts, the day turned over when the time says so
void count(bool chat) {
    {
        os::Lock g(useM);
        if (clock::now()) {
            char day[12];
            dayOf(clock::now(), day, sizeof day);
            if (strcmp(day, today)) {
                if (today[0] && strcmp(today, "unknown")) {   // yesterday's line joins the old ones
                    size_t u = strlen(useOld);
                    snprintf(useOld + u, sizeof useOld - u, "%s chats=%d requests=%d\n", today, chatsToday, requestsToday);
                }
                snprintf(today, sizeof today, "%s", day);
                chatsToday = requestsToday = 0;
            }
        }
        requestsToday++;
        if (chat) chatsToday++;
    }
}

// a request ended (front task): the day's line written; the day itself now if it was not known when
// the request went (the reply's Date is usually what tells the console the time, D101)
void logUse() {
    {
        os::Lock g(useM);
        if ((!today[0] || !strcmp(today, "unknown")) && clock::now()) dayOf(clock::now(), today, sizeof today);
    }
    if (!tasks::storage(writeUsageJob, S.cart)) logs::put(logs::ERR, "cart %s: net.log: the storage task is busy", S.cart);
}

// ---- the worker's side of a slot

bool alive(Slot &s, uint32_t gen) {
    os::Lock g(s.fifoM);
    return s.gen == gen && s.fifo;
}

// a record into the slot's queue: [kind][len a 2][len b 2][a][b]; waits while it is full (the
// tick boundary empties it). false: the slot was let go (cancelled, the run ended)
bool put(Slot &s, uint32_t gen, char kind, const char *a, size_t an, const char *b = nullptr, size_t bn = 0) {
    size_t need = 5 + an + bn;
    if (need > FIFO_BYTES) return true;   // never fits (a source's url near 1 KB): left out
    for (;;) {
        {
            os::Lock g(s.fifoM);
            if (s.gen != gen || !s.fifo) return false;
            // text after text: the record grows (Lua then joins one piece a tick, not one per 64 bytes)
            if (kind == 'T' && s.lastText >= 0 && s.n + an <= FIFO_BYTES) {
                char *p = s.fifo + s.lastText;
                size_t had = (uint8_t)p[1] | (size_t)(uint8_t)p[2] << 8;
                memcpy(s.fifo + s.n, a, an);
                had += an;
                p[1] = (char)(had & 0xff), p[2] = (char)(had >> 8);
                s.n += (uint32_t)an;
                return true;
            }
            if (s.n + need <= FIFO_BYTES) {
                s.lastText = kind == 'T' ? (int32_t)s.n : -1;
                char *p = s.fifo + s.n;
                p[0] = kind;
                p[1] = (char)(an & 0xff), p[2] = (char)(an >> 8);
                p[3] = (char)(bn & 0xff), p[4] = (char)(bn >> 8);
                memcpy(p + 5, a, an);
                if (bn) memcpy(p + 5 + an, b, bn);
                s.n += (uint32_t)need;
                return true;
            }
        }
        os::sleepMs(2);
    }
}

void setSt(Slot &s, uint32_t gen, St st) {
    os::Lock g(s.fifoM);
    if (s.gen == gen && !s.finished) s.st = st;
}

void finish(Slot &s, uint32_t gen, St st, const char *err, int status) {
    os::Lock g(s.fifoM);
    if (s.gen != gen) return;
    s.st = st;
    snprintf(s.err, sizeof s.err, "%s", err ? err : "");
    s.status = status;
    s.finished = true;
}

// The reply's text as it comes, counted against TEXT_MAX: false once it is full (too-big)
struct TextOut {
    Slot *s;
    uint32_t gen;
    uint32_t total = 0;
    bool tooBig = false, gone = false;
    bool text(const char *p, size_t n) {
        if (tooBig || gone) return false;
        if (total + n > TEXT_MAX) {
            size_t room = TEXT_MAX - total;
            // cut at a character's start
            size_t k = room;
            while (k && ((unsigned char)p[k] & 0xC0) == 0x80) k--;
            if (k && !put(*s, gen, 'T', p, k)) gone = true;
            total += (uint32_t)k;
            tooBig = true;
            return false;
        }
        for (size_t at = 0; at < n;) {   // in pieces a queue holds (the network's reads are 512 bytes)
            size_t k = n - at < 512 ? n - at : 512;
            if (!put(*s, gen, 'T', p + at, k)) {
                gone = true;
                return false;
            }
            at += k;
        }
        total += (uint32_t)n;
        return true;
    }
};

// A test run's clock: the Date of a scripted reply (front: adopted at the next tick boundary)
void sawDate(const char *name, const char *value) {
    if (!S.test || strcasecmp(name, "Date")) return;
    if (uint32_t t = clock::parseHttpDate(value)) datePending = t;
}

// ---- net.get / net.post: the body as it comes

struct Plain : net::Sink {
    TextOut out;
    int status = 0;
    void begin(int st) override { status = st; }
    void header(const char *name, const char *value) override { sawDate(name, value); }
    bool data(const char *p, size_t n) override { return out.text(p, n); }
};

// ---- net.chat: the model's streamed reply (D139: every event read as it comes, whatever its length)

struct Chat : net::Sink {
    TextOut out;
    int status = 0;
    bool stream = true;   // a 2xx reply: server-sent events; otherwise an error body
    json::Stream js;
    enum Line : uint8_t { START, SKIP, DATA_WS, DATA, DONE } ln = START;
    char pre[6] = "";
    int preLen = 0;
    bool done = false, events = false, searching = false;
    char finishReason[16] = "";
    char errMsg[96] = "";
    char ev[24] = "";     // a server_tool_event's type, as it comes
    int evLen = 0;
    // the source being read (annotations.<k>.url_citation): title and url
    int srcAt = -1;
    char title[80] = "", url[512] = "";
    int tlen = 0, ulen = 0;
    bool tcut = false, ubad = false;
    int nsrc = 0;

    void begin(int st) override {
        status = st;
        stream = st >= 200 && st < 300;
        if (!stream) js.begin(piece, this);   // the error body is one JSON
    }
    void header(const char *name, const char *value) override { sawDate(name, value); }
    void reset() override {
        ln = START, preLen = 0, done = events = searching = false;
        finishReason[0] = errMsg[0] = 0;
        evLen = 0, srcAt = -1, tlen = ulen = 0, tcut = ubad = false, nsrc = 0;
    }

    void source() {   // the source read so far, handed over
        if (srcAt >= 0 && ulen && !ubad && nsrc < SOURCES) {
            if (tcut && tlen + 3 < (int)sizeof title) memcpy(title + tlen, "…", 3), tlen += 3;
            if (!put(*out.s, out.gen, 'S', title, (size_t)tlen, url, (size_t)ulen)) out.gone = true;
            nsrc++;
        }
        srcAt = -1, tlen = ulen = 0, tcut = ubad = false;
    }

    static bool ends(const char *s, const char *tail) {
        size_t a = strlen(s), b = strlen(tail);
        return a >= b && !strcmp(s + a - b, tail);
    }
    static void piece(void *ctx, const char *path, char kind, const char *v, size_t n, bool more) {
        Chat &c = *static_cast<Chat *>(ctx);
        if (!strcmp(path, "error.message") && kind == 's') {
            size_t l = strlen(c.errMsg);
            if (l + n < sizeof c.errMsg) memcpy(c.errMsg + l, v, n), c.errMsg[l + n] = 0;
            return;
        }
        if (strncmp(path, "choices.0.", 10)) return;
        const char *rest = path + 10;
        if (!strcmp(rest, "delta.content") && kind == 's') {
            c.out.text(v, n);
        } else if (!strcmp(rest, "finish_reason") && kind == 's') {
            snprintf(c.finishReason, sizeof c.finishReason, "%.*s", (int)n, v);
        } else if (ends(rest, "server_tool_event.type") && kind == 's') {   // D141: the model searches
            if (c.evLen + (int)n < (int)sizeof c.ev) memcpy(c.ev + c.evLen, v, n), c.evLen += (int)n;
            if (!more) {
                c.ev[c.evLen] = 0;
                if (!strcmp(c.ev, "call_started")) c.searching = true, setSt(*c.out.s, c.out.gen, St::Search);
                else if (!strcmp(c.ev, "call_completed")) c.searching = false, setSt(*c.out.s, c.out.gen, St::Run);
                c.evLen = 0;
            }
        } else if (!strncmp(rest, "delta.annotations.", 18)) {   // the sources: url_citation {url, title}
            char *end;
            long k = strtol(rest + 18, &end, 10);
            if (end == rest + 18 || *end != '.') return;
            if (k != c.srcAt) c.source(), c.srcAt = (int)k;
            if (!strcmp(end, ".url_citation.url") && kind == 's') {
                if (c.ulen + n < sizeof c.url) memcpy(c.url + c.ulen, v, n), c.ulen += (int)n;
                else c.ubad = true;   // longer than a source's url may be: left out, not cut
            } else if (!strcmp(end, ".url_citation.title") && kind == 's') {
                if (c.tcut) return;
                size_t room = sizeof c.title - 4 - (size_t)c.tlen;   // and "…"
                if (n > room) {   // a title is for showing: cut at a character, marked
                    while (room && ((unsigned char)v[room] & 0xC0) == 0x80) room--;
                    n = room, c.tcut = true;
                }
                memcpy(c.title + c.tlen, v, n), c.tlen += (int)n;
            }
        }
    }

    void endLine() {   // an event ends: a source it held is whole
        if (ln == DATA) source(), events = true;
        ln = START, preLen = 0;
    }

    bool data(const char *p, size_t n) override {
        if (!stream) {
            js.feed(p, n);
            return true;
        }
        for (size_t i = 0; i < n;) {
            char ch = p[i];
            switch (ln) {
            case START:
                if (ch == '\n') {
                    preLen = 0;
                    i++;
                    break;
                }
                if (ch == '\r') {
                    i++;
                    break;
                }
                pre[preLen++] = ch;
                i++;
                if (strncmp(pre, "data:", (size_t)preLen)) ln = SKIP;
                else if (preLen == 5) ln = DATA_WS;
                break;
            case SKIP:
                if (ch == '\n') ln = START, preLen = 0;
                i++;
                break;
            case DATA_WS:
                if (ch == ' ') {
                    i++;
                    break;
                }
                if (ch == '\n' || ch == '\r') {
                    endLine();
                    i++;
                    break;
                }
                if (ch == '[') {   // [DONE]
                    done = true;
                    ln = DONE;
                    i++;
                    break;
                }
                js.begin(piece, this);
                ln = DATA;
                break;
            case DATA: {
                const char *nl = (const char *)memchr(p + i, '\n', n - i);
                size_t k = nl ? (size_t)(nl - (p + i)) : n - i;
                js.feed(p + i, k);
                i += k;
                if (nl) {
                    endLine();
                    i++;
                }
                break;
            }
            case DONE:
                if (ch == '\n') ln = START, preLen = 0;
                i++;
                break;
            }
            if (out.tooBig || out.gone) return false;
        }
        return true;
    }
    void finish() {   // after fetch: an event without its newline
        if (ln == DATA) endLine();
        source();
    }
};

// net.chat's body: {"model":..,"stream":true,"max_tokens":..,<extra>[tools,]"messages":<the cartridge's>}
struct ChatBody : net::Body {
    Slot &s;
    uint32_t gen;
    char head[224];
    size_t headLen = 0;
    ChatBody(Slot &sl, uint32_t g, const net::Service &sv, int max, bool search) : s(sl), gen(g) {
        headLen = (size_t)snprintf(head, sizeof head, "{\"model\":\"%s\",\"stream\":true,\"max_tokens\":%d,%s%s\"messages\":", sv.model, max,
                                   sv.extra, search ? "\"tools\":[{\"type\":\"deepseek_web_search\"}]," : "");
    }
    size_t length() override {
        os::Lock g(s.reqM);
        return headLen + (s.attached ? s.req.bodyLen : 0) + 1;
    }
    bool write(net::Conn &c) override {
        os::Lock g(s.reqM);   // the cartridge's text is read only while it is attached (stop() waits for this)
        if (!s.attached || !alive(s, gen)) return false;
        return c.write(head, headLen) && c.write(s.req.body, s.req.bodyLen) && c.write("}", 1);
    }
};

struct PostBody : net::Body {
    Slot &s;
    uint32_t gen;
    PostBody(Slot &sl, uint32_t g) : s(sl), gen(g) {}
    size_t length() override {
        os::Lock g(s.reqM);
        return s.attached ? s.req.bodyLen : 0;
    }
    bool write(net::Conn &c) override {
        os::Lock g(s.reqM);
        if (!s.attached || !alive(s, gen)) return false;
        return !s.req.bodyLen || c.write(s.req.body, s.req.bodyLen);
    }
};

// ---- scripted replies (run --net <dir>, D142): connection n replies with <dir>/<n>.http

char scriptDir[SCRIPT_DIR] = "";
fs::Id scriptWho() { return fs::Id{S.asAgent ? fs::Who::Agent : fs::Who::Human, nullptr}; }

class CardConn : public net::Conn {
public:
    explicit CardConn(int n) { snprintf(path_, sizeof path_, "%s/%d.http", scriptDir, n); }
    bool open(const char *, uint16_t, bool, uint32_t, char *why, int cap) override {
        fs::Result r;
        size_ = fs::size(scriptWho(), path_, r);
        if (size_ < 0) {
            snprintf(why, cap, "scripted network: no reply %s", path_);
            return false;
        }
        char head[16];
        int k = fs::readAt(scriptWho(), path_, 0, head, (int)sizeof head - 1, r);
        if (k >= 6 && !strncmp(head, "DELAY ", 6)) {   // the desktop's simulated wait: a test run does not wait
            char line[64];
            int m = fs::readAt(scriptWho(), path_, 0, line, (int)sizeof line - 1, r);
            line[m > 0 ? m : 0] = 0;
            char *nl = strchr(line, '\n');
            at_ = nl ? (uint32_t)(nl - line + 1) : 0;
        }
        return true;
    }
    bool write(const char *, size_t) override { return true; }
    int read(char *p, size_t cap, uint32_t) override {
        if ((long)at_ >= size_) return 0;
        fs::Result r;
        int k = fs::readAt(scriptWho(), path_, at_, p, (int)cap, r);
        if (k < 0) return -1;
        at_ += (uint32_t)k;
        return k;
    }
    void close() override {}

private:
    char path_[fs::PATH_LEN];
    long size_ = -1;
    uint32_t at_ = 0;
};
net::Conn *cardConn() { return new CardConn(++scriptN); }

// ---- the worker

os::Mutex parseM;   // one reply read at a time (the live worker and a script's)
Chat chatSink;
Plain plainSink;

const char *errOf(const net::Result &r) { return r.err == net::Err::Ok ? "" : net::errName(r.err); }

void doChat(Slot &s, uint32_t gen, const Req &q, bool scripted) {
    Chat &c = chatSink;
    c.out = TextOut{&s, gen};
    const char *lastErr = "no-key";
    int lastStatus = 0;
    int n = net::serviceCount();
    for (int t = 0; t < n; ++t) {
        int idx = t == 0 ? S.chat : (t <= S.chat ? t - 1 : t);
        const net::Service &sv = net::service(idx);
        char auth[limits::SECRET + 8];
        memcpy(auth, "Bearer ", 7);
        if (scripted) memcpy(auth + 7, "-", 2);   // nothing leaves the console: no key is read
        else if (fs::secret(sv.key, auth + 7, (int)sizeof auth - 7) <= 0) continue;
        bool search = q.search && !strcmp(sv.name, "deepseek");   // qwen has no web search: ignored
        int max = q.max;
        // the key goes to the service's own host only (it is not the cartridge's to send anywhere)
        net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}, {"Accept", "text/event-stream"}};
        ChatBody body(s, gen, sv, max, search);
        net::Request rq;
        rq.method = "POST";
        rq.url = sv.url;
        rq.headers = h;
        rq.nheaders = 3;
        rq.body = &body;
        rq.timeoutMs = 60000;
        rq.attempts = 2;
        if (scripted) rq.conn = cardConn;
        c.reset();
        c.status = 0, c.stream = true;
        s.inNet = !scripted;
        net::Result r = net::fetch(rq, c);
        s.inNet = false;
        memset(auth, 0, sizeof auth);
        c.finish();
        if (!alive(s, gen)) return;
        logs::put(r.ok() ? logs::OUT : logs::ERR, "cart %s: net chat %s %s status=%d bytes=%u text=%u%s%s", S.cart, sv.name, errOf(r),
                  r.status, (unsigned)r.bytes, (unsigned)c.out.total, c.errMsg[0] ? " " : "", c.errMsg);
        if (c.out.tooBig) return finish(s, gen, St::Fail, "too-big", r.status);
        if (r.ok() && (c.done || c.finishReason[0] || c.out.total)) return finish(s, gen, St::Done, "", r.status);
        lastErr = r.ok() ? "protocol" : errOf(r), lastStatus = r.status;
        // what reached the cartridge cannot be taken back: no other service after it
        if (c.out.total || r.err == net::Err::NoWifi || r.err == net::Err::Cancelled) break;
    }
    finish(s, gen, St::Fail, lastErr, lastStatus);
}

void doPlain(Slot &s, uint32_t gen, bool scripted) {
    char url[256];
    char hbuf[512];
    net::Header h[9];
    int nh = 0;
    Kind kind;
    {
        os::Lock g(s.reqM);
        if (!s.attached) return;
        kind = s.req.kind;
        snprintf(url, sizeof url, "%s", s.req.url);   // request() checked it fits
        size_t at = 0;
        const char *q = s.req.headers;
        bool type = false;
        for (int i = 0; i < s.req.nheaders && nh < 8; ++i) {
            size_t a = strlen(q), b = strlen(q + a + 1);
            if (at + a + b + 2 > sizeof hbuf) break;
            memcpy(hbuf + at, q, a + b + 2);
            h[nh].name = hbuf + at, h[nh].value = hbuf + at + a + 1;
            type = type || !strcasecmp(h[nh].name, "Content-Type");
            nh++;
            at += a + b + 2;
            q += a + b + 2;
        }
        if (s.req.kind == Kind::Post && !type) h[nh++] = {"Content-Type", "application/json"};
    }
    Plain &p = plainSink;
    p.out = TextOut{&s, gen};
    p.status = 0;
    PostBody body(s, gen);
    net::Request rq;
    rq.method = kind == Kind::Post ? "POST" : "GET";
    rq.url = url;
    rq.headers = h;
    rq.nheaders = nh;
    rq.body = kind == Kind::Post ? &body : nullptr;
    rq.timeoutMs = 30000;
    rq.attempts = 2;
    if (scripted) rq.conn = cardConn;
    s.inNet = !scripted;
    net::Result r = net::fetch(rq, p);
    s.inNet = false;
    if (!alive(s, gen)) return;
    logs::put(r.ok() ? logs::OUT : logs::ERR, "cart %s: net %s %s %s status=%d bytes=%u", S.cart, rq.method, url, errOf(r), r.status,
              (unsigned)r.bytes);
    if (p.out.tooBig) return finish(s, gen, St::Fail, "too-big", r.status);
    if (r.ok()) return finish(s, gen, St::Done, "", r.status);
    finish(s, gen, St::Fail, errOf(r), r.status);
}

void doWork(const char *arg);
void work(const char *arg) {
    doWork(arg);
    jobsNow--;
}
void doWork(const char *arg) {
    int i = atoi(arg);
    const char *sp = strchr(arg, ' ');
    uint32_t gen = sp ? (uint32_t)strtoul(sp + 1, nullptr, 10) : 0;
    if (i < 0 || i >= SLOTS) return;
    Slot &s = slots[i];
    if (!alive(s, gen)) return;
    bool scripted = sp && strstr(sp + 1, " s");
    os::Lock pl(parseM);
    Req q;
    {
        os::Lock g(s.reqM);
        if (!s.attached) return;
        q = s.req;   // its strings are read under reqM only
    }
    setSt(s, gen, St::Run);
    char why[96];
    if (!scripted && !net::up(20000, why, sizeof why)) {
        logs::put(logs::ERR, "cart %s: net: %s", S.cart, why);
        return finish(s, gen, St::Fail, "no-wifi", 0);
    }
    if (q.kind == Kind::Chat) doChat(s, gen, q, scripted);
    else doPlain(s, gen, scripted);
}

bool queue(int i) {
    Slot &s = slots[i];
    char arg[32];
    uint32_t gen;
    {
        os::Lock g(s.fifoM);
        gen = s.gen;
    }
    bool scripted = S.script[0] != 0;
    snprintf(arg, sizeof arg, "%d %u%s", i, (unsigned)gen, scripted ? " s" : "");
    jobsNow++;
    s.queued = scripted ? tasks::storage(work, arg) : tasks::feiyu(work, arg);
    if (!s.queued) jobsNow--;
    if (s.queued && !S.test) count(s.req.kind == Kind::Chat);   // today's use: what went on its way
    return s.queued;
}

// the slot let go: the worker sees it gone at its next step; the cartridge's text detached
void letGo(Slot &s) {
    {
        os::Lock g(s.fifoM);
        s.gen++;
        s.n = 0, s.lastText = -1;
        s.finished = false;
    }
    if (s.inNet) net::cancel();   // its exchange stops at the next read
    {
        os::Lock g(s.reqM);   // a body being sent finishes first (Lua frees the text after this)
        s.attached = false;
    }
    s.used = s.queued = false;
}

}  // namespace

void start(const Setup &setup, char *stage) {
    stop();
    S = setup;
    running = setup.net;
    snprintf(scriptDir, sizeof scriptDir, "%s", S.script);
    scriptN = 0;
    datePending = 0, testDate = testBase = 0, runMsNow = 0;
    if (strcmp(timesCart, S.cart) || S.test) ntimes = 0;   // a test run counts its own minute
    snprintf(timesCart, sizeof timesCart, "%s", S.test ? "" : S.cart);
    scratch = nullptr;
    for (int i = 0; i < SLOTS; ++i) {
        os::Lock g(slots[i].fifoM);
        slots[i].fifo = stage ? stage + i * FIFO_BYTES : nullptr;
        slots[i].n = 0, slots[i].lastText = -1;
    }
    if (stage) scratch = stage + SLOTS * FIFO_BYTES;
    if (running && !S.test) readUsage(S.usage ? S.usage : "");
    S.usage = "";
}

void stop() {
    for (Slot &s : slots) {
        if (s.used) letGo(s);
        os::Lock g(s.fifoM);
        s.fifo = nullptr;
    }
    scratch = nullptr;
    running = false;
}

void setAllow(Allow a) {
    S.allow = a;
    for (int i = 0; i < SLOTS; ++i) {
        Slot &s = slots[i];
        if (!s.used || s.queued) continue;
        uint32_t gen;
        {
            os::Lock g(s.fifoM);
            gen = s.gen;
        }
        if (a == Allow::No) finish(s, gen, St::Fail, "denied", 0);
        else if (a == Allow::Yes && !queue(i)) finish(s, gen, St::Fail, "busy", 0);
    }
}
Allow allow() { return S.allow; }
bool active() { return running; }
bool test() { return S.test; }
bool scripted() { return S.script[0] != 0; }
const char *cart() { return S.cart; }

int request(const Req &r, uint32_t nowMs, const char *&err) {
    err = "";
    if (!running) return err = "denied", -1;
    if (r.kind == Kind::Chat) {
        if (S.chat < 0) return err = "denied", -1;   // cart.cfg [net] has no chat =
    } else {
        net::Url u;
        if (!r.url || strlen(r.url) >= 256 || !net::parseUrl(r.url, u) || !u.tls) return err = "bad-url", -1;   // https only
        if (!hostListed(u.host)) return err = "denied", -1;
    }
    if (S.allow == Allow::No) return err = "denied", -1;
    if (S.test && !S.script[0]) return err = "no-wifi", -1;   // a test run without --net: offline (D142)
    if (r.bodyLen > BODY_MAX) return err = "too-big", -1;
    int recent = 0;
    for (int i = 0; i < ntimes; ++i) recent += nowMs - times[i] < 60000;
    if (recent >= PER_MINUTE) return err = "limit", -1;
    if (r.kind == Kind::Chat && !S.test) {
        os::Lock g(useM);
        if (chatsToday >= dayLimit()) return err = "limit", -1;
    }
    int i = 0;
    while (i < SLOTS && slots[i].used) i++;
    if (i == SLOTS) return err = "busy", -1;
    Slot &s = slots[i];
    {
        os::Lock g(s.reqM);
        s.req = r;
        s.attached = true;
    }
    {
        os::Lock g(s.fifoM);
        if (!s.fifo) return err = "denied", -1;
        s.n = 0, s.lastText = -1, s.st = St::Wait, s.err[0] = 0, s.status = 0, s.finished = false;
    }
    s.used = true, s.queued = false;
    if (S.allow == Allow::Yes && !queue(i)) {
        letGo(s);
        return err = "busy", -1;
    }
    // the minute's count: once it is on its way (or waits for the person's answer)
    if (ntimes == PER_MINUTE) memmove(times, times + 1, sizeof times - sizeof times[0]), ntimes--;
    times[ntimes++] = nowMs;
    return i;
}

Now drain(int i, Piece fn, void *ctx) {
    Now now{St::Fail, "", 0, true};
    if (i < 0 || i >= SLOTS || !slots[i].used) return now;
    Slot &s = slots[i];
    uint32_t n = 0;
    {
        os::Lock g(s.fifoM);
        if (scratch && s.n) memcpy(scratch, s.fifo, s.n);
        n = scratch ? s.n : 0;
        s.n = 0, s.lastText = -1;
        now.st = s.st, now.status = s.status, now.final = s.finished;
        now.err = s.finished && s.err[0] ? s.err : "";
    }
    if (now.final && !S.test) logUse();
    // handed to Lua outside the lock (Lua may fail for want of memory and not come back here)
    for (uint32_t at = 0; at + 5 <= n;) {
        const char *p = scratch + at;
        size_t an = (uint8_t)p[1] | (size_t)(uint8_t)p[2] << 8, bn = (uint8_t)p[3] | (size_t)(uint8_t)p[4] << 8;
        fn(ctx, p[0], p + 5, an, p + 5 + an, bn);
        at += 5 + (uint32_t)(an + bn);
    }
    return now;
}

void release(int i) {
    if (i >= 0 && i < SLOTS && slots[i].used) letGo(slots[i]);
}
void cancel(int i) { release(i); }
bool busy(int i) { return i >= 0 && i < SLOTS && slots[i].used; }
int inFlight() {
    int k = 0;
    for (Slot &s : slots) k += s.used;
    return k;
}

int jobs() { return jobsNow; }

void boundary(uint32_t runMs) {
    runMsNow = runMs;
    if (uint32_t d = datePending.exchange(0)) testDate = d, testBase = runMs;
}

uint32_t now(uint32_t runMs) {
    if (!S.test) return clock::now();
    return testDate ? testDate + (runMs - testBase) / 1000 : 0;
}

int statusLine(char *out, int cap) {
    os::Lock g(useM);
    return snprintf(out, cap, "net cart=%s allow=%s chats_today=%d/%d requests_today=%d in_flight=%d", S.cart[0] && S.net ? S.cart : "-",
                    S.allow == Allow::Yes ? "yes" : S.allow == Allow::No ? "no" : "ask", chatsToday, dayLimit(), requestsToday, inFlight());
}

}  // namespace fy::cartnet
