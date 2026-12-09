#include "../text/text.h"
#include "agent.h"
#include "../limits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>
#include <string>

#include "../app/app.h"
#include "../bus.h"
#include "../cmd/cmd.h"
#include "transcript.h"
#include "../console/console.h"
#include "../fs/config.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../mem/mem.h"
#include "../net/json.h"
#include "../net/net.h"
#include "../net/services.h"
#include "../task/front.h"
#include "../task/tasks.h"
#include "../ui/i18n.h"
#include "sse.h"

namespace fy::agent {

namespace {

// ---------------------------------------------------------------- what the model is told

// D125 §4.1: who she is, her tools, one way of working, where knowledge is, how to answer. What
// used to be here (the five stages in full, trigger words, the map rule, command lists, numbers, test
// recipes) is kept by mechanisms (the file tree's policies, the task's pace, ask) or in the manuals.
const char PROMPT[] =
    "你是肥鱼，M5Stack Cardputer 小游戏机（240×135 的屏、键盘，不是电脑）上的助手，和用户一起做、改卡带（Lua 小游戏）。\n"
    "你有五个工具：read（读文件，from/count 按行分页）、write（整份写入）、edit（把文件里唯一出现的 old 换成 new）、"
    "sh（执行一条设备命令；有哪些命令用 help 查，某个命令怎么用 help <命令>）、ask（停下问用户）。"
    "调用时在 why 里写一句话（30 字以内）说这一步做什么、为什么：人在屏幕上一步步看着你干活。\n"
    "做任何事都走同一个循环：\n"
    "1 弄清目标：看消息开头的 [任务状态]（来自 /agent/task.md 开头的「卡带：」「阶段：」「自主：」三行，开始一个任务时先写好）"
    "和卡带的 design.md；不清楚就用 ask 问。\n"
    "2 看现状：check、grep、read 需要的那一段，不要整份读大文件。\n"
    "3 写计划：写进 /agent/task.md：改哪些文件、要哪些资源、放在哪（精灵的位置用 slots 找）。\n"
    "4 动手：改代码、画图、改地图。\n"
    "5 验证：run <卡带> --ticks <拍数> --assert \"<式子>\"、check <卡带>；不过就回到 4。\n"
    "6 记录与汇报：更新 task.md 和 design.md；没做过的事不要说做了。\n"
    "什么时候停下汇报由自主程度决定，设备会让你停；要用户决定、回答或看结果时用 ask。用户要换节奏，就改 task.md 的「自主：」那一行。\n"
    "不知道怎么做先读说明书：/docs/README.md（命令索引与文件树）、/docs/develop.md（做游戏的流程与参考）、/docs/cart.md（卡带格式）。\n"
    "每条消息开头的 [page=… base=… at=…] 是提问时所在的页面和用户正看着的地方（工作台里是位置，首页和卡带页是选中的卡带名）；没说哪张卡带时就是 at 里的那张；收到「[用户插话]」时按这句话调整接下来的做法。\n"
    "给人看的回复：简短，一般一两句，最多约 250 字；跟随用户的语言，不用 markdown，也不用 ✅ 之类的符号。";


// She asks the person (D125 S1): the ask tool ends the round with her question, shown on the chat
// page as a question to them; their answer is the next message. (Before: she wrote a magic line into
// task.md, and the device took the tools away; device trials ran on for hundreds of calls without it.)
char askText[400];
bool personAsked = false;
// A command's result is for the person to look at first (Out::review, D125 S1: pix style's anchors):
// the next request goes without tools and she reports in words.
const char REVIEW_NOTE[] =
    "[系统] 刚才的结果要用户先看（对话页里已经给他看了）：现在不能调用任何工具。用文字（200 字以内）说明这是什么、"
    "请他看什么，问他行不行；他说可以，下一轮再接着做。";
bool reviewAsked = false;

// The task's state (D125 S2): the head of /agent/task.md, "卡带：" "阶段：" "自主：" lines, given with
// every question; how often she stops comes from 自主 (the pace), kept by the device.
struct TaskState {
    char cart[24] = "", stage[32] = "";
    Pace pace = Pace::Result;   // 每个成果停: the default
    bool found = false;
};
}  // namespace
const char *paceName(Pace p) { return p == Pace::Step ? "每步都停" : p == Pace::All ? "一口气做完" : "每个成果停"; }
namespace {
volatile Pace knownPace = Pace::Result;   // as last read from task.md or set by the person
const char PACE_STEP_NOTE[] =
    "[系统] 自主程度是「每步都停」：这一步做完了，现在不能调用任何工具。用文字告诉用户这一步做了什么、下一步打算做什么"
    "（150 字以内），问他要不要接着做。";
const char PACE_RESULT_NOTE[] =
    "[系统] 自主程度是「每个成果停」：改动已经测试通过，现在不能调用任何工具。用文字告诉用户做成了什么、请他看哪里、"
    "下一步打算（250 字以内），问他要不要接着做。";
bool testPassed = false;   // this round: a test run passed (watchErrors)

// She stops and asks (D102): after STEP budget rounds of one question (Settings > 每轮最多步数), or when
// the same error comes back STUCK_REPEATS times in a row. The next request goes without tools and
// with the note below: her last words say where she is and what she needs, and the question ends.
// (7.6 on the device: 739 to 1508 rounds a try, hundreds of them on one Lua error.)
const char STEP_NOTE[] =
    "[系统] 这一轮已经做了 %d 步，到了每轮的上限：现在不能调用任何工具。用文字告诉用户（250 字以内）："
    "做到哪了、还差什么、遇到的问题、接下来打算怎么做、需要他决定或帮忙的地方；最后问他要不要继续。";
const char STUCK_NOTE[] =
    "[系统] 同一个错误已经连续出现 %d 次：「%s」。先别再试了，现在不能调用任何工具。用文字告诉用户（250 字以内）："
    "哪里出错、你试过哪些办法、你怀疑的原因、需要他看什么或决定什么，然后问他，和他一起解决。";
// A round of only looking (read, ls, grep, help, check ...) is not one of the round's steps (D106:
// the first 30 went on reading the manuals); still, at most LOOK_FACTOR x the budget rounds in all.
constexpr int LOOK_FACTOR = 3;
// Before she stops and reports, the cartridge she changed has to start (D106: 7.6 ended on a broken
// cartridge): when a 30-tick test run fails she gets REPAIR_STEPS more to mend it or put the backup back.
constexpr int REPAIR_STEPS = 5;
const char REPAIR_NOTE[] =
    "[系统] 这一轮的步数快用完了，但卡带 %s 现在跑不起来（%s）。再给你 %d 步：先让它能跑——修好，或者从 /agent/backup/ "
    "恢复上一个能跑的版本——然后停下汇报。不要开始新的改动。";
bool repairGiven = false;
char changedCart[24] = "";   // the cartridge changed in this question (kept after it is tested)
char outlineFor[24] = "";    // the cartridge whose outline went with a result this question (D127)

// the cartridge's outline after a result, the first time she changes it in a question (D127): what
// the game is to be stays in front of her without her reading it; bytes added
size_t addOutline(char *out, size_t cap, const char *cart) {
    char path[fs::PATH_LEN];
    snprintf(path, sizeof path, "/carts/%s/outline.md", cart);
    struct Into : fs::Sink {
        char *p;
        size_t cap, n = 0;
        bool full = false;
        void put(const char *s, size_t k, bool eol) override {
            if (full || n + k + 2 > cap) return void(full = true);
            memcpy(p + n, s, k), n += k;
            if (eol) p[n++] = '\n';
        }
    } into;
    int h = snprintf(out, cap, "\n[大纲 %s（这一轮第一次改这张卡带，给你看一次）]\n", path);
    if (h < 0 || (size_t)h >= cap) return 0;
    into.p = out + h, into.cap = cap - (size_t)h;
    fs::Result r = fs::read(fs::Id{fs::Who::System, nullptr}, path, 1, 1 << 30, into);
    if (!r.ok()) return 0;   // no outline: nothing to give
    if (into.full) return (size_t)snprintf(out, cap, "\n[大纲 %s 放不下这里：read 它]", path);
    out[h + into.n] = 0;
    return (size_t)h + into.n;
}

char stopText[480];
const char *stopNote = nullptr;   // set: the next request goes without tools, this told last
bool helpReply = false;           // her reply is the stop's report: the chat shows it as a question to the person
char lastErr[120];
int errRepeats = 0;

}  // namespace
int stepBudget() {   // 0: none
    char v[8];
    config::get("steps", v, sizeof v);
    return !strcmp(v, "off") ? 0 : atoi(v) > 0 ? atoi(v) : 30;
}
namespace {

bool statusOf(const char *r, size_t n, char *out, int cap);   // below

// a tool's result: the same error again (digits aside: line numbers move as she edits) counts toward
// a stop; a test that passes starts over
void watchErrors(const char *result, size_t n) {
    char status[160];
    bool ok = statusOf(result, n, status, sizeof status);
    if (ok) {
        if (!strncmp(status, "OK test", 7)) errRepeats = 0, lastErr[0] = 0, testPassed = true;
        return;
    }
    char norm[120];
    int k = 0;
    for (const char *p = status; *p && k < (int)sizeof norm - 1; ++p)
        if (*p < '0' || *p > '9') norm[k++] = *p;
    norm[k] = 0;
    if (!strcmp(norm, lastErr)) errRepeats++;
    else snprintf(lastErr, sizeof lastErr, "%s", norm), errRepeats = 1;
    if (errRepeats >= STUCK_REPEATS && !stopNote) {
        snprintf(stopText, sizeof stopText, STUCK_NOTE, errRepeats, status);
        stopNote = stopText;
    }
}

// the window compacted (WINDOW_COMPACT): what the model is asked for, last in the conversation
const char SUMMARY[] =
    "请把上面的对话写成一份进度摘要，接下来的工作只能看到这份摘要和 /agent/task.md。"
    "包括：用户要的是什么；已经做完的（改了哪些文件、建了哪些卡带、用过的命令和结果）；"
    "读过的大文件的结构（关键函数、表、变量在第几行），下次直接按行号读，不要重读整份；"
    "任务的卡带、阶段和自主程度在 /agent/task.md 开头，不用写进摘要；"
    "发现的问题和已知的坑；接下来要做的几步。只写事实，不寒暄，不超过 800 字。";

const char TOOLS[] =
    "[{\"type\":\"function\",\"function\":{\"name\":\"read\",\"description\":\"Read a text file of the file tree. "
    "Lines from `from` (1-based, default 1), `count` lines (default 200); the end says how to continue.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"why\":{\"type\":\"string\",\"description\":\"这一步做什么、为什么：一句话，给看着你干活的人\"},\"path\":{\"type\":\"string\"},\"from\":{\"type\":\"integer\"},"
    "\"count\":{\"type\":\"integer\"}},\"required\":[\"why\",\"path\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"write\",\"description\":\"Write a whole file (created or replaced). Any length: the content streams to the card.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{\"why\":{\"type\":\"string\",\"description\":\"这一步做什么、为什么：一句话，给看着你干活的人\"},\"path\":{\"type\":\"string\"},\"content\":{\"type\":\"string\"}},"
    "\"required\":[\"why\",\"path\",\"content\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"edit\",\"description\":\"Replace the text `old`, which must occur exactly "
    "once in the file, with `new`.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"why\":{\"type\":\"string\",\"description\":\"这一步做什么、为什么：一句话，给看着你干活的人\"},\"path\":{\"type\":\"string\"},"
    "\"old\":{\"type\":\"string\"},\"new\":{\"type\":\"string\"}},\"required\":[\"why\",\"path\",\"old\",\"new\"]}}},"
    "{\"type\":\"function\",\"function\":{\"name\":\"sh\",\"description\":\"Run one command line of the device's command "
    "table (help lists them) and return its output; the last line is OK or ERR.\",\"parameters\":{\"type\":\"object\","
    "\"properties\":{\"why\":{\"type\":\"string\",\"description\":\"这一步做什么、为什么：一句话，给看着你干活的人\"},\"command\":{\"type\":\"string\"}},\"required\":[\"why\",\"command\"]}}}";
// the fifth (setTools): she stops and asks the person
const char TOOL_ASK[] =
    ",{\"type\":\"function\",\"function\":{\"name\":\"ask\",\"description\":\"Stop and ask the person: the question shows on "
    "the chat page as one to them and this round ends; their answer comes as the next message.\",\"parameters\":{\"type\":"
    "\"object\",\"properties\":{\"question\":{\"type\":\"string\",\"description\":\"给用户的话：做成了什么、要他决定或看什么（250 字以内）\"}},"
    "\"required\":[\"question\"]}}}";

// what the firmware using the agent sets (setPrompt, setContext, setTools)
const char *prompt = PROMPT;
bool (*contextFn)(char *out, int cap) = nullptr;
bool askTool = true;

using net::Service;   // the services table is shared with the cartridges' net.chat (core/net/services.h)

// Settings > 思考模式 / 思考深度 (D93): only DeepSeek's requests think
bool thinkingOn(const Service &s) { return !strcmp(s.name, "deepseek") && config::on("thinking", false); }
const char *thinkDepth() {
    char v[8];
    config::get("thinkdepth", v, sizeof v);
    return !strcmp(v, "high") ? "high" : !strcmp(v, "max") ? "max" : "low";
}

// ---------------------------------------------------------------- state for /sys/status

std::atomic<bool> working{false}, stopping{false};
std::atomic<bool> pausedNow{false};   // she waits before her next step (D101)
// words said while she works: taken in at her next step (D101)
char said[400];
std::atomic<bool> saidWaiting{false};
uint32_t compactAt = WINDOW_COMPACT;
struct Status {
    char state[12] = "idle";
    char tool[8] = "";
    char service[12] = "";
    char last[48] = "";   // how the last question ended
    int round = 0;
    int work = 0;         // rounds that changed or ran something (a round of only looking is not one, D106)
    int heapMin = -1;     // lowest free heap during the network exchanges of the last question
    long window = 0;      // bytes of the window at the last request
    uint32_t seconds = 0, compactions = 0;   // the question under way (or the last one)
    uint32_t questions = 0, requests = 0, tools = 0;
} st;

void setState(const char *s, const char *tool = "") {
    snprintf(st.state, sizeof st.state, "%s", s);
    snprintf(st.tool, sizeof st.tool, "%s", tool);
}

fs::Id sysId() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}
fs::Id agentId() {
    fs::Id id;
    id.who = fs::Who::Agent;
    return id;
}

// ---------------------------------------------------------------- the agent block (AGENT.md 4)

constexpr size_t SEND_PIECE = 4096;   // a request body's write (RequestBody::write): mbedTLS's record

// a write's content goes to /tmp/fy-call<k> as it arrives and from there to its file (D139)
constexpr const char *SPOOL = "/tmp/fy-call";

struct Mem {
    char line[2048];
    char args[TOOL_ARGS];   // a reply's tool calls; while a request goes out, its body's pieces (SEND_PIECE)
    char text[2048];   // the reply's words (a summary can take most of it)
    char result[RESULT_MAX + 1];
    char io[512];    // bytes read from the card
    char out[512];   // bytes on their way out (to the connection, or appended to the window)
};

// ---------------------------------------------------------------- byte outputs

struct Out {
    virtual ~Out() {}
    virtual bool put(const char *p, size_t n) = 0;
    bool str(const char *s) { return put(s, strlen(s)); }
};

struct Count : Out {
    size_t n = 0;
    bool put(const char *, size_t k) override {
        n += k;
        return true;
    }
};

// buffered, flushed by the subclass
struct Buffered : Out {
    char *buf;
    size_t cap, n = 0;
    bool ok = true;
    Buffered(char *b, size_t c) : buf(b), cap(c) {}
    virtual bool flushOut(const char *p, size_t k) = 0;
    bool put(const char *p, size_t k) override {
        while (ok && k) {
            if (n == cap && !flush()) return false;
            size_t m = cap - n < k ? cap - n : k;
            memcpy(buf + n, p, m);
            n += m, p += m, k -= m;
        }
        return ok;
    }
    bool flush() {
        if (ok && n) ok = flushOut(buf, n);
        n = 0;
        return ok;
    }
};

struct ConnOut : Buffered {
    net::Conn &c;
    ConnOut(net::Conn &conn, char *b, size_t cap) : Buffered(b, cap), c(conn) {}
    bool flushOut(const char *p, size_t k) override { return c.write(p, k); }
};

struct WindowOut : Buffered {
    fs::Result r;
    WindowOut(char *b, size_t cap) : Buffered(b, cap) {}
    bool flushOut(const char *p, size_t k) override {
        r = fs::append(sysId(), WINDOW, p, k);
        return r.ok();
    }
};

// a JSON string's inside: UTF-8 passes through, quotes, backslashes and control characters escaped
// a JSON string's content; bytes that are not UTF-8 become U+FFFD: the request body must stay valid
// JSON whatever a file held (M7 device run: a PNG read into the window made every request a 400).
// A character cut at the end of s passes only when more says the next piece goes on with it (a
// file sent in pieces): a whole string cut in a character was kept in the window and made every
// request after it a 400 (11-23: a long ask cut at 320 bytes, both services refused for 10 minutes).
bool esc(Out &o, const char *s, size_t n, bool more = false) {
    size_t run = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x80) {
            size_t need = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
            size_t k = 1;
            while (need && k < need && i + k < n && ((unsigned char)s[i + k] & 0xC0) == 0x80) k++;
            if (need && (k == need || (more && i + k == n))) {   // whole, or cut where the next piece goes on
                run += k, i += k - 1;
                continue;
            }
            if (run && !o.put(s + i - run, run)) return false;
            run = 0;
            if (!o.put("\\ufffd", 6)) return false;
            if (need) i += k - 1;   // the broken character's continuation bytes go with it: one U+FFFD
            continue;
        }
        if (c >= 0x20 && c != '"' && c != '\\') {
            run++;
            continue;
        }
        if (run && !o.put(s + i - run, run)) return false;
        run = 0;
        char e[8];
        int k;
        if (c == '"') k = snprintf(e, sizeof e, "\\\"");
        else if (c == '\\') k = snprintf(e, sizeof e, "\\\\");
        else if (c == '\n') k = snprintf(e, sizeof e, "\\n");
        else if (c == '\r') k = snprintf(e, sizeof e, "\\r");
        else if (c == '\t') k = snprintf(e, sizeof e, "\\t");
        else k = snprintf(e, sizeof e, "\\u%04x", c);
        if (!o.put(e, (size_t)k)) return false;
    }
    return !run || o.put(s + n - run, run);
}
bool esc(Out &o, const char *s) { return esc(o, s, strlen(s)); }

