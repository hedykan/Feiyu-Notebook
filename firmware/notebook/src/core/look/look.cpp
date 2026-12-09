// look (look.h, D145).
#include "look.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <new>

#include "../agent/transcript.h"
#include "../app/app.h"
#include "../bus.h"
#include "../clock/clock.h"
#include "../cmd/cmd.h"
#include "../fs/card.h"
#include "../fs/config.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../gfx/pngout.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../limits.h"
#include "../net/json.h"
#include "../net/net.h"
#include "../net/services.h"
#include "../task/front.h"
#include "../task/tasks.h"
#include "../text/text.h"

namespace fy::look {

namespace {

using cmd::Call;
using cmd::Res;

fs::Id sys() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

constexpr int SCALE = 2;          // a palette frame goes 480x270 (whole pixels): see DESIGN-look.md
constexpr int MAX_TOKENS = 800;   // the reply (the prompt asks for 300 characters and an answer)

// ---------------------------------------------------------------- today's count (look.log)

os::Mutex useM;
char useOld[256] = "";   // the other days' lines (6 kept)
char today[12] = "";     // "2026-12-02"; "" unknown
int countToday = 0;
bool loaded = false;
// the last look, for /sys/status
char lastWhat[8] = "-", lastRes[16] = "-";
uint32_t lastPng = 0, lastSent = 0, lastMs = 0;

void dayOf(uint32_t t, char *out, int cap) {
    clock::Local l = clock::local(t);
    snprintf(out, cap, "%04d-%02d-%02d", l.y, l.mo, l.d);
}

// look.log's text into today's count and the other days (under useM)
void parseUsage(const char *text) {
    useOld[0] = 0;
    countToday = 0;
    char day[12] = "";
    if (clock::now()) dayOf(clock::now(), day, sizeof day);
    const char *last = nullptr;   // the time unknown: the last line's day counts (against, not forgiven)
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\n");
        if (n >= 10) last = p;
        p += n + (p[n] ? 1 : 0);
    }
    if (!day[0] && last) snprintf(day, sizeof day, "%.10s", last);
    snprintf(today, sizeof today, "%s", day);
    size_t used = 0;
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, "\n");
        if (n >= 10 && day[0] && !strncmp(p, day, 10)) {
            const char *c = strstr(p, "looks=");
            if (c && c < p + n) countToday = atoi(c + 6);
        } else if (n >= 10 && n < 40 && used + n + 2 < sizeof useOld) {
            memcpy(useOld + used, p, n);
            used += n;
            useOld[used++] = '\n';
            useOld[used] = 0;
        }
        p += n + (p[n] ? 1 : 0);
    }
    int lines = 0;
    for (const char *q = useOld; *q; ++q) lines += *q == '\n';
    char *q = useOld;
    while (lines-- > 6) q = strchr(q, '\n') + 1;
    if (q != useOld) memmove(useOld, q, strlen(q) + 1);
}

// not the front task
void loadUsage() {
    char buf[300];
    fs::Result r;
    int k = fs::readAt(sys(), LOG, 0, buf, (int)sizeof buf - 1, r);
    buf[k > 0 ? k : 0] = 0;
    os::Lock g(useM);
    if (loaded) return;
    parseUsage(buf);
    loaded = true;
}
void loadJob(const char *) { loadUsage(); }

void onEvent(const Event &e, void *) {
    if (e.type == Ev::CardState && card::state() == card::State::Mounted && !loaded) tasks::storage(loadJob, "");
}

// one more look today (the day turned over when the time says so)
void countOne() {
    os::Lock g(useM);
    if (clock::now()) {
        char day[12];
        dayOf(clock::now(), day, sizeof day);
        if (strcmp(day, today)) {
            if (today[0]) {   // the day before joins the old lines
                size_t u = strlen(useOld);
                snprintf(useOld + u, sizeof useOld - u, "%s looks=%d\n", today, countToday);
            }
            snprintf(today, sizeof today, "%s", day);
            countToday = 0;
        }
    }
    countToday++;
}

void saveUsage() {   // not the front task
    char text[sizeof useOld + 40];
    {
        os::Lock g(useM);
        if (!today[0] && clock::now()) dayOf(clock::now(), today, sizeof today);   // the reply's Date told the time
        snprintf(text, sizeof text, "%s%s looks=%d\n", useOld, today[0] ? today : "unknown", countToday);
    }
    fs::Result r = fs::write(sys(), LOG, text, strlen(text));
    if (!r.ok()) logs::put(logs::ERR, "look: %s: %s", LOG, r.why);
}

