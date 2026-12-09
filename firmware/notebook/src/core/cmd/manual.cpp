// The manuals under /docs, generated on read from the command table and the file tree's own
// tables and constants (D13): nothing here is a second list that could drift.
//
//   /docs/README.md       what the device is, the four tools, the file tree, results, the index
//   /docs/fs.md           paths, identities and permissions, reads, writes, edit
//   /docs/cmd/<name>.md   one per indexed command (help <name> prints the same)
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../fs/card.h"
#include "../fs/log.h"
#include "../version.h"
#include "cmd.h"

namespace fy::cmd {

namespace {

constexpr int FIXED_DOCS = 2;   // README.md, fs.md

// printf for text of any length (TextOut::fmt cuts at 160 bytes): literal runs go out as they
// are; %s %d %u %% are the only conversions
void say(fs::TextOut &o, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    const char *run = f;
    for (const char *p = f; *p; ++p) {
        if (*p != '%') continue;
        o.write(run, (size_t)(p - run));
        char c = p[1];
        if (!c) {
            run = p;
            break;
        }
        if (c == 's') o.str(va_arg(ap, const char *));
        else if (c == 'd') o.fmt("%d", va_arg(ap, int));
        else if (c == 'u') o.fmt("%u", va_arg(ap, unsigned));
        else if (c == '%') o.write("%", 1);
        run = ++p + 1;
    }
    o.str(run);
    va_end(ap);
}

void whoWords(fs::TextOut &o, uint8_t who) {
    bool first = true;
    static const uint8_t BITS[] = {HUMAN, AGENT, CART};
    for (uint8_t b : BITS)
        if (who & b) {
            o.str(first ? "" : " ");
            o.str(b == HUMAN ? "human" : b == AGENT ? "agent" : "cart");
            first = false;
        }
}

// the k-th command of the index (category order, then table order)
const Cmd *indexAt(int k) {
    for (int c = 0; c < (int)Cat::Count; ++c)
        for (int i = 0; i < count(); ++i) {
            const Cmd *d = at(i);
            if (indexed(*d) && (int)d->cat == c && k-- == 0) return d;
        }
    return nullptr;
}

int indexCount() {
    int n = 0;
    for (int i = 0; i < count(); ++i) n += indexed(*at(i));
    return n;
}

// ---- permissions, probed through fs::allowed (the rules themselves, not a copy)

bool can(fs::Who w, const char *path, fs::Op op) {
    fs::Id id;
    id.who = w;
    id.cart = "x";
    fs::Path p;
    char why[112];
    return fs::parse(path, p, why, sizeof why) && fs::allowed(id, p, op, why, sizeof why);
}

const char *access(fs::Who w, fs::Mount m) {
    char p[48];
    snprintf(p, sizeof p, "/%s/f", fs::mountName(m));
    bool r = can(w, p, fs::Op::Read), wr = can(w, p, fs::Op::Write);
    if (r) return wr ? "读写" : "只读";
    if (w == fs::Who::Cart) {
        snprintf(p, sizeof p, "/%s/x/f", fs::mountName(m));
        if (can(w, p, fs::Op::Read)) return can(w, p, fs::Op::Write) ? "仅自己的 <卡带名>/ 读写" : "仅自己的 <卡带名>/ 只读";
    }
    return "不可";
}

void mountLines(fs::TextOut &o) {
    for (int m = 1; m < fs::M_COUNT; ++m) {
        fs::Mount mm = (fs::Mount)m;
        say(o, "- `/%s/` %s · human %s · agent %s · cart %s\n", fs::mountName(mm), fs::mountAbout(mm), access(fs::Who::Human, mm),
              access(fs::Who::Agent, mm), access(fs::Who::Cart, mm));
        if (mm != fs::M_SYS) continue;
        for (int i = 0; i < fs::sysCount(); ++i) say(o, "  - `/sys/%s` %s\n", fs::sysName(i), fs::sysAbout(i));
        o.str("  - `/sys/log/");
        for (int s = 0; s < logs::STREAMS; ++s) say(o, "%s%s", s ? "` `/sys/log/" : "", logs::name((logs::Stream)s));
        o.str("` 标准输出、错误、每次开机一行（含上次重启原因）；各有大小上限（");
        for (int s = 0; s < logs::STREAMS; ++s) say(o, "%s%u KB", s ? " / " : "", (unsigned)(logs::CAP_BYTES[s] / 1024));
        o.str("），超过时旧的留一代\n");
    }
}

// ---- results

struct Kind_ {
    const char *name, *about;
};
const Kind_ KINDS[] = {
    {"unknown", "没有这个命令（见 help）"},
    {"usage", "参数不对，信息里有正确用法"},
    {"denied", "这个身份不能做这件事，信息里有原因"},
    {"bad-path", "路径写法不对"},
    {"not-found", "没有这个文件、目录、路由或命令"},
    {"is-dir", "这是目录（用 ls）"},
    {"not-dir", "这不是目录"},
    {"no-card", "没插卡或卡被停用"},
    {"text-not-found", "edit 的原文不在文件里"},
    {"not-unique", "edit 的原文出现了不止一次"},
    {"low-battery", "电量低又没充电，拒绝大的写入"},
    {"io", "读写卡或硬件出错"},
    {"busy", "任务队列满或等待超时，稍后再试"},
    {"exists", "已经有同名的文件或卡带"},
    {"invalid", "卡带的文件写法不对，信息里有文件和行号（见 /docs/cart.md）"},
    {"failed", "其他失败"},
};

void results(fs::TextOut &o) {
    o.str("每条命令输出若干行，**最后一行是状态**：成功是 `OK`（可能带结果，如 `OK wrote /tmp/a.txt bytes=5 lines=1`），"
          "失败是 `ERR <kind>: <原因>`。不认识的命令返回 `ERR unknown: <名字>: no such command, see help`。\n\n");
    say(o, "数据行以 `| ` 开头；一行超过 %d 字节时在下一行以 `+ ` 续。`read` 的数据前有 `READ <路径> from=<行>`、后有 `END …` 行，"
          "`ls` 的是 `LS <路径>` 和 `END entries=<n>`；其余命令的结果行各有标签（`VERSION` `MEM` `PERF` `SET` `SD`）。\n\n",
          LINE - 3);
    o.str("kind：");
    for (const Kind_ &k : KINDS) say(o, "%s`%s` %s", &k == KINDS ? "" : "；", k.name, k.about);
    o.str("。\n");
}

void readme(fs::TextOut &o) {
    o.str("# 肥鱼游戏机说明书\n\n");
    o.str("固件 " FY_VERSION "。本说明书由固件里的命令表和文件树在读取时生成，与固件永远一致。\n\n");
    o.str("这是一台 M5Stack Cardputer（ESP32-S3，240×135 屏，键盘，TF 卡）上的幻想游戏机。卡带是 TF 卡上的文本文件夹。"
          "人用键盘和串口、肥鱼（机器里的助手）用下面四个工具、卡带用 Lua，走的是同一张命令表和同一棵文件树，各按自己的权限。\n\n");
    o.str("## 四个工具\n\n");
    o.str("- `read <路径> [起始行] [行数]` 按行读任何可读的路径；行数缺省 ");
    say(o, "%d", fs::READ_DEFAULT_LINES);
    o.str("。没读完时结尾有截断标记，照它给的命令续读。\n");
    o.str("- `write <路径> <内容>` 新建或整体重写一个文件。\n");
    o.str("- `edit <路径> <原文> <新文本>` 精确替换：原文必须恰好出现一次，否则报错、不改。\n");
    o.str("- `sh <命令行>` 执行下面索引里的一条命令。不是真的 shell：没有管道、重定向、变量、通配符；一次一条。\n\n");
    o.str("## 文件树\n\n");
    mountLines(o);
    o.str("\n写入范围、截断标记、edit 的规则见 `/docs/fs.md`。\n\n");
    o.str("## 结果\n\n");
    results(o);
    o.str("\n## 命令索引\n\n");
    o.str("参数写法：`<必需>` `[可选]`；含空格的参数加引号，`\\n` `\\t` `\\\\` `\\\"` 是转义。行尾括号里是谁能用。\n\n");
    writeIndex(o, false);
    o.str("## 更多\n\n");
    o.str("- `help <命令>` 或 `read /docs/cmd/<命令>.md`：一条命令的参数、说明和例子\n");
    o.str("- `/docs/fs.md`：路径规则、身份与权限、读窗口与截断标记、写入与 edit\n");
    o.str("- `/docs/develop.md`：做一个游戏的步骤（设计书、任务笔记、画图、地图、代码、测试）\n");
    o.str("- `ls /docs`：全部说明书\n");
}

void fsDoc(fs::TextOut &o) {
    o.str("# 文件树\n\n");
    o.str("一棵树给所有人用：人（按键、串口）、肥鱼、卡带读写的是同一批路径，权限按身份在文件树里检查。\n\n");
    o.str("## 路径\n\n");
    say(o, "- 一律以 `/` 开头；多余的 `/` 会被去掉；最长 %d 字节。\n", fs::PATH_LEN - 1);
    o.str("- 不允许 `.` 和 `..`，不允许控制字符和 `\\ : * \" < > |`。\n");
    o.str("- 只有 `/sys` 下的文件接受参数，如 `/sys/screen?scale=8`。\n");
    say(o, "- 卡上的文件在 TF 卡的 `%s/` 下（卡上路径 = `%s` + 文件树路径）；卡上别的文件夹从不读、不列、不写。\n\n", card::ROOT, card::ROOT);
    o.str("## 挂载点与权限\n\n");
    o.str("| 路径 | 内容 | human | agent | cart |\n|:--|:--|:--|:--|:--|\n");
    for (int m = 1; m < fs::M_COUNT; ++m) {
        fs::Mount mm = (fs::Mount)m;
        say(o, "| `/%s/` | %s | %s | %s | %s |\n", fs::mountName(mm), fs::mountAbout(mm), access(fs::Who::Human, mm),
              access(fs::Who::Agent, mm), access(fs::Who::Cart, mm));
    }
    o.str("\n身份：human 是按键和串口，agent 是肥鱼，cart 是正在运行的卡带（只碰得到自己的 `/carts/<名>/` 和 `/saves/<名>/`）。"
          "被拒绝时返回 `ERR denied: <原因>`。`/secrets` 对谁都不可读、不可列、不可写，路径出现在信息里时只写成 `/secrets/...`。\n\n");
    o.str("## 读\n\n");
    say(o, "- `read <路径> [起始行] [行数]`：行号从 1 起；行数缺省或为 0 时取 %d 行，也可以要任意多行。没有大小上限：内容边读边输出，不攒在内存里。\n",
          fs::READ_DEFAULT_LINES);
    say(o, "- 输出：`READ <路径> from=<起始行>`，每行 `| 内容`，超过 %d 字节的行在下一行以 `+ ` 续（不切开汉字），最后是 END 行。\n", LINE - 3);
    o.str("- 读到结尾：`END lines=<行数> eof`。没读完：`END lines=<行数> next=<下一行> more=<剩余字节>` 加截断标记，例如\n\n");
    fs::ReadEnd e;
    e.start = 1;
    e.lines = fs::READ_DEFAULT_LINES;
    e.next = fs::READ_DEFAULT_LINES + 1;
    e.more = 5120;
    char marker[160];
    fs::truncMarker(marker, sizeof marker, "/carts/tidal/main.lua", e, 0);
    say(o, "  `%s`\n\n", marker);
    o.str("  照标记里的命令续读。\n");
    o.str("- `/sys` 下的文件读的时候现生成，读到的是同一帧的状态；`/docs` 是固件里现生成的说明书。\n\n");
    o.str("## 写\n\n");
    say(o, "- `write` 整体替换：先写 `X%s`，写完同步，再把旧的 `X` 改名为 `X%s`、新文件改名为 `X`，最后删掉旧的。"
          "断电时留下的要么是完整的旧文件，要么是完整的新文件，开机时自动补完或清理。名字以 `%s` 或 `%s` 结尾的文件不许写。\n",
          card::TEMP_SUFFIX, card::OLD_SUFFIX, card::TEMP_SUFFIX, card::OLD_SUFFIX);
    o.str("- 父目录不存在时自动建。成功：`OK wrote <路径> bytes=<字节数> lines=<换行数>`。\n");
    say(o, "- 电量低于 %d%% 且没在充电时，超过 %u 字节的写入被拒（`ERR low-battery`）。\n",
          fs::LOW_BATTERY_PERCENT, (unsigned)fs::LOW_BATTERY_BYTES);
    o.str("- 文件被写或改之后，打开着它的页面会刷新。\n\n");
    o.str("## edit\n\n");
    o.str("- `edit <路径> <原文> <新文本>`：先把整个文件数一遍原文出现几次（重叠的也算）。恰好一次才替换并写回（同样是临时文件加改名）。\n");
    o.str("- 找不到：`ERR text-not-found`；不止一次：`ERR not-unique`，信息里有次数。两种情况都不改文件、不猜。\n");
    o.str("- 成功：`OK edited <路径> line=<改动所在行> bytes=<文件新大小>`。\n\n");
    o.str("## 列目录与查找\n\n");
    o.str("- `ls <目录>`：文件一行 `名字 大小`，目录一行 `名字/`。`ls /` 列出挂载点。\n");
    o.str("- `grep <文字> <路径>`：原样匹配，路径是目录时逐层往下找；每处匹配一行 `路径:行号:该行文字`。\n");
}

// ---- /docs provider

int docsCount() { return FIXED_DOCS + indexCount(); }

bool docsPath(int i, char *out, int cap) {
    if (i == 0) return snprintf(out, cap, "/README.md") < cap;
    if (i == 1) return snprintf(out, cap, "/fs.md") < cap;
    const Cmd *c = indexAt(i - FIXED_DOCS);
    return c && snprintf(out, cap, "/cmd/%s.md", c->name) < cap;
}

void docsGen(int i, fs::TextOut &o) {
    if (i == 0) readme(o);
    else if (i == 1) fsDoc(o);
    else if (const Cmd *c = indexAt(i - FIXED_DOCS)) writeManual(o, *c);
}

const fs::Docs DOCS = {docsCount, docsPath, docsGen};

}  // namespace

void writeUsage(fs::TextOut &o, const Cmd &c) {
    o.str(c.name);
    for (int i = 0; i < c.nargs; ++i) say(o, c.args[i].optional ? " [%s]" : " <%s>", c.args[i].name);
}

void writeIndex(fs::TextOut &o, bool debug) {
    for (int k = 0; k < (int)Cat::Count; ++k) {
        Cat cat = (Cat)k;
        if ((cat == Cat::Debug) != debug) continue;
        bool any = false;
        for (int i = 0; i < count(); ++i) {
            const Cmd &c = *at(i);
            if (c.cat != cat) continue;
            if (!any) say(o, "### %s %s\n\n", catName(cat), catTitle(cat));
            any = true;
            o.str("- `");
            writeUsage(o, c);
            o.str("` ");
            o.str(c.summary);
            o.str("（");
            whoWords(o, c.who);
            o.str("）\n");
        }
        if (any) o.str("\n");
    }
}

void writeManual(fs::TextOut &o, const Cmd &c) {
    say(o, "# %s\n\n", c.name);
    o.str(c.summary);
    o.str("\n\n- 用法：`");
    writeUsage(o, c);
    o.str("`\n- 谁能用：");
    whoWords(o, c.who);
    say(o, "\n- 类别：%s %s\n", catName(c.cat), catTitle(c.cat));
    if (c.flags & F_FRONT) o.str("- 在前台任务执行（界面状态只在那里改）\n");
    o.str("\n## 参数\n\n");
    if (!c.nargs) o.str("无。\n");
    for (int i = 0; i < c.nargs; ++i) {
        const Arg &a = c.args[i];
        say(o, "- `%s`（%s，%s）", a.name, kindName(a.kind), a.optional ? "可选" : "必需");
        o.str(a.about);
        o.str("\n");
    }
    o.str("\n## 说明\n\n");
    o.str(c.details);
    o.str("\n\n## 例子\n\n```\n");
    o.str(c.examples);
    o.str("\n```\n\n## 结果\n\n最后一行是状态：成功 `OK …`，失败 `ERR <kind>: <原因>`（kind 见 /docs/README.md 的「结果」）。\n");
}

void registerDocs() { fs::registerDocs(&DOCS); }

}  // namespace fy::cmd