// cut n back to a whole UTF-8 character (a cut text must stay valid for the next request)
size_t utf8Whole(const char *s, size_t n) { return text::whole(s, n); }   // one implementation (core/text, D125)

// ---------------------------------------------------------------- the request body

// a card file's bytes, in pieces through io; '\n' becomes sep (0: kept), the last byte dropped
// when it is a '\n' and sep is set; escaped as a JSON string when json
bool streamFile(Out &o, const char *path, char *io, size_t ioCap, char sep, bool json) {
    fs::Result r;
    long size = fs::size(sysId(), path, r);
    if (size < 0) return false;
    uint32_t off = 0;
    while (off < (uint32_t)size) {
        int k = fs::readAt(sysId(), path, off, io, (int)ioCap, r);
        if (k <= 0) return false;
        if (off + (uint32_t)k > (uint32_t)size) k = (int)((uint32_t)size - off);
        off += (uint32_t)k;
        if (sep) {
            if (off == (uint32_t)size && io[k - 1] == '\n') k--;
            for (int i = 0; i < k; ++i)
                if (io[i] == '\n') io[i] = sep;
        }
        if (!(json ? esc(o, io, (size_t)k, off < (uint32_t)size) : o.put(io, (size_t)k))) return false;
    }
    return true;
}

class RequestBody : public net::Body {
public:
    // summary: no tools, and the conversation ends with SUMMARY (the window compacted)
    RequestBody(const Service &s, Mem &m, bool customPrompt, bool summary = false) : s_(s), m_(m), custom_(customPrompt), summary_(summary) {}
    size_t length() override {
        Count c;
        ok_ = emit(c);
        return c.n;
    }
    // The body goes out in pieces of SEND_PIECE: each write is one TLS record, and lwIP takes a whole
    // segment's pbuf for every record however small (TCP_OVERSIZE), so 512-byte records piled ~21 KB
    // of heap up while sending (11-21: the free heap fell to 108 bytes); 4 KB records, ~5 KB. The
    // piece is m.args: it holds a reply's tool calls, never in use while a request goes out.
    bool write(net::Conn &conn) override {
        ConnOut o(conn, m_.args, SEND_PIECE);
        return ok_ && emit(o) && o.flush();
    }

private:
    const Service &s_;
    Mem &m_;
    bool custom_, summary_;
    bool ok_ = true;
    bool emit(Out &o) {
        char head[160];
        // thinking (D93, Settings): DeepSeek thinks first at the depth set; its reasoning counts in
        // max_tokens. 8192 either way (12-02, D139: 2048 cut a 9 KB write at ~5 KB on the model's side,
        // once the device took any length); only what is used is billed
        bool think = thinkingOn(s_);
        char extra[96];
        if (!strcmp(s_.name, "deepseek"))
            snprintf(extra, sizeof extra, think ? "\"thinking\":{\"type\":\"enabled\"},\"reasoning_effort\":\"%s\"," : "\"thinking\":{\"type\":\"disabled\"},",
                     thinkDepth());
        else snprintf(extra, sizeof extra, "%s", s_.extra);
        snprintf(head, sizeof head, "{\"model\":\"%s\",\"stream\":true,\"max_tokens\":%d,%s", s_.model, MAX_TOKENS, extra);
        if (!o.str(head)) return false;
        if (!summary_ && !stopNote) {   // stopping: words only
            if (!o.str("\"tools\":") || !o.str(TOOLS) || (askTool && !o.str(TOOL_ASK))) return false;
            if (!o.str("],")) return false;
        }
        if (!o.str("\"messages\":[{\"role\":\"system\",\"content\":\"")) return false;
        if (custom_ ? !streamFile(o, PROMPT_FILE, m_.io, sizeof m_.io, 0, true) : !esc(o, prompt)) return false;
        if (!o.str("\"},") || !streamFile(o, WINDOW, m_.io, sizeof m_.io, ',', false)) return false;
        if (summary_ && (!o.str(",{\"role\":\"user\",\"content\":\"") || !esc(o, SUMMARY) || !o.str("\"}"))) return false;
        // waiting for the person: without tools the model may still try a call and write its raw markup
        // as text (device trial: "<｜｜DSML｜｜ calls>..."), so it is told plainly to answer in words
        if (!summary_ && stopNote && (!o.str(",{\"role\":\"user\",\"content\":\"") || !esc(o, stopNote) || !o.str("\"}")))
            return false;
        return o.str("]}");
    }
};

