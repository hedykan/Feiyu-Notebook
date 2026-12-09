// Commands over the file tree (core/fs/fs.h): read write edit ls grep rm, and the test commands
// fill and sd. Card work never waits on the front task: a handler that meets Err::WouldBlock
// returns Res::Defer and the table runs it again on the storage task (core/cmd/cmd.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/app.h"
#include "../cmd/cmd.h"
#include "../fs/card.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../task/tasks.h"
#include "console.h"

namespace fy::console {

namespace {

using cmd::Arg;
using cmd::Call;
using cmd::Cat;
using cmd::Cmd;
using cmd::Kind;
using cmd::Res;

Res doRead(Call &c) {
    const char *path = c.arg(0);
    int start = c.num(1, 1), count = c.num(2, 0);
    if (start < 1) start = 1;
    cmd::LineSink sink(*c.out, "READ", path, start);
    fs::ReadEnd e;
    fs::Result r = fs::read(c.id, path, start, count, sink, &e);
    if (!r.ok()) return c.fsErr(r);
    sink.header();
    char l[cmd::LINE];
    if (!e.next) snprintf(l, sizeof l, "END lines=%d eof", e.lines);
    else {
        int n = snprintf(l, sizeof l, "END lines=%d next=%d more=%u ", e.lines, e.next, (unsigned)e.more);
        fs::truncMarker(l + n, sizeof l - n, path, e, count);
    }
    c.line(l);
    return c.ok();
}

Res doList(Call &c) {
    const char *path = c.arg(0, "/");
    cmd::LineSink sink(*c.out, "LS", path, 0);
    fs::Result r = fs::list(c.id, path, sink);
    if (!r.ok()) return c.fsErr(r);
    sink.header();
    c.fmt("END entries=%d", r.line);
    return c.ok();
}

Res doWrite(Call &c) {
    const char *path = c.arg(0), *text = c.arg(1);
    fs::Result r = fs::write(c.id, path, text, strlen(text));
    if (!r.ok()) return c.fsErr(r);
    return c.ok("wrote %s bytes=%u lines=%d", path, (unsigned)r.bytes, r.line);
}

Res doAppend(Call &c) {
    const char *path = c.arg(0), *text = c.arg(1);
    fs::Result r = fs::append(c.id, path, text, strlen(text));
    if (!r.ok()) return c.fsErr(r);
    return c.ok("appended %s bytes=%u", path, (unsigned)strlen(text));
}

// append64: a binary file from a computer (a recording for voice inject) over the text console
Res doAppend64(Call &c) {
    const char *path = c.arg(0), *s = c.arg(1);
    char bin[128];
    int n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (; *s; ++s) {
        int v = *s >= 'A' && *s <= 'Z' ? *s - 'A' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 26 : *s >= '0' && *s <= '9' ? *s - '0' + 52
              : *s == '+' ? 62 : *s == '/' ? 63 : *s == '=' ? -2 : -1;
        if (v == -2) break;
        if (v < 0) return c.fail("usage", "append64 <path> <base64>: '%c' is not base64", *s);
        acc = acc << 6 | (uint32_t)v, bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n == (int)sizeof bin) return c.fail("usage", "append64: at most %d bytes per line", (int)sizeof bin);
            bin[n++] = (char)(acc >> bits);
        }
    }
    fs::Result r = fs::append(c.id, path, bin, (size_t)n);
    if (!r.ok()) return c.fsErr(r);
    return c.ok("appended %s bytes=%d", path, n);
}

// cp: a copy of a file, any bytes (a backup before a big change: /agent/backup/...)
Res doCopy(Call &c) {
    const char *from = c.arg(0), *to = c.arg(1);
    fs::Result r;
    long size = fs::size(c.id, from, r);
    if (size < 0) return c.fsErr(r);
    struct Src : fs::Source {
        const fs::Id *id;
        const char *path;
        uint32_t at = 0;
        bool bad = false;
        int next(char *buf, int cap) override {
            fs::Result rr;
            int k = fs::readAt(*id, path, at, buf, cap, rr);
            if (k < 0) return bad = true, -1;
            at += (uint32_t)k;
            return k;
        }
    } src;
    src.id = &c.id, src.path = from;
    r = fs::writeFrom(c.id, to, src, (size_t)size);
    if (!r.ok()) return c.fsErr(r);
    return c.ok("copied %s to %s bytes=%u", from, to, (unsigned)r.bytes);
}

