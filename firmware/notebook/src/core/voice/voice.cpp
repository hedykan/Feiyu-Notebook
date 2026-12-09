#include "../text/text.h"
#include "voice.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../app/app.h"
#include "../cmd/cmd.h"
#include "../console/console.h"
#include "../ui/textbox.h"
#include "../limits.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../mem/mem.h"
#include "../net/json.h"
#include "../net/net.h"
#include "../task/front.h"
#include "../task/tasks.h"

namespace fy::voice {

namespace {

std::atomic<uint8_t> st{0};
std::atomic<bool> active{false};   // a job is queued or running
std::atomic<bool> heldNow{false};
std::atomic<uint32_t> recMs{0};
std::atomic<int> lvl{0};
char noteText[64] = "";
std::atomic<uint32_t> noteMs{0};

fs::Id sysId() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

void setNote(const char *s) {
    snprintf(noteText, sizeof noteText, "%s", s);
    noteMs = hal::ms() | 1;
}

// ---------------------------------------------------------------- recording

constexpr int HALF = 2048;   // samples in each half of the ping-pong: 128 ms, 4 KB
constexpr int WARMUP = 1024; // the codec settles: the first 64 ms are dropped
constexpr int FADE = 64;     // the first samples kept fade in (no click)

struct Recorded {
    uint32_t ms = 0, bytes = 0;
    int peak = 0;
};

bool waitFilled(int below, uint32_t ms) {
    uint32_t t0 = hal::ms();
    while (hal::micBusy() >= below)
        if (hal::ms() - t0 > ms) return false;
        else os::sleepMs(2);
    return true;
}

// feiyu task: until released (untilReleased) or maxMs
bool record(bool untilReleased, uint32_t maxMs, Recorded &out, char *why, int cap) {
    Arena &ar = mem::arena(mem::VOICE);
    auto *buf = static_cast<int16_t *>(ar.alloc(HALF * 2 * sizeof(int16_t)));
    if (!buf) {
        snprintf(why, cap, "no room for the recording (the agent block is in use)");
        return false;
    }
    mem::report(mem::VOICE, HALF * 2 * sizeof(int16_t));
    bool ok = true;
    fs::Result r = fs::write(sysId(), PCM, "", 0);
    if (!r.ok()) ok = false, snprintf(why, cap, "%s: %s", PCM, r.why);
    if (ok && !hal::micBegin(RATE)) ok = false, snprintf(why, cap, "the microphone did not start");
    if (ok && (!hal::micQueue(buf, WARMUP) || !waitFilled(1, 1000))) ok = false, snprintf(why, cap, "the microphone gave nothing (warm-up)");
    int16_t *half[2] = {buf, buf + HALF};
    if (ok) hal::micQueue(half[0], HALF), hal::micQueue(half[1], HALF);
    uint32_t samples = 0, maxSamples = maxMs * (RATE / 1000);
    int cur = 0;
    st = (uint8_t)State::Recording;
    while (ok) {
        if (!waitFilled(2, 1000)) {   // two queued: the first is still filling
            ok = false;
            snprintf(why, cap, "the microphone gave nothing for 1 s");
            break;
        }
        int16_t *h = half[cur];
        if (!samples)
            for (int i = 0; i < FADE; ++i) h[i] = (int16_t)((int32_t)h[i] * i / FADE);
        int pk = 0;
        for (int i = 0; i < HALF; ++i) pk = abs(h[i]) > pk ? abs(h[i]) : pk;
        if (pk > out.peak) out.peak = pk;
        lvl = pk < 400 ? 0 : (int)fminf(5, log2f(pk / 400.0f) + 1);
        r = fs::append(sysId(), PCM, reinterpret_cast<const char *>(h), HALF * sizeof(int16_t));
        if (!r.ok()) {
            ok = false;
            snprintf(why, cap, "%s: %s", PCM, r.why);
            break;
        }
        samples += HALF;
        recMs = samples * 1000 / RATE;
        if (samples >= maxSamples || (untilReleased && !heldNow)) break;
        hal::micQueue(h, HALF);   // fills after the other half
        cur ^= 1;
    }
    hal::micEnd();
    ar.free(buf);
    mem::report(mem::VOICE, 0);
    lvl = 0;
    out.ms = samples * 1000 / RATE;
    out.bytes = samples * sizeof(int16_t);
    return ok;
}

// ---------------------------------------------------------------- recognition

#define CONTEXT                                                                                                 \
    "这是掌上游戏机的语音输入：用户在对游戏助手肥鱼说话，多半和做游戏、改卡带有关，可能出现这些词：肥鱼、卡带、" \
    "精灵、地图、像素、关卡、Lua、篮子、金币、雾岛。请只转写实际听到的内容，不要回答。"
const char URL[] = "https://dashscope.aliyuncs.com/api/v1/services/aigc/multimodal-generation/generation";
const char PREFIX[] =
    "{\"model\":\"qwen3-asr-flash\",\"input\":{\"messages\":[{\"role\":\"system\",\"content\":[{\"text\":\"" CONTEXT
    "\"}]},{\"role\":\"user\",\"content\":[{\"audio\":\"data:audio/wav;base64,";
const char SUFFIX[] = "\"}]}]},\"parameters\":{\"asr_options\":{\"language\":\"zh\",\"enable_itn\":true}}}";
constexpr int IN = 768, OUT = 1024, REPLY = 3072;   // IN is a multiple of 3: base64 of whole pieces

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

// the request body: the JSON around the audio, the audio as base64 read from the card as it goes
class AudioBody : public net::Body {
public:
    AudioBody(const char *path, uint32_t size, bool wav, uint8_t *in, char *out) : path_(path), size_(size), wav_(wav), in_(in), out_(out) {}
    size_t length() override { return strlen(PREFIX) + (total() + 2) / 3 * 4 + strlen(SUFFIX); }
    bool write(net::Conn &c) override {
        if (!c.write(PREFIX, strlen(PREFIX))) return false;
        uint8_t hdr[44];
        wavHeader(hdr, size_);
        for (uint32_t at = 0, end = total(); at < end;) {
            int n = 0;
            while (n < IN && at < end) {
                if (!wav_ && at < 44) {
                    in_[n++] = hdr[at++];
                    continue;
                }
                int want = (int)(end - at < (uint32_t)(IN - n) ? end - at : (uint32_t)(IN - n));
                fs::Result r;
                int k = fs::readAt(sysId(), path_, wav_ ? at : at - 44, reinterpret_cast<char *>(in_) + n, want, r);
                if (k <= 0) return false;
                n += k, at += (uint32_t)k;
            }
            if (!c.write(out_, (size_t)b64(in_, n, out_))) return false;
        }
        return c.write(SUFFIX, strlen(SUFFIX));
    }

private:
    const char *path_;
    uint32_t size_;
    bool wav_;
    uint8_t *in_;
    char *out_;
    uint32_t total() const { return size_ + (wav_ ? 0 : 44); }
};

struct Collect : net::Sink {
    char *b;
    int cap, n = 0;
    uint32_t total = 0;   // the reply's bytes; over cap - 1 it is not read (D125 A13: cut, then "nothing heard")
    Collect(char *buf, int c) : b(buf), cap(c) {}
    bool data(const char *p, size_t k) override {
        total += (uint32_t)k;
        for (size_t i = 0; i < k && n < cap - 1; ++i) b[n++] = p[i];
        return true;
    }
    void reset() override { n = 0, total = 0; }
};

struct Found {
    char *text;
    int cap;
    char msg[96] = "";
    size_t len = 0;   // what was heard, in bytes (it is not kept when it does not fit)
};

void visit(void *ctx, const char *path, char kind, const char *v, size_t n) {
    Found &f = *static_cast<Found *>(ctx);
    if (kind != 's') return;
    if (!strcmp(path, "output.choices.0.message.content.0.text")) f.len = n, text::copyN(f.text, (size_t)f.cap, v, n);
    else if (!strcmp(path, "message")) snprintf(f.msg, sizeof f.msg, "%.*s", (int)n, v);
}

// feiyu task: the text of a recording (raw 16 kHz PCM, or a WAV file as it is)
bool transcribe(const char *path, char *text, int cap, char *why, int whyCap) {
    text[0] = 0;
    fs::Result r;
    long size = fs::size(sysId(), path, r);
    if (size <= 0) {
        snprintf(why, whyCap, "%s: %s", path, size < 0 ? r.why : "empty");
        return false;
    }
    char head[4] = {0};
    fs::readAt(sysId(), path, 0, head, 4, r);
    bool wav = !memcmp(head, "RIFF", 4);
    char auth[limits::SECRET + 8];   // "Bearer " and a key
    memcpy(auth, "Bearer ", 7);
    int kl = fs::secret("qwen.key", auth + 7, (int)sizeof auth - 7);
    if (kl <= 0) {
        snprintf(why, whyCap, "no key for speech recognition (secret qwen.key)");
        return false;
    }
    if (!net::up(20000, why, whyCap)) {   // as the mascot and pix do: speech said first after boot found no Wi-Fi
        memset(auth, 0, sizeof auth);
        return false;
    }
    Arena &ar = mem::arena(mem::VOICE);
    char *blk = static_cast<char *>(ar.alloc(IN + OUT + REPLY));
    if (!blk) {
        memset(auth, 0, sizeof auth);
        snprintf(why, whyCap, "no room for the request (the agent block is in use)");
        return false;
    }
    mem::report(mem::VOICE, IN + OUT + REPLY);
    AudioBody body(path, (uint32_t)size, wav, reinterpret_cast<uint8_t *>(blk), blk + IN);
    Collect sink(blk + IN + OUT, REPLY);
    net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}};
    net::Request rq;
    rq.method = "POST";
    rq.url = URL;
    rq.headers = h;
    rq.nheaders = 2;
    rq.body = &body;
    rq.timeoutMs = 30000;
    rq.attempts = 2;
    uint32_t t0 = hal::ms();
    net::Result res = net::fetch(rq, sink);
    memset(auth, 0, sizeof auth);
    Found f{text, cap};
    sink.b[sink.n] = 0;
    bool whole = sink.total < (uint32_t)REPLY;
    if (whole) json::walk(sink.b, (size_t)sink.n, visit, &f);
    ar.free(blk);
    mem::report(mem::VOICE, 0);
    char l[160];
    snprintf(l, sizeof l, "VOICE request %s status=%d sent=%u ms=%u", net::errName(res.err), res.status, (unsigned)body.length(),
             (unsigned)(hal::ms() - t0));
    consoleWrite(l);
    if (!res.ok()) {
        snprintf(why, whyCap, "speech recognition: %s %d %.60s", net::errName(res.err), res.status, f.msg[0] ? f.msg : res.why);
        text[0] = 0;
        return false;
    }
    if (!whole) {
        snprintf(why, whyCap, "the recogniser's reply is %u bytes, more than the %d read", (unsigned)sink.total, REPLY - 1);
        return false;
    }
    if (f.len >= (size_t)cap) {
        snprintf(why, whyCap, "too long: what was said is %u bytes, at most %d", (unsigned)f.len, cap - 1);
        text[0] = 0;
        return false;
    }
    // with (almost) nothing said the recogniser can hand back its context: that was not said
    if (!text[0] || strstr(text, "掌上游戏机的语音输入")) {
        snprintf(why, whyCap, "nothing was heard");
        text[0] = 0;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- the flow

bool deliver(void *ctx) {   // front task: into the ask sheet
    App &a = app();
    if (strcmp(a.route(), ROUTE_ASK)) a.navigate(ROUTE_ASK);   // first: opening the sheet takes what was heard before as seen
    snprintf(a.heard, sizeof a.heard, "%s", static_cast<const char *>(ctx));
    a.heardSeq++;
    a.invalidate();
    return true;
}

void finish(const char *text, const char *why, const char *forPeople) {
    st = (uint8_t)State::Idle;
    char l[320];
    if (text) {
        snprintf(l, sizeof l, "VOICE heard %s", text);
        consoleWrite(l);
        noteText[0] = 0;
        static char copy[TextBox::ROOM + 1];
        text::copy(copy, sizeof copy, text);   // transcribe kept it to this
        front::callCtx(deliver, copy, 2000);
    } else {
        snprintf(l, sizeof l, "VOICE failed %s", why);
        consoleWrite(l);
        logs::put(logs::ERR, "voice: %s", why);
        setNote(forPeople);
    }
    active = false;
    front::callCtx([](void *) { app().invalidate(); return true; }, nullptr, 500);
}

// "h" (while held), "r <ms>" (for so long), "i <path>" (a file instead of the mic)
void job(const char *arg) {
    char why[160] = "";
    bool full = false;
    const char *path = PCM;
    if (arg[0] == 'i') path = arg + 2;
    else {
        Recorded rec;
        bool held = arg[0] == 'h';
        uint32_t ms = held ? MAX_MS : (uint32_t)atoi(arg + 2);
        if (ms > MAX_MS) ms = MAX_MS;
        if (!record(held, ms, rec, why, sizeof why)) return finish(nullptr, why, "录音失败");
        char l[96];
        snprintf(l, sizeof l, "VOICE recorded ms=%u bytes=%u peak=%d", (unsigned)rec.ms, (unsigned)rec.bytes, rec.peak);
        consoleWrite(l);
        if (rec.ms < MIN_MS) return finish(nullptr, "too short", "录音太短：按住 Tab 说话");
        full = held && rec.ms + 100 >= MAX_MS;   // held to the limit: what came after was not recorded
    }
    st = (uint8_t)State::Hearing;
    front::callCtx([](void *) { app().invalidate(); return true; }, nullptr, 500);
    char text[TextBox::ROOM + 1];   // what was said goes into the ask box whole, or not at all
    if (!transcribe(path, text, sizeof text, why, sizeof why))
        return finish(nullptr, why,
                      strstr(why, "no key")     ? "缺语音识别的密钥 qwen.key"
                      : strstr(why, "nothing")  ? "没听清，再说一次"
                      : strstr(why, "too long") ? "说的话太长，分两次说"
                                                : "语音识别失败");
    finish(text, nullptr, nullptr);
    if (full) {   // said (D125 R6): the words after 30 s are not in it
        char l[80];
        snprintf(l, sizeof l, "VOICE recording stopped at the %u s limit", (unsigned)(MAX_MS / 1000));
        consoleWrite(l);
        setNote("录音到 30 秒上限，后面的没录到");
    }
}

bool queue(const char *arg) {
    bool expected = false;
    if (!active.compare_exchange_strong(expected, true)) return false;
    recMs = 0;
    if (!tasks::feiyu(job, arg)) {
        active = false;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- commands

using cmd::Arg;
using cmd::Call;
using cmd::Cat;
using cmd::Kind;
using cmd::Res;

Res doVoice(Call &c) {
    const char *op = c.arg(0);
    char a[tasks::JOB_ARG];
    if (!strcmp(op, "status")) {
        static const char *const N[] = {"idle", "recording", "hearing"};
        return c.ok("voice state=%s ms=%u level=%d note=%s", N[st.load()], (unsigned)recMs.load(), lvl.load(), noteText[0] ? noteText : "-");
    }
    bool fit = true;
    if (!strcmp(op, "record")) fit = text::format(a, sizeof a, "r %d", c.num(1, 3000));
    else if (!strcmp(op, "inject") && c.has(1)) fit = text::format(a, sizeof a, "i %s", c.arg(1));
    else return c.fail("usage", "voice record [ms] | voice inject <file> | voice status");
    if (!fit) return c.fail("too-long", "the path is too long: a job takes at most %d bytes", tasks::JOB_ARG - 1);
    if (!queue(a)) return c.fail("busy", "voice is already recording or hearing");
    return c.ok("queued");
}

const Arg A_VOICE[] = {{"op", Kind::Word, false, "record、inject 或 status"},
                       {"arg", Kind::Word, true, "record：录多少毫秒（缺省 3000，最长 30000）；inject：卡上的录音文件（WAV，或 16 kHz 单声道 16 位的裸 PCM）"}};

const cmd::Cmd CMDS[] = {
    {"voice", A_VOICE, 2, cmd::HUMAN, Cat::System, 0, "语音输入：录音并识别，文字进问肥鱼的输入框",
     "平时按住 Tab 说话、松开识别；这条命令给测试用。voice record 从麦克风录一段（16 kHz，边录边写 /agent/voice.pcm），"
     "voice inject 用卡上已有的录音代替麦克风；都排到肥鱼任务上，立刻回 OK queued。之后打印 VOICE recorded ms=… bytes=… peak=…"
     "（inject 没有这行）、VOICE request <结果> status=…，最后 VOICE heard <文字>（同时打开问肥鱼、填进输入框）或 VOICE failed <原因>。"
     "识别用 qwen3-asr-flash，密钥 qwen.key。voice status 输出 OK voice state=idle|recording|hearing ms=… level=… note=…。",
     "voice record 3000\nvoice inject /tmp/basket.wav\nvoice status", doVoice},
};

}  // namespace

State state() { return (State)st.load(); }
uint32_t recordedMs() { return recMs; }
int level() { return lvl; }
const char *note() { return noteText; }
uint32_t noteAt() { return noteMs; }
void setHeld(bool held) { heldNow = held; }
bool start() {
    if (mem::away(mem::VOICE)) {   // a game is played on the agent block (D98)
        setNote("游戏借用了内存，退出游戏后再说");
        return false;
    }
    heldNow = true;
    return queue("h");
}

void registerCommands() { cmd::addTable(CMDS, sizeof CMDS / sizeof CMDS[0]); }

}  // namespace fy::voice