// ---------------------------------------------------------------- the window

// trims the oldest turns when the window has grown past WINDOW_TRIM: keeps from the first user
// message whose line starts at or after size - WINDOW_KEEP
void trimWindow(Mem &m) {
    fs::Result r;
    long size = fs::size(sysId(), WINDOW, r);
    if (size <= (long)WINDOW_TRIM) return;
    const char *mark = "{\"role\":\"user\"";
    size_t ml = strlen(mark);
    uint32_t from = (uint32_t)size - WINDOW_KEEP, keep = 0;
    // a line start is a byte after '\n'; read a little before `from` to see the newline
    for (uint32_t off = from - 1; off < (uint32_t)size && !keep;) {
        int k = fs::readAt(sysId(), WINDOW, off, m.io, (int)sizeof m.io, r);
        if (k <= (int)ml) break;
        for (int i = 0; i + (int)ml < k; ++i)
            if (m.io[i] == '\n' && !strncmp(m.io + i + 1, mark, ml)) {
                keep = off + (uint32_t)i + 1;
                break;
            }
        off += (uint32_t)(k - (int)ml);   // overlap: a mark across two pieces is seen in the next
    }
    if (!keep) {
        fs::remove(sysId(), WINDOW);
        logs::put(logs::OUT, "agent: window %ld bytes, no turn to keep: started over", size);
        return;
    }
    struct Src : fs::Source {
        Mem &m;
        uint32_t off, end;
        Src(Mem &mm, uint32_t o, uint32_t e) : m(mm), off(o), end(e) {}
        int next(char *buf, int cap) override {
            if (off >= end) return 0;
            fs::Result rr;
            int want = cap < (int)(end - off) ? cap : (int)(end - off);
            int k = fs::readAt(sysId(), WINDOW, off, buf, want, rr);
            if (k > 0) off += (uint32_t)k;
            return k;
        }
    } src(m, keep, (uint32_t)size);
    fs::Result w = fs::writeFrom(sysId(), WINDOW, src, (size_t)size - keep);
    logs::put(logs::OUT, "agent: window trimmed %ld -> %ld bytes (%s)", size, size - (long)keep, fs::errName(w.err));
}

bool appendUser(Mem &m, const char *q) {
    WindowOut o(m.out, sizeof m.out);
    return o.str("{\"role\":\"user\",\"content\":\"") && esc(o, q) && o.str("\"}\n") && o.flush();
}

bool appendAssistant(Mem &m, const Reply &rp) {
    WindowOut o(m.out, sizeof m.out);
    // reasoning_content: DeepSeek in thinking mode refuses (400) a tool call's turn sent back without
    // it; empty is accepted, and the reasoning itself is not kept (D93)
    bool ok = o.str("{\"role\":\"assistant\",\"content\":\"") && esc(o, rp.text(), utf8Whole(rp.text(), rp.textLen)) &&
              o.str("\",\"reasoning_content\":\"\"");
    if (ok && rp.ncalls) {
        ok = o.str(",\"tool_calls\":[");
        for (int i = 0; ok && i < rp.ncalls; ++i) {
            char id[128];   // an id is at most 63 bytes (sse.h) and the rest 48: whole or not written (D125, A9)
            ok = text::format(id, sizeof id, "%s{\"id\":\"%s\",\"type\":\"function\",\"function\":{\"name\":\"", i ? "," : "",
                              rp.calls[i].id) &&
                 o.str(id) && esc(o, rp.calls[i].name) && o.str("\",\"arguments\":\"") &&
                 (rp.argsCut ? esc(o, "{}", 2) : esc(o, rp.args(i), rp.calls[i].len)) && o.str("\"}}");
        }
        ok = ok && o.str("]");
    }
    return ok && o.str("}\n") && o.flush();
}

