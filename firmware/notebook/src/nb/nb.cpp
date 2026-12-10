#include "nb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../core/agent/agent.h"
#include "../core/app/app.h"
#include "../core/clock/clock.h"
#include "../core/cmd/cmd.h"
#include "../core/hal/hal.h"
#include "../core/hal/os.h"
#include "helper.h"
#include "inbox.h"
#include "pages.h"
#include "rec.h"
#include "theme.h"
#include "talk.h"
#include "orient.h"
#include "book.h"
#include "../core/task/front.h"
#include "../core/fs/fs.h"
#include "../core/net/setup.h"
#include "worker.h"
#include "guide.h"

#ifdef ARDUINO
#include <Arduino.h>
#endif

namespace fy::nb {

namespace {

std::atomic<bool> testHold{false}, testG0{false};   // the desktop has neither key held: nbkey hold / nbkey g0
bool g0Was = false;

bool g0Down() {
#ifdef ARDUINO
    return digitalRead(0) == LOW || testG0;
#else
    return testG0;
#endif
}

bool onStack(App &a, const char *route) {
    for (Page *p = a.top(); p; p = a.beneath(p))
        if (!strcmp(p->route(), route)) return true;
    return false;
}

// the phone setup (D31): its page left, by any way, closes the hotspot; the phone saying done takes
// its page away (settings shows Wi-Fi joining)
void phoneTick(App &a) {
    static setup::State was = setup::State::Off;
    setup::State st = setup::state();
    bool open = st == setup::State::On || st == setup::State::Starting;
    if (open && !onStack(a, ROUTE_PHONE)) setup::stop();
    else if (was == setup::State::On && !open && !strcmp(a.route(), ROUTE_PHONE)) a.back();
    was = st;
}

// every frame (front task): the talk key's state goes to the recording; G0 pressed opens the sheet
// from any page (Tab does that through the core's ask route)
void onTick(const Event &ev, void *) {
    App &a = app();
    bool g0 = g0Down();
    // the talk keys: Tab, G0, and in portrait ' (the hand is on the keyboard's right half, D29)
    rec::setHeld(hal::keyHeld(K_TAB, 0) || (portrait() && hal::keyHeld(K_CHAR, '\'')) || g0 || testHold);
    bool onSheet = !strcmp(a.route(), ROUTE_ASK);
    if (onSheet && !rec::recording()) {   // the recording ended: its sheet goes (never from inside a draw)
        a.back();
        // a tap opens her page, or closes it when it is open; words said end on it, to see what she does (D27)
        bool onHers = !strcmp(a.route(), ROUTE_FEIYU);
        if (rec::heldMs() < rec::MIN_MS && onHers) a.back();
        else if (!onHers) a.navigate(ROUTE_FEIYU);
    } else if (g0 && !g0Was && !rec::recording() && !onSheet)
        a.navigate(ROUTE_ASK);
    g0Was = g0;
    // G0 is read here, not as a key: it wakes the screen itself, and a recording keeps it on (D34)
    if (g0 || rec::recording()) a.wake();
    worker::tick((uint32_t)ev.i);
    {   // a question asked offline: asked again once the network is back (tried every 20 s)
        static uint32_t lastNet = 0;
        uint32_t now = (uint32_t)ev.i;
        if (agent::waitingForNet() && now - lastNet > 20000) lastNet = now, agent::retryOffline();
    }
    {   // idle, 大肥鱼 changes what she does every few seconds (D46): the page is drawn again then
        static uint32_t slot = 0;
        uint32_t now = (uint32_t)ev.i, k = now / 5000;
        if (k != slot) slot = k, a.invalidate();
    }
    talk::tick((uint32_t)ev.i);
    orient::tick((uint32_t)ev.i);
    phoneTick(a);
    static bool herTurn = false;   // her turn ended: what she may have edited is read again (D28)
    bool idle = agent::idle();
    if (herTurn && idle) refresh();
    herTurn = !idle;
}

// ------------------------------------------------------------------ the console: nb ...
using cmd::Arg;
using cmd::Call;
using cmd::Cat;
using cmd::Kind;
using cmd::Res;

// front-task calls of her open / show
bool frontOpen(const char *rel, char *out, int cap) { return openNote(rel, out, cap); }
bool frontShow(const char *what, char *out, int cap) { return show(what, out, cap); }

// the entry's number wherever it is in what she wrote: "13", "条目=13", "[语音 条目=13] …" (device
// 12-08: she copied the question's head, atoi read 0 and her drop failed, so the words were noted)
int seqOf(const char *s) {
    while (*s && (*s < '0' || *s > '9')) s++;
    return atoi(s);
}

// her commands (D23): what the notebook can do, for 肥鱼 and for a person at the console
Res herCommand(Call &c, const char *op, const char *rest, bool &taken) {
    static char out[2400];   // find / web / todos: one at a time (her commands run one by one)
    char msg[200] = "";
    taken = true;
    if (!strcmp(op, "note") || !strcmp(op, "drop") || !strcmp(op, "retry")) {
        int seq = seqOf(rest);
        if (seq <= 0) return c.fail("usage", "nb %s <条目号>，如 nb %s 13", op, op);
        if (!strcmp(op, "note")) return worker::note(seq, msg, sizeof msg) ? c.ok("%s", msg) : c.fail("note", "%s", msg);
        if (!strcmp(op, "drop")) return worker::drop(seq, msg, sizeof msg) ? c.ok() : c.fail("drop", "%s", msg);
        return worker::retry(seq, msg, sizeof msg) ? c.ok("%s", msg) : c.fail("retry", "%s", msg);
    }
    if (!strcmp(op, "find")) {
        if (!*rest) return c.fail("usage", "nb find <词…>");
        int n = worker::find(rest, out, sizeof out);
        for (char *l = out, *e; *l; l = e + 1) {
            if (!(e = strchr(l, '\n'))) break;
            *e = 0, c.line(l);
        }
        return n ? c.ok("found=%d", n) : c.ok("found=0 没有找到；全部笔记见 /agent/nb/index.txt");
    }
    if (!strcmp(op, "todos")) {   // the todos not ticked, as the home page has them
        int n = todoLines(out, sizeof out);
        if (n < 0) return c.fail("busy", "卡正忙，稍后再试");
        for (char *l = out, *e; *l; l = e + 1) {
            if (!(e = strchr(l, '\n'))) break;
            *e = 0, c.line(l);
        }
        return c.ok("todos=%d%s", n, n ? "" : " 没有没打钩的待办");
    }
    if (!strcmp(op, "web")) {   // outside facts (DeepSeek's search API): one line per result
        if (!*rest) return c.fail("usage", "nb web <搜索词>");
        int n = helper::web(rest, out, sizeof out, msg, sizeof msg);
        if (n < 0) return c.fail("web", "%s", msg);
        for (char *l = out, *e; *l; l = e + 1) {
            if ((e = strchr(l, '\n'))) *e = 0;
            c.line(l);
            if (!e) break;
        }
        return c.ok("results=%d", n);
    }
    if (!strcmp(op, "open") || !strcmp(op, "show")) {
        if (!*rest) return c.fail("usage", "nb open <路径> | nb show home|inbox|dir|cats|settings");
        if (!strcmp(op, "open")) {   // is it there (the front task cannot look at the card)
            const char *rel = rest;
            while (*rel == '/') rel++;
            size_t vl = strlen(book::VAULT) - 1;   // "saves/nb" without its leading /
            if (!strncmp(rel, book::VAULT + 1, vl) && rel[vl] == '/') rel += vl + 1;
            char p[112];
            snprintf(p, sizeof p, "%s/%s", book::VAULT, rel);
            fs::Result r;
            if (fs::size(sysId(), p, r) < 0) return c.fail("open", "没有这篇：%s（先 nb find）", rel);
        }
        front::Result r = front::call(!strcmp(op, "open") ? frontOpen : frontShow, rest, msg, sizeof msg, 2000);
        return r == front::Result::Ok ? c.ok() : c.fail(op, "%s", msg[0] ? msg : front::resultName(r));
    }
    if (!strcmp(op, "inbox")) {
        int seqs[8];
        int n = inbox::list(seqs, 8, true);
        for (int i = 0; i < n; ++i) {
            inbox::Entry e;
            if (!inbox::load(seqs[i], e)) continue;
            c.fmt("条目 %d %s %s%s", e.seq, inbox::stateName(e.state), e.said[0] ? e.said : "", e.err[0] && e.state == inbox::FAIL ? e.err : "");
        }
        return c.ok("entries=%d", n);
    }
    if (!strcmp(op, "cats")) {
        Cats cs;
        book::ensure();
        book::cats(cs);
        for (int i = 0; i < cs.n; ++i) c.line(cs.name[i]);
        return c.ok("cats=%d", cs.n);
    }
    if (!strcmp(op, "addcat")) return book::addCat(rest, msg, sizeof msg) ? c.ok() : c.fail("addcat", "%s", msg);
    taken = false;
    return Res::Ok;
}

Res doNb(Call &c) {
    const char *op = c.arg(0), *rest = c.arg(1);
    char why[120] = "";
    bool taken;
    Res hr = herCommand(c, op, rest, taken);
    if (taken) return hr;
    if (c.id.who == fs::Who::Agent) return c.fail("usage", "nb note|drop|find|todos|web|open|show|inbox|retry|cats|addcat（其余是测试用的）");
    // the ones that need no card, on whatever task the console is
    if (!strcmp(op, "piece")) return rec::setPieceMs((uint32_t)atoi(rest)), c.ok("piece_ms=%u", (unsigned)rec::pieceMs());
    if (!strcmp(op, "run")) return worker::kick(), c.ok("kicked");
    if (!strcmp(op, "tilt")) {   // nb tilt <right> <top> (g) | off | (nothing: what is read)
        float r = 0, t = 0;
        if (!strcmp(rest, "off")) orient::fake(false);
        else if (sscanf(rest, "%f %f", &r, &t) == 2) orient::fake(true, r, t);
        bool got = orient::reading(r, t);
        return c.ok("imu=%d right=%.2f top=%.2f mode=%d portrait=%d", (int)got, r, t, (int)orient::mode(), (int)portrait());
    }
    if (!strcmp(op, "fake")) {
        bool ok = true;
        if (!strncmp(rest, "asr ", 4)) ok = helper::fakeAsr(rest + 4);
        else if (!strcmp(rest, "asr")) ok = helper::fakeAsr("");
        else if (!strncmp(rest, "llm ", 4)) ok = helper::fakeLlm(rest + 4);
        else if (!strcmp(rest, "clear")) helper::fakeClear();
        else return c.fail("usage", "nb fake asr <text> | llm <card file> | clear");
        if (ok) worker::kick();   // a reply to take: the waiting round goes on
        return ok ? c.ok("fakes=%d", helper::fakes()) : c.fail("full", "at most 4 scripted replies, each under 160 bytes");
    }
    if (!strcmp(op, "pose")) return c.ok("pose=%s", herPose(rest));   // tests: her pose now, or for a step (D46)
    if (!strcmp(op, "date")) {   // "2026-12-08 18:32:05", the person's time: the clock, as a reply's Date would set it
        int y, mo, d, h, mi, s;
        if (sscanf(rest, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return c.fail("usage", "nb date YYYY-MM-DD HH:MM:SS");
        uint32_t t = clock::fromParts(y, mo, d, h, mi, s) - clock::ZONE_SECONDS;
        static const char *const M[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        clock::Local u = clock::local(t - clock::ZONE_SECONDS);
        char http[48];
        snprintf(http, sizeof http, "Mon, %02d %s %04d %02d:%02d:%02d GMT", u.d, M[u.mo - 1], u.y, u.h, u.mi, u.s);
        clock::fromHttpDate(http);
        return c.ok("now=%u", (unsigned)clock::now());
    }
    if (!strcmp(op, "status"))
        return c.ok("rec=%d ms=%u busy=%d act=%s fakes=%d said=%s", (int)rec::recording(), (unsigned)rec::ms(), (int)worker::busy(),
                    worker::activity()[0] ? worker::activity() : "-", helper::fakes(), worker::said().text[0] ? worker::said().text : "-");
    // the rest read or write the card: on the storage task
    if (os::isFront()) return Res::Defer;
    if (!strcmp(op, "list")) {
        int seqs[32];
        int n = inbox::list(seqs, 32, false);
        for (int i = 0; i < n; ++i) {
            inbox::Entry e;
            if (!inbox::load(seqs[i], e)) continue;
            c.fmt("NB entry seq=%d src=%c state=%c segs=%d ms=%u logged=%d her=%d tries=%d day=%s block=%s said=%s err=%s", e.seq, e.src, e.state, e.segs,
                  (unsigned)e.ms, (int)e.logged, (int)e.her, e.tries, e.day, e.block, e.said, e.err);
        }
        return c.ok("entries=%d", n);
    }
    if (!strcmp(op, "inject")) {
        int seq;
        return rec::inject(rest, seq, why, sizeof why) ? c.ok("seq=%d", seq) : c.fail("inject", "%s", why);
    }
    if (!strcmp(op, "type")) {
        int seq;
        return rec::typed(rest, seq, why, sizeof why) ? c.ok("seq=%d", seq) : c.fail("type", "%s", why);
    }
    return c.fail("usage", "nb status|list|inject <wav...>|type <text>|hold on|off|g0 down|up|fake ...|piece <ms>|date <time>|run|tilt <右> <上>|off");
}

const Arg A_NB[] = {{"op", Kind::Word, false, "note drop find web open show inbox retry cats addcat；测试用：status list inject type fake piece date run tilt"},
                    {"rest", Kind::Line, true, "the rest of the line"}};
// the talk keys by hand (tests, the device's console too): on the front task, at once, not queued
// behind the feiyu task's network wait like nb's commands (D50: on the device the two arrived together)
Res doKey(Call &c) {
    const char *op = c.arg(0), *v = c.arg(1);
    if (!strcmp(op, "hold")) return testHold = !strcmp(v, "on"), c.ok("hold=%d", (int)testHold);
    if (!strcmp(op, "g0")) return testG0 = !strcmp(v, "down"), c.ok("g0=%d", (int)testG0);
    return c.fail("usage", "nbkey hold on|off | nbkey g0 down|up");
}
const cmd::Arg A_KEY[] = {{"key", cmd::Kind::Word, false, "hold（说话键）或 g0（侧键）"}, {"state", cmd::Kind::Word, false, "on|off 或 down|up"}};

const cmd::Cmd CMDS[] = {
    {"nb", A_NB, 2, cmd::HUMAN | cmd::AGENT, Cat::System, cmd::F_FEIYU, "肥鱼笔记本：记、找、打开笔记，收件箱（肥鱼的工具）",
     "nb note <条目>：把这条记下来（写日志、整理成笔记）。nb drop <条目>：这句不是笔记，不记。nb find <词…>：按标题 / 分类 / 开头找笔记。nb todos：没打钩的待办，每行「日期｜内容｜笔记路径」。nb web <搜索词>：联网搜索，每行一条「标题｜网址｜摘要」。"
     "nb open <路径>：屏幕上打开一篇（笔记库里的相对路径）。nb show home|inbox|dir|cats|settings：打开页面。nb inbox：收件箱最近几条。"
     "nb retry <条目>：失败的再整理。nb cats / nb addcat <名字>：分类表。"
     "nb status：录音、后台、肥鱼最后说的话。nb list：收件箱每条一行 NB entry ...。"
     "nb inject <wav...>：卡上的 16 kHz 单声道 WAV 首尾相接，当成一次录音放进收件箱（D10）。nb type <文字>：打字记一条。"
     "测试用：nb fake asr <文字> / llm <卡上文件> / clear 用写好的回复代替网络；"
     "nb piece <毫秒> 改分段长度；nb date YYYY-MM-DD HH:MM:SS 设时钟；nb run 立刻跑一轮后台；nb tilt <右> <上> 模拟重力（g），off 用真的，不带参数看读数。"
     "后台打印 NB rec / asr / logged / organized / retry / failed 行。",
     "nb find 妈妈 电话\nnb web 上海 今天 天气\nnb note 12\nnb open 笔记/待办/给妈妈打电话.md\nnb status\nnb inject /tmp/a.wav /tmp/b.wav", doNb},
    {"nbkey", A_KEY, 2, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "模拟说话键、侧键（测试用）",
     "nbkey hold on|off 模拟按住 / 松开说话键；nbkey g0 down|up 模拟侧键。在前台任务上立刻生效。", "nbkey hold on\nnbkey g0 down", doKey},
};

}  // namespace

void registerNotebook() {
    useTheme();
    talk::begin();
    registerPages();
    cmd::addTable(CMDS, sizeof CMDS / sizeof CMDS[0]);
    guide::registerCommands();
}

void afterBegin() {
#ifdef ARDUINO
    pinMode(0, INPUT_PULLUP);
#endif
    app().bus.subscribe(evBit(Ev::Tick), onTick, nullptr);
    rec::begin();
    worker::begin();
    app().onSystem(SK_TURN, [](App &, const KeyEvent &) { return orient::next(), true; });   // Fn+R (D24)
    app().onSystem(SK_SETTINGS, [](App &a, const KeyEvent &) { return a.navigate(ROUTE_SETTINGS), true; });   // Fn+S (D30)
    orient::begin();
}

}  // namespace fy::nb