Res doEdit(Call &c) {
    const char *path = c.arg(0), *o = c.arg(1), *n = c.arg(2);
    fs::Result r = fs::edit(c.id, path, o, strlen(o), n, strlen(n));
    if (!r.ok()) return c.fsErr(r);
    return c.ok("edited %s line=%d bytes=%u", path, r.line, (unsigned)r.bytes);
}

Res doRemove(Call &c) {
    fs::Result r = fs::remove(c.id, c.arg(0));
    if (!r.ok()) return c.fsErr(r);
    if (r.why[0]) return c.ok("removed %s (%s)", c.arg(0), r.why);   // the mascot's: kept in the trash (D147)
    return c.ok("removed %s", c.arg(0));
}

Res doFill(Call &c) {
    int kib = c.num(1, 0);
    if (kib < 1 || kib > 256) return c.fail("usage", "fill <path> <KiB>: KiB from 1 to 256");
    fs::Result r = fs::fill(c.id, c.arg(0), (uint32_t)kib * 1024u);
    if (!r.ok()) return c.fsErr(r);
    return c.ok("wrote %s bytes=%u lines=%d", c.arg(0), (unsigned)r.bytes, r.line);
}

void sdState(Call &c) {
    c.fmt("SD state=%s bytes=%llu kept=%s", card::stateName(card::state()), (unsigned long long)card::bytes(),
          hal::keepGet("sdoff", 0) ? "off" : "on");
}

Res doSd(Call &c) {
    const char *a = c.arg(0);
    bool cut = !strcmp(a, "cut");
    if (*a && strcmp(a, "on") && strcmp(a, "off") && !cut) return c.fail("usage", "sd [on|off] | sd cut <1|2> <path> <text>");
    if (cut && ((c.num(1, 0) != 1 && c.num(1, 0) != 2) || !c.has(2))) return c.fail("usage", "sd cut <1|2> <path> <text>");
    if (!cut && c.has(1)) return c.fail("usage", "sd [on|off] takes nothing more");
    if (!tasks::onStorage()) return Res::Defer;   // the card belongs to the storage task
    if (cut) {
        const char *path = c.arg(2), *text = c.arg(3);
        fs::Result r = fs::writeCut(c.id, path, text, strlen(text), c.num(1, 0));
        if (!r.ok()) return c.fsErr(r);
        return c.ok("wrote %s bytes=%u lines=%d %s", path, (unsigned)r.bytes, r.line, r.why);
    }
    if (*a) {
        card::setOn(!strcmp(a, "on"));
        app().bus.post(Ev::CardState, card::stateName(card::state()));
    }
    sdState(c);
    return c.ok();
}

// ---- grep: text (with \\| ^ $ -i), streamed, over a file or a folder (recursively)

constexpr int GREP_PATTERN = 64, GREP_DEPTH = 10;

// The pattern: plain text, or the few grep habits a model brings along (M7 device run: every
// `grep "a\\|b"` found nothing and the whole file was read instead): alternatives split by \|,
// ^ at the start of one anchors it to the line's start, $ at its end to the line's end; -i (as a
// first argument) makes ASCII case not matter, -n is how it always is.
struct Alt {
    const char *s;
    size_t n;
    bool start, end;
};

struct Grep {
    Call &c;
    Alt alt[8];
    int nalt = 0;
    bool icase = false;
    int matches = 0, files = 0, skipped = 0;
    int longLines = 0;   // lines past LINE_KEEP: searched in their start only, said at the end (D125 A18)
    char path[fs::PATH_LEN + 8];
};