bool appendTool(Mem &m, const char *callId, const char *result, size_t n) {
    WindowOut o(m.out, sizeof m.out);
    return o.str("{\"role\":\"tool\",\"tool_call_id\":\"") && esc(o, callId) && o.str("\",\"content\":\"") && esc(o, result, n) &&
           o.str("\"}\n") && o.flush();
}

// ---------------------------------------------------------------- the four operations

// collects an operation's result, up to RESULT_MAX (the rest counted, not kept)
struct Collect : cmd::Out, fs::Sink {
    char *buf;
    size_t n = 0, dropped = 0;
    explicit Collect(char *b) : buf(b) { buf[0] = 0; }
    void add(const char *s, size_t k) {
        size_t room = RESULT_MAX - n;
        size_t m = k < room ? k : room;
        memcpy(buf + n, s, m);
        n += m;
        dropped += k - m;
        buf[n] = 0;
    }
    void line(const char *s) override {
        add(s, strlen(s));
        add("\n", 1);
    }
    void put(const char *s, size_t k, bool eol) override {
        add(s, k);
        if (eol) add("\n", 1);
    }
    void err(const fs::Result &r) {
        char l[160];
        snprintf(l, sizeof l, "ERR %s: %s", fs::errName(r.err), r.why);
        line(l);
    }
    size_t finish() {   // the length to keep, with a note when something was dropped
        if (dropped) {
            n = utf8Whole(buf, n > RESULT_MAX - 96 ? RESULT_MAX - 96 : n);
            n += (size_t)snprintf(buf + n, RESULT_MAX + 1 - n, "\n[result cut: %u more bytes not shown]", (unsigned)dropped);
        }
        return n;
    }
};

struct Args {
    const char *path = nullptr, *content = nullptr, *oldT = nullptr, *newT = nullptr, *command = nullptr;
    const char *why = nullptr;   // the step's note for the person (D101)
    const char *question = nullptr;   // ask (D125 S1)
    size_t contentN = 0, oldN = 0, newN = 0;
    int from = 1, count = 0;
};

void argVisit(void *ctx, const char *path, char kind, const char *v, size_t n) {
    Args &a = *static_cast<Args *>(ctx);
    if (kind == 's') const_cast<char *>(v)[n] = 0;   // past the string's last byte: already parsed (json.h)
    if (!strcmp(path, "path") && kind == 's') a.path = v;
    else if (!strcmp(path, "content") && kind == 's') a.content = v, a.contentN = n;
    else if (!strcmp(path, "old") && kind == 's') a.oldT = v, a.oldN = n;
    else if (!strcmp(path, "new") && kind == 's') a.newT = v, a.newN = n;
    else if (!strcmp(path, "command") && kind == 's') a.command = v;
    else if (!strcmp(path, "why") && kind == 's') a.why = v;
    else if (!strcmp(path, "question") && kind == 's') a.question = v;
    else if (!strcmp(path, "from")) a.from = atoi(v);
    else if (!strcmp(path, "count")) a.count = atoi(v);
}

void progress(const char *what);   // below

// A cartridge changed in this question and not test-run since (M8 device run: the model edited
// coins and told the person to run it). Before the final answer it is reminded once.
char untested[24] = "";
bool nudged = false;


void cartOf(const char *path, char *out, int cap) {   // "/carts/<name>/..." -> name, else ""
    out[0] = 0;
    if (!path || strncmp(path, "/carts/", 7)) return;
    const char *e = strchr(path + 7, '/');
    if (e) snprintf(out, cap, "%.*s", (int)(e - path - 7), path + 7);
}

void noteTool(const char *name, const char *path, const char *command, const char *text) {
    char c[24];
    if ((!strcmp(name, "write") || !strcmp(name, "edit")) && path && !fs::refuses(agentId(), path, fs::Op::Write, nullptr, 0)) {   // a refused write changes nothing
        cartOf(path, c, sizeof c);
        if (c[0]) snprintf(untested, sizeof untested, "%s", c), snprintf(changedCart, sizeof changedCart, "%s", c);
    } else if (!strcmp(name, "sh") && command) {
        while (*command == ' ') command++;
        char ap[fs::PATH_LEN] = "";
        if (!strncmp(command, "append ", 7) && !(sscanf(command + 7, "%95s", ap) == 1 && fs::refuses(agentId(), ap, fs::Op::Write, nullptr, 0))) {
            cartOf(command + 7, c, sizeof c);
            if (c[0]) snprintf(untested, sizeof untested, "%s", c), snprintf(changedCart, sizeof changedCart, "%s", c);
        } else if (!strncmp(command, "run ", 4) && strstr(command, "--ticks")) {
            size_t l = strlen(untested);
            if (l && !strncmp(command + 4, untested, l) && (command[4 + l] == ' ' || !command[4 + l])) untested[0] = 0;
        }
    }
}

// ---- the transcript (D101): what each step did, for the chat page

namespace tr = transcript;

int countLines(const char *s, size_t n) {
    if (!n) return 0;
    int k = 1;
    for (size_t i = 0; i + 1 < n; ++i) k += s[i] == '\n';
    return k;
}
// bytes of the first k lines (at most cap)
int firstLines(const char *s, size_t n, int k, int cap) {
    size_t i = 0;
    for (int l = 0; i < n && (int)i < cap; ++i)
        if (s[i] == '\n' && ++l == k) break;
    return (int)utf8Whole(s, i < (size_t)cap ? i : (size_t)cap);
}
// a command's result: its status line (the last one starting OK or ERR) into out; true when OK
bool statusOf(const char *r, size_t n, char *out, int cap) {
    out[0] = 0;
    const char *best = nullptr;
    for (const char *p = r; p < r + n;) {
        const char *e = (const char *)memchr(p, '\n', (size_t)(r + n - p));
        if (!e) e = r + n;
        if (!strncmp(p, "OK", 2) || !strncmp(p, "ERR", 3)) best = p;
        p = e + 1;
    }
    if (!best) return snprintf(out, cap, "%s", n ? "(no status)" : ""), true;
    const char *e = (const char *)memchr(best, '\n', (size_t)(r + n - best));
    int k = (int)((e ? e : r + n) - best);
    k = (int)utf8Whole(best, (size_t)(k < cap - 1 ? k : cap - 1));
    snprintf(out, cap, "%.*s", k, best);
    return !strncmp(best, "OK", 2);
}
void noteCmd(const char *line, const char *result, size_t n) {
    char status[160];
    bool ok = statusOf(result, n, status, sizeof status);
    tr::add(tr::CMD, line, status, ok ? "1" : "0");
}
// a test run (run <cart> --ticks): the runner adds its own entry (game/cart/chatlog)
bool testRun(const char *cmdl, const char *result) {
    return !strncmp(cmdl, "run ", 4) && strstr(cmdl, "--ticks") && (strstr(result, "TEST ") || strstr(result, "ERR failed") || strstr(result, "ERR assert"));
}
// a look that saw something: the command adds its own entry, what she saw (D145)
bool lookSeen(const char *cmdl, const char *result) {
    return !strncmp(cmdl, "look", 4) && (cmdl[4] == ' ' || !cmdl[4]) && strstr(result, "\nOK look ");
}

// a call that changes and runs nothing (D106): reading a file, or a command that only looks
bool lastLooked = false;
bool looksOnly(const char *name, const char *command) {
    if (!strcmp(name, "read")) return true;
    if (strcmp(name, "sh") || !command) return false;
    while (*command == ' ') command++;
    char word[16];   // the command's name: its table says whether it only looks (D125 S5, B7)
    size_t n = strcspn(command, " ");
    if (!text::copyN(word, sizeof word, command, n)) return false;
    const cmd::Cmd *k = cmd::find(word);
    return k && (k->flags & cmd::F_LOOK);
}

// a spooled content, read back from the card piece by piece (D139)
struct SpoolSource : fs::Source {
    const char *path;
    uint32_t off = 0;
    fs::Result r;
    explicit SpoolSource(const char *p) : path(p) {}
    int next(char *buf, int cap) override {
        int k = fs::readAt(sysId(), path, off, buf, cap, r);
        if (k > 0) off += (uint32_t)k;
        return k < 0 ? -1 : k;
    }
    const char *error() const override { return "the content (spooled on the card) could not be read back"; }
};