// ---------------------------------------------------------------- capturing the frame to the card

// the PNG of the held frame, written by the storage task; it stops (-1) when the hold was lost
struct Capture : fs::Source {
    png::FrameImage *fi = nullptr;
    png::Out out;
    uint32_t token = 0;
    const char *err = nullptr;
    int next(char *buf, int cap) override {
        if (!app().holding(token)) {
            err = "the screen was drawn on before the capture ended (held too long)";
            return -1;
        }
        int k = out.next(reinterpret_cast<uint8_t *>(buf), cap);
        if (k < 0) err = "the frame changed during the capture";
        return k;
    }
    const char *error() const override { return err; }
};

// the frame held under token into path (any task but the front one); false with why
bool capture(uint32_t token, const char *path, char *why, int cap, uint32_t &bytes) {
    png::FrameImage *fi = new (std::nothrow) png::FrameImage;
    if (!fi) return snprintf(why, cap, "no memory for the colour table (%u bytes)", (unsigned)sizeof(png::FrameImage)), false;
    Capture c;
    c.token = token;
    fi->scan(app().screen());
    bool ok = c.out.begin(W, H, fi->palette, fi->pal, fi->n, png::FrameImage::row, fi);
    bytes = c.out.size();
    fs::Result r;
    if (ok) r = fs::writeFrom(sys(), path, c, bytes);
    c.out.end();
    delete fi;
    if (!ok) return snprintf(why, cap, "no memory for a row"), false;
    if (!r.ok()) return snprintf(why, cap, "%s: %s", path, c.err ? c.err : r.why), false;
    return true;
}

bool holdNow(void *ctx) {   // 0: another capture holds it now
    *static_cast<uint32_t *>(ctx) = app().held() ? 0 : app().hold(HOLD_MS);
    return true;
}

// ---- a test run's last frame

enum class TestSt : uint8_t { None, Writing, Ready, NoFrame, Failed };
struct TestFrame {
    std::atomic<uint8_t> st{(uint8_t)TestSt::None};
    char cart[24] = "";
    uint32_t ticks = 0;
    char why[96] = "";
} test;
os::Mutex testM;

void testJob(const char *arg) {
    uint32_t token = (uint32_t)strtoul(arg, nullptr, 10);
    char why[96] = "";
    uint32_t bytes = 0;
    bool ok = capture(token, TEST_PNG, why, sizeof why, bytes);
    app().release(token);
    {
        os::Lock g(testM);
        if (!ok) snprintf(test.why, sizeof test.why, "%s", why);
    }
    test.st = (uint8_t)(ok ? TestSt::Ready : TestSt::Failed);
    if (!ok) logs::put(logs::ERR, "look: the test frame was not kept: %s", why);
}

// ---------------------------------------------------------------- the request

void b64(const uint8_t *in, int n, char *out) {   // n a multiple of 3 except at the end
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int k = 0;
    for (int i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[k++] = T[v >> 18], out[k++] = T[(v >> 12) & 63];
        out[k++] = i + 1 < n ? T[(v >> 6) & 63] : '=';
        out[k++] = i + 2 < n ? T[v & 63] : '=';
    }
}

int readCard(void *ctx, uint32_t off, uint8_t *buf, int n) {
    int got = 0;
    while (got < n) {
        fs::Result r;
        int k = fs::readAt(sys(), static_cast<const char *>(ctx), off + (uint32_t)got, reinterpret_cast<char *>(buf) + got, n - got, r);
        if (k <= 0) break;
        got += k;
    }
    return got;
}

// {"model":..,"messages":[{"role":"user","content":[{image_url: data:image/png;base64,<PNG>},{text}]}]}
// The PNG is made from the capture on the card as the request goes (2x when it has a palette).
struct Body : net::Body {
    static constexpr int IN = 384, OUT = IN / 3 * 4;   // IN a multiple of 3: base64 never pads mid-stream
    const char *head = nullptr, *tail = nullptr;
    size_t headLen = 0, tailLen = 0;
    png::Out *png = nullptr;
    uint8_t in[IN];
    char out[OUT];
    bool failed = false;
    size_t length() override { return headLen + (png->size() + 2) / 3 * 4 + tailLen; }
    bool write(net::Conn &c) override {
        png->restart();
        if (!c.write(head, headLen)) return false;
        for (;;) {
            int n = 0;
            while (n < IN) {   // whole: a short piece would pad base64 in the middle
                int k = png->next(in + n, IN - n);
                if (k < 0) return failed = true, false;
                if (!k) break;
                n += k;
            }
            if (!n) break;
            b64(in, n, out);
            if (!c.write(out, (size_t)(n + 2) / 3 * 4)) return false;
            if (n < IN) break;
        }
        return c.write(tail, tailLen);
    }
};

