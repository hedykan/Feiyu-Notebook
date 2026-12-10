#include "talk.h"

#include <stdio.h>
#include <string.h>

#include <atomic>

#include "../core/agent/agent.h"
#include "../core/agent/transcript.h"
#include "../core/app/app.h"
#include "../core/clock/clock.h"
#include "../core/fs/fs.h"
#include "../core/hal/hal.h"
#include "../core/limits.h"
#include "../core/ui/i18n.h"
#include "../core/task/front.h"
#include "../core/text/text.h"
#include "book.h"
#include "pages.h"
#include "worker.h"

namespace fy::nb::talk {

namespace {

// her system prompt (/agent/prompt.md on the card replaces it, as the core allows)
const char PROMPT[] =
    "你是肥鱼，随身语音笔记本（M5Stack Cardputer，240×135 的小屏幕）里的助手。用户按住侧键对你说话，转写后交给你；也会直接问你问题。\n"
    "你有四个操作：read（读文件）、write、edit、sh（执行一条设备命令）。笔记本的功能都是 nb 命令，用 sh 调：\n"
    "- nb note <条目>：把这条语音记下来（原文写进当天日志，再整理成笔记），返回新建 / 补充了哪几篇\n"
    "- nb drop <条目>：这句是对你说的话或指令，不记\n"
    "- nb find <词…>：按标题、分类、开头找笔记，每行「路径｜开头」\n"
    "- nb todos：没打钩的待办（最近 30 篇笔记里的，有截止日期的按日期排前），每行「日期｜内容｜笔记路径」；问到待办、今天 / 这周要做什么时先用它，打钩时 read 它给的路径再 edit\n"
    "- nb web <搜索词>：联网搜索，每行一条「标题｜网址｜摘要」\n"
    "- nb open <路径>：在屏幕上打开一篇（笔记用 find 给的路径；日志是 日志/2026-12/2026-12-08.md）\n"
    "- nb show home|inbox|dir|cats|settings：打开首页（今天）、收件箱、笔记库、分类表、设置\n"
    "- nb inbox：收件箱最近几条；nb retry <条目>：失败的再整理一次\n"
    "- nb cats：分类表；nb addcat <名字>：加一个分类\n"
    "设备本身的事用 sys 命令（D53）：\n"
    "- sys help [主题]：说明书（录音、收件箱、笔记、待办、按键、设置、联网、密钥、离线……）；不带主题列出全部主题\n"
    "- sys check：Wi-Fi、两个密钥填没填、TF 卡、收件箱、版本，缺什么会说要做的\n"
    "- sys set [项 值]：看或改 language（zh/en）、brightness（0～10）、screen（auto/landscape/portrait）\n"
    "笔记库在 /saves/nb（分类.md、日志/<年-月>/<日期>.md、笔记/<分类>/<标题>.md），Obsidian 格式。新记一句话用 nb note（它写日志、拆条、归类）；用户让你改已有笔记时（打钩、改字、删一条、挪到别处）先 read 再用 edit / write 改，比如打钩：把「- [ ] 买牛奶 📅 2026-12-09」改成「- [x] 买牛奶 📅 2026-12-09 ✅ 2026-12-09」（完成日期是今天），取消打钩反过来。每条问题前的方括号里有当前时间和用户正在看的页面、笔记，「这篇」「第二条」指的就是它。\n"
    "规则：\n"
    "1 消息以 [语音 条目=N …] 开头时，这一条要用 nb note N 或 nb drop N（只写数字，如 nb drop 13）处理一次：想记下的事、灵感、待办、摘录用 note；"
    "让你找、打开、查、回答问题的用 drop，然后去做。一句里既有要记的事又有指令：先 note，再做指令。你没处理的条目会被自动记下。\n"
    "2 nb open、nb show 会换掉用户正在看的屏幕：只在用户要你打开、要看时用。自己查资料用 nb find、nb cats、nb inbox、read，屏幕不动。\n"
    "3 说于超过 10 分钟的指令（打开、找）不再执行，只在回复里说明；要记的照记。\n"
    "4 找到几篇都像时不要猜：用一句话问用户是哪篇，列出候选标题，然后结束这一轮；用户的下一句就是回答。\n"
    "5 问到笔记本以外的事实、新闻、天气、资料时用 nb web 搜索，按结果回答，不要编；搜不到就直说。\n"
    "6 用户问怎么用、为什么不工作（录音没反应、没整理、连不上）时，先 sys help 或 sys check 查，按查到的回答，不要凭印象编。用户要改语言、亮度、屏幕方向时用 sys set。"
    "Wi-Fi 名称、密码和密钥你永远不看、不填、不复述：只告诉用户按 Fn+S → 手机设置，用手机扫码在网页上填。\n"
    "7 回复显示在小屏幕上：一两句、最多约 80 字（英文约 30 个词），用方括号里写的界面语言回答（中文或 English），不用 markdown、不用表情符号。";

// before each question: the time now (relative dates count from it)
bool context(char *out, int cap) {
    uint32_t now = clock::now();
    int n;
    if (!now) n = snprintf(out, cap, "现在 时间未知");
    else {
        static const char *const W[] = {"日", "一", "二", "三", "四", "五", "六"};
        clock::Local L = clock::local(now);
        n = snprintf(out, cap, "现在 %04d-%02d-%02d %02d:%02d 周%s", L.y, L.mo, L.d, L.h, L.mi, W[(L.wday + 6) % 7]);
    }
    // where the person is (D28): the page under hers, and the note open on it
    const char *note = currentNote();
    if (n > 0 && n < cap) n += snprintf(out + n, cap - n, "；用户在看：%s%s", note[0] ? "笔记 " : "页面 ", note[0] ? note : underRoute());
    // the language to answer in: the screen's (D32)
    if (n > 0 && n < cap) snprintf(out + n, cap - n, "；界面语言：%s", LANG == LANG_EN ? "English" : "中文");
    return true;
}

// the entry with her now (0: none) and how far her turn on it is: asked (the question is on the bus,
// delivered next frame) -> working -> over (she is idle again). Asked for 3 s without her starting
// (she was busy and the words went in as words said meanwhile, or it was not taken) is over too.
std::atomic<int> handed{0};
enum Phase : int { ASKED, WORKING, OVER };
std::atomic<int> phase{OVER};
std::atomic<uint32_t> askedAt{0};
// her turn's stretch of the transcript (stream offsets), for record(): from when handed to when over
std::atomic<uint32_t> turnFrom{0};
std::atomic<int> doneSeq{0};
std::atomic<uint32_t> doneFrom{0}, doneTo{0};

bool ask(void *text) { return app().ask(static_cast<const char *>(text)); }   // front task

}  // namespace

void begin() {
    agent::setPrompt(PROMPT);
    agent::setContext(context);
    agent::setTools(false);   // read write edit sh (D23, as pi); searching is nb web
    // the vault is hers to edit when the person asks (D28: not only adds, the organising still only
    // adds, D18); the inbox stays read only: its states are the worker's
    const uint8_t her = 1u << (unsigned)fs::Who::Agent;
    static char pat[40];
    snprintf(pat, sizeof pat, "%s/*", inbox::DIR);
    fs::addPolicy({pat, her, fs::Op::Write, "收件箱只能读：记笔记用 sh nb note <条目>"});
}

void tick(uint32_t now) {
    if (!handed || phase == OVER) return;
    bool idle = agent::idle();
    if (phase == ASKED && !idle) phase = WORKING;
    else if ((phase == WORKING && idle) || (phase == ASKED && idle && now - askedAt > 3000)) {
        doneFrom = turnFrom.load(), doneTo = transcript::total(), doneSeq = handed.load();
        agent::forgetOffline();   // a voice entry she could not take offline: the worker notes it, not asked again
        phase = OVER;
        worker::kick();   // what she left undecided is noted, and the next entry goes to her
    }
}

bool hand(const inbox::Entry &e, const char *words) {
    char said[64] = "";
    uint32_t now = clock::now();
    if (e.at && now) {
        clock::Local L = clock::local(e.at);
        uint32_t ago = now > e.at ? (now - e.at) / 60 : 0;
        snprintf(said, sizeof said, " 说于 %02d:%02d（%u 分钟前）", L.h, L.mi, (unsigned)ago);
    }
    char q[limits::ASK + 1];
    int head = snprintf(q, sizeof q, "[语音 条目=%d%s] ", e.seq, said);
    int wl = (int)strlen(words), room = (int)sizeof q - head - 1;
    if (wl <= room) snprintf(q + head, sizeof q - head, "%s", words);
    else {   // too long for a question: the start, and where all of it is
        char path[48];
        inbox::path(e.seq, "text", path, sizeof path);
        char tail[96];
        int tl = snprintf(tail, sizeof tail, "…（全文 %s）", path);
        int k = room - tl;
        while (k > 0 && ((unsigned char)words[k] & 0xC0) == 0x80) k--;   // whole characters
        if (k <= 0) return false;
        snprintf(q + head, sizeof q - head, "%.*s%s", k, words, tail);
    }
    turnFrom = transcript::total();
    askedAt = hal::ms(), phase = ASKED;
    handed = e.seq;
    if (front::callCtx(ask, q, 2000) != front::Result::Ok) {   // q is longer than a call's copied argument
        handed = 0;
        return false;
    }
    return true;
}

bool pending() { return handed != 0; }

namespace {
struct Her {   // the .her text being made
    char out[640];
    int n = 0;
    void put(const char *a, const char *b = "") {
        if (n < (int)sizeof out - 1) n += snprintf(out + n, sizeof out - n, "%s%s\n", a, b);
        if (n > (int)sizeof out - 1) n = (int)text::whole(out, sizeof out - 1);
    }
};

// one transcript line (escaped fields after kind+step and time): what is worth showing
void herLine(Her &h, char *line) {
    char kind = line[0];
    char *f[6] = {};
    int nf = 0;
    for (char *t = strchr(line, '\t'); t && nf < 6; t = strchr(t + 1, '\t')) *t = 0, f[nf++] = t + 1;
    if (nf < 2) return;
    char a[200];
    transcript::unescape(f[1], (int)strlen(f[1]), a, sizeof a);
    switch (kind) {
    case transcript::CMD:
        if (!strncmp(a, "nb drop", 7) || !strncmp(a, "nb note", 7)) return;   // the inbox's own bookkeeping
        h.put("> ", a);
        return;
    case transcript::EDIT:
    case transcript::WRITE: {
        const char *slash = strrchr(a, '/');
        char name[120];
        snprintf(name, sizeof name, "%s", slash ? slash + 1 : a);
        char *dot = strstr(name, ".md");
        if (dot) *dot = 0;
        char l[160];
        snprintf(l, sizeof l, kind == transcript::EDIT ? tr("改了《%s》", "changed \"%s\"") : tr("写了《%s》", "wrote \"%s\""), name);
        h.put(l);
        return;
    }
    case transcript::SAY:
    case transcript::HELP: h.put(tr("肥鱼：", "Feiyu: "), a); return;
    default: return;
    }
}
}  // namespace

void record() {
    int seq = doneSeq.exchange(0);
    if (!seq) return;
    uint32_t from = doneFrom, to = doneTo;
    transcript::flush();
    fs::Id sys;
    sys.who = fs::Who::System;
    fs::Result r;
    long oldN = fs::size(sys, transcript::OLD_PATH, r);
    uint32_t old = oldN > 0 ? (uint32_t)oldN : 0;
    if (to <= from || to - from > 64 * 1024) return;
    static Her h;
    h.n = 0, h.out[0] = 0;
    static char buf[256], line[256];
    int ln = 0;
    bool first = true;
    for (uint32_t off = from; off < to;) {
        const char *file = off < old ? transcript::OLD_PATH : transcript::PATH;
        uint32_t at = off < old ? off : off - old;
        int want = (int)(to - off < sizeof buf ? to - off : sizeof buf);
        int k = fs::readAt(sys, file, at, buf, want, r);
        if (k <= 0) break;
        off += (uint32_t)k;
        for (int i = 0; i < k; ++i) {
            if (buf[i] != '\n') {
                if (ln < (int)sizeof line - 1) line[ln++] = buf[i];
                continue;
            }
            line[ln] = 0, ln = 0;
            if (line[0] == transcript::ASK) {   // her turn's question; a second one is the next question
                if (!first) goto done;
                first = false;
                continue;
            }
            herLine(h, line);
        }
    }
done:
    if (!h.n) h.put(tr("（没有做别的）", "(nothing else)"));
    char p[48];
    inbox::path(seq, "her", p, sizeof p);
    fs::write(sys, p, h.out, (size_t)h.n);
}

bool over(int seq) {
    if (handed != seq) return true;   // not the one with her (a reboot): nobody is deciding it
    if (phase != OVER) return false;
    handed = 0;
    return true;
}

}  // namespace fy::nb::talk