size_t runTool(Mem &m, const ToolCall &c, char *args, bool argsCut, const char *lostWhy, const char *spoolFile) {
    Collect res(m.result);
    const char *name = c.name;
    setState("tool", name);
    st.tools++;
    Args a;
    if (argsCut) {   // the real reason (D125: it always said "over 5 KB", also for a fifth call or a dropped event)
        char l[200];
        snprintf(l, sizeof l, "ERR not-received: %s; nothing was run (make the call smaller: edit files in smaller pieces, fewer calls at once)",
                 lostWhy && *lostWhy ? lostWhy : "the call was not received whole");
        res.line(l);
        return res.finish();
    }
    if (!json::walk(args, c.len, argVisit, &a)) {
        res.line("ERR bad-arguments: the arguments are not valid JSON");
        return res.finish();
    }
    {   // what was done, for the console and the log (names and paths only, never file content)
        // a console command called as an operation is logged as what it is: sh with its line, or (without
        // one) the command named, told how to call it (below)
        bool op = !strcmp(name, "read") || !strcmp(name, "write") || !strcmp(name, "edit") || !strcmp(name, "sh");
        const cmd::Cmd *asCmd = op ? nullptr : cmd::find(name);
        char l[160];
        snprintf(l, sizeof l, "AGENT tool=%s%s %.100s heap_min_boot=%d", asCmd && a.command ? "sh" : name,
                 asCmd && !a.command ? " (console command)" : "", a.command ? a.command : a.path ? a.path : "",
                 hal::heapMinFree());
        consoleWrite(l);   // queued to the front task (the serial port is written from there)
        progress(l + 11);   // without "AGENT tool="
        // not into /sys/log/out any more: her steps are in the transcript (D101), and hundreds of
        // these lines pushed everything else out of what a read of the log shows
    }
    lastLooked = looksOnly(name, a.command);
    if (a.why && a.why[0]) tr::add(tr::NOTE, a.why);   // what this step is for, before what it did
    char head[241];   // a spooled content's start: what the transcript shows of it
    const char *pv = a.content;
    size_t pn = a.contentN;
    if (c.spooled) {
        fs::Result hr;
        int k = fs::readAt(sysId(), spoolFile, 0, head, (int)sizeof head - 1, hr);
        pn = k > 0 ? text::whole(head, (size_t)k) : 0;
        head[pn] = 0;
        pv = head;
    }
    noteTool(name, a.path, a.command, !strcmp(name, "write") ? pv : !strcmp(name, "edit") ? a.newT : nullptr);
    fs::Id id = agentId();
    if (!strcmp(name, "read")) {
        if (!a.path) return res.line("ERR usage: read needs path"), res.finish();
        {   // a binary file is not read into the conversation (a PNG made every request invalid)
            char head[64];
            fs::Result hr;
            int k = fs::readAt(id, a.path, 0, head, (int)sizeof head, hr);
            bool png = k >= 4 && !memcmp(head, "\x89PNG", 4), nul = k > 0 && memchr(head, 0, (size_t)k);
            if (png || nul) {
                char l[200];
                snprintf(l, sizeof l, "ERR binary: %s is not text (%s); pictures go onto a sprite sheet with import or pix place, "
                         "and the sheet itself is the text file assets/sprites.img", a.path, png ? "a PNG image" : "binary data");
                return res.line(l), res.finish();
            }
        }
        fs::ReadEnd end;
        fs::Result r = fs::read(id, a.path, a.from < 1 ? 1 : a.from, a.count, res, &end);
        if (!r.ok()) res.err(r);
        else {
            char f[12], l[12];
            snprintf(f, sizeof f, "%d", a.from < 1 ? 1 : a.from), snprintf(l, sizeof l, "%d", end.lines);
            tr::add(tr::READ, a.path, f, l);
            char t[160];
            if (fs::truncMarker(t, sizeof t, a.path, end, a.count) > 0) res.line(t);
        }
    } else if (!strcmp(name, "write")) {
        if (!a.path || !a.content) return res.line("ERR usage: write needs path and content"), res.finish();
        fs::Result er;
        bool existed = fs::size(id, a.path, er) >= 0;
        fs::Result r;
        if (c.spooled) {   // any length: from the card to the card, never whole in memory
            SpoolSource src(spoolFile);
            r = fs::writeFrom(id, a.path, src, c.content);
        } else
            r = fs::write(id, a.path, a.content, a.contentN);
        if (!r.ok()) res.err(r);
        else {
            char t[200];   // an overwrite of a cartridge file says where the old one is kept (D147)
            if (r.why[0]) snprintf(t, sizeof t, "OK %u bytes, %d lines (%s)", (unsigned)r.bytes, r.line, r.why);
            else snprintf(t, sizeof t, "OK %u bytes, %d lines", (unsigned)r.bytes, r.line);
            res.line(t);
            char ln[12];
            snprintf(ln, sizeof ln, "%d", r.line);
            tr::Field f[] = {{a.path, -1}, {ln, -1}, {existed ? "over" : "new", -1}, {pv, firstLines(pv, pn, 2, 200)}};
            tr::add(tr::WRITE, f, 4);
        }
    } else if (!strcmp(name, "edit")) {
        if (!a.path || !a.oldT || !a.newT) return res.line("ERR usage: edit needs path, old and new"), res.finish();
        fs::Result r = fs::edit(id, a.path, a.oldT, a.oldN, a.newT, a.newN);
        if (!r.ok()) res.err(r);
        else {
            char t[64];
            snprintf(t, sizeof t, "OK line=%d bytes=%u", r.line, (unsigned)r.bytes);
            res.line(t);
            char ln[12], on[12], nn[12];
            snprintf(ln, sizeof ln, "%d", r.line);
            snprintf(on, sizeof on, "%d", countLines(a.oldT, a.oldN)), snprintf(nn, sizeof nn, "%d", countLines(a.newT, a.newN));
            tr::Field f[] = {{a.path, -1},
                             {ln, -1},
                             {a.oldT, firstLines(a.oldT, a.oldN, tr::DIFF_LINES, 480)},
                             {a.newT, firstLines(a.newT, a.newN, tr::DIFF_LINES, 480)},
                             {on, -1},
                             {nn, -1}};
            tr::add(tr::EDIT, f, 6);
        }
    } else if (!strcmp(name, "ask")) {   // S1: she stops and asks; the round ends after this call's batch
        if (!a.question || !*a.question) return res.line("ERR usage: ask needs question"), res.finish();
        if (!text::copy(askText, sizeof askText, a.question)) {
            char t[96];
            snprintf(t, sizeof t, "ERR too-long: the question is %u bytes, at most %u; say it shorter", (unsigned)strlen(a.question),
                     (unsigned)sizeof askText - 1);
            return res.line(t), res.finish();
        }
        personAsked = true;
        res.line("OK asked: the question is on the chat page; this round ends, the answer comes as the next message");
    } else if (!strcmp(name, "sh")) {
        if (!a.command) return res.line("ERR usage: sh needs command"), res.finish();
        const char *cmdl = a.command;
        while (*cmdl == ' ') cmdl++;
        // "sh help pix": the tool's name written into its command (7.6: three rounds lost to
        // "unknown: sh"); the command is what follows
        while (!strncmp(cmdl, "sh ", 3)) {
            cmdl += 3;
            while (*cmdl == ' ') cmdl++;
        }
        a.command = cmdl;
        cmd::run(a.command, id, res);   // the file tree keeps its policies (map.txt: its commands)
        reviewAsked |= res.review;
    } else if (const cmd::Cmd *k = cmd::find(name); k && (k->who & cmd::AGENT)) {
        // a console command called as an operation (11-21, M7 7.6: the model called mput itself):
        // with a command line it runs as sh would; otherwise the way to call it
        if (a.command && !strncmp(a.command, name, strlen(name)) && (a.command[strlen(name)] == ' ' || !a.command[strlen(name)]))
            cmd::run(a.command, id, res), reviewAsked |= res.review;
        else {
            char t[320];
            int n = snprintf(t, sizeof t, "ERR unknown-tool: %s is a console command, not an operation: call sh with command \"%s", name, name);
            for (int i = 0; i < k->nargs && n < (int)sizeof t; ++i)
                n += snprintf(t + n, sizeof t - n, k->args[i].optional ? " [%s]" : " <%s>", k->args[i].name);
            if (n < (int)sizeof t) {
                const char *ex = k->examples ? k->examples : "";
                int el = (int)(strchr(ex, '\n') ? strchr(ex, '\n') - ex : (long)strlen(ex));
                snprintf(t + n, sizeof t - n, "\", e.g. %.*s", el, ex);
            }
            res.line(t);
        }
    } else {
        char t[96];
        snprintf(t, sizeof t, "ERR unknown-tool: %s; the operations are read, write, edit and sh", name);
        res.line(t);
    }
    size_t n = res.finish();
    // the transcript: commands (and what failed) here; reads, writes and edits that worked above
    bool fileOp = !strcmp(name, "read") || !strcmp(name, "write") || !strcmp(name, "edit");
    if (a.command && !fileOp) {
        if (!testRun(a.command, m.result) && !lookSeen(a.command, m.result)) noteCmd(a.command, m.result, n);
    } else if (fileOp && !strncmp(m.result, "ERR", 3)) {
        char l[140];
        snprintf(l, sizeof l, "%s %s", name, a.path ? a.path : "");
        noteCmd(l, m.result, n);
    } else if (!fileOp)
        noteCmd(name, m.result, n);
    return n;
}

