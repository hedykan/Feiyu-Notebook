#include "helper.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/clock/clock.h"
#include "../core/console/console.h"
#include "../core/hal/hal.h"
#include "../core/hal/os.h"
#include "../core/limits.h"
#include "../core/net/json.h"
#include "../core/net/net.h"
#include "../core/net/services.h"
#include "../core/text/text.h"
#include "inbox.h"

namespace fy::nb::helper {

namespace {

// ---------------------------------------------------------------- scripted replies (tests)
struct Fake {
    char kind;   // 'a' recogniser, 'l' model
    char s[160];
};
Fake fq[4];
int fqN = 0;
os::Mutex fqLock;

bool push(char kind, const char *s) {
    os::Lock l(fqLock);
    if (fqN >= 4 || strlen(s) >= sizeof fq[0].s) return false;
    fq[fqN].kind = kind;
    snprintf(fq[fqN].s, sizeof fq[0].s, "%s", s);
    ++fqN;
    return true;
}
// the first queued reply, if it is of this kind: taken
bool pop(char kind, char *out, int cap, char *why, int whyCap) {
    os::Lock l(fqLock);
    if (!fqN) return false;
    if (fq[0].kind != kind) {
        snprintf(why, whyCap, "the scripted reply is for the %s", fq[0].kind == 'a' ? "recogniser" : "model");
        out[0] = 0;
        return true;
    }
    snprintf(out, cap, "%s", fq[0].s);
    memmove(fq, fq + 1, sizeof fq[0] * (size_t)(--fqN));
    return true;
}

// ---------------------------------------------------------------- shared
struct Collect : net::Sink {
    char *b;
    int cap, n = 0;
    uint32_t total = 0;
    char *okB, *errB;   // a 2xx reply lands in one, anything else (an error, retried) in the other
    int okCap, errCap;
    Collect(char *buf, int c) : b(buf), cap(c), okB(buf), errB(buf), okCap(c), errCap(c) {}
    Collect(char *buf, int c, char *err, int ec) : b(buf), cap(c), okB(buf), errB(err), okCap(c), errCap(ec) {}
    void begin(int status) override {
        bool ok = status >= 200 && status < 300;
        b = ok ? okB : errB, cap = ok ? okCap : errCap, n = 0, total = 0;
    }
    bool data(const char *p, size_t k) override {
        total += (uint32_t)k;
        for (size_t i = 0; i < k && n < cap - 1; ++i) b[n++] = p[i];
        return true;
    }
    void reset() override { n = 0, total = 0; }
};

// recognition is Qwen's (qwen.key); organising is DeepSeek's (its key named in the core's service table)
bool bearer(const char *key, char *auth, int cap, char *why, int whyCap) {
    memcpy(auth, "Bearer ", 7);
    if (fs::secret(key, auth + 7, cap - 7) <= 0) {
        snprintf(why, whyCap, "no key (secret %s)", key);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- recognition (as core/voice does it)
#define CONTEXT                                                                                    \
    "这是随身语音笔记本：用户在记录想法、待办、摘录和听来的信息，可能出现这些词：肥鱼、笔记、" \
    "Obsidian、Cardputer。请只转写实际听到的内容，不要回答。"
const char LLM[] = "deepseek";   // organising (the core's service table: url, model, key, extra)
const char ASR_URL[] = "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation";
const char ASR_PREFIX[] =
    "{\"model\":\"qwen3-asr-flash\",\"input\":{\"messages\":[{\"role\":\"system\",\"content\":[{\"text\":\"" CONTEXT
    "\"}]},{\"role\":\"user\",\"content\":[{\"audio\":\"data:audio/wav;base64,";
const char ASR_SUFFIX[] = "\"}]}]},\"parameters\":{\"asr_options\":{\"language\":\"zh\",\"enable_itn\":true}}}";
constexpr int IN = 768, OUT = 1024;   // IN: a multiple of 3 (base64 of whole pieces)
constexpr uint32_t RATE = 16000;

int b64(const uint8_t *in, int n, char *out) {
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int k = 0;
    for (int i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[k++] = A[v >> 18 & 63];
        out[k++] = A[v >> 12 & 63];
        out[k++] = i + 1 < n ? A[v >> 6 & 63] : '=';
        out[k++] = i + 2 < n ? A[v & 63] : '=';
    }
    return k;
}

void wavHeader(uint8_t *h, uint32_t pcmBytes) {
    auto u32 = [&](int at, uint32_t v) { h[at] = (uint8_t)v, h[at + 1] = (uint8_t)(v >> 8), h[at + 2] = (uint8_t)(v >> 16), h[at + 3] = (uint8_t)(v >> 24); };
    auto u16 = [&](int at, uint16_t v) { h[at] = (uint8_t)v, h[at + 1] = (uint8_t)(v >> 8); };
    memcpy(h, "RIFF", 4), u32(4, 36 + pcmBytes), memcpy(h + 8, "WAVEfmt ", 8);
    u32(16, 16), u16(20, 1), u16(22, 1), u32(24, RATE), u32(28, RATE * 2), u16(32, 2), u16(34, 16);
    memcpy(h + 36, "data", 4), u32(40, pcmBytes);
}

// the body: JSON around the audio, the audio a WAV header and the piece read from the card as base64
class AudioBody : public net::Body {
public:
    AudioBody(const char *path, uint32_t size, uint8_t *in, char *out) : path_(path), size_(size), in_(in), out_(out) {}
    size_t length() override { return strlen(ASR_PREFIX) + (size_ + 44 + 2) / 3 * 4 + strlen(ASR_SUFFIX); }
    bool write(net::Conn &c) override {
        if (!c.write(ASR_PREFIX, strlen(ASR_PREFIX))) return false;
        uint8_t hdr[44];
        wavHeader(hdr, size_);
        for (uint32_t at = 0, end = size_ + 44; at < end;) {
            int n = 0;
            while (n < IN && at < end) {
                if (at < 44) {
                    in_[n++] = hdr[at++];
                    continue;
                }
                int want = (int)(end - at < (uint32_t)(IN - n) ? end - at : (uint32_t)(IN - n));
                fs::Result r;
                int k = fs::readAt(sysId(), path_, at - 44, reinterpret_cast<char *>(in_) + n, want, r);
                if (k <= 0) return false;
                n += k, at += (uint32_t)k;
            }
            if (!c.write(out_, (size_t)b64(in_, n, out_))) return false;
        }
        return c.write(ASR_SUFFIX, strlen(ASR_SUFFIX));
    }

private:
    const char *path_;
    uint32_t size_;
    uint8_t *in_;
    char *out_;
};

struct Found {
    const char *want;
    const char *v = nullptr;
    size_t n = 0;
    char msg[96] = "";
};
void found(void *ctx, const char *path, char kind, const char *v, size_t n) {
    Found &f = *static_cast<Found *>(ctx);
    if (kind != 's') return;
    if (!strcmp(path, f.want)) f.v = v, f.n = n;
    else if (!strcmp(path, "message") || !strcmp(path, "error.message")) snprintf(f.msg, sizeof f.msg, "%.*s", (int)n, v);
}

// ---------------------------------------------------------------- organising
const char SYSTEM[] =
    "你是随身语音笔记本的整理员。把用户的一段口述原文拆成若干条目，每条对应一件事（想法、待办、摘录、知识、生活……）。\n"
    "规则：\n"
    "1. 只整理原文里说过的内容，不添加原文没有的事实；去掉口头禅和重复；用户自我更正时只采用更正后的说法；按意思分段。\n"
    "2. 摘录（书里的话、别人说的话、看到的句子）在正文里原样保留引用的文字。\n"
    "3. category 只能从「分类表」里选一个，选不出就填「未分类」，不能自己造类别。\n"
    "4. 如果这一条说的事和「已有笔记」里某一篇是同一件事，to 填那篇的标题（一字不差照抄）；否则 to 填「新建」。\n"
    "5. 待办放进 todos；说到相对日期（明天、周四）按「今天」换算成 YYYY-MM-DD 填进 date，没说日期 date 留空。\n"
    "6. related 只能从「已有笔记」的标题里选，最多 3 个；tags 最多 5 个，每个简短。\n"
    "7. title 不超过 18 个字；to 不是「新建」时 title 和 category 可以留空。\n"
    "只输出 JSON，格式：{\"items\":[{\"to\":\"新建\",\"title\":\"\",\"category\":\"\",\"tags\":[],\"body\":\"\","
    "\"todos\":[{\"text\":\"\",\"date\":\"\"}],\"related\":[]}]}";

// A request body produced twice (docs/11): once only counted (Content-Length), once sent in small
// pieces as it is put together, so no buffer holds it. JSON strings are escaped on the way.
struct Req {
    net::Conn *c = nullptr;   // null: counting
    size_t n = 0;
    bool bad = false;         // a write failed
    int k = 0;
    char buf[256];
    void flush() {
        if (c && k && !bad) bad = !c->write(buf, (size_t)k);
        k = 0;
    }
    void raw(const char *s, int len) {
        n += (size_t)len;
        if (!c) return;
        while (len > 0 && !bad) {
            int m = len < (int)sizeof buf - k ? len : (int)sizeof buf - k;
            memcpy(buf + k, s, (size_t)m), k += m, s += m, len -= m;
            if (k == (int)sizeof buf) flush();
        }
    }
    void raw(const char *s) { raw(s, (int)strlen(s)); }
    void esc(const char *s, int len) {   // inside a JSON string
        for (int i = 0; i < len; ++i) {
            unsigned char ch = (unsigned char)s[i];
            char e[8];
            if (ch == '"' || ch == '\\') e[0] = '\\', e[1] = (char)ch, raw(e, 2);
            else if (ch == '\n') raw("\\n", 2);
            else if (ch < 0x20) snprintf(e, sizeof e, "\\u%04x", ch), raw(e, 6);
            else {   // a run of plain bytes at once
                int j = i;
                while (j < len && (unsigned char)s[j] >= 0x20 && s[j] != '"' && s[j] != '\\') ++j;
                raw(s + i, j - i), i = j - 1;
            }
        }
    }
    void esc(const char *s) { esc(s, (int)strlen(s)); }
};

// a body whose bytes build(q) produces (called twice: counted, then sent)
template <typename F>
class Built : public net::Body {
public:
    explicit Built(F build) : build_(build) {}
    size_t length() override {
        if (!len_) {
            Req q;
            build_(q);
            len_ = q.n;
        }
        return len_;
    }
    bool write(net::Conn &c) override {
        Req q;
        q.c = &c;
        build_(q);
        q.flush();
        return !q.bad && q.n == length();
    }

private:
    F build_;
    size_t len_ = 0;
};
template <typename F>
Built<F> built(F f) { return Built<F>(f); }

// the model's items, as walk() hands their fields over: "items.2.todos.0.date"
struct Parse {
    Items *out;
    const Recent *rec;
    int nrec;
    int maxItem = -1;
    bool tooMany = false;
    Str to[MAX_ITEMS];
    bool hasTo[MAX_ITEMS] = {};
    Str related[MAX_ITEMS][MAX_RELATED];
    int nrel[MAX_ITEMS] = {};
    Str cat[MAX_ITEMS];
};

void field(void *ctx, const char *path, char kind, const char *v, size_t n) {
    Parse &P = *static_cast<Parse *>(ctx);
    if (strncmp(path, "items.", 6)) return;
    char *end;
    long i = strtol(path + 6, &end, 10);
    if (end == path + 6 || *end != '.') return;
    if (i >= MAX_ITEMS) {
        P.tooMany = true;
        return;
    }
    if (i > P.maxItem) P.maxItem = (int)i;
    Item &it = P.out->it[i];
    const char *f = end + 1;
    Str s{v, (int)n};
    if (kind != 's') return;
    auto idx = [&](const char *name) -> long {   // "tags.3" -> 3 (-1: not this field)
        size_t k = strlen(name);
        if (strncmp(f, name, k) || f[k] != '.') return -1;
        return strtol(f + k + 1, nullptr, 10);
    };
    if (!strcmp(f, "to")) P.to[i] = s, P.hasTo[i] = true;
    else if (!strcmp(f, "title")) it.title = s;
    else if (!strcmp(f, "category")) P.cat[i] = s;
    else if (!strcmp(f, "body")) it.body = s;
    else if (long t = idx("tags"); t >= 0) {
        if (it.ntags < MAX_TAGS && n) it.tags[it.ntags++] = s;
    } else if (long r = idx("related"); r >= 0) {
        if (P.nrel[i] < MAX_RELATED) P.related[i][P.nrel[i]++] = s;
    } else if (!strncmp(f, "todos.", 6)) {
        long t = strtol(f + 6, &end, 10);
        if (t >= MAX_TODOS || *end != '.') return;
        if (t >= it.ntodos) it.ntodos = (int)t + 1;
        if (!strcmp(end + 1, "text")) it.todos[t].text = s;
        else if (!strcmp(end + 1, "date") && n == 10 && v[4] == '-' && v[7] == '-') text::copyN(it.todos[t].date, sizeof it.todos[t].date, v, n);
    }
}

bool same(const Str &s, const char *z) { return (int)strlen(z) == s.n && !memcmp(z, s.p, (size_t)s.n); }

// the text as a note takes it: Markdown headings and rules the model added become plain lines, blank
// ends trimmed (the note's own headings come from the template, design §3.2)
// a title for a new note the model gave none: its first line up to the first stop, about 15 characters
// (the file name is cut to whole characters later)
Str titleFrom(const Str &s) {
    static const char *const STOPS[] = {"。", "，", "！", "？", "；", "：", ". ", ", "};
    int n = 0;
    for (; n < s.n && n < 45 && s.p[n] != '\n'; ++n) {
        bool stop = false;
        for (const char *t : STOPS) stop = stop || (n + (int)strlen(t) <= s.n && !strncmp(s.p + n, t, strlen(t)));
        if (stop) break;
    }
    return Str{s.p, n};
}

void tidy(Str &s) {
    char *p = const_cast<char *>(s.p);
    int w = 0;
    for (int r = 0; r < s.n;) {
        int e = r;
        while (e < s.n && p[e] != '\n') ++e;
        int a = r;
        while (a < e && p[a] == '#') ++a;
        if (a > r && a < e && p[a] == ' ') ++a;
        bool rule = e - r >= 3 && (!strncmp(p + r, "---", 3) || !strncmp(p + r, "***", 3));
        if (!rule) {
            memmove(p + w, p + a, (size_t)(e - a));
            w += e - a;
            if (e < s.n) p[w++] = '\n';
        }
        r = e + 1;
    }
    while (w && (p[w - 1] == '\n' || p[w - 1] == ' ')) --w;
    int lead = 0;
    while (lead < w && (p[lead] == '\n' || p[lead] == ' ')) ++lead;
    s.p = p + lead, s.n = w - lead;
}

int recentOf(const Str &title, const Recent *rec, int nrec) {
    for (int i = 0; i < nrec; ++i)
        if (same(title, rec[i].title)) return i;
    return -1;
}

}  // namespace

// ---------------------------------------------------------------- web search (her nb web)
// DeepSeek's search API for agents (api-docs.deepseek.com guides/search): its server-side
// deepseek_web_search cannot be declared together with client tools (device 12-08: 400 "client tools
// can only be used together with ..."), so a search is a command she runs. The reply is read as it
// streams (json::Stream): one line per result, "N. 标题｜网址｜摘要", each field cut to fit.
namespace {
const char SEARCH_URL[] = "https://api.deepseek.com/v1/tools/search";

struct Hits : net::Sink {
    json::Stream js;
    char *o;
    int cap, n = 0, count = 0, at = -1, field = 0;   // field: bytes of the field being written
    bool fresh = true;                                // the next piece starts a field
    char err[100] = "";
    Hits(char *out, int c) : o(out), cap(c) { reset(); }
    void put(const char *s, size_t k) {
        if (n + (int)k >= cap) k = text::whole(s, (size_t)(cap - 1 - n));
        for (size_t j = 0; j < k; ++j) o[n++] = s[j] == '\n' || s[j] == '\r' ? ' ' : s[j];   // one line per result
        o[n] = 0;
    }
    static void piece(void *ctx, const char *path, char kind, const char *v, size_t k, bool more) {
        Hits &h = *static_cast<Hits *>(ctx);
        bool first = h.fresh;
        h.fresh = !more;
        if (kind != 's') return;
        if (!strcmp(path, "error.message")) {
            size_t l = strlen(h.err);
            if (l + k < sizeof h.err) memcpy(h.err + l, v, k), h.err[l + k] = 0;
            return;
        }
        if (strncmp(path, "results.", 8)) return;
        char *end;
        long i = strtol(path + 8, &end, 10);
        if (*end != '.') return;
        const char *f = end + 1;
        int limit = !strcmp(f, "title") ? 90 : !strcmp(f, "url") ? 120 : !strcmp(f, "summary") ? 240 : 0;
        if (!limit) return;
        if (i != h.at) {
            h.at = (int)i, h.count++;
            if (h.n && h.n < h.cap - 1) h.o[h.n++] = '\n', h.o[h.n] = 0;   // a line per result
            char head[12];
            snprintf(head, sizeof head, "%d. ", h.count);
            h.put(head, strlen(head));
        }
        if (first) {
            h.field = 0;
            if (strcmp(f, "title")) h.put("｜", strlen("｜"));
        }
        size_t room = h.field < limit ? (size_t)(limit - h.field) : 0;
        size_t take = k <= room ? k : text::whole(v, room);
        h.put(v, take), h.field += (int)take;
    }
    bool data(const char *p, size_t k) override {
        js.feed(p, k);   // a malformed reply: what came before it stays
        return true;
    }
    void reset() override { n = 0, count = 0, at = -1, field = 0, fresh = true, err[0] = 0, o[0] = 0, js.begin(piece, this); }
};
}  // namespace

int web(const char *query, char *out, int cap, char *why, int wcap) {
    int si = net::serviceIndex(LLM);
    if (si < 0) return snprintf(why, wcap, "no %s service", LLM), -1;
    auto b = built([&](Req &q) { q.raw("{\"query\":\""), q.esc(query), q.raw("\",\"count\":5}"); });
    if (b.length() > 512) return snprintf(why, wcap, "搜索词太长（最多 128 字）"), -1;
    char auth[limits::SECRET + 8];
    if (!bearer(net::service(si).key, auth, sizeof auth, why, wcap)) return -1;
    if (!net::up(20000, why, wcap)) return memset(auth, 0, sizeof auth), -1;
    Hits h(out, cap);
    net::Header hd[] = {{"Authorization", auth}, {"Content-Type", "application/json"}};
    net::Request rq;
    rq.method = "POST", rq.url = SEARCH_URL, rq.headers = hd, rq.nheaders = 2, rq.body = &b, rq.timeoutMs = 30000, rq.attempts = 2;
    rq.keep = true;   // the same host as her requests: no second TLS handshake
    uint32_t t0 = hal::ms();
    net::Result res = net::fetch(rq, h);
    memset(auth, 0, sizeof auth);
    char l[120];
    snprintf(l, sizeof l, "NB web %s status=%d results=%d ms=%u", net::errName(res.err), res.status, h.count, (unsigned)(hal::ms() - t0));
    consoleWrite(l);
    if (!res.ok()) return snprintf(why, wcap, "搜索失败：%s %d %.60s", net::errName(res.err), res.status, h.err[0] ? h.err : res.why), -1;
    return h.count;
}

bool fakeAsr(const char *text) { return push('a', text); }
bool fakeLlm(const char *path) { return push('l', path); }
void fakeClear() {
    os::Lock l(fqLock);
    fqN = 0;
}
int fakes() { return fqN; }
bool scripted() { return fqN > 0; }

bool syncClock(char *why, int cap) {
    if (!net::up(20000, why, cap)) return false;
    char buf[256];
    Collect sink(buf, sizeof buf);   // http.cpp takes the Date header for the clock on its own
    net::Request rq;
    rq.method = "GET", rq.url = "https://dashscope.aliyuncs.com/", rq.timeoutMs = 15000, rq.attempts = 2, rq.restartable = true;
    net::Result res = net::fetch(rq, sink);
    if (!clock::now()) return snprintf(why, cap, "no time from the network (%s %d)", net::errName(res.err), res.status), false;
    return true;
}

Got transcribe(const char *pcm, Work &w, const char *&out, int &outLen, char *why, int cap) {
    out = w.b, outLen = 0, w.b[0] = 0;
    char fake[160];
    if (pop('a', fake, sizeof fake, why, cap)) {
        if (!fake[0] && why[0]) return FAILED;
        text::copy(w.b, (size_t)w.bCap, fake);
        outLen = (int)strlen(w.b);
        return outLen ? OK : SILENT;
    }
    fs::Result r;
    long size = fs::size(sysId(), pcm, r);
    if (size <= 0) return snprintf(why, cap, "%s: %s", pcm, size < 0 ? r.why : "empty"), FAILED;
    char auth[limits::SECRET + 8];
    if (!bearer("qwen.key", auth, sizeof auth, why, cap)) return FAILED;
    if (!net::up(20000, why, cap)) return memset(auth, 0, sizeof auth), FAILED;
    AudioBody body(pcm, (uint32_t)size, reinterpret_cast<uint8_t *>(w.a), w.a + IN);
    Collect sink(w.b, w.bCap);
    net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}};
    net::Request rq;
    rq.method = "POST", rq.url = ASR_URL, rq.headers = h, rq.nheaders = 2, rq.body = &body, rq.timeoutMs = 60000, rq.attempts = 2;
    rq.keep = true;   // a round hears all its pieces first, on one connection (docs/11 §3.2)
    uint32_t t0 = hal::ms();
    net::Result res = net::fetch(rq, sink);
    memset(auth, 0, sizeof auth);
    sink.b[sink.n] = 0;
    Found f{"output.choices.0.message.content.0.text"};
    bool whole = sink.total < (uint32_t)w.bCap;
    if (whole) json::walk(sink.b, (size_t)sink.n, found, &f);
    char l[120];
    snprintf(l, sizeof l, "NB asr request %s status=%d sent=%u ms=%u", net::errName(res.err), res.status, (unsigned)body.length(), (unsigned)(hal::ms() - t0));
    consoleWrite(l);
    if (!res.ok()) return snprintf(why, cap, "recogniser: %s %d %.60s", net::errName(res.err), res.status, f.msg[0] ? f.msg : res.why), FAILED;
    if (!whole) return snprintf(why, cap, "the recogniser's reply is over %d bytes", w.bCap - 1), FAILED;
    if (!f.v || !f.n || strstr(f.v, "随身语音笔记本")) return SILENT;   // with nothing said it can hand back its context
    char *t = const_cast<char *>(f.v);
    t[f.n] = 0;
    out = t, outLen = (int)f.n;
    return OK;
}

Got organize(const char *words, const char *today, const Cats &cats, const Recent *rec, int nrec, Work &w, Items &out, char *why, int cap) {
    out = Items{};
    char *content = nullptr;
    size_t clen = 0;
    char fake[160];
    if (pop('l', fake, sizeof fake, why, cap)) {
        if (!fake[0]) return FAILED;
        int n;
        if (!inbox::readAll(fake, w.b, w.bCap, n)) return snprintf(why, cap, "scripted reply %s: missing or too big", fake), FAILED;
        content = w.b, clen = (size_t)n;
    } else {
        int si = net::serviceIndex(LLM);
        if (si < 0) return snprintf(why, cap, "no %s service", LLM), FAILED;
        const net::Service &svc = net::service(si);
        char auth[limits::SECRET + 8];
        if (!bearer(svc.key, auth, sizeof auth, why, cap)) return FAILED;
        if (!net::up(20000, why, cap)) return memset(auth, 0, sizeof auth), FAILED;
        auto body = built([&](Req &q) {   // the words are read while it is sent ...
            q.raw("{\"model\":\""), q.raw(svc.model), q.raw("\","), q.raw(svc.extra ? svc.extra : "");
            q.raw("\"temperature\":0.2,\"response_format\":{\"type\":\"json_object\"},\"messages\":[{\"role\":\"system\",\"content\":\"");
            q.esc(SYSTEM);
            q.raw("\"},{\"role\":\"user\",\"content\":\"");
            q.esc("今天："), q.esc(today), q.esc("\n分类表：");
            for (int i = 0; i < cats.n; ++i) q.esc(i ? "、" : ""), q.esc(cats.name[i]);
            q.esc("\n已有笔记（标题｜分类｜开头）：\n");
            if (!nrec) q.esc("（无）\n");
            for (int i = 0; i < nrec; ++i) q.esc("- "), q.esc(rec[i].title), q.esc("｜"), q.esc(rec[i].cat), q.esc("｜"), q.esc(rec[i].head), q.esc("\n");
            q.esc("原文：\n"), q.esc(words);
            q.raw("\"}]}");
        });
        Collect sink(w.b, w.bCap, w.a, w.aCap);   // ... and the reply may land over them (a 2xx one: never retried)
        net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}};
        net::Request rq;
        rq.method = "POST", rq.url = svc.url, rq.headers = h, rq.nheaders = 2, rq.body = &body, rq.timeoutMs = 90000, rq.attempts = 2;
        rq.keep = true;   // the round's entries one after another on one connection (docs/11 §3.2)
        uint32_t t0 = hal::ms();
        net::Result res = net::fetch(rq, sink);
        memset(auth, 0, sizeof auth);
        sink.b[sink.n] = 0;
        bool whole = sink.total < (uint32_t)w.bCap;
        Found f{"choices.0.message.content"};
        if (whole) json::walk(sink.b, (size_t)sink.n, found, &f);
        char l[120];
        snprintf(l, sizeof l, "NB llm request %s status=%d sent=%u got=%u ms=%u", net::errName(res.err), res.status, (unsigned)body.length(), (unsigned)sink.total,
                 (unsigned)(hal::ms() - t0));
        consoleWrite(l);
        if (!res.ok()) return snprintf(why, cap, "model: %s %d %.60s", net::errName(res.err), res.status, f.msg[0] ? f.msg : res.why), FAILED;
        if (!whole) return snprintf(why, cap, "the model's reply is over %d bytes", w.bCap - 1), FAILED;
        if (!f.v) return snprintf(why, cap, "the model's reply has no content"), FAILED;
        content = const_cast<char *>(f.v), clen = f.n;
    }
    content[clen] = 0;
    {   // what came, for the console (a failed check is read against it)
        char l[300];
        snprintf(l, sizeof l, "NB llm content %.*s", (int)text::whole(content, clen < 250 ? clen : 250), content);
        for (char *c = l; *c; ++c)
            if (*c == '\n') *c = ' ';
        consoleWrite(l);
    }

    // the checks (design §3.3): what does not fit is corrected, dropped or sent back
    static Parse P;   // feiyu task only (about 1 KB: off its stack)
    P = Parse{};
    P.out = &out, P.rec = rec, P.nrec = nrec;
    if (!json::walk(content, clen, field, &P)) return snprintf(why, cap, "the model's reply is not JSON"), FAILED;
    if (P.tooMany) return snprintf(why, cap, "more than %d items", MAX_ITEMS), FAILED;
    out.n = P.maxItem + 1;
    if (!out.n) return snprintf(why, cap, "no items"), FAILED;
    for (int i = 0; i < out.n; ++i) {
        Item &it = out.it[i];
        tidy(it.body);
        int k = 0;   // todos without words are dropped
        for (int t = 0; t < it.ntodos; ++t)
            if (it.todos[t].text.n) it.todos[k++] = it.todos[t];
        it.ntodos = k;
        if (!it.body.n && !it.ntodos) return snprintf(why, cap, "item %d says nothing (no body, no todo)", i + 1), FAILED;   // a bare todo is fine
        if (!P.hasTo[i]) return snprintf(why, cap, "item %d says not where it goes (to)", i + 1), FAILED;
        it.target = same(P.to[i], "新建") ? -1 : recentOf(P.to[i], rec, nrec);   // not in the list: a new note
        if (it.target < 0) {
            tidy(it.title);
            if (!it.title.n) it.title = titleFrom(it.body.n ? it.body : it.todos[0].text);   // the model left it out
            if (!it.title.n) return snprintf(why, cap, "item %d is new and has no title", i + 1), FAILED;
            const Str &c = P.cat[i];
            if (c.n && c.n < CAT_BYTES && cats.has(c.p, c.n)) text::copyN(it.cat, sizeof it.cat, c.p, (size_t)c.n);
            else text::copy(it.cat, sizeof it.cat, UNSORTED);
        }
        it.nrelated = 0;   // only notes it was given, each once, never the one it goes into
        for (int r = 0; r < P.nrel[i]; ++r) {
            int at = recentOf(P.related[i][r], rec, nrec);
            bool dup = at < 0 || at == it.target;
            for (int q = 0; q < it.nrelated && !dup; ++q) dup = it.related[q] == at;
            if (!dup) it.related[it.nrelated++] = at;
        }
    }
    return OK;
}

}  // namespace fy::nb::helper
