// System commands: help version mem perf set agent, and the test commands radio fps xtask as.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../text/text.h"
#include "../agent/agent.h"
#include "../app/app.h"
#include "../cmd/cmd.h"
#include "../fs/config.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../mem/htrace.h"
#include "../net/setup.h"
#include "../mem/mem.h"
#include "../net/net.h"
#include "../task/tasks.h"
#include "../version.h"
#include "console.h"

namespace fy::console {

namespace {

using cmd::Arg;
using cmd::Call;
using cmd::Cat;
using cmd::Cmd;
using cmd::Kind;
using cmd::Res;

// a manual streamed as "| " lines
template <typename F>
void lines(Call &c, F gen) {
    cmd::LineSink sink(*c.out, nullptr, "", 0);
    fs::LineWindow w(sink, 1, 1000000000);
    gen(w);
    w.finish();
}

Res doHelp(Call &c) {
    const char *name = c.arg(0);
    if (!*name || !strcmp(name, "debug")) {
        bool debug = *name != 0;
        lines(c, [&](fs::TextOut &o) { cmd::writeIndex(o, debug); });
        int n = 0;
        for (int i = 0; i < cmd::count(); ++i) n += cmd::indexed(*cmd::at(i)) != debug;
        return c.ok("commands=%d", n);
    }
    const Cmd *d = cmd::find(name);
    if (!d) return c.fail("not-found", "%s: no such command (help lists them)", name);
    lines(c, [&](fs::TextOut &o) { cmd::writeManual(o, *d); });
    return c.ok();
}

Res doVersion(Call &c) {
    c.line("VERSION " FY_VERSION);
    return c.ok();
}

// secret list | set <name> <value> | unset <name>: the value is never written anywhere but its file
Res doSecret(Call &c) {
    if (!tasks::onStorage()) return Res::Defer;
    const char *op = c.arg(0);
    if (!strcmp(op, "list")) {
        struct S : fs::Sink {
            Call *c;
            int n = 0;
            void put(const char *s, size_t len, bool) override {
                c->fmt("SECRET %.*s", (int)len, s);
                n++;
            }
        } sink;
        sink.c = &c;
        fs::Result r = fs::listSecrets(sink);
        if (!r.ok()) return c.fsErr(r);
        return c.ok("%d", sink.n);
    }
    bool set = !strcmp(op, "set"), unset = !strcmp(op, "unset");
    if (!set && !unset) return c.fail("usage", "secret list | set <name> <value> | unset <name>");
    const char *name = c.arg(1);
    if (!fs::secretName(name)) return c.fail("usage", "a secret's name is letters, digits, '.', '_' or '-' (up to 40)");
    if (set && !c.has(2)) return c.fail("usage", "secret set <name> <value>");
    const char *v = set ? c.arg(2) : "";
    size_t n = strlen(v);
    if (set && !n) return c.fail("usage", "an empty value: use secret unset");
    fs::Result r = fs::setSecret(name, v, n);
    if (!r.ok()) return c.fsErr(r);
    return set ? c.ok("%s %u bytes", name, (unsigned)n) : c.ok("%s removed", name);
}

Res doMem(Call &c) {
    mem::dump([](const char *l, void *ctx) { static_cast<Call *>(ctx)->line(l); }, &c);
    return c.ok();
}

Res doPerf(Call &c) {   // stats since the last "perf", then reset
    char l[cmd::LINE];
    app().perfReport(l, sizeof l);
    c.line(l);
    return c.ok();
}

Res doFps(Call &c) {   // fps <ms per frame>: 33 = the normal cap, 0 = as fast as it goes
    int ms = c.num(0, 33);
    if (ms < 0) return c.fail("usage", "fps <ms>: 0 or more");
    app().frameMs = (uint32_t)ms;
    return c.ok();
}

const char *const SETTING_KEYS[] = {"language", "brightness", "volume", "clicks", "autosave", "sleep", "steps", "netchats"};

Res doSet(Call &c) {
    if (!c.has(0)) {
        for (const char *k : SETTING_KEYS) {
            char v[config::VALUE];
            config::get(k, v, sizeof v);
            c.fmt("SET %s=%s", k, v);
        }
        return c.ok();
    }
    if (!c.has(1) || !*c.arg(1)) return c.fail("usage", "set <key> <value>");
    char why[80];
    if (!config::set(c.arg(0), c.arg(1), why, sizeof why)) return c.fail("refused", "%s", why);
    app().invalidate();
    return c.ok("%s=%s", c.arg(0), c.arg(1));
}

Res doRadio(Call &c) {   // the Wi-Fi radio without a connection
    const char *a = c.arg(0);
    bool on = !strcmp(a, "on");
    if (!on && strcmp(a, "off")) return c.fail("usage", "radio on|off");
    if (!hal::radio(on)) return c.fail("io", "the radio did not switch %s", a);   // the hal counts what it took (D111)
    return c.ok("radio=%s heap=%d", on ? "on" : "off", hal::freeHeap());
}

// agent: what the mascot's question under way is doing, or stop it (a person's word, D74)
Res doAgent(Call &c) {
    const char *a = c.arg(0);
    if (!strcmp(a, "stop")) {
        if (!agent::busy()) return c.ok("idle");
        agent::stop();
        return c.ok("stopping");
    }
    if (!strcmp(a, "pause") || !strcmp(a, "resume")) {   // D101: between steps, then on
        if (!agent::busy()) return c.ok("idle");
        if (*a == 'p') agent::pause();
        else agent::resume();
        return c.ok("%s", *a == 'p' ? "pausing" : "resumed");
    }
    if (strcmp(a, "status")) return c.fail("usage", "agent status|stop|pause|resume");
    char line[256];
    agent::statusLine(line, sizeof line);
    return c.ok("%s", line);
}

// xtask: the feiyu task runs a command line through the table, as the agent's sh will
void xtaskJob(const char *line) {
    uint32_t t0 = hal::ms();
    Res r = cmd::run(line, fs::Id{}, *cmd::console());
    char msg[cmd::LINE];
    snprintf(msg, sizeof msg, "XTASK %s task=%s core=%d wait=%ums line=%s", cmd::resName(r), os::currentName(), os::currentCore(),
             (unsigned)(hal::ms() - t0), strncmp(line, "secret ", 7) ? line : "secret ...");
    consoleWrite(msg);
}

// net up | net get <url>: the network layer by hand (Wi-Fi, TLS, a whole reply), on the feiyu task
void *lentHere = nullptr;   // net lend: the block held between the two commands

void netJob(const char *arg) {
    char msg[cmd::LINE], why[112] = "";
    if (!strncmp(arg, "lend ", 5)) {   // what a TLS connection does (D79), without one: for testing
        int kib = atoi(arg + 5);
        if (kib > 0 && !lentHere) {
            lentHere = mem::borrow((uint32_t)kib * 1024);
            snprintf(msg, sizeof msg, "NET lend %s bytes=%d", lentHere ? "ok" : "refused", kib * 1024);
        } else {
            mem::giveBack(lentHere);
            snprintf(msg, sizeof msg, "NET lend back=%s", lentHere ? "yes" : "none");
            lentHere = nullptr;
        }
        consoleWrite(msg);
        return;
    }
    if (!strcmp(arg, "off") || !strcmp(arg, "on")) {
        net::setEnabled(arg[1] == 'n');
        snprintf(msg, sizeof msg, "NET %s", arg);
        consoleWrite(msg);
        return;
    }
    uint32_t t0 = hal::ms();
    if (!net::up(20000, why, sizeof why)) {
        snprintf(msg, sizeof msg, "NET up failed ms=%u why=%s", (unsigned)(hal::ms() - t0), why);
        consoleWrite(msg);
        return;
    }
    uint32_t tUp = hal::ms() - t0;
    if (!strncmp(arg, "post ", 5)) {   // a body made in memory (no card): what sending alone costs the heap
        char url[128], what[96] = "";
        unsigned n = 0;
        if (sscanf(arg + 5, "%127s %95s", url, what) != 2) what[0] = 0;
        // @<file>: the body read from the card 512 bytes at a time while it goes out (as the mascot's requests)
        const char *file = what[0] == '@' ? what + 1 : nullptr;
        if (!file) n = (unsigned)atoi(what);
        fs::Result fr;
        if (file) n = (unsigned)fs::size(fs::Id{fs::Who::System, nullptr}, file, fr);
        struct Gen : net::Body {
            size_t n;
            const char *file;
            size_t length() override { return n; }
            bool write(net::Conn &c) override {
                char *b = static_cast<char *>(malloc(4096));   // whole TLS records, as the mascot's requests
                if (!b) return false;
                struct Free {
                    char *p;
                    ~Free() { free(p); }
                } f{b};
                const size_t cap = 4096;
                memset(b, 'x', cap);
                for (size_t at = 0; at < n;) {
                    size_t k = n - at < cap ? n - at : cap;
                    if (file) {
                        fs::Result r;
                        int got = fs::readAt(fs::Id{fs::Who::System, nullptr}, file, (uint32_t)at, b, (int)k, r);
                        if (got <= 0) return false;
                        k = (size_t)got;
                    }
                    if (!c.write(b, k)) return false;
                    at += k;
                }
                return true;
            }
        } body;
        body.n = n, body.file = file;
        struct S : net::Sink {
            bool data(const char *, size_t) override { return true; }
            void reset() override {}
        } sink;
        net::Request rq;
        rq.url = url;
        rq.method = "POST";
        rq.body = &body;
        rq.timeoutMs = 15000;
        int before = hal::heapMinFree();
        net::Result r = net::fetch(rq, sink);
        snprintf(msg, sizeof msg, "NET post %s status=%d bytes=%u sent=%u boot_min_before=%d after_open=%d after_send=%d after=%d",
                 net::errName(r.err), r.status, (unsigned)r.bytes, n, before, r.bootMinOpen, r.bootMinSent, r.bootMinEnd);
    } else if (!strncmp(arg, "get ", 4)) {
        struct S : net::Sink {
            char head[48];
            size_t n = 0;
            bool data(const char *p, size_t k) override {
                for (size_t i = 0; i < k && n + 1 < sizeof head; ++i) head[n++] = p[i] >= 32 && p[i] < 127 ? p[i] : '.';
                head[n] = 0;
                return true;
            }
            void reset() override { n = 0, head[0] = 0; }
        } sink;
        sink.head[0] = 0;
        net::Request rq;
        rq.url = arg + 4;
        rq.timeoutMs = 15000;
        uint32_t t1 = hal::ms();
        net::Result r = net::fetch(rq, sink);
        snprintf(msg, sizeof msg, "NET get %s status=%d bytes=%u attempts=%d up_ms=%u ms=%u heap=%u why=%s head=%s", net::errName(r.err),
                 r.status, (unsigned)r.bytes, r.attempts, (unsigned)tUp, (unsigned)(hal::ms() - t1), (unsigned)hal::freeHeap(), r.why,
                 sink.head);
    } else
        snprintf(msg, sizeof msg, "NET up ok ms=%u heap=%u", (unsigned)tUp, (unsigned)hal::freeHeap());
    consoleWrite(msg);
}

Res doNet(Call &c) {
    char arg[tasks::JOB_ARG];
    const char *op = c.arg(0);
    bool fit = true;
    if (!strcmp(op, "up") || !strcmp(op, "off") || !strcmp(op, "on")) fit = text::copy(arg, sizeof arg, op);
    else if (!strcmp(op, "get") && c.has(1)) fit = text::format(arg, sizeof arg, "get %s", c.arg(1));
    else if (!strcmp(op, "post") && c.has(2)) fit = text::format(arg, sizeof arg, "post %s %s", c.arg(1), c.arg(2));
    else if (!strcmp(op, "lend") && c.has(1)) fit = text::format(arg, sizeof arg, "lend %d", atoi(c.arg(1)));
    else if (!strcmp(op, "keep")) {   // keep-alive on or off, or how it went (12-02)
        if (c.has(1)) net::setKeep(!strcmp(c.arg(1), "on"));
        uint32_t opened, reused;
        net::keepStats(opened, reused);
        return c.ok("keep %s opened=%u reused=%u kept=%d", net::keepEnabled() ? "on" : "off", (unsigned)opened, (unsigned)reused,
                    net::kept() ? 1 : 0);
    }
    else return c.fail("usage", "net up | net get <url> | net post <url> <bytes> | net off | net on | net lend <KiB>|0 | net keep [on|off]");
    if (!fit) return c.fail("too-long", "the url is too long: a job on the feiyu task takes at most %d bytes", tasks::JOB_ARG - 1);
    if (!tasks::feiyu(netJob, arg)) return c.fail("busy", "the feiyu task's queue is full");
    return c.ok("queued");
}

Res doHtrace(Call &c) {   // the memory hunt (core/mem/htrace.h)
    const char *op = c.arg(0);
    char why[96];
    if (!strcmp(op, "start")) return htrace::start(why, sizeof why) ? c.ok("tracing") : c.fail("unavailable", "%s", why);
    if (!strcmp(op, "stop")) return htrace::stop(), c.ok("stopped");
    if (!strcmp(op, "dump")) {
        if (!htrace::available()) return c.fail("unavailable", "not in this build (needs the heap-tracing libs)");
        htrace::dump([](const char *l, void *ctx) { static_cast<Call *>(ctx)->line(l); }, &c);
        return c.ok();
    }
    return c.fail("usage", "htrace start | stop | dump");
}

Res doPhone(Call &c) {   // the phone setup (core/net/setup.h, D92)
    const char *op = c.arg(0);
    if (!strcmp(op, "start")) return setup::start(), c.ok("starting");
    if (!strcmp(op, "stop")) return setup::stop(), c.ok("stopping");
    if (!strcmp(op, "status")) {
        const setup::Shown &s = setup::shown();
        char code[80], url[40];
        setup::joinCode(code, sizeof code);
        setup::pageUrl(url, sizeof url);
        c.fmt("PHONE state=%s ssid=%s clients=%d last=%s", setup::stateName(setup::state()), s.ssid, s.clients, s.last[0] ? s.last : "-");
        if (setup::state() == setup::State::On) c.fmt("PHONE join=%s url=%s", code, url);
        return c.ok();
    }
    if (!strcmp(op, "req")) {   // as a phone would: the page's request handled here (it reaches the card)
        if (!tasks::onStorage()) return Res::Defer;
        hal::WebReq rq{c.arg(1, "GET"), c.arg(2, "/"), c.arg(3, "")};
        hal::WebRes res;
        setup::handle(rq, res, nullptr);
        size_t len = res.len ? res.len : strlen(res.body);
        c.fmt("PHONE %d %s %u", res.code, res.type, (unsigned)len);
        bool json = !strncmp(res.type, "application/json", 16);
        c.fmt("| %.*s", json ? (int)(len < 600 ? len : 600) : (int)(len < 120 ? len : 120), res.body);
        return c.ok();
    }
    return c.fail("usage", "phone start | stop | status | req <GET|POST> <path> [body]");
}

Res doXtask(Call &c) {
    if (!tasks::fits(c.arg(0)))   // D125 (A6): it was cut
        return c.fail("too-long", "the line is %u bytes; a job on the feiyu task takes at most %d", (unsigned)strlen(c.arg(0)), tasks::JOB_ARG - 1);
    if (!tasks::feiyu(xtaskJob, c.arg(0))) return c.fail("busy", "the feiyu task's queue is full");
    return c.ok("queued");
}

Res doAs(Call &c) {   // the file tree and the table check who asks
    const char *who = c.arg(0);
    fs::Id id;
    char cart[32] = "";
    if (!strncmp(who, "cart:", 5) || !strcmp(who, "cart")) {
        id.who = fs::Who::Cart;
        snprintf(cart, sizeof cart, "%s", who[4] == ':' ? who + 5 : "");
        id.cart = cart;
    } else if (!fs::whoByName(who, id.who) || id.who == fs::Who::System)
        return c.fail("usage", "as <human|agent|cart[:name]> <command>");
    Res r = cmd::run(c.arg(1), id, *c.out);
    c.said = true;   // the inner command wrote (or will write) the status line
    return r;
}

const Arg A_HELP[] = {{"name", Kind::Word, true, "命令名；debug 列出调试命令；缺省列出命令索引"}};
const Arg A_SET[] = {{"key", Kind::Word, true, "设置项：language（zh|en）brightness volume（0–10）clicks autosave（on|off）sleep（息屏：off 30s 1m 2m 5m 10m）netchats（联网卡带每张每天和模型对话的次数，缺省 100，D141）looks（每天用 look 看画面的次数，缺省 30，D145）"},
                     {"value", Kind::Text, true, "新值"}};
const Arg A_AGENT[] = {{"op", Kind::Word, false, "status 或 stop"}};
const Arg A_ONOFF[] = {{"state", Kind::Word, false, "on 或 off"}};
const Arg A_FPS[] = {{"ms", Kind::Int, false, "每帧最短毫秒数：33 为正常的 30 帧，0 为不限"}};
const Arg A_SECRET[] = {{"op", Kind::Word, false, "list、set 或 unset"},
                        {"name", Kind::Word, true, "密钥名，如 wifi.ssid、deepseek.key"},
                        {"value", Kind::Text, true, "set 的值；不会回显，也不进日志"}};
const Arg A_NET[] = {{"op", Kind::Word, false, "up、get、post、off、on 或 lend"},
                     {"url", Kind::Word, true, "get / post 的 http:// 或 https:// 地址；lend 的 KiB（0 还回去）"},
                     {"bytes", Kind::Word, true, "post：正文字节数（内存里生成，不读卡），或 @<文件>（边读卡边发，同肥鱼的请求）"}};
const Arg A_PHONE[] = {{"op", Kind::Word, false, "start、stop、status 或 req"},
                       {"method", Kind::Word, true, "req：GET 或 POST"},
                       {"path", Kind::Word, true, "req：路径，如 /api/state"},
                       {"body", Kind::Text, true, "req：POST 的正文，a=b&c=d"}};
const Arg A_HTRACE[] = {{"op", Kind::Word, false, "start、stop 或 dump"}};
const Arg A_XTASK[] = {{"line", Kind::Line, false, "一条完整的命令行"}};
const Arg A_AS[] = {{"who", Kind::Word, false, "human、agent、cart 或 cart:<卡带名>"}, {"line", Kind::Line, false, "一条完整的命令行"}};

constexpr uint8_t HA = cmd::HUMAN | cmd::AGENT;

const Cmd SYS[] = {
    {"help", A_HELP, 1, HA, Cat::System, cmd::F_LOOK, "命令索引；help <命令> 看一条命令的说明",
     "不带参数时输出命令索引，与 /docs/README.md 里的索引逐行相同；help <命令> 输出与 /docs/cmd/<命令>.md 相同的说明。"
     "两者都由固件里的命令表生成。",
     "help\nhelp read", doHelp},
    {"version", nullptr, 0, cmd::HUMAN | cmd::AGENT | cmd::CART, Cat::System, 0, "固件版本", "输出 VERSION <版本号>。",
     "version", doVersion},
    {"mem", nullptr, 0, HA, Cat::System, cmd::F_FRONT, "内存分区、堆与任务栈",
     "每行以 MEM 开头：各内存区（game net storage agent voice）的大小、已用、峰值，开机各阶段的空闲堆，"
     "预留是否还放得下（budget … fits=yes|no），当前堆与最大连续块，各任务栈的峰值。"
     "/sys/status 的末尾是同样的内容。",
     "mem", doMem},
    {"perf", nullptr, 0, HA, Cat::System, cmd::F_FRONT, "上次 perf 以来的帧率与绘制耗时",
     "输出 PERF route=<页面> fps=<帧率> draw=<平均绘制> present=<平均推屏> max=<最长一帧> frames=<帧数> span=<时长> "
     "cap=<帧间隔上限> heap=<空闲堆>，然后清零重新计。量一段时间的帧率：先 perf，等一会儿，再 perf。",
     "perf", doPerf},
    {"set", A_SET, 2, cmd::HUMAN, Cat::System, cmd::F_FRONT, "查看或修改设置",
     "不带参数：每项一行 SET <键>=<值>。带键和值：改这一项，语言、亮度、音量当场生效，"
     "1 秒后写回 /config/settings.cfg（没插卡时只留在内存里）。",
     "set\nset language en", doSet},
    {"secret", A_SECRET, 3, cmd::HUMAN, Cat::System, 0, "设置或列出密钥（Wi-Fi、模型服务的 key）",
     "密钥存在卡上 /feiyu/secrets/<名>，一个密钥一个文件，不在文件树里，谁都读不到（D33）；只有固件里联网的代码按名取用。"
     "secret list 每个密钥一行 SECRET <名> <字节数>，不输出值；secret set 写入或替换，回 OK <名> <字节数>；"
     "secret unset 删除。只有人在串口上能用，肥鱼和卡带都不能调。用到的名字：wifi.ssid wifi.password deepseek.key "
     "qwen.key openrouter.key。",
     "secret list\nsecret set wifi.ssid \"my network\"\nsecret unset openrouter.key", doSecret},
    {"agent", A_AGENT, 1, cmd::HUMAN, Cat::System, 0, "看肥鱼手上的任务做到哪，或让它停下",
     "agent status 输出一行 OK agent state=… round=… seconds=… compactions=…（同 /sys/status 的 agent 行）。"
     "agent stop 让肥鱼做完当前这一步就停，回 OK stopping（手上没有任务时回 OK idle）；长任务没有步数和时间上限，只有人能叫停。"
     "任务笔记留在 /agent/task.md，下次问它可以接着做。agent pause 让她做完当前这一步就原地等着（回 OK pausing），"
     "agent resume 接着做；暂停时问她的话会加进她的对话并让她接着做（D101）。",
     "agent status\nagent stop\nagent pause\nagent resume", doAgent},
    {"radio", A_ONOFF, 1, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "打开或关闭 Wi-Fi 射频（不连网）",
     "只开射频、不连接任何网络，用来量射频占的内存（记到 net 区）。", "radio on", doRadio},
    {"fps", A_FPS, 1, cmd::HUMAN, Cat::Debug, cmd::F_FRONT, "设置帧间隔上限", "测性能用：0 让前台任务尽快出帧。",
     "fps 0", doFps},
    {"phone", A_PHONE, 4, cmd::HUMAN, Cat::Debug, 0, "手机扫码配置（热点 + 网页）",
     "start 开热点和配置网页（设置里的「手机配置」也是它）；stop 关掉并去连 Wi-Fi；status 打出状态、加入热点的二维码内容"
     "和网页地址；req 像手机那样请求网页（桌面测试用），打出状态码、类型、长度和回复的开头。",
     "phone start\nphone status\nphone req POST /api/wifi \"ssid=home&password=12345678\"", doPhone},
    {"htrace", A_HTRACE, 1, cmd::HUMAN, Cat::Debug, 0, "堆追踪：找出空闲堆最低时谁占着内存",
     "只在用带堆追踪的库编的调试固件里有效。start 开始记录每次分配（记录放在游戏区），一个高优先级任务每毫秒看一次空闲堆；"
     "stop 停止；dump 打出最低点那一刻还活着的分配，每行 HT <字节> <调用地址…>，地址用 addr2line 对固件的 elf 换成函数名。",
     "htrace start\nhtrace dump", doHtrace},
    {"net", A_NET, 3, cmd::HUMAN, Cat::Debug, 0, "手动测网络：连 Wi-Fi，或取一个网址",
     "在肥鱼任务上执行，立刻返回 OK queued。net up 用密钥 wifi.ssid / wifi.password 连 Wi-Fi，做完打一行 "
     "NET up ok|failed ms=<耗时>；net get 再取整个回复（证书按内置证书包校验），打一行 NET get <ok|错误> status=<状态码> "
     "bytes=<字节数> attempts=<尝试次数> ms=<耗时> heap=<空闲堆> head=<回复开头>。net off 断开 Wi-Fi 并拒绝再连（飞行模式），"
     "net on 恢复；各打一行 NET off|on。net lend <KiB> 像 TLS 连接那样向游戏区借一块（D79：没有卡带在运行时，工作台的卡带存储挂起），"
     "打一行 NET lend ok|refused bytes=…；net lend 0 还回去，打 NET lend back=yes|none。测试用。",
     "net up\nnet get https://api.deepseek.com/\nnet off", doNet},
    {"xtask", A_XTASK, 1, cmd::HUMAN, Cat::Debug, 0, "让肥鱼任务执行一条命令",
     "把命令行交给肥鱼任务，经命令表执行（界面命令再排进前台任务），和以后肥鱼的 sh 走同一条路。"
     "立刻返回 OK queued；做完后另打一行 XTASK <ok|failed|queued> task=… core=… wait=<毫秒> line=<命令行>。",
     "xtask go settings", doXtask},
    {"as", A_AS, 2, cmd::HUMAN, Cat::Debug, 0, "以另一个身份执行一条命令",
     "用来测权限：命令表按 who 检查谁能调用，文件树按 who 检查谁能读写。",
     "as agent read /secrets/x\nas cart:tidal ls /saves/tidal", doAs},
};

}  // namespace

void registerSys() { cmd::addTable(SYS, sizeof SYS / sizeof SYS[0]); }

}  // namespace fy::console