// ---------------------------------------------------------------- one request

// the reasoning as it comes, to the screen (App::thought) a few times a second
void showThought(const char *tail, void *) {
    static uint32_t last = 0;
    if (hal::ms() - last < 300) return;
    last = hal::ms();
    front::callCtx([](void *c) {
        snprintf(app().thought, sizeof app().thought, "%s", static_cast<const char *>(c));
        app().invalidate();
        return true;
    }, const_cast<char *>(tail), 500);
}

// asks the services in turn; false with why when none answered
bool request(Mem &m, Reply &rp, bool customPrompt, char *why, int cap, bool summary = false) {
    why[0] = 0;
    for (int i = 0; i < net::serviceCount(); ++i) {
        const Service &s = net::service(i);
        char auth[limits::SECRET + 8];   // "Bearer " and a key
        memcpy(auth, "Bearer ", 7);
        int kl = fs::secret(s.key, auth + 7, (int)sizeof auth - 7);
        if (kl <= 0) {
            if (!why[0]) snprintf(why, cap, "no key for %s (secret %s)", s.name, s.key);
            continue;
        }
        net::Header h[] = {{"Authorization", auth}, {"Content-Type", "application/json"}, {"Accept", "text/event-stream"}};
        RequestBody body(s, m, customPrompt, summary);
        net::Request rq;
        rq.method = "POST";
        rq.url = s.url;
        rq.headers = h;
        rq.nheaders = 3;
        rq.body = &body;
        rq.timeoutMs = 60000;
        rq.attempts = 2;
        rq.keep = true;   // her next step goes to the same service (dropped at the question's end)
        snprintf(st.service, sizeof st.service, "%s", s.name);
        setState("thinking");
        st.requests++;
        rp.reset();
        rp.onThought = showThought;
        int bootBefore = hal::heapMinFree();
        net::Result r = net::fetch(rq, rp);
        rp.onThought = nullptr;
        if (rp.thoughtTotal) {   // the reasoning's end, on the console (and in the log)
            char l[cmd::LINE];
            snprintf(l, sizeof l, "THINK %u chars: %s", (unsigned)rp.thoughtTotal, rp.thought);
            consoleWrite(l);
            logs::put(logs::OUT, "agent: thought %u chars", (unsigned)rp.thoughtTotal);
        }
        memset(auth, 0, sizeof auth);
        if (r.heapMin >= 0 && (st.heapMin < 0 || r.heapMin < st.heapMin)) st.heapMin = r.heapMin;
        {
            char l[320];
            int n = snprintf(l, sizeof l,
                             "AGENT request %s %s status=%d attempts=%d bytes=%u heap_min=%d boot_min_before=%d after_open=%d after_send=%d "
                             "after_status=%d after=%d reused=%d%s open_ms=%d first_ms=%d ms=%d",
                             s.name, net::errName(r.err), r.status, r.attempts, (unsigned)r.bytes, r.heapMin, bootBefore, r.bootMinOpen,
                             r.bootMinSent, r.bootMinFirst, r.bootMinEnd, r.reused ? 1 : 0, r.staleKept ? " stale=1" : "", r.msOpen,
                             r.msFirst, r.msTotal);
            if (!r.ok() && n < (int)sizeof l)   // what the heap looked like (TLS needs ~16 KB and ~4.5 KB in one piece each)
                snprintf(l + n, sizeof l - n, " free=%d largest=%d", hal::freeHeap(), hal::heapLargest());
            consoleWrite(l);
        }
        rp.finish();
        if (r.ok() && (rp.done || rp.finishReason[0] || rp.ncalls || rp.textLen)) return true;
        if (r.ok()) snprintf(why, cap, "%s: the reply ended early", s.name);
        else if (rp.error[0]) snprintf(why, cap, "%s: %s %d %.60s", s.name, net::errName(r.err), r.status, rp.error);
        else snprintf(why, cap, "%s: %s %.70s", s.name, net::errName(r.err), r.why);
        logs::put(logs::ERR, "agent: %s", why);
        if (r.err == net::Err::NoWifi || r.err == net::Err::Cancelled) break;   // another service will not help
    }
    return false;
}

// what the mascot is doing, on the screen (App::progress) while it works
void progress(const char *what) {
    char line[96];
    snprintf(line, sizeof line, "第 %d 步 · %s", st.round, what);
    front::callCtx([](void *c) {
        snprintf(app().progress, sizeof app().progress, "%s", static_cast<const char *>(c));
        app().invalidate();
        return true;
    }, line, 1000);
}

// the window past WINDOW_COMPACT: the model writes down where the work stands, and the window
// starts over from that summary and the question (the task's notes are in /agent/task.md)
bool compact(Mem &m, Reply &rp, bool custom, const char *question, char *why, int cap) {
    progress("整理对话");
    if (!request(m, rp, custom, why, cap, true) || !rp.textLen) return false;
    if (!fs::write(sysId(), WINDOW, "", 0).ok()) return false;
    WindowOut o(m.out, sizeof m.out);
    bool ok = o.str("{\"role\":\"user\",\"content\":\"") && esc(o, "[较早的对话已压缩成下面的摘要；任务笔记在 /agent/task.md]\n") &&
              esc(o, rp.text(), utf8Whole(rp.text(), rp.textLen)) && esc(o, "\n\n原来的要求：") && esc(o, question) &&
              esc(o, "\n\n接着做。") && o.str("\"}\n") && o.flush();
    if (ok) {
        st.compactions++;
        logs::put(logs::OUT, "agent: window compacted (%u)", (unsigned)st.compactions);
    }
    return ok;
}

// the final words to the screen (App::reply, on the front task: the call waits until it is copied,
// so text may live in the agent block) and to the console
// failed: she could not answer (no network, no key, no memory): her face says so (kit mascotPose)
void say(const char *text, bool failed = false) {
    transcript::add(helpReply ? transcript::HELP : transcript::SAY, text);
    struct Said {
        const char *text;
        bool failed;
    } said{text, failed};
    front::callCtx([](void *c) {
        Said &s = *static_cast<Said *>(c);
        app().say(s.text, s.failed);
        return true;
    }, &said, 2000);
    char l[cmd::LINE];
    size_t n = utf8Whole(text, strlen(text) < sizeof l - 5 ? strlen(text) : sizeof l - 5);
    snprintf(l, sizeof l, "SAY %.*s", (int)n, text);
    for (char *p = l; *p; ++p)
        if (*p == '\n') *p = ' ';   // one console line
    consoleWrite(l);
}

}  // namespace

// ---------------------------------------------------------------- the loop

// the person's words without the page markers ("[page=work/chat base=work] [work/chat mistisle] 改…")
const char *spoken(const char *q) {
    while (*q == '[') {
        const char *e = strchr(q, ']');
        if (!e) break;
        q = e + 1;
        while (*q == ' ') q++;
    }
    return q;
}

// the task's state: the "卡带：" "阶段：" "自主：" lines at the head of /agent/task.md (S2)
void readTask(TaskState &t) {
    struct Head : fs::Sink {
        TaskState *t;
        int line = 0;
        bool start = true;
        void put(const char *s, size_t n, bool eol) override {
            bool first = start;
            start = eol;
            if (!first || line++ >= 12) return;   // the head: its first lines, as they start
            char l[96];
            text::copyN(l, sizeof l, s, text::whole(s, n < sizeof l - 1 ? n : sizeof l - 1));
            const char *v = nullptr;
            auto key = [&](const char *k) {
                size_t kl = strlen(k);
                if (strncmp(l, k, kl)) return false;
                v = l + kl;
                if (!strncmp(v, "\xEF\xBC\x9A", 3)) v += 3;   // ：
                else if (*v == ':') v++;
                else return false;
                while (*v == ' ') v++;
                return true;
            };
            if (key("卡带")) text::copyN(t->cart, sizeof t->cart, v, text::whole(v, strcspn(v, " ") < sizeof t->cart - 1 ? strcspn(v, " ") : sizeof t->cart - 1));
            else if (key("阶段")) text::copyN(t->stage, sizeof t->stage, v, text::whole(v, strlen(v) < sizeof t->stage - 1 ? strlen(v) : sizeof t->stage - 1));
            else if (key("自主")) t->pace = strstr(v, "每步") ? Pace::Step : strstr(v, "一口气") ? Pace::All : Pace::Result;
            else return;
            t->found = true;
        }
    } h;
    h.t = &t;
    t = TaskState{};
    fs::read(sysId(), "/agent/task.md", 1, 12, h);
    knownPace = t.pace;
}