// the reply: one JSON (not streamed), read as it comes
struct Reply : net::Sink {
    json::Stream js;
    char *text = nullptr;
    size_t cap = 0, n = 0, total = 0;
    bool cut = false;
    char err[120] = "", finish[16] = "";
    int inTok = -1, outTok = -1;
    void begin(int) override { js.begin(piece, this); }
    void reset() override {
        n = total = 0, cut = false, err[0] = finish[0] = 0, inTok = outTok = -1;
        js.begin(piece, this);
    }
    bool data(const char *p, size_t k) override {
        js.feed(p, k);
        return true;
    }
    static void piece(void *ctx, const char *path, char kind, const char *v, size_t k, bool) {
        Reply &r = *static_cast<Reply *>(ctx);
        if (kind == 's' && !strcmp(path, "choices.0.message.content")) {
            r.total += k;
            if (!r.cut && r.n + k < r.cap) {
                memcpy(r.text + r.n, v, k), r.n += k;
            } else if (!r.cut) {   // a piece never splits a character: what fits of it, whole
                size_t room = text::whole(v, r.cap - 1 - r.n);
                memcpy(r.text + r.n, v, room), r.n += room;
                r.cut = true;
            }
            r.text[r.n] = 0;
        } else if (kind == 's' && (!strcmp(path, "error.message") || !strcmp(path, "message"))) {
            size_t l = strlen(r.err);
            size_t m = k < sizeof r.err - 1 - l ? k : sizeof r.err - 1 - l;
            memcpy(r.err + l, v, text::whole(v, m)), r.err[l + text::whole(v, m)] = 0;
        } else if (kind == 's' && !strcmp(path, "choices.0.finish_reason")) {
            snprintf(r.finish, sizeof r.finish, "%.*s", (int)k, v);
        } else if (kind == 'n' && !strcmp(path, "usage.prompt_tokens")) {
            r.inTok = atoi(v);
        } else if (kind == 'n' && !strcmp(path, "usage.completion_tokens")) {
            r.outTok = atoi(v);
        }
    }
};

// s as a JSON string's inside (no quotes) into out; the bytes, or -1 when it does not fit
// (out null: only the length it needs)
int jsonInside(const char *s, char *out, int cap) {
    if (!out) {
        int n = 0;
        for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
            n += strchr("\"\\\n\t\r", *p) && *p ? 2 : *p < 0x20 ? 6 : 1;
        return n;
    }
    int k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        char e = *p == '"' ? '"' : *p == '\\' ? '\\' : *p == '\n' ? 'n' : *p == '\t' ? 't' : *p == '\r' ? 'r' : 0;
        if (e) {
            if (k + 2 >= cap) return -1;
            out[k++] = '\\', out[k++] = e;
        } else if (*p < 0x20) {
            if (k + 6 >= cap) return -1;
            k += snprintf(out + k, (size_t)(cap - k), "\\u%04x", *p);
        } else {
            if (k + 1 >= cap) return -1;
            out[k++] = (char)*p;
        }
    }
    out[k] = 0;
    return k;
}

const char PROMPT[] =
    "这是一台掌上游戏机的屏幕截图（屏幕 240×135 像素%s）%s。请用中文简洁地说（300 字以内）：\n"
    "1. 画面上有什么：角色、物体、文字、界面元素；\n"
    "2. 布局：各部分在画面的什么位置、大概多大；\n"
    "3. 主要的颜色，彼此分得清吗；\n"
    "4. 文字看得清吗，写的是什么；\n"
    "5. 哪里看起来不对或没做完：重叠、出界、空着、像占位的色块、看不清的东西。";

