// The HTTP/1.1 client (net.h): portable, over whatever Conn the hal gives.
//
// Keep-alive (12-02): a request that asks for it (Request::keep) leaves its connection open when
// the reply was read whole and the server did not say close; the next request to the same host
// uses it again, without a new TLS handshake (~40 KB of heap at its peak, and the seconds of a
// certificate check). A kept connection still holds the TLS block lent from the game region, so it
// is dropped after KEEP_IDLE_MS, by dropKept() (the agent at a question's end, the runner when a
// cartridge waits for the block) and when a request goes to another host. A kept connection the
// server has closed meanwhile is found out before anything of the reply came (the request cannot
// be written, or the connection ends before a status line) and the request goes again on a new
// one, which is not counted as an attempt.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../clock/clock.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "net.h"
#include "wifi.h"

namespace fy::net {

namespace {
ConnFactory factory = nullptr;
os::Mutex &lockOf() {
    static os::Mutex m;   // one exchange at a time (D40)
    return m;
}
std::atomic<bool> cancelled{false};

// the connection kept open after a reply (keep-alive); only touched under lockOf()
constexpr uint32_t KEEP_IDLE_MS = 20000;
struct Kept {
    Conn *conn = nullptr;
    char host[64] = "";
    uint16_t port = 0;
    bool tls = false;
    uint32_t at = 0;   // when its last reply ended
} kept;
std::atomic<bool> keptNow{false};
std::atomic<bool> keepOn{true};   // net keep on|off: to measure with and without
uint32_t reuses = 0, opens = 0;

void closeKept() {   // under lockOf()
    if (!kept.conn) return;
    kept.conn->close();
    delete kept.conn;
    kept.conn = nullptr;
    kept.host[0] = 0;
    keptNow = false;
}
}  // namespace

const char *errName(Err e) {
    static const char *const N[] = {"ok", "no-wifi", "no-key", "bad-url", "connect", "tls", "send", "timeout", "http", "protocol", "cancelled", "busy"};
    return N[(int)e];
}

void setConnFactory(ConnFactory f) { factory = f; }
void cancel() { cancelled = true; }

bool parseUrl(const char *s, Url &u) {
    u = Url{};
    if (!strncmp(s, "https://", 8)) u.tls = true, s += 8;
    else if (!strncmp(s, "http://", 7)) s += 7;
    else return false;
    const char *slash = strchr(s, '/');
    const char *end = slash ? slash : s + strlen(s);
    const char *colon = (const char *)memchr(s, ':', (size_t)(end - s));
    size_t hl = (size_t)((colon ? colon : end) - s);
    if (!hl || hl >= sizeof u.host) return false;
    memcpy(u.host, s, hl);
    u.host[hl] = 0;
    u.port = colon ? (uint16_t)atoi(colon + 1) : (u.tls ? 443 : 80);
    if (!u.port) return false;
    snprintf(u.path, sizeof u.path, "%s", slash ? slash : "/");
    return strlen(slash ? slash : "/") < sizeof u.path;
}

bool kept() { return keptNow; }

bool dropKept() {
    if (!keptNow) return true;
    if (!lockOf().tryLock()) return false;   // an exchange is under way: it is not idle
    closeKept();
    lockOf().unlock();
    return true;
}

void keepStats(uint32_t &opened, uint32_t &reused) { opened = opens, reused = reuses; }

void setKeep(bool on) {
    keepOn = on;
    if (!on) dropKept();
}
bool keepEnabled() { return keepOn; }

namespace {

void say(Result &r, Err e, const char *fmt, const char *a = "") {
    r.err = e;
    snprintf(r.why, sizeof r.why, fmt, a);
}

constexpr uint32_t PACE_SLACK = 6 * 1024;   // heap a request's writes may hold at once (Sampled::pace)
constexpr uint32_t PACE_MAX_MS = 500;

int heapLow = -1, bootMinOpen = -1, bootMinSent = -1, bootMinFirst = -1;
void sampleHeap() {
    int h = hal::freeHeap();
    if (h >= 0 && (heapLow < 0 || h < heapLow)) heapLow = h;
}

// a Conn that samples the heap on every write (TLS records go out from here)
struct Sampled : Conn {
    Conn &c;
    explicit Sampled(Conn &conn) : c(conn) {}
    bool open(const char *h, uint16_t p, bool t, uint32_t ms, char *why, int cap) override {
        bool ok = c.open(h, p, t, ms, why, cap);   // the TLS handshake
        sampleHeap();
        bootMinOpen = hal::heapMinFree();
        openFree = hal::freeHeap();
        return ok;
    }
    // Pacing (D90): every write of a TLS record leaves its segments in lwIP until the server
    // acknowledges them; a heap trace (11-21) found 11 of them, 16.8 KB, at the free heap's lowest
    // point while a request went out. Before writing more, the heap comes back to within PACE_SLACK
    // of what it was once connected (the earlier records acknowledged), or PACE_MAX_MS has passed.
    int openFree = -1;
    void pace() {
        if (openFree < 0) return;
        uint32_t t0 = hal::ms();
        while (hal::freeHeap() >= 0 && hal::freeHeap() < openFree - (int)PACE_SLACK && hal::ms() - t0 < PACE_MAX_MS) os::sleepMs(5);
    }
    bool write(const char *p, size_t n) override {
        pace();
        bool ok = c.write(p, n);
        sampleHeap();
        return ok;
    }
    int read(char *p, size_t cap, uint32_t ms) override {
        int k = c.read(p, cap, ms);
        sampleHeap();
        return k;
    }
    bool alive() override { return c.alive(); }
    void close() override { c.close(); }
};

// reads the reply, byte source with a small buffer
struct Reader {
    Conn &c;
    uint32_t timeoutMs;
    bool own;   // the request's own connection: cancel() is not for it
    char buf[512];
    size_t at = 0, n = 0;
    int last = 1;   // last read result
    uint32_t got = 0;   // bytes read from the connection (a kept one that gives none was closed)
    Reader(Conn &conn, uint32_t t, bool ownConn) : c(conn), timeoutMs(t), own(ownConn) {}
    bool fill() {
        if (cancelled && !own) {
            last = -3;
            return false;
        }
        int k = c.read(buf, sizeof buf, timeoutMs);
        last = k;
        if (k <= 0) return false;
        at = 0, n = (size_t)k;
        got += (uint32_t)k;
        return true;
    }
    int get() {
        if (at == n && !fill()) return -1;
        return (unsigned char)buf[at++];
    }
    // a line without its CRLF; false at the end or past cap
    bool line(char *out, size_t cap) {
        size_t k = 0;
        for (;;) {
            int ch = get();
            if (ch < 0) return false;
            if (ch == '\n') break;
            if (ch != '\r' && k + 1 < cap) out[k++] = (char)ch;
        }
        out[k] = 0;
        return true;
    }
    // up to want bytes of body straight to the sink
    long chunk(Sink &s, size_t want, bool &stop) {
        long got = 0;
        while (want) {
            if (at == n && !fill()) return got ? got : -1;
            size_t k = n - at < want ? n - at : want;
            if (!s.data(buf + at, k)) stop = true;
            at += k, want -= k, got += (long)k;
            if (stop) break;
        }
        return got;
    }
};

Err readErr(int last) { return last == -2 ? Err::Timeout : last == -3 ? Err::Cancelled : Err::Protocol; }

// One attempt; delivered: body bytes given to the sink (a retry is only safe while it is 0). On a
// kept connection the server had closed, stale is set and nothing else happened: go again.
void exchange(const Request &rq, const Url &u, Sink &sink, Result &r, uint32_t &delivered, bool &stale) {
    stale = false;
    uint32_t t0 = hal::ms();
    Conn *raw = nullptr;
    bool reused = false;
    if (kept.conn && !rq.conn) {
        bool same = !strcmp(kept.host, u.host) && kept.port == u.port && kept.tls == u.tls;
        if (same && hal::ms() - kept.at < KEEP_IDLE_MS && kept.conn->alive()) {
            raw = kept.conn, reused = true;
            kept.conn = nullptr, kept.host[0] = 0, keptNow = false;   // in use now
        } else
            closeKept();
    }
    if (!raw) raw = rq.conn ? rq.conn() : factory ? factory() : nullptr;
    if (!raw) {
        say(r, Err::NoWifi, "no network connection is available");
        return;
    }
    Sampled sampled(*raw);
    Conn *c = &sampled;
    auto drop = [&] {
        c->close();
        delete raw;
    };
    if (!reused) {
        char why[96] = "";
        if (!c->open(u.host, u.port, u.tls, rq.timeoutMs, why, sizeof why)) {
            say(r, u.tls && strstr(why, "tls") ? Err::Tls : Err::Connect, "%s", why);
            delete raw;
            return;
        }
        opens++;
        r.msOpen = (int)(hal::ms() - t0);
    } else {
        reuses++;
        r.reused = true;
        sampled.openFree = hal::freeHeap();
    }
    // the request
    uint32_t tSend = hal::ms();
    char head[384];
    size_t len = rq.body ? rq.body->length() : 0;
    int k = snprintf(head, sizeof head, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: %s\r\nUser-Agent: feiyu-game\r\n", rq.method,
                     u.path, u.host, rq.keep && keepOn ? "keep-alive" : "close");
    if (rq.body) k += snprintf(head + k, sizeof head - k, "Content-Length: %u\r\n", (unsigned)len);
    bool ok = c->write(head, (size_t)k);
    for (int i = 0; ok && i < rq.nheaders; ++i) {
        ok = c->write(rq.headers[i].name, strlen(rq.headers[i].name)) && c->write(": ", 2) &&
             c->write(rq.headers[i].value, strlen(rq.headers[i].value)) && c->write("\r\n", 2);
    }
    ok = ok && c->write("\r\n", 2);
    if (ok && rq.body) ok = rq.body->write(*c);
    if (!ok) {
        if (reused) stale = true;
        else say(r, Err::Send, "the request could not be sent");
        drop();
        return;
    }
    bootMinSent = hal::heapMinFree();
    // the reply: status line, headers, body (Content-Length, chunked, or until the connection closes)
    Reader rd(*c, rq.timeoutMs, rq.conn != nullptr);
    char line[256];
    bool gotLine = rd.line(line, sizeof line);
    bootMinFirst = hal::heapMinFree();
    r.msFirst = (int)(hal::ms() - tSend);
    if (!gotLine && reused && !rd.got && rd.last != -3) {   // closed by the server while it waited
        stale = true;
        drop();
        return;
    }
    if (!gotLine || strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) {
        r.err = rd.last == -2 ? Err::Timeout : rd.last == -3 ? Err::Cancelled : Err::Protocol;
        snprintf(r.why, sizeof r.why, "%s", r.err == Err::Timeout ? "no reply in time" : r.err == Err::Cancelled ? "cancelled" : "no status line");
        drop();
        return;
    }
    r.status = atoi(line + 9);
    sink.begin(r.status);
    long contentLength = -1;
    bool chunked = false, serverCloses = false;
    for (;;) {
        if (!rd.line(line, sizeof line)) {
            say(r, readErr(rd.last), "the reply's headers were cut off");
            drop();
            return;
        }
        if (!line[0]) break;
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ') v++;
        sink.header(line, v);
        if (!strcasecmp(line, "Date")) {
            if (!rq.conn) clock::fromHttpDate(v);   // the console's only clock (D101); not a script's made-up date
        }
        else if (!strcasecmp(line, "Content-Length")) contentLength = atol(v);
        else if (!strcasecmp(line, "Transfer-Encoding") && strstr(v, "chunked")) chunked = true;
        else if (!strcasecmp(line, "Connection") && strstr(v, "close")) serverCloses = true;
    }
    bool stop = false;
    bool whole = false;   // the reply was read to its exact end (the connection can carry another)
    if (chunked) {
        for (;;) {
            if (!rd.line(line, sizeof line)) {
                say(r, readErr(rd.last), "the reply ended inside a chunk header");
                break;
            }
            long size = strtol(line, nullptr, 16);
            if (size <= 0) {   // the last chunk, then trailers up to an empty line
                bool end = false;
                while (rd.line(line, sizeof line))
                    if (!line[0]) {
                        end = true;
                        break;
                    }
                whole = end;
                break;
            }
            long got = rd.chunk(sink, (size_t)size, stop);
            if (got > 0) delivered += (uint32_t)got, r.bytes += (uint32_t)got;
            if (stop) break;
            if (got < size) {
                say(r, readErr(rd.last), "the reply was cut off");
                break;
            }
            rd.line(line, sizeof line);   // the CRLF after the chunk
        }
    } else {
        size_t want = contentLength >= 0 ? (size_t)contentLength : (size_t)-1;
        while (want && !stop) {
            long got = rd.chunk(sink, want < 4096 ? want : 4096, stop);
            if (got <= 0) {
                if (contentLength >= 0) say(r, readErr(rd.last), "the reply was cut off");
                break;
            }
            delivered += (uint32_t)got, r.bytes += (uint32_t)got;
            if (contentLength >= 0) want -= (size_t)got;
        }
        whole = contentLength >= 0 && !want && !stop;
    }
    // kept for the next request: asked for, read to its end with nothing left over, not closed
    if (rq.keep && keepOn && !rq.conn && whole && !stop && r.err == Err::Ok && !serverCloses && rd.at == rd.n && raw->alive()) {
        kept.conn = raw;
        snprintf(kept.host, sizeof kept.host, "%s", u.host);
        kept.port = u.port, kept.tls = u.tls;
        kept.at = hal::ms();
        keptNow = true;
        return;
    }
    drop();
}

}  // namespace

Result fetch(const Request &rq, Sink &sink) {
    Result r;
    Url u;
    if (!parseUrl(rq.url, u)) {
        say(r, Err::BadUrl, "not an http:// or https:// url: %s", rq.url);
        return r;
    }
    // one exchange on the network at a time (D40); a request with its own connections does not wait
    struct MaybeLock {
        os::Mutex *m;
        explicit MaybeLock(os::Mutex *mu) : m(mu) {
            if (m) m->lock();
        }
        ~MaybeLock() {
            if (m) m->unlock();
        }
    } lock(rq.conn ? nullptr : &lockOf());
    if (!rq.conn) cancelled = false;
    heapLow = -1;
    sampleHeap();
    uint32_t t0 = hal::ms();
    int attempts = rq.attempts < 1 ? 1 : rq.attempts;
    for (int i = 0; i < attempts; ++i) {
        if (i) {
            os::sleepMs(400u * (uint32_t)i);
            sink.reset();
        }
        r = Result{};
        r.attempts = i + 1;
        uint32_t delivered = 0;
        bool stale = false;
        exchange(rq, u, sink, r, delivered, stale);
        if (stale) {   // a kept connection the server had closed: once more on a new one, same attempt
            r = Result{};
            r.attempts = i + 1;
            r.staleKept = true;
            exchange(rq, u, sink, r, delivered, stale);
            r.staleKept = true;
        }
        if (r.err == Err::Cancelled) break;
        if (rq.conn && r.err == Err::NoWifi) break;   // a script with no more replies
        bool retry = (r.err == Err::Connect || r.err == Err::Tls || r.err == Err::Send || r.err == Err::Timeout || r.err == Err::Protocol ||
                      r.status >= 500 || (r.err == Err::Ok && r.status >= 200 && r.status < 300 && !r.bytes)) &&
                     !(delivered && r.err != Err::Ok && !rq.restartable);
        if (!retry) break;
        logs::put(logs::ERR, "net: %s attempt %d: %s %d %s", u.host, i + 1, errName(r.err), r.status, r.why);
    }
    r.msTotal = (int)(hal::ms() - t0);
    r.heapMin = heapLow;
    r.bootMinOpen = bootMinOpen;
    r.bootMinSent = bootMinSent;
    r.bootMinFirst = bootMinFirst;
    r.bootMinEnd = hal::heapMinFree();
    if (r.err == Err::Ok && (r.status < 200 || r.status >= 300)) {
        r.err = Err::Http;
        if (!r.why[0]) snprintf(r.why, sizeof r.why, "HTTP %d", r.status);
    }
    return r;
}

namespace {
std::atomic<bool> enabledFlag{true};
}
void setEnabled(bool on) {
    enabledFlag = on;
    if (!on) {
        dropKept();
        hal::wifiDisconnect();
    }
}
bool enabled() { return enabledFlag; }

bool up(uint32_t timeoutMs, char *why, int cap) {
    if (!enabledFlag) {
        snprintf(why, cap, "the network is switched off (net on)");
        return false;
    }
    if (hal::wifiConnected()) return true;
    (void)timeoutMs;   // the saved networks have their own (wifi.cpp)
    return wifi::connect(why, cap);
}

}  // namespace fy::net