// the pace line rewritten (storage task): "自主：X" replaces the one at the head, or goes first
void paceJob(const char *arg) {
    Pace p = (Pace)(arg[0] - '0');
    char line[48];
    snprintf(line, sizeof line, "自主：%s", paceName(p));
    constexpr int MAX = 16 * 1024;   // task.md is her short notes; past this the line is left to her
    fs::Result r;
    long n = fs::size(sysId(), "/agent/task.md", r);
    if (n < 0) n = 0;
    if (n > MAX) {
        logs::put(logs::ERR, "agent: task.md is %ld bytes, the pace not written", n);
        return;
    }
    char *old = static_cast<char *>(malloc((size_t)n + 1)), *out = static_cast<char *>(malloc((size_t)n + sizeof line + 2));
    if (!old || !out) {
        free(old), free(out);
        logs::put(logs::ERR, "agent: no memory to write the pace");
        return;
    }
    int got = n ? fs::readAt(sysId(), "/agent/task.md", 0, old, (int)n, r) : 0;
    if (got < 0) got = 0;
    old[got] = 0;
    // the line within the head (its first 12 lines)
    const char *at = nullptr, *p2 = old;
    for (int i = 0; i < 12 && *p2 && !at; ++i) {
        if (!strncmp(p2, "自主", 6)) at = p2;
        const char *nl = strchr(p2, '\n');
        p2 = nl ? nl + 1 : p2 + strlen(p2);
    }
    int k;
    if (at) {
        const char *end = strchr(at, '\n');
        end = end ? end : at + strlen(at);
        k = snprintf(out, (size_t)n + sizeof line + 2, "%.*s%s%s", (int)(at - old), old, line, end);
    } else
        k = snprintf(out, (size_t)n + sizeof line + 2, "%s\n%s", line, old);
    fs::Result w = fs::write(sysId(), "/agent/task.md", out, (size_t)k);
    if (!w.ok()) logs::put(logs::ERR, "agent: the pace not written: %s", w.why);
    free(old), free(out);
}
void paceRead(const char *) {
    TaskState t;
    readTask(t);
}

// asked while offline: kept (the latest one, in RAM) and asked again once the network is back
static char offline[400];
static std::atomic<bool> offlineWaiting{false};

void answerOnce(const char *question, bool again);
void answer(const char *question) { answerOnce(question, false); }

void answerOnce(const char *question, bool again) {
    if (!again) offlineWaiting = false;   // a newer question replaces the one waiting
    tr::setStep(0);
    if (!again) tr::add(tr::ASK, spoken(question));
    working = true;
    st.questions++;
    st.round = 0;
    st.work = 0;
    st.heapMin = -1;
    Arena &arena = mem::arena(mem::AGENT);
    arena.reset();
    Mem *m = static_cast<Mem *>(arena.alloc(sizeof(Mem)));
    bool out = false;
    char why[112] = "";
    if (!m) {
        say("内存不够，没法开始。", true), out = true;
        snprintf(st.last, sizeof st.last, "no memory");
    } else if (!net::up(20000, why, sizeof why)) {
        snprintf(st.last, sizeof st.last, "no wifi");
        if (question != offline) snprintf(offline, sizeof offline, "%s", question);
        offlineWaiting = true;
        if (!again) say(fy::tr("未联网，联网后我会开始处理。", "Offline. I'll start on it once I'm online."), true);
        out = true;
        if (!again) logs::put(logs::ERR, "agent: %s", why);
    } else {
        offlineWaiting = false;   // online: the kept question is this one now
        trimWindow(*m);
        fs::Result pr;
        bool custom = fs::size(sysId(), PROMPT_FILE, pr) > 0;
        Reply rp(Buffers{m->line, sizeof m->line, m->args, sizeof m->args, m->text, sizeof m->text, SPOOL});
        {   // her reasoning's start, for the transcript, in what the agent block has left
            uint32_t room = arena.largestFree();
            uint32_t k = room > 96 ? room - 64 : 0;
            if (k > (uint32_t)tr::THINK_MAX) k = tr::THINK_MAX;
            if (k >= 256 && (rp.keep = static_cast<char *>(arena.alloc(k)))) rp.keepCap = k;
        }
        uint32_t t0 = hal::ms();
        stopping = false;
        untested[0] = 0, nudged = false, personAsked = false, reviewAsked = false;
        changedCart[0] = 0, outlineFor[0] = 0, repairGiven = false;
        stopNote = nullptr, helpReply = false, lastErr[0] = 0, errRepeats = 0;
        st.compactions = 0;
        // the task's state with the question (S2: was a note only when the words looked like "go on")
        TaskState task;
        readTask(task);
        const char *asked = question;
        char ctx[160];
        if (contextFn) {
            if (contextFn(ctx, sizeof ctx) && text::format(m->result, RESULT_MAX, "[%s]\n%s", ctx, question)) asked = m->result;
        } else if (text::format(m->result, RESULT_MAX, "[任务状态] %s%s%s%s 自主=%s\n%s", task.found ? "卡带=" : "还没有任务笔记（/agent/task.md）",
                         task.cart, task.found && task.stage[0] ? " 阶段=" : "", task.stage, paceName(task.pace), question))
            asked = m->result;
        else
            logs::put(logs::ERR, "agent: the task state did not fit beside the question; asked without it");
        if (!appendUser(*m, asked)) {
            say("对话记录写不进卡。", true), out = true;
            snprintf(st.last, sizeof st.last, "window write failed");
        }
        // no limit on rounds or time (D74): until the model answers, a person stops it, or it fails
        while (!out) {
            st.round++;
            st.seconds = (hal::ms() - t0) / 1000;
            // paused: wait here, between steps (the person reads what she did); words said meanwhile
            // go into the conversation and end the pause
            if (pausedNow && !stopping && !saidWaiting) {
                setState("paused");
                progress("已暂停");
                while (pausedNow && !stopping && !saidWaiting) os::sleepMs(100);
            }
            if (saidWaiting && !stopping) {
                char u[440];
                snprintf(u, sizeof u, "[用户插话] %s", said);
                saidWaiting = false;
                pausedNow = false;
                tr::setStep(st.round);
                tr::add(tr::SAID, said);
                if (!appendUser(*m, u)) logs::put(logs::ERR, "agent: words said meanwhile were not kept");
            }
            if (stopping) {
                say("好，先停在这里。"), out = true;
                snprintf(st.last, sizeof st.last, "stopped round=%d", st.round - 1);
                break;
            }
            fs::Result wr;
            st.window = fs::size(sysId(), WINDOW, wr);
            if (st.window > (long)compactAt && !compact(*m, rp, custom, question, why, sizeof why)) {
                say(stopping ? "好，先停在这里。" : "对话太长又没能整理好，先停在这里。", !stopping), out = true;
                snprintf(st.last, sizeof st.last, "compact failed: %.30s", why);
                break;
            }
            progress("思考");
            bool got = request(*m, rp, custom, why, sizeof why);
            // a long task does not end on a bad minute: the heap or the line comes back (M7 device run:
            // two TLS allocations failed 17 s apart, the heap was whole again soon after). Not when
            // there is no Wi-Fi or no key: that needs a person.
            static const uint16_t WAIT_S[] = {5, 15, 30, 60, 60, 60, 60, 60, 60, 60, 60};
            for (int t = 0; !got && !stopping && !strstr(why, "no key") && !strstr(why, "no-wifi") && !strstr(why, "no wifi") && t < (int)(sizeof WAIT_S / sizeof WAIT_S[0]); ++t) {
                char p[64];
                snprintf(p, sizeof p, "网络不通，%d 秒后第 %d 次重试", WAIT_S[t], t + 1);
                progress(p);
                for (int k = 0; k < WAIT_S[t] && !stopping; ++k) os::sleepMs(1000);
                if (stopping) break;
                progress("思考");
                got = request(*m, rp, custom, why, sizeof why);
            }
            if (!got) {
                if (stopping) say("好，先停在这里。");
                else say(strstr(why, "no key") ? "缺模型服务的密钥。" : "模型服务连不上，稍后再试。", true);
                out = true;
                snprintf(st.last, sizeof st.last, "%.47s", stopping ? "stopped" : why);
                break;
            }
            appendAssistant(*m, rp);
            tr::setStep(st.round);
            if (rp.keepLen) {   // her reasoning for this step (thinking on)
                char total[16];
                snprintf(total, sizeof total, "%u", (unsigned)rp.thoughtTotal);
                tr::Field f[] = {{rp.keep, (int)utf8Whole(rp.keep, rp.keepLen)}, {total, -1}};
                tr::add(tr::THINK, f, 2);
            }
            bool whyGiven = false;   // the calls say what they are for themselves (their why)
            for (int i = 0; i < rp.ncalls && !whyGiven; ++i) whyGiven = strstr(rp.args(i), "\"why\"") != nullptr;
            if (rp.ncalls && rp.textLen && !whyGiven) {   // her note for this step (the words beside the calls)
                const char *t = rp.text();
                const char *mark = strstr(t, "<｜");
                size_t tn = mark ? (size_t)(mark - t) : rp.textLen;
                while (tn && (t[tn - 1] == '\n' || t[tn - 1] == ' ')) tn--;
                if (tn) {
                    tr::Field f[] = {{t, (int)utf8Whole(t, tn < 400 ? tn : 400)}};
                    tr::add(tr::NOTE, f, 1);
                }
            }
            if (!rp.ncalls && untested[0] && !nudged && !stopping && !stopNote) {   // once: test what was changed first
                nudged = true;
                char r[200];
                snprintf(r, sizeof r, "[提醒] 你改了卡带 %s，改完还没有用 run %s --ticks <拍数> --assert \"<式子>\" 自己测过。"
                         "先测，通过了再回答；确实没法测就在回答里说明原因。", untested, untested);
                if (appendUser(*m, r)) continue;
            }
            if (!rp.ncalls) {
                {   // a tool call written out as text (the model's own markup) is not for the person
                    char *t = rp.textLen ? const_cast<char *>(rp.text()) : nullptr;
                    if (t)
                        if (char *mark = strstr(t, "<｜")) *mark = 0;
                    helpReply = stopNote != nullptr;   // a stop's report: a question to the person
                    say(t && t[0] ? t : "（没有回复）");
                    helpReply = false;
                }
                out = true;
                snprintf(st.last, sizeof st.last, "ok rounds=%d", st.round);
                break;
            }
            // the calls' ids and names are copied: running one may not touch the reply's buffers,
            // but its arguments are unescaped in place. Every call gets its result (the model expects
            // one per call), even after a stop: those not run say so.
            bool worked = false;
            testPassed = false;
            for (int i = 0; i < rp.ncalls; ++i) {
                size_t n;
                if (stopping) n = (size_t)snprintf(m->result, RESULT_MAX, "ERR stopped: a person stopped the task before this ran");
                else {
                    char sp[48];
                    rp.spoolPath(i, sp, sizeof sp);
                    n = runTool(*m, rp.calls[i], rp.args(i), rp.argsCut, rp.lost, sp), worked |= !lastLooked;
                    if (rp.calls[i].spooled) fs::remove(sysId(), sp);
                }
                if (!stopping && changedCart[0] && strcmp(outlineFor, changedCart)) {   // D127: once a question
                    text::copy(outlineFor, sizeof outlineFor, changedCart);
                    n += addOutline(m->result + n, RESULT_MAX - n, changedCart);
                }
                appendTool(*m, rp.calls[i].id, m->result, n);
                if (!stopping) watchErrors(m->result, n);
            }
            if (worked) st.work++;
            if (personAsked) {   // S1: her question ends the round; their answer is the next message
                helpReply = true;
                say(askText);
                helpReply = false;
                out = true;
                snprintf(st.last, sizeof st.last, "asked rounds=%d", st.round);
                break;
            }
            if (reviewAsked && !stopNote) stopNote = REVIEW_NOTE, reviewAsked = false;
            // S2: the pace says when she stops and reports
            if (!stopNote && task.pace == Pace::Step && worked) stopNote = PACE_STEP_NOTE;
            if (!stopNote && task.pace == Pace::Result && testPassed && changedCart[0]) stopNote = PACE_RESULT_NOTE;
            int budget = stepBudget();
            if (budget && (st.work >= budget || st.round >= budget * LOOK_FACTOR) && !stopNote) {
                // this question's share is done; the cartridge she changed must start first (once)
                char status[160] = "";
                if (changedCart[0] && !repairGiven && !stopping) {
                    char line[48];
                    snprintf(line, sizeof line, "run %s --ticks 30", changedCart);   // a short test: check does not compile the Lua
                    Collect res(m->result);
                    cmd::run(line, agentId(), res);
                    size_t n = res.finish();
                    if (!statusOf(m->result, n, status, sizeof status)) {
                        repairGiven = true;
                        st.work = budget - REPAIR_STEPS;
                        char note[480];
                        snprintf(note, sizeof note, REPAIR_NOTE, changedCart, status, REPAIR_STEPS);
                        tr::add(tr::NOTE, note);
                        if (appendUser(*m, note)) continue;
                    }
                }
                snprintf(stopText, sizeof stopText, STEP_NOTE, st.work);
                stopNote = stopText;
            }
        }
        st.seconds = (hal::ms() - t0) / 1000;
    }
    arena.reset();
    tr::setStep(0);
    pausedNow = false;
    saidWaiting = false;
    net::dropKept();   // the question is over: the TLS block goes back (keep-alive)
    setState("idle");
    working = false;
}