// the result for the caller: "LOOK <what>", the text as "| " lines, a cut said at its end
void emit(Call &c, const char *what, const Reply &rp) {
    cmd::LineSink ls(*c.out, "LOOK", what, 0);
    ls.header();
    const char *p = rp.text;
    while (*p) {
        size_t n = strcspn(p, "\n");
        bool last = !p[n];
        ls.put(p, n, !(last && rp.cut));
        p += n + (p[n] ? 1 : 0);
    }
    if (rp.cut) {
        char m[48];
        snprintf(m, sizeof m, "%s(+%u)", text::MARK, (unsigned)(rp.total - rp.n));
        ls.put(m, strlen(m), true);
    }
    ls.flush();
}

void remember(const char *what, const char *res, uint32_t png, uint32_t sent, uint32_t ms) {
    os::Lock g(useM);
    snprintf(lastWhat, sizeof lastWhat, "%s", what);
    snprintf(lastRes, sizeof lastRes, "%s", res);
    lastPng = png, lastSent = sent, lastMs = ms;
}

Res failNote(Call &c, const char *what, const char *kind, const char *f, const char *a = "") {
    remember(what, kind, 0, 0, 0);
    char m[200];
    snprintf(m, sizeof m, f, a);
    return c.fail(kind, "%s", m);
}