bool same(const char *a, const char *b, size_t n, bool icase) {
    for (size_t i = 0; i < n; ++i) {
        char x = a[i], y = b[i];
        if (icase && x >= 'A' && x <= 'Z') x += 32;
        if (icase && y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return false;
    }
    return true;
}

bool lineMatches(const Grep &g, const char *s, size_t n) {
    for (int k = 0; k < g.nalt; ++k) {
        const Alt &a = g.alt[k];
        if (a.n > n) continue;
        if (a.start && a.end) {
            if (a.n == n && same(s, a.s, n, g.icase)) return true;
        } else if (a.start) {
            if (same(s, a.s, a.n, g.icase)) return true;
        } else if (a.end) {
            if (same(s + n - a.n, a.s, a.n, g.icase)) return true;
        } else
            for (size_t i = 0; i + a.n <= n; ++i)
                if (same(s + i, a.s, a.n, g.icase)) return true;
    }
    return false;
}

// one file, line by line: the first LINE_KEEP bytes of each line are what is matched (and the
// start of it what is shown); a line arrives in parts when it is long
constexpr size_t LINE_KEEP = 1024;
class GrepSink : public fs::Sink {
public:
    explicit GrepSink(Grep &g) : g_(g) {}
    void put(const char *s, size_t n, bool eol) override {
        size_t room = LINE_KEEP - len_, k = n < room ? n : room;
        memcpy(buf_ + len_, s, k);
        len_ += k;
        bytes_ += (uint32_t)n;
        if (!eol) return;
        line_++;
        if (bytes_ > LINE_KEEP) g_.longLines++;
        if (lineMatches(g_, buf_, len_)) emit();
        len_ = 0, bytes_ = 0;
    }

private:
    Grep &g_;
    int line_ = 0;
    uint32_t bytes_ = 0;
    char buf_[LINE_KEEP];
    size_t len_ = 0;
    void emit() {
        char l[cmd::LINE];
        int n = snprintf(l, sizeof l, "| %s:%d:", g_.path, line_);
        char cutNote[cmd::LINE / 2];
        int room = (int)sizeof l - 1 - n;
        size_t show = len_ < 160 ? len_ : 160;
        cutNote[0] = 0;
        if (bytes_ > show || (int)show > room) {
            snprintf(cutNote, sizeof cutNote, " [line of %u bytes cut; read %s %d 1]", (unsigned)bytes_, g_.path, line_);
            int r = room - (int)strlen(cutNote);
            if (r < 0) r = 0;
            if ((int)show > r) show = (size_t)r;
            // drop the last character: it may be cut
            while (show > 0 && ((unsigned char)buf_[show - 1] & 0xC0) == 0x80) show--;
            if (show > 0 && (unsigned char)buf_[show - 1] >= 0xC0) show--;
        }
        memcpy(l + n, buf_, show);
        snprintf(l + n + show, sizeof l - n - show, "%s", cutNote);
        g_.c.line(l);
        g_.matches++;
    }
};

fs::Result grepFile(Grep &g) {
    GrepSink *sink = new GrepSink(g);   // 1 KB: not on the calling task's stack
    fs::Result r = fs::read(g.c.id, g.path, 1, 1000000000, *sink);
    delete sink;
    if (r.ok()) g.files++;
    return r;
}

// the n-th entry of a listing: "name size" or "name/"
struct NthEntry : fs::Sink {
    int want, at = 0;
    bool found = false, dir = false;
    char name[fs::PATH_LEN];
    explicit NthEntry(int n) : want(n) {}
    void put(const char *s, size_t n, bool eol) override {
        if (at++ != want) return;
        found = true;
        size_t len = n;
        if (len && s[len - 1] == '/') {
            dir = true;
            len--;
        } else {
            while (len && s[len - 1] != ' ') len--;   // drop " <size>"
            if (len) len--;
        }
        if (len >= sizeof name) len = sizeof name - 1;
        memcpy(name, s, len);
        name[len] = 0;
    }
};

// a folder, depth first; each entry is found by listing the folder again (no list of names is
// kept, and no folder stays open while a file is read)
void grepDir(Grep &g) {
    int idx[GREP_DEPTH];
    uint8_t len[GREP_DEPTH];
    int depth = 0;
    idx[0] = 0;
    len[0] = (uint8_t)strlen(g.path);
    while (depth >= 0) {
        g.path[len[depth]] = 0;
        NthEntry e(idx[depth]++);
        fs::Result r = fs::list(g.c.id, g.path, e);
        if (!r.ok() || !e.found) {
            if (!r.ok()) g.skipped++;
            depth--;
            continue;
        }
        size_t at = len[depth];
        snprintf(g.path + at, sizeof g.path - at, "%s%s", at == 1 ? "" : "/", e.name);
        if (!e.dir) {
            if (!grepFile(g).ok()) g.skipped++;
        } else if (depth + 1 < GREP_DEPTH && strlen(g.path) < fs::PATH_LEN - 1) {
            depth++;
            idx[depth] = 0;
            len[depth] = (uint8_t)strlen(g.path);
        } else
            g.skipped++;
    }
}

Res doGrep(Call &c) {
    int at = 0;
    bool icase = false;
    while (at < c.argc - 2 && c.arg(at)[0] == '-') {   // -n -i ... (Unix habits)
        if (strchr(c.arg(at), 'i')) icase = true;
        at++;
    }
    const char *pat = c.arg(at), *path = c.arg(at + 1);
    size_t plen = strlen(pat);
    if (!plen || plen > (size_t)GREP_PATTERN || !path[0])
        return c.fail("usage", "grep [-i] <pattern> <path>: the pattern is 1 to %d bytes", GREP_PATTERN);
    fs::Path p;
    char why[112];
    if (!fs::parse(path, p, why, sizeof why)) return c.fail("bad-path", "%s", why);
    // the front task does only what needs no card: /docs and the generated /sys files
    bool light = p.mount == fs::M_DOCS || (p.mount == fs::M_SYS && p.rest()[0] && !fs::onCard(path) && strcmp(p.rest(), "/log"));
    if (os::isFront() && !light) return Res::Defer;
    Grep g{c, {}, 0, false, 0, 0, 0, 0, ""};
    g.icase = icase;
    for (const char *q = pat; *q;) {   // alternatives split by \|
        if (g.nalt == 8) return c.fail("usage", "grep: at most 8 alternatives split by \\|");
        const char *e = strstr(q, "\\|");
        size_t n = e ? (size_t)(e - q) : strlen(q);
        Alt a{q, n, false, false};
        if (a.n && a.s[0] == '^') a.s++, a.n--, a.start = true;
        if (a.n && a.s[a.n - 1] == '$') a.n--, a.end = true;
        if (a.n || a.start || a.end) g.alt[g.nalt++] = a;
        q += n + (e ? 2 : 0);
        if (!e) break;
    }
    snprintf(g.path, sizeof g.path, "%s", p.p);
    fs::Result r = grepFile(g);
    if (r.err == fs::Err::IsDir) grepDir(g);
    else if (!r.ok()) return c.fsErr(r);
    if (g.longLines)
        return c.ok("matches=%d files=%d skipped=%d long=%d (lines over %u bytes were searched in their first %u only)", g.matches, g.files,
                    g.skipped, g.longLines, (unsigned)LINE_KEEP, (unsigned)LINE_KEEP);
    return c.ok("matches=%d files=%d skipped=%d", g.matches, g.files, g.skipped);
}

// ---- the table

const Arg A_READ[] = {{"path", Kind::Word, false, "文件路径；/sys 下的文件可带参数，如 /sys/screen?scale=8"},
                      {"start", Kind::Int, true, "起始行，从 1 起，缺省 1"},
                      {"count", Kind::Int, true, "最多读几行，缺省或 0 为 200"}};
const Arg A_WRITE[] = {{"path", Kind::Word, false, "文件路径；父目录不存在时自动建"},
                       {"text", Kind::Text, true, "全部内容（到行尾）；\\n 换行；缺省为空文件"}};
const Arg A_APPEND[] = {{"path", Kind::Word, false, "文件路径；不存在时新建（父目录自动建）"},
                        {"text", Kind::Text, false, "接在末尾的内容（到行尾）；\\n 换行"}};
const Arg A_EDIT[] = {{"path", Kind::Word, false, "文件路径"},
                      {"old", Kind::Word, false, "原文：必须在文件里恰好出现一次；含空格时加引号"},
                      {"new", Kind::Word, false, "新文本；含空格时加引号，\"\" 表示删除原文"}};
const Arg A_LS[] = {{"path", Kind::Word, true, "目录，缺省 /"}};
const Arg A_GREP[] = {{"pattern", Kind::Word, false, "要找的文字，1 到 64 字节；含空格时加引号。可在前面加 -i（英文不分大小写）"},
                      {"path", Kind::Word, false, "文件或目录；目录会逐层往下找"},
                      {"rest", Kind::Word, true, "前面加了 -i 或 -n 时，路径挪到这里"}};
const Arg A_COPY[] = {{"from", Kind::Word, false, "要复制的文件"}, {"to", Kind::Word, false, "复制到哪（已有的会被替换；父目录自动建）"}};
const Arg A_PATH[] = {{"path", Kind::Word, false, "文件或空目录的路径"}};
const Arg A_FILL[] = {{"path", Kind::Word, false, "文件路径"}, {"kib", Kind::Int, false, "大小，单位 KiB，1 到 256"}};
const Arg A_SD[] = {{"action", Kind::Word, true, "on 恢复卡；off 当作没插卡（重启后保持）；cut 造一个断电残留；缺省只显示状态"},
                    {"stage", Kind::Int, true, "cut：1 停在写完临时文件后，2 停在旧文件改名后"},
                    {"path", Kind::Word, true, "cut：文件路径"},
                    {"text", Kind::Text, true, "cut：新内容"}};

constexpr uint8_t ALL = cmd::HUMAN | cmd::AGENT | cmd::CART;

const Cmd FILES[] = {
    {"read", A_READ, 3, ALL, Cat::Files, cmd::F_LOOK, "按行读文件（与工具 read 相同）",
     "从 start 行起读 count 行，边读边输出，文件多大都行。输出：READ <路径> from=<起始行>，"
     "每行以 \"| \" 开头（太长的行在下一行以 \"+ \" 续），然后 END 行：读到结尾是 END lines=<n> eof，"
     "没读完是 END lines=<n> next=<下一行> more=<剩余字节> 加截断标记，照标记里的命令续读。\n"
     "能读的：/carts /saves /agent /tmp /config /docs /sys；/secrets 谁也不能读。详见 /docs/fs.md。",
     "read /docs/README.md\nread /carts/tidal/main.lua 40 20  # 第 40 行起 20 行\nread /sys/page", doRead},
    {"write", A_WRITE, 2, ALL, Cat::Files, 0, "新建或整体重写一个文件（与工具 write 相同）",
     "用 text 整个替换文件内容：先写临时文件再改名，断电时留下的不是旧文件就是新文件。"
     "成功时 OK wrote <路径> bytes=<字节数> lines=<换行数>。\n"
     "肥鱼能写 /carts /saves /agent /tmp；卡带只能写自己的 /saves/<名>。",
     "write /tmp/note.txt \"第一行\\n第二行\"", doWrite},
    {"append", A_APPEND, 2, cmd::HUMAN | cmd::AGENT, Cat::Files, 0, "把一段内容接到文件末尾",
     "写大文件用：先 write 写第一段，再一段段 append（一条命令行装不下时；肥鱼的 write 工具不限长度，D139）。"
     "直接追加，不走临时文件：断电最多丢最后一段。成功时 OK appended <路径> bytes=<这次追加的字节数>。",
     "append /carts/demo/main.lua \"function init()\\nend\\n\"\n  # 接在 write 写好的第一段后面", doAppend},
    {"append64", A_APPEND, 2, cmd::HUMAN, Cat::Debug, 0, "把一段 base64 解码后接到文件末尾（传二进制文件用）",
     "从电脑经串口传录音、图片这类二进制文件：先 write 建空文件，再一行行 append64（每行最多解出 128 字节）。"
     "成功时 OK appended <路径> bytes=<这次追加的字节数>。tools/upload.py --file 用的就是它。",
     "append64 /tmp/a.wav UklGRgIBAQBXQVZF", doAppend64},
    {"edit", A_EDIT, 3, ALL, Cat::Files, 0, "精确替换一处文字（与工具 edit 相同）",
     "old 在文件里恰好出现一次时换成 new；找不到报 text-not-found，出现多次报 not-unique 并给出次数，"
     "这两种情况都不改文件、不猜。成功时 OK edited <路径> line=<改动所在行> bytes=<文件新大小>。",
     "edit /carts/tidal/main.lua \"speed = 2\" \"speed = 4\"", doEdit},
    {"ls", A_LS, 1, ALL, Cat::Files, cmd::F_LOOK, "列出目录",
     "输出 LS <路径>，每项一行：文件是 \"| 名字 大小\"，目录是 \"| 名字/\"，最后 END entries=<项数>。"
     "/ 列出各挂载点；/docs、/sys 这些虚拟目录也能列。",
     "ls /\nls /docs/cmd\nls /carts/tidal", doList},
    {"grep", A_GREP, 3, ALL, Cat::Files, cmd::F_LOOK, "在文件或目录里找一段文字",
     "原样匹配（区分大小写），不是正则，只认几个常用写法：a\\|b 找 a 或 b，^ 开头表示行首，$ 结尾表示行尾，"
     "第一个参数 -i 不分英文大小写（-n 可写可不写，行号总是有）。边读边找，path 是目录时逐层往下找所有文件。"
     "大文件先用它找到行号，再 read <路径> <行号> <行数> 只读那一段。"
     "每处匹配一行：\"| 路径:行号:该行文字\"，该行太长时截短并注明怎样读整行；"
     "最后 OK matches=<匹配行数> files=<读过的文件数> skipped=<读不了而跳过的项数>。",
     "grep speed /carts/tidal\ngrep \"go <route>\" /docs\ngrep \"^function\\\\|^local function\" /carts/tidal/main.lua", doGrep},
    {"cp", A_COPY, 2, cmd::HUMAN | cmd::AGENT, Cat::Files, 0, "复制一个文件（任何内容）",
     "整份复制，二进制也行；目标已存在时整体替换（安全写入，不会写一半）。成功时 OK copied <源> to <目标> bytes=<字节数>。"
     "大改之前先备份：cp /carts/x/main.lua /agent/backup/x/main.lua，改坏了再 cp 回去。",
     "cp /carts/coins/main.lua /agent/backup/coins/main.lua", doCopy},
    {"rm", A_PATH, 1, ALL, Cat::Files, 0, "删除一个文件或空目录", "只能删可写范围里的东西；目录必须是空的。"
     "肥鱼删卡带里的文件（或整个覆盖它：write、cp、import）时，旧的先进回收站 /agent/trash/<编号>-<卡带>~<路径>，"
     "每个文件留最近 3 份、一共最多 40 份（D147）；删错了用 cp 从那里拷回去。",
     "rm /tmp/note.txt", doRemove},
    {"fill", A_FILL, 2, cmd::HUMAN, Cat::Debug, 0, "生成一个带行号的测试文件",
     "写一个 kib KiB 的文件，每行形如 fill 000001 abc...，用来测大文件读取。", "fill /tmp/big.txt 64", doFill},
    {"sd", A_SD, 4, cmd::HUMAN, Cat::Debug, 0, "TF 卡状态；模拟没插卡；造断电残留",
     "不带参数：SD state=<状态> bytes=<容量> kept=<on|off>。sd off 把卡当作没插（存在芯片里，重启后仍然有效），"
     "sd on 恢复。sd cut 1|2 <路径> <内容> 让一次写入停在断电会停的位置，用来测开机清理。",
     "sd\nsd off\nsd cut 2 /tmp/cut.txt new", doSd},
};

}  // namespace

void registerFiles() { cmd::addTable(FILES, sizeof FILES / sizeof FILES[0]); }

}  // namespace fy::console