bool busy() { return working; }
uint32_t questionNo() { return st.questions; }

void pause() {
    if (working) pausedNow = true;
}
void resume() { pausedNow = false; }
bool paused() { return working && pausedNow; }

void setCompactAt(uint32_t bytes) { compactAt = bytes ? bytes : WINDOW_COMPACT; }

void stop() {
    if (!working) return;
    stopping = true;
    pausedNow = false;
    net::cancel();   // a request under way ends at its next read
}

bool escapeForTest(const char *s, size_t n, std::string &out, bool more) {
    struct Str : Out {
        std::string *o;
        bool put(const char *p, size_t k) override {
            o->append(p, k);
            return true;
        }
    } w;
    w.o = &out;
    return esc(w, s, n, more);
}

int statusLine(char *out, int cap) {
    return snprintf(out, cap,
                    "agent state=%s%s%s round=%d budget=%d stuck=%d seconds=%u compactions=%u questions=%u requests=%u tools=%u service=%s window=%ld heap_min=%d last=%s",
                    st.state, st.tool[0] ? " tool=" : "", st.tool, st.round, stepBudget(), errRepeats, (unsigned)st.seconds, (unsigned)st.compactions,
                    (unsigned)st.questions, (unsigned)st.requests, (unsigned)st.tools, st.service[0] ? st.service : "-", st.window,
                    st.heapMin, st.last[0] ? st.last : "-");
}

namespace {
// the question waiting for the feiyu task: longer than a job's argument (a spoken sentence, the
// work page's context), so it waits here; one at a time
char asked[400];
std::atomic<bool> queued{false};
bool held = false;   // asked while a game had the agent block (D98): starts when it comes back

void job(const char *) {
    answer(asked);
    queued = false;
}

void onEvent(const Event &e, void *) {
    if (e.type != Ev::AgentAsk) return;
    App &a = app();
    if (working) {   // she is at it (queued stays set until she ends): the words go into her next step (D101)
        snprintf(said, sizeof said, "%s", a.lastAsk);
        saidWaiting = true;
        return;
    }
    if (queued || working) {
        app().bus.publish(Ev::AgentSay, "我还在忙上一件事。");
        return;
    }
    char at[64] = "";   // the place the person looks at (D123): she knows what "this" is
    if (a.whereHook) a.whereHook(a, at, sizeof at);
    if (!text::format(asked, sizeof asked, "[page=%s base=%s%s%s] %s", a.route(), a.baseRoute(), at[0] ? " at=" : "", at, a.lastAsk))
        snprintf(asked, sizeof asked, "[page=%s base=%s] %s", a.route(), a.baseRoute(), a.lastAsk);
    if (mem::away(mem::AGENT)) {   // a game is played on her block: the question waits for it
        held = true;
        app().bus.publish(Ev::AgentSay, "游戏借用了我的内存，退出游戏后我就开始。");
        return;
    }
    queued = true;
    if (!tasks::feiyu(job, "")) {
        queued = false;
        app().bus.publish(Ev::AgentSay, "我还在忙上一件事。");
    }
}
}  // namespace

Pace pace() { return knownPace; }
void setPace(Pace p) {
    knownPace = p;
    static char arg[2];
    arg[0] = (char)('0' + (int)p), arg[1] = 0;
    if (!tasks::storage(paceJob, arg)) logs::put(logs::ERR, "agent: the pace not queued");
}

void setPrompt(const char *p) { prompt = p ? p : PROMPT; }
void setContext(bool (*fn)(char *out, int cap)) { contextFn = fn; }
void setTools(bool ask) { askTool = ask; }
bool idle() { return !queued && !working; }
const char *builtinPrompt() { return prompt; }

void begin() {
    // her window is this conversation itself: reading it back only repeats it into itself (B21)
    fs::addPolicy({"/agent/window.jsonl", 1u << (unsigned)fs::Who::Agent, fs::Op::Read,
                   "/agent/window.jsonl is this conversation itself; it is already in front of you"});
    app().bus.subscribe(evBit(Ev::AgentAsk), onEvent, nullptr);
    tasks::storage(paceRead, "");   // what task.md says, for the chat page
}

namespace {
void againJob(const char *) {
    char why[96];
    if (offlineWaiting && net::up(20000, why, sizeof why)) answerOnce(offline, true);
    queued = false;
}
}  // namespace

bool waitingForNet() { return offlineWaiting; }
void forgetOffline() { offlineWaiting = false; }

void retryOffline() {
    if (!offlineWaiting || queued || working || held || mem::away(mem::AGENT)) return;
    queued = true;
    if (!tasks::feiyu(againJob, "")) queued = false;
}

void released() {
    if (!held || mem::away(mem::AGENT) || queued || working) return;
    held = false;
    queued = true;
    if (!tasks::feiyu(job, "")) queued = false;
}

}  // namespace fy::agent