Res doLook(Call &c) {
    uint32_t t0 = hal::ms();
    // look [test] [question]
    const char *q = c.arg(0);
    while (*q == ' ') q++;
    bool isTest = !strncmp(q, "test", 4) && (q[4] == ' ' || !q[4]);
    if (isTest) {
        q += 4;
        while (*q == ' ') q++;
    }
    const char *what = isTest ? "test" : "screen";
    const char *path = isTest ? TEST_PNG : SCREEN_PNG;

    if (!loaded) loadUsage();
    int si = net::serviceIndex("qwen");
    const net::Service &sv = net::service(si < 0 ? 0 : si);
    char auth[limits::SECRET + 8];
    memcpy(auth, "Bearer ", 7);
    if (si < 0 || !sv.vision || fs::secret(sv.key, auth + 7, (int)sizeof auth - 7) <= 0)
        return failNote(c, what, "no-key", "no key for the vision model: a person sets it with `secret set qwen.key <key>`");
    char why[112] = "";
    if (!net::up(20000, why, sizeof why)) {
        memset(auth, 0, sizeof auth);
        return failNote(c, what, "no-wifi", "%s", why);
    }

    // the frame onto the card (or the test's, kept when it ended)
    char label[64] = "";
    if (isTest) {
        for (int i = 0; i < 60 && test.st == (uint8_t)TestSt::Writing; ++i) os::sleepMs(50);
        TestSt st = (TestSt)test.st.load();
        os::Lock g(testM);
        if (st != TestSt::Ready) {
            memset(auth, 0, sizeof auth);
            if (st == TestSt::None) return failNote(c, what, "no-frame", "no test run since the console started: run <cart> --ticks N first");
            if (st == TestSt::NoFrame)
                return failNote(c, what, "no-frame", "the last test run (%s) ended before it drew a frame", test.cart);
            return failNote(c, what, "io", "the last test's frame was not kept: %s", st == TestSt::Failed ? test.why : "still being written");
        }
        snprintf(label, sizeof label, "，%s 测试运行第 %u 拍的最后一帧", test.cart, (unsigned)test.ticks);
    } else {
        uint32_t token = 0;
        for (int i = 0; i < 60 && !token; ++i) {   // a test's frame may be on its way to the card
            if (front::callCtx(holdNow, &token, 2000) != front::Result::Ok) break;
            if (!token) os::sleepMs(50);
        }
        if (!token) {
            memset(auth, 0, sizeof auth);
            return failNote(c, what, "busy", "the screen could not be held for the capture (the front task is busy)");
        }
        uint32_t bytes = 0;
        bool ok = capture(token, path, why, sizeof why, bytes);
        app().release(token);
        if (!ok) {
            memset(auth, 0, sizeof auth);
            return failNote(c, what, "io", "%s", why);
        }
    }

    // the request
    fs::Result r;
    long fileBytes = fs::size(sys(), path, r);
    png::FileImage *fi = new (std::nothrow) png::FileImage;
    png::Out *png = new (std::nothrow) png::Out;
    Body *body = new (std::nothrow) Body;
    char *headBuf = static_cast<char *>(malloc(256));
    size_t tailCap = 0;
    char *tailBuf = nullptr;   // sized once the prompt is known
    char *textBuf = static_cast<char *>(malloc(TEXT_MAX));
    Reply *rp = new (std::nothrow) Reply;
    auto cleanup = [&] {
        memset(auth, 0, sizeof auth);
        delete fi;
        delete png;
        delete body;
        free(headBuf);
        free(tailBuf);
        free(textBuf);
        delete rp;
    };
    if (!fi || !png || !body || !headBuf || !textBuf || !rp) {
        cleanup();
        return failNote(c, what, "memory", "not enough memory for the request");
    }
    if (fileBytes < 0 || !fi->open(readCard, (void *)path, (uint32_t)fileBytes, why, sizeof why)) {
        cleanup();
        return failNote(c, what, "io", "%s", fileBytes < 0 ? r.why : why);
    }
    int scale = fi->palette ? SCALE : 1;   // an RGB frame (over 256 colours) stays 1x: 2x would be 389 KB
    if (!fi->begin(scale) || !png->begin(fi->outW(), fi->outH(), fi->palette, fi->pal, fi->n, png::FileImage::row, fi)) {
        cleanup();
        return failNote(c, what, "memory", "not enough memory for the picture's rows");
    }
    // the prompt, the question, the JSON around them
    char scaled[32] = "";
    if (scale > 1) snprintf(scaled, sizeof scaled, "，图放大了 %d 倍", scale);
    char *prompt = textBuf;   // the reply's buffer is not used yet
    int pl = snprintf(prompt, TEXT_MAX, PROMPT, scaled, label);
    if (*q) pl += snprintf(prompt + pl, TEXT_MAX - pl, "\n然后回答这个问题：%s", q);
    if (pl >= TEXT_MAX) {
        cleanup();
        return failNote(c, what, "too-long", "the question is too long");
    }
    tailCap = 48 + (size_t)jsonInside(prompt, nullptr, 0);
    tailBuf = static_cast<char *>(malloc(tailCap));
    if (!tailBuf) {
        cleanup();
        return failNote(c, what, "memory", "not enough memory for the request");
    }
    int tl = snprintf(tailBuf, tailCap, "\"}},{\"type\":\"text\",\"text\":\"");
    int k = jsonInside(prompt, tailBuf + tl, (int)tailCap - tl - 16);
    if (k < 0) {
        cleanup();
        return failNote(c, what, "too-long", "the question is too long");
    }
    tl += k;
    tl += snprintf(tailBuf + tl, tailCap - tl, "\"}]}]}");
    int hl = snprintf(headBuf, 256,
                      "{\"model\":\"%s\",\"max_tokens\":%d,\"enable_thinking\":false,\"messages\":[{\"role\":\"user\",\"content\":"
                      "[{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/png;base64,",
                      sv.vision, MAX_TOKENS);
    body->head = headBuf, body->headLen = (size_t)hl, body->tail = tailBuf, body->tailLen = (size_t)tl, body->png = png;
    rp->text = textBuf, rp->cap = TEXT_MAX, rp->text[0] = 0;

    countOne();   // what went on its way counts
    net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}};
    net::Request rq;
    rq.method = "POST";
    rq.url = sv.url;
    rq.headers = h;
    rq.nheaders = 2;
    rq.body = body;
    rq.timeoutMs = 90000;   // not streamed: the whole description is written before the first byte
    rq.attempts = 2;
    int heap0 = hal::freeHeap();
    net::Result res = net::fetch(rq, *rp);
    memset(auth, 0, sizeof auth);
    uint32_t ms = hal::ms() - t0;
    uint32_t pngBytes = png->size(), sent = (uint32_t)body->length();
    saveUsage();
    int used;
    {
        os::Lock g(useM);
        used = countToday;
    }
    logs::put(res.ok() ? logs::OUT : logs::ERR, "look %s: %s status=%d png=%u sent=%u text=%u tokens=%d+%d ms=%u heap=%d->%d%s%s", what,
              net::errName(res.err), res.status, (unsigned)pngBytes, (unsigned)sent, (unsigned)rp->total, rp->inTok, rp->outTok,
              (unsigned)ms, heap0, res.heapMin, rp->err[0] ? " " : "", rp->err);
    Res out;
    if (body->failed) {
        remember(what, "io", pngBytes, sent, ms);
        out = c.fail("io", "the picture could not be read back from %s", path);
    } else if (!res.ok()) {
        const char *kind = res.err == net::Err::Http ? "http" : net::errName(res.err);
        remember(what, kind, pngBytes, sent, ms);
        out = c.fail(kind, "%s %d %s", sv.name, res.status, rp->err[0] ? rp->err : res.why);
    } else if (!rp->n) {
        remember(what, "empty", pngBytes, sent, ms);
        out = c.fail("empty", "the model said nothing about the picture%s%s", rp->finish[0] ? ": finish_reason=" : "", rp->finish);
    } else {
        remember(what, "ok", pngBytes, sent, ms);
        emit(c, what, *rp);
        if (c.id.who == fs::Who::Agent) {   // her step, for the person (D101): what she saw
            char shown[SHOWN_MAX];
            text::shown(shown, sizeof shown, rp->text);
            transcript::Field f[] = {{shown, -1}, {what, -1}, {q, -1}};
            transcript::add(transcript::LOOK, f, 3);
        }
        out = c.ok("look %s %dx%d %s png=%u sent=%u tokens=%d+%d ms=%u today=%d%s", what, fi->outW(), fi->outH(),
                   fi->palette ? "palette" : "rgb", (unsigned)pngBytes, (unsigned)sent, rp->inTok, rp->outTok, (unsigned)ms, used,
                   rp->cut ? " cut" : "");
    }
    cleanup();
    return out;
}

