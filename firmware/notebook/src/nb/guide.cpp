#include "guide.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../core/app/app.h"
#include "../core/cmd/cmd.h"
#include "../core/fs/card.h"
#include "../core/fs/config.h"
#include "../core/fs/fs.h"
#include "../core/hal/os.h"
#include "../core/net/wifi.h"
#include "../core/task/tasks.h"
#include "../core/ui/i18n.h"
#include "../core/version.h"
#include "orient.h"
#include "pages.h"
#include "worker.h"

namespace fy::nb::guide {

namespace {

// ---- which secrets are set: their names listed on the storage task (never their values)
std::atomic<bool> known{false}, wifiSet{false}, llmSet{false}, asrSet{false}, listing{false};
std::atomic<uint32_t> listed{0};   // fs::secretsVersion() when last listed

struct Names : fs::Sink {   // "name bytes" lines
    bool wifi = false, llm = false, asr = false;
    void put(const char *s, size_t n, bool) override {
        char l[64];
        snprintf(l, sizeof l, "%.*s", (int)(n < sizeof l - 1 ? n : sizeof l - 1), s);
        char *sp = strchr(l, ' ');
        if (!sp || atoi(sp + 1) <= 0) return;
        *sp = 0;
        size_t k = strlen(l);
        if (!strncmp(l, "wifi", 4) && k > 5 && !strcmp(l + k - 5, ".ssid")) wifi = true;   // wifi.ssid, wifi1.ssid ...
        else if (!strcmp(l, "deepseek.key")) llm = true;
        else if (!strcmp(l, "qwen.key")) asr = true;
    }
};

void listJob(const char *) {
    uint32_t v = fs::secretsVersion();
    Names n;
    fs::Result r = fs::listSecrets(n);
    if (r.ok() || card::state() == card::State::Mounted) {   // no secrets folder yet: none set
        wifiSet = n.wifi, llmSet = n.llm, asrSet = n.asr;
        listed = v, known = true;
    }
    listing = false;
}

// front task: listed again when a secret changed (the phone setup, `secret set`), once the card is up
void relist() {
    if (listing || (known && listed == fs::secretsVersion()) || card::state() != card::State::Mounted) return;
    listing = true;
    if (!tasks::storage(listJob, "")) listing = false;
}

// ---- the manual: one topic a block, short lines (what a person asks her about)
struct Topic {
    const char *name, *about;
    const char *lines;   // '\n' between lines
};
const Topic TOPICS[] = {
    {"录音", "怎么记一句话",
     "按住 G0（侧键）或 Tab 说话，松开就存；竖屏时是 ' 键。\n"
     "录音先进收件箱保住，联网后再转写、写进当天日志、整理成笔记。\n"
     "一次最长约 5 分钟；屏幕上的音量条不动，说明麦克风没听到声音。\n"
     "N 键打字记一条，和说的一样处理。"},
    {"收件箱", "录下的话去了哪",
     "I 键打开收件箱：每条录音或打字一行，显示状态（等网络、转写、整理、已记、失败）。\n"
     "Enter 打开一条，能看到原话，交给肥鱼的还能看到她做了什么。\n"
     "失败的条目原话还在，联网后会自动重试，也可以让肥鱼 nb retry。"},
    {"笔记", "笔记存在哪、怎么看",
     "O 键打开笔记库：按分类列出笔记；笔记里 ↑↓ 选 [[链接]]，Enter 跳过去，` 一层层退回。\n"
     "卡上的位置：/feiyu-notebook/saves/nb/，用 Obsidian 直接打开。分类表在 分类.md，可以自己改。\n"
     "原话一字不改留在 日志/年-月/日期.md，每篇笔记都链回日志里那一段。"},
    {"待办", "待办怎么记、怎么打钩",
     "说「明天给妈妈打电话」这类话会变成待办，相对日期按说话那天换算。\n"
     "首页（H 键）列出没打钩的待办，有日期的在前。\n"
     "让肥鱼打钩、改日期、删一条都行；格式是 Obsidian Tasks：- [ ] 内容 📅 日期。"},
    {"肥鱼", "能让她做什么",
     "轻点 G0 / Tab 打开肥鱼页，对她说话或打字。\n"
     "她能找笔记、打开某篇、给待办打钩、加一条、列出要做的事、联网搜索、改语言亮度方向。\n"
     "断网时问她，她会说联网后再做，联网后自己接着做。"},
    {"按键", "各个按键",
     "按住 G0 / Tab：说话；轻点：肥鱼页。` ：返回。H 或 Fn+M：首页。\n"
     "I：收件箱；O：笔记库；N：打字记。Fn+S：设置；Fn+R：横屏 / 竖屏 / 跟着重力。\n"
     "Fn+H：本页的按键说明。竖屏时按键换到键盘右半边（' 是说话键，Del 是返回）。"},
    {"设置", "设置里有什么",
     "Fn+S 打开设置：语言、屏幕方向、亮度、手机设置、Wi-Fi 状态、两个密钥填没填、版本。\n"
     "←→ 或 Enter 改，马上生效并保存。\n"
     "语言、亮度、屏幕方向也可以让肥鱼改（sys set）。"},
    {"联网", "怎么连 Wi-Fi",
     "Fn+S → 手机设置：手机扫屏幕上的二维码连上设备的热点，多数手机会自己弹出设置页；没弹出就按 ; 换成网页的码再扫，或在浏览器打开 192.168.4.1。\n"
     "在网页上填 Wi-Fi 名称和密码（可以存几个），填完设备自己去连。\n"
     "连不上时先确认是 2.4 GHz 的网络、密码对、设备离路由器不远。"},
    {"密钥", "两个密钥是什么、去哪填",
     "要两个密钥，都在 Fn+S → 手机设置 的网页上填：\n"
     "DeepSeek（deepseek.key）：整理笔记、和肥鱼对话、联网搜索。在 DeepSeek 开放平台创建。\n"
     "通义千问（qwen.key）：语音转文字。在阿里云百炼（中国内地）创建，国际站的密钥用不了。\n"
     "两个都按用量计费，没余额时会提示调用失败。密钥存在卡上 /feiyu-notebook/secrets/，别把卡借给别人。"},
    {"离线", "没网能做什么",
     "录音、打字记、看笔记、链接跳转、设置都不用联网。\n"
     "没网时录下的话留在收件箱，联网后按顺序转写、整理。"},
    {"卡", "TF 卡",
     "笔记、录音、设置、密钥都在 TF 卡的 /feiyu-notebook/ 下；没插卡或卡坏了，首页会说。\n"
     "换卡前先关机；电池和 USB 同时供电时拔卡可能写坏文件。"},
};
constexpr int NTOPICS = sizeof TOPICS / sizeof TOPICS[0];

void lines(cmd::Call &c, const char *text) {
    char l[400];
    for (const char *p = text; *p;) {
        const char *nl = strchr(p, '\n');
        int n = nl ? (int)(nl - p) : (int)strlen(p);
        snprintf(l, sizeof l, "| %.*s", n, p);
        c.line(l);
        p += n + (nl ? 1 : 0);
    }
}

// ---- the settings she may change (the rest are the person's: Wi-Fi and keys never)
const char *orientWord(orient::Mode m) { return m == orient::PORTRAIT ? "portrait" : m == orient::LANDSCAPE ? "landscape" : "auto"; }

cmd::Res doHelp(cmd::Call &c) {
    const char *t = c.arg(1);
    if (!*t) {
        c.line("| 说明书的主题（sys help <主题>）：");
        for (const Topic &x : TOPICS) c.fmt("| %s：%s", x.name, x.about);
        return c.ok("topics=%d", NTOPICS);
    }
    for (const Topic &x : TOPICS)
        if (!strcmp(x.name, t)) return lines(c, x.lines), c.ok();
    for (const Topic &x : TOPICS)   // a word of it: the first topic that mentions it
        if (strstr(x.name, t) || strstr(x.about, t) || strstr(x.lines, t)) return c.fmt("| （%s）", x.name), lines(c, x.lines), c.ok();
    return c.fail("no-topic", "没有「%s」这个主题；sys help 看全部主题", t);
}

cmd::Res doSetting(cmd::Call &c) {
    const char *k = c.arg(1), *v = c.arg(2);
    if (!*k) {
        char lang[8];
        config::get("language", lang, sizeof lang);
        c.fmt("| language=%s（zh 中文 / en English）", lang[0] ? lang : "zh");
        c.fmt("| brightness=%d（0～10）", config::getInt("brightness", 7));
        c.fmt("| screen=%s（auto 跟着重力 / landscape 锁横屏 / portrait 锁竖屏）", orientWord(orient::mode()));
        c.line("| Wi-Fi 和密钥不在这里：只能用户自己在 Fn+S → 手机设置 里填");
        return c.ok();
    }
    if (strstr(k, "wifi") || strstr(k, "Wi-Fi") || strstr(k, "key") || strstr(k, "密") || strstr(k, "secret"))
        return c.fail("refused", "Wi-Fi 和密钥只能用户自己填：Fn+S → 手机设置，手机扫码后在网页上填");
    if (!*v) return c.fail("usage", "sys set <language|brightness|screen> <值>");
    if (!strcmp(k, "language")) {
        if (strcmp(v, "zh") && strcmp(v, "en")) return c.fail("usage", "language zh 或 en");
        config::set("language", v);
        config::apply();
        nb::refresh();   // every page's words again
    } else if (!strcmp(k, "brightness")) {
        char *end;
        long b = strtol(v, &end, 10);
        if (*end || b < 0 || b > 10) return c.fail("usage", "brightness 0～10");
        config::setInt("brightness", (int)b);
        config::apply();
    } else if (!strcmp(k, "screen")) {
        orient::Mode m = !strcmp(v, "auto") ? orient::AUTO : !strcmp(v, "landscape") ? orient::LANDSCAPE : !strcmp(v, "portrait") ? orient::PORTRAIT : (orient::Mode)-1;
        if ((int)m < 0) return c.fail("usage", "screen auto、landscape 或 portrait");
        orient::set(m, true);
    } else
        return c.fail("usage", "能改的只有 language、brightness、screen");
    app().invalidate();
    return c.ok("%s=%s", k, v);
}

cmd::Res doCheck(cmd::Call &c) {
    relist();
    Have h = have();
    const char *ws;
    switch (wifi::state()) {
    case wifi::State::Up: ws = "已连接"; break;
    case wifi::State::Connecting: ws = "连接中"; break;
    case wifi::State::NotSet: ws = "没设置"; break;
    case wifi::State::Failed: ws = "连不上"; break;
    default: ws = "关";
    }
    int f = wifi::failures();
    if (h.known && !h.wifi) c.fmt("| Wi-Fi：%s（没存任何网络）", ws);   // never its name
    else if (f && wifi::state() != wifi::State::Up) c.fmt("| Wi-Fi：%s（存过的网络已经连续 %d 次没连上）", ws, f);
    else c.fmt("| Wi-Fi：%s", ws);
    if (h.known) {
        c.fmt("| DeepSeek 密钥（整理、对话、搜索）：%s", h.llm ? "已填" : "没填");
        c.fmt("| 通义千问密钥（语音转文字）：%s", h.asr ? "已填" : "没填");
    } else
        c.line("| 密钥：还没查到（卡还没准备好）");
    c.fmt("| TF 卡：%s", card::stateName(card::state()));
    c.fmt("| 收件箱：%s", worker::activity()[0] ? worker::activity() : "空闲");
    c.fmt("| 版本：%s", FY_VERSION);
    const char *g = hint();
    if (g[0]) c.fmt("| 要做的：%s", g);
    return c.ok("%s", g[0] ? "needs-setup" : "ready");
}

cmd::Res doSys(cmd::Call &c) {
    const char *op = c.arg(0);
    if (!strcmp(op, "help")) return doHelp(c);
    if (!strcmp(op, "set")) return doSetting(c);
    if (!strcmp(op, "check")) return doCheck(c);
    return c.fail("usage", "sys help [主题] | sys set [项 值] | sys check");
}

const cmd::Arg A_SYS[] = {{"op", cmd::Kind::Word, false, "help、set 或 check"},
                          {"what", cmd::Kind::Word, true, "help：主题；set：language、brightness 或 screen"},
                          {"value", cmd::Kind::Word, true, "set：新的值"}};

const cmd::Cmd CMDS[] = {
    {"sys", A_SYS, 3, cmd::HUMAN | cmd::AGENT, cmd::Cat::System, cmd::F_FRONT, "肥鱼笔记本的说明书、设置检查、改设置（肥鱼的工具）",
     "sys help：说明书的主题列表；sys help <主题>：这个主题的说明（主题名或里面的一个词）。"
     "sys check：Wi-Fi、两个密钥填没填（只说填没填，从不给出值和网络名）、TF 卡、收件箱、版本，还缺什么就说要做的；最后一行 OK ready 或 OK needs-setup。"
     "sys set：能改的设置和现在的值；sys set language zh|en、sys set brightness 0～10、sys set screen auto|landscape|portrait，当场生效并保存。"
     "Wi-Fi 和密钥不能用 sys set 改，只能用户自己在 Fn+S → 手机设置 里填。",
     "sys help\nsys help 密钥\nsys check\nsys set brightness 5\nsys set language en", doSys},
};

}  // namespace

Have have() {
    relist();
    Have h;
    h.known = known, h.wifi = wifiSet, h.llm = llmSet, h.asr = asrSet;
    return h;
}

const char *hint() {
    Have h = have();
    if (!h.known) return "";
    if (!h.wifi && (!h.llm || !h.asr)) return tr("Fn+S 去设置：先连 Wi-Fi、填两个密钥", "Fn+S to set up: Wi-Fi and the two keys");
    if (!h.wifi) return tr("Fn+S 去设置：连 Wi-Fi", "Fn+S to set up Wi-Fi");
    if (!h.llm && !h.asr) return tr("Fn+S 去设置：填两个密钥", "Fn+S to set up the two keys");
    if (!h.llm) return tr("Fn+S 去设置：缺 DeepSeek 密钥（整理、对话）", "Fn+S: the DeepSeek key is missing (notes, talking)");
    if (!h.asr) return tr("Fn+S 去设置：缺通义千问密钥（语音转文字）", "Fn+S: the Qwen key is missing (speech to text)");
    if (wifi::state() != wifi::State::Up && wifi::failures() >= 2) return tr("Wi-Fi 连不上：Fn+S 看看", "Wi-Fi won't connect: see Fn+S");
    return "";
}

void registerCommands() { cmd::addTable(CMDS, sizeof CMDS / sizeof CMDS[0]); }

}  // namespace fy::nb::guide