const cmd::Arg A_LOOK[] = {{"question", cmd::Kind::Text, true, "要她特别看的问题；以 test 开头时看最近一次测试运行的最后一帧"}};

const cmd::Cmd CMDS[] = {
    {"look", A_LOOK, 1, cmd::HUMAN | cmd::AGENT, cmd::Cat::Ui, cmd::F_FEIYU | cmd::F_LOOK, "把画面发给能看图的模型，听它说看到了什么",
     "模型只读文字，/sys/screen 是字符格；look 把屏幕上的一帧编成图片发给通义千问的视觉模型（密钥 qwen.key），"
     "它用中文说：画了什么、布局、颜色、文字看不看得清、哪里不对或没做完，再回答你的问题。"
     "look [问题] 看现在的屏幕；look test [问题] 看最近一次测试运行（run <卡带> --ticks N）的最后一帧，测试结束时它已存下。"
     "画面先存到卡上 /tmp/look/screen.png、test.png（240×135；屏幕停住约一帧的时间），再放大 2 倍边编码边发送。"
     "输出 LOOK <screen|test>，然后每行 | <文字>，太长的在末尾标 …(+N)；最后 OK look … png=<图片字节> sent=<请求字节> "
     "tokens=<输入>+<输出> today=<今天第几次>。不限次数，次数记在 /agent/look.log。"
     "错误：ERR no-key、ERR no-wifi、ERR no-frame（还没有测试运行，或它没画出一帧）、ERR http 等。",
     "look\nlook 主角在哪里？文字看得清吗？\nlook test 平台和背景分得清吗？", doLook},
};

}  // namespace

void registerCommands() { cmd::addTable(CMDS, sizeof CMDS / sizeof CMDS[0]); }

void begin() {
    app().bus.subscribe(evBit(Ev::CardState), onEvent, nullptr);
    if (card::state() == card::State::Mounted) tasks::storage(loadJob, "");
}

void keepTest(const char *cart, uint32_t ticks, bool frame) {
    {
        os::Lock g(testM);
        snprintf(test.cart, sizeof test.cart, "%s", cart);
        test.ticks = ticks;
        test.why[0] = 0;
    }
    if (!frame) {
        test.st = (uint8_t)TestSt::NoFrame;
        return;
    }
    uint32_t token = app().hold(HOLD_MS, false);   // the test's frame as it is: the pages would paint over it
    char arg[16];
    snprintf(arg, sizeof arg, "%u", (unsigned)token);
    test.st = (uint8_t)TestSt::Writing;
    if (!tasks::storage(testJob, arg)) {
        app().release(token);
        os::Lock g(testM);
        snprintf(test.why, sizeof test.why, "the storage task's queue was full");
        test.st = (uint8_t)TestSt::Failed;
    }
}

int statusLine(char *out, int cap) {
    os::Lock g(useM);
    return snprintf(out, cap, "look today=%d last=%s %s png=%u sent=%u ms=%u", countToday, lastWhat, lastRes, (unsigned)lastPng,
                    (unsigned)lastSent, (unsigned)lastMs);
}

}  // namespace fy::look
