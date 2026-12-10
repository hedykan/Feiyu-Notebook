// The notebook's pages (design §5): the inbox (first page), an entry's result, the reader, the vault's
// folders, the category table, typing, the recording sheet (the core's "ask" route: Tab on any page
// opens it, D6) and the keys help. Flat pages (PHILOSOPHY: no sea outside home). Pages never touch the
// card themselves (the front task cannot): what they show is loaded by a storage job, which says so
// with a redraw.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../core/agent/agent.h"
#include "../core/agent/transcript.h"
#include "../core/app/app.h"
#include "../core/clock/clock.h"
#include "../core/fs/card.h"
#include "../core/fs/config.h"
#include "../core/net/setup.h"
#include "../core/net/wifi.h"
#include "../core/ui/i18n.h"
#include "../core/version.h"
#include "../core/fs/stream.h"
#include "../core/hal/os.h"
#include "../core/task/tasks.h"
#include "../core/text/text.h"
#include "../core/ui/kit.h"
#include "../core/ui/textbox.h"
#include "book.h"
#include "inbox.h"
#include "orient.h"
#include "guide.h"
#include "nb.h"
#include "pages.h"
#include "rec.h"
#include "worker.h"
#include "theme.h"

namespace fy::nb {

namespace {

constexpr int BODY_Y = HDR_H + 1, TURN_LH = 13;   // TURN_LH: a wrapped line of FONT12
struct SayY {   // her line above the hint bar, wherever the bar is (landscape or portrait, D24)
    constexpr SayY() {}
    operator int() const { return FOOT_Y - 12; }
};
constexpr SayY SAY_Y;

void redraw() {
    Event ev;
    ev.type = Ev::Redraw;
    app().bus.post(ev);
}

// what her step is doing (App::progress: "第 N 步 · read …", "… · sh nb web …"): a pose for it (D46)
Pose stepPose(const char *progress) {
    if (strstr(progress, "已暂停")) return Pose::Sit;
    const char *d = strstr(progress, " · ");
    if (!d) return Pose::Think;
    d += strlen(" · ");
    auto is = [&](const char *w) { return !strncmp(d, w, strlen(w)); };
    if (is("sh nb web")) return Pose::Walk;   // out on the web
    if (is("read ") || is("sh nb find") || is("sh nb todos") || is("sh nb open") || is("sh nb inbox") || is("sh nb cats") || is("sh ls"))
        return Pose::Read;
    if (is("write ") || is("edit ") || is("sh nb note") || is("sh nb addcat") || is("sh nb retry") || is("sh append")) return Pose::Work;
    if (is("sh nb show")) return Pose::Wave;   // showing a page
    if (is("sh ")) return Pose::Work;
    return Pose::Think;
}

// her pose now (D46): what she is doing - listening while recording, her step while she works on what was
// said to her, the inbox's work (hearing, organising; asleep while it waits for the network); glad or
// worried for a while after she said something; else the core's idle play (sit, wave, hop, rice, asleep
// after a while)
Pose pose() {
    App &a = app();
    const worker::Said &s = worker::said();
    if (rec::recording()) return Pose::Listen;
    if (a.waiting) return stepPose(a.progress);
    if (s.at && hal::ms() - s.at < ERROR_MS) return s.bad ? Pose::Error : Pose::Happy;
    switch (worker::phase()) {
    case worker::Phase::Net: return Pose::Sleep;
    case worker::Phase::Hear: return Pose::Listen;
    case worker::Phase::Organise: return Pose::Work;
    default: break;
    }
    if (agent::waitingForNet()) return Pose::Sleep;
    return mascotPose(a, false);
}
}  // namespace
const char *herPose(const char *progress) { return poseName(progress && *progress ? stepPose(progress) : pose()); }
namespace {
// she moves (the page redraws every frame) while something is going on
bool herBusy() { return app().waiting || rec::recording() || worker::busy() || worker::activity()[0]; }

// her place at the bottom right of every page (D45): above her line on the pages that have it, else above
// the hint bar. What is chosen on the page (a row, the reading cursor: focusTop..focusBottom) she leaves
// alone: when it comes under her she steps out of sight
constexpr int HER_W = 34, HER_H = 33;
int herTop(bool sayLine) { return (sayLine ? (int)SAY_Y : FOOT_Y) - HER_H; }
void herCorner(App &a, Gfx &g, bool sayLine, int focusTop = -1, int focusBottom = -1) {
    const int y = herTop(sayLine);
    if (focusBottom > y + 2 && focusTop < y + HER_H) return;
    mascot(g, pose(), W - HER_W, y, a.now);
}
Mood mood() {
    switch (pose()) {
    case Pose::Think: return Mood::Think;
    case Pose::Happy: return Mood::Happy;
    case Pose::Error: return Mood::Worried;
    default: return Mood::Neutral;
    }
}

// the line she says at the bottom: what she does, else the recording's problem, else (the home page)
// what is not set up yet (D53: Fn+S, never a popup), else what she said last
// the work under way, unless it only waits for the network and the home page can say why (D53)
const char *doing(bool setupToo) {
    const char *s = worker::activity();
    if (setupToo && worker::phase() == worker::Phase::Net && guide::hint()[0]) return "";
    return s;
}
void sayLine(Gfx &g, bool setupToo = false) {
    const char *s = doing(setupToo);
    if (!s[0] && rec::noteAt() && hal::ms() - rec::noteAt() < 8000) s = rec::note();
    bool setup = false;
    if (!s[0] && setupToo) setup = (s = guide::hint())[0];
    if (!s[0]) s = worker::said().text;
    if (!s[0]) s = tr("按住侧键或 Tab，对我说", "Hold G0 or Tab and talk to me");
    g.hline(0, SAY_Y - 1, W, T.line);
    mascotHead(g, mood(), 2, SAY_Y + 1, true);
    g.text(FONT8, s, 15, SAY_Y + 2, setup ? T.acc : worker::said().bad && !doing(setupToo)[0] ? T.warn : T.text, AL_L, W - 18);
}

// ------------------------------------------------------------------ the inbox
struct Row {
    int seq;
    char state, src;
    bool her;
    char when[16];
    char text[100];
};
constexpr int ROWS = 16;
Row rows[ROWS];
int nRows = 0;
bool rowsReady = false;
os::Mutex rowsLock;
std::atomic<bool> rowsLoading{false};

void loadRows(const char *) {
    int seqs[ROWS];
    int n = inbox::list(seqs, ROWS, true);
    Row tmp;
    int got = 0;
    for (int i = 0; i < n; ++i) {
        tasks::storageService();   // a recording's writes between two entries (docs/11)
        inbox::Entry e;
        if (!inbox::load(seqs[i], e)) continue;
        tmp = Row{};
        tmp.seq = e.seq, tmp.state = e.state, tmp.src = e.src, tmp.her = e.her;
        if (e.at) clock::label(e.at, tmp.when, sizeof tmp.when);
        else snprintf(tmp.when, sizeof tmp.when, "#%d", e.seq);
        if (e.state == inbox::DONE && !e.her) snprintf(tmp.text, sizeof tmp.text, "%s", e.said);   // said to her: the words (D39)
        else if (e.state == inbox::FAIL || e.err[0]) snprintf(tmp.text, sizeof tmp.text, "%s", e.err);
        if (!tmp.text[0]) {   // the start of the words
            char p[48];
            fs::Result r;
            inbox::path(e.seq, "text", p, sizeof p);
            int k = fs::readAt(sysId(), p, 0, tmp.text, sizeof tmp.text - 1, r);
            tmp.text[k > 0 ? text::whole(tmp.text, (size_t)k) : 0] = 0;
        }
        if (!tmp.text[0]) snprintf(tmp.text, sizeof tmp.text, tr("录音 %u 秒", "%u s recorded"), (unsigned)((e.ms + 500) / 1000));
        for (char *c = tmp.text; *c; ++c)
            if (*c == '\n') *c = ' ';
        os::Lock l(rowsLock);
        rows[got++] = tmp;
    }
    {
        os::Lock l(rowsLock);
        nRows = got, rowsReady = true;
    }
    rowsLoading = false;
    redraw();
}

int openSeq = 0;           // the entry page's entry
char readPath[96] = "";    // the reader's file

class InboxPage : public Page {
public:
    uint32_t seen = 0xFFFFFFFF;
    int sel = 0;
    const char *route() const override { return "inbox"; }
    bool animated() const override { return herBusy(); }
    enum { A_UP = 1, A_DOWN, A_OPEN, A_TYPE, A_DIR };
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "上一条", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下一条", "Down", 0},
            {K_OK, 0, FN_NO, A_OPEN, "ENT", "看结果", "Open", KB_BAR},
            {K_CHAR, 'n', FN_NO, A_TYPE, "N", "打字记", "Type", KB_BAR},
            {K_CHAR, 'o', FN_NO, A_DIR, "O", "笔记库", "Notes", KB_BAR},
        };
        return {B, 5};
    }
    void enter(App &) override { seen = 0xFFFFFFFF; }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action == A_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (action == A_DOWN) sel = sel + 1 < nRows ? sel + 1 : sel;
        else if (action == A_OPEN) {
            if (!nRows) return a.shake(), true;
            openSeq = rows[sel].seq;
            a.navigate("entry");
        } else if (action == A_TYPE)
            a.navigate("type");
        else if (action == A_DIR)
            a.navigate("dir");
        a.invalidate();
        return true;
    }
    void build(App &, NodeList &n) override {
        if (worker::changes() != seen && !rowsLoading && !rec::recording()) {   // not while recording: the card is its (D48)
            seen = worker::changes();
            rowsLoading = true;
            if (!tasks::storage(loadRows, "")) rowsLoading = false;
        }
        n.add("inbox.said", Role::Status, worker::activity()[0] ? worker::activity() : worker::said().text);
        os::Lock l(rowsLock);
        if (sel >= nRows) sel = nRows ? nRows - 1 : 0;
        for (int i = 0; i < nRows; ++i) {
            char key[16], label[160];
            snprintf(key, sizeof key, "inbox.%d", rows[i].seq);
            snprintf(label, sizeof label, "%s %s", inbox::label(rows[i].state, rows[i].her), rows[i].text);   // the time is on the entry page (the user, 12-09)
            n.add(key, Role::Item, label, 0, 0, 0, 0, (uint8_t)(NF_FOCUSABLE | (i == sel ? NF_SELECTED : 0)));
        }
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_EDIT, tr("肥鱼笔记本", "Feiyu Notebook"), tr("收件箱", "Inbox"), a.status);
        const int w = W, rows_ = (SAY_Y - 1 - BODY_Y) / ROW_H;
        os::Lock l(rowsLock);
        if (!nRows) paragraph(g, FONT12, rowsReady ? tr("还没有记录。按住侧键或 Tab 说话，或按 N 打字。", "Nothing yet. Hold G0 or Tab and talk, or press N to type.") : tr("读取中…", "Reading…"), 6, BODY_Y + 8, w - 12, 6, T.dim, TURN_LH);
        int top = sel >= rows_ ? sel - rows_ + 1 : 0;
        for (int i = top; i < nRows && i < top + rows_; ++i) {
            const Row &r = rows[i];
            row(g, 0, BODY_Y + (i - top) * ROW_H, w, ROW_H, r.text, inbox::label(r.state, r.her), r.src == 'k' ? IC_EDIT : IC_SPEAKER, i == sel);
        }
        const int sy = BODY_Y + (sel - top) * ROW_H;
        herCorner(a, g, true, nRows ? sy : -1, nRows ? sy + ROW_H : -1);   // over the rows, the chosen one left alone
        sayLine(g);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ text pages (an entry, a note)
// what a page reads is put in the reader's buffer by a storage job
std::atomic<bool> textReady{false};
char entryNotes[MAX_ITEMS][96];
int nEntryNotes = 0;

void loadEntry(const char *) {
    int cap;
    char *buf = worker::readerBuf(cap);
    int n = 0;
    nEntryNotes = 0;
    inbox::Entry e;
    if (!inbox::load(openSeq, e)) {
        snprintf(buf, cap, "%s", tr("这条已经不在收件箱里了。", "This one is no longer in the inbox."));
    } else {
        char when[16];   // when it was said: here, not in the lists
        if (e.at) clock::label(e.at, when, sizeof when);
        else snprintf(when, sizeof when, "#%d", e.seq);
        const char *more = e.state == inbox::DONE ? e.said : e.err;
        n += snprintf(buf + n, cap - n, "%s · %s%s%s\n", when, inbox::label(e.state, e.her), more[0] ? " · " : "", more);
        char p[48], jl[1024];
        int k;
        inbox::path(e.seq, "notes", p, sizeof p);
        if (e.state == inbox::DONE && inbox::readAll(p, jl, sizeof jl, k)) {
            n += snprintf(buf + n, cap - n, "%s", tr("\n—— 笔记（按数字键打开）——\n", "\n—— Notes (a number opens one) ——\n"));
            for (char *line = jl; line && *line && nEntryNotes < MAX_ITEMS;) {
                char *end = strchr(line, '\n');
                if (end) *end = 0;
                char *tab = strchr(line, '\t');
                if (tab) {
                    *tab = 0;
                    snprintf(entryNotes[nEntryNotes], sizeof entryNotes[0], "%s", line);
                    const char *shown = strstr(line, "/笔记/");
                    n += snprintf(buf + n, cap - n, "%d  %s%s\n", nEntryNotes + 1, shown ? shown + 1 : line, atol(tab + 1) >= 0 ? tr("（补充）", " (added to)") : "");
                    ++nEntryNotes;
                }
                line = end ? end + 1 : nullptr;
            }
        }
        n += snprintf(buf + n, cap - n, "%s", tr("\n—— 原文 ——\n", "\n—— As said ——\n"));
        inbox::path(e.seq, "text", p, sizeof p);
        fs::Result r;
        k = fs::readAt(sysId(), p, 0, buf + n, cap - n - 1, r);
        if (k > 0) n += (int)text::whole(buf + n, (size_t)k);
        else n += snprintf(buf + n, cap - n, "%s", tr("（还没有转写）", "(not heard yet)"));
        if (n < cap - 1 && buf[n - 1] != '\n') buf[n++] = '\n', buf[n] = 0;
        inbox::path(e.seq, "her", p, sizeof p);   // what she did with it (D39)
        int hn;
        if (n >= cap - 1) {
        } else if (inbox::readAll(p, jl, sizeof jl, hn)) n += snprintf(buf + n, cap - n, "%s%s", tr("\n—— 肥鱼做了 ——\n", "\n—— What Feiyu did ——\n"), jl);
        else if (e.her) n += snprintf(buf + n, cap - n, "%s", tr("\n—— 肥鱼做了 ——\n（这条之前没有记下）\n", "\n—— What Feiyu did ——\n(not kept for this one)\n"));
        if (n > cap - 1) n = cap - 1;
        buf[n] = 0;
    }
    textReady = true;
    redraw();
}

// each line of a card file to fn, read in pieces (a line longer than the piece is cut)
template <class F> void eachLine(const char *path, F fn) {
    static char b[512];
    fs::Result r;
    uint32_t off = 0;
    int have = 0;
    for (;;) {
        int k = fs::readAt(sysId(), path, off, b + have, (int)sizeof b - 1 - have, r);
        if (k <= 0 && !have) break;
        if (k > 0) off += (uint32_t)k, have += k;
        b[have] = 0;
        char *nl = strchr(b, '\n');
        if (!nl && k > 0 && have < (int)sizeof b - 1) continue;
        if (!nl) nl = b + have;   // the last line, or one too long
        char keep = *nl;
        *nl = 0;
        fn(b);
        int used = (int)(nl - b) + (keep ? 1 : 0);
        memmove(b, b + used, (size_t)(have - used));
        have -= used;
        if (k <= 0 && !have) break;
    }
}

// ---- links on the reading page (D37): where each [[link]] of the text shown is, noted while it is drawn
constexpr int LINKS = 32, BACKLINK_NOTES = 120;   // memory is tight (no PSRAM): small tables
struct Link {
    char target[64];
    int16_t line;    // the line of the text it is on (lines end at a newline)
};
Link links[LINKS];
int nLinks = 0;
int linkSel = -1;            // the chosen one; -1: none
int cursorLine = -1;         // the reading page's cursor, a line of the text (D43); -1: none
int curV = 0, curNL = 1;     // where the cursor's line is drawn: its first visual line, how many it wraps to
int nSrc = 0;                // lines in the text

// the links on line `ln`: the first, and how many
int linksAt(int ln, int &first) {
    int k = 0;
    first = -1;
    for (int i = 0; i < nLinks; ++i)
        if (links[i].line == ln && !k++) first = i;
    return k;
}
char pendingLink[96] = "";   // a link followed: the job finds its file before reading it
char anchor[16] = "";        // a block (^id) in a log: scrolled to once the text is drawn
int anchorV = -1, anchorLine = 0;

// [[target|alias]] or [[target#heading]] -> the file (and a block id); the title alone is looked up in the index
bool resolveLink(const char *link, char *path, int cap, char *blk, int bcap) {
    char t[96];
    snprintf(t, sizeof t, "%s", link);
    if (char *bar = strchr(t, '|')) *bar = 0;
    blk[0] = 0;
    if (char *h = strchr(t, '#')) {
        if (h[1] == '^') snprintf(blk, bcap, "%s", h + 2);
        *h = 0;
    }
    size_t tl = strlen(t);
    if (tl > 3 && !strcmp(t + tl - 3, ".md")) t[tl - 3] = 0;
    fs::Result r;
    if (strchr(t, '/')) {
        snprintf(path, cap, "%s/%s.md", book::VAULT, t);
        return fs::size(sysId(), path, r) >= 0;
    }
    bool found = false;
    eachLine(book::INDEX, [&](char *l) {   // cat \t title \t head: the latest of that title
        char *tab = strchr(l, '\t');
        if (!tab) return;
        *tab++ = 0;
        char *e = strchr(tab, '\t');
        if (e) *e = 0;
        if (!strcmp(tab, t)) snprintf(path, cap, "%s/笔记/%s/%s.md", book::VAULT, l, tab), found = true;
    });
    if (found && fs::size(sysId(), path, r) >= 0) return true;
    snprintf(path, cap, "%s/%s.md", book::VAULT, t);   // at the vault's top (made on a computer)
    return fs::size(sysId(), path, r) >= 0;
}

// whether a card file has any of the words (read in pieces of its own: eachLine's buffer is in use)
bool fileHas(const char *path, const char *const *words, int n) {
    static char b[384];
    fs::Result r;
    uint32_t off = 0;
    for (;;) {
        int k = fs::readAt(sysId(), path, off, b, (int)sizeof b - 1, r);
        if (k <= 0) return false;
        b[k] = 0;
        for (int i = 0; i < n; ++i)
            if (strstr(b, words[i])) return true;
        if (k < (int)sizeof b - 1) return false;
        off += (uint32_t)k - 100;   // overlapping: a link across two pieces is still found
    }
}

uint32_t hashOf(const char *s) {   // FNV-1a: the notes seen, without keeping their names
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

// the notes that link to this one, appended to the text shown (only on screen: Obsidian has its own panel, D38)
void backlinks(char *buf, int cap) {
    const char *notes = strstr(readPath, "/笔记/");
    if (!notes) return;
    char rel[96], title[72];
    snprintf(rel, sizeof rel, "%s", notes + 1);
    size_t rl = strlen(rel);
    if (rl > 3) rel[rl - 3] = 0;   // 笔记/cat/title
    const char *ts = strrchr(rel, '/');
    snprintf(title, sizeof title, "%s", ts ? ts + 1 : rel);
    char want1[104], want2[80], want3[80];
    snprintf(want1, sizeof want1, "[[%s", rel);
    snprintf(want2, sizeof want2, "[[%s]]", title);
    snprintf(want3, sizeof want3, "[[%s|", title);
    const char *const wants[] = {want1, want2, want3};
    static uint32_t seen[BACKLINK_NOTES];
    int nSeen = 0;
    char add[400];
    int n = 0;
    eachLine(book::INDEX, [&](char *l) {   // cat \t title \t head; each note once
        char *tab = strchr(l, '\t');
        if (!tab || nSeen >= BACKLINK_NOTES || n > (int)sizeof add - 100) return;
        *tab++ = 0;
        char *e = strchr(tab, '\t');
        if (e) *e = 0;
        char r2[96];
        if (snprintf(r2, sizeof r2, "笔记/%s/%s", l, tab) >= (int)sizeof r2 || !strcmp(r2, rel)) return;
        uint32_t h = hashOf(r2);
        for (int i = 0; i < nSeen; ++i)
            if (seen[i] == h) return;
        seen[nSeen++] = h;
        char p[112];
        snprintf(p, sizeof p, "%s/%s.md", book::VAULT, r2);
        if (fileHas(p, wants, 3))
            n += snprintf(add + n, sizeof add - n, "%s[[%s]]\n", n ? "" : tr("\n—— 被提到 ——\n", "\n—— Linked from ——\n"), r2);
    });
    if (!n) return;
    int have = (int)strlen(buf);
    if (have + n >= cap) return;
    memcpy(buf + have + 1, add + 1, (size_t)n);   // all but the first character, then it: the text is never cut half way
    buf[have + n] = 0;
    buf[have] = add[0];
}

void loadFile(const char *) {
    int cap;
    char *buf = worker::readerBuf(cap);
    fs::Result r;
    if (pendingLink[0]) {   // a link followed
        char path[sizeof readPath], blk[16];
        bool ok = resolveLink(pendingLink, path, sizeof path, blk, sizeof blk);
        snprintf(readPath, sizeof readPath, "%s", path);
        snprintf(anchor, sizeof anchor, "%s", blk);
        if (!ok) {
            snprintf(buf, cap, tr("没有这篇：%s\n\n按 ` 返回", "No such note: %s\n\n` to go back"), pendingLink);
            pendingLink[0] = 0;
            textReady = true;
            redraw();
            return;
        }
        pendingLink[0] = 0;
    }
    int k = fs::readAt(sysId(), readPath, 0, buf, cap - 1, r);
    if (k < 0) snprintf(buf, cap, tr("读不到：%s", "Cannot read: %s"), r.why);
    else buf[text::whole(buf, (size_t)k)] = 0;
    textReady = true;
    redraw();
    if (k >= 0) {   // then who links here (a moment later: many notes are read)
        backlinks(buf, cap);
        redraw();
    }
}

// one line's colour as VS Code shows Markdown (theme.h); in the front matter "key: value" is two
uint16_t lineColour(const char *l, bool front, int &keyLen) {
    keyLen = 0;
    if (!strncmp(l, "---", 3)) return SYN_GREY;
    if (front) {
        const char *c = strchr(l, ':');
        if (c) keyLen = (int)(c - l) + 1;
        return SYN_ORANGE;
    }
    if (l[0] == '#') return SYN_BLUE;
    if (!strncmp(l, "- [ ]", 5) || !strncmp(l, "- [x]", 5)) return SYN_PURPLE;
    if (!strncmp(l, "- [[", 4)) return SYN_TEAL;
    if (!strncmp(l, "↳", 3) || !strncmp(l, "->", 2) || !strncmp(l, "来源", 6)) return SYN_GREEN;
    if (!strncmp(l, "——", 6)) return T.dim;
    return T.text;
}

// the text line by line, wrapped, from visual line `top`, at most `shown` lines; returns all the lines
int markdown(Gfx &g, const char *s, int x, int y, int w, int shown, int top, bool linked = false) {
    static char line[512];
    int v = 0, drawn = 0, n = 0, li = 0;
    bool front = !strncmp(s, "---\n", 4), first = true;
    if (linked) nLinks = 0;
    for (const char *p = s;; p += n + 1) {
        const char *e = strchr(p, '\n');
        n = e ? (int)(e - p) : (int)strlen(p);
        if (!e && !n) break;
        int k = n < (int)sizeof line - 1 ? n : (int)sizeof line - 1;
        memcpy(line, p, (size_t)k), line[k] = 0;
        const char *due = tr("截止", "due");   // the font has no emoji (the file keeps it for Obsidian Tasks)
        const int dl = (int)strlen(due);
        if (char *d = strstr(line, "📅"); d && k + dl - 4 < (int)sizeof line - 1)
            memmove(d + dl, d + 4, strlen(d + 4) + 1), memcpy(d, due, (size_t)dl);
        if (!strncmp(line, "↳", 3)) line[0] = '-', line[1] = '>', memmove(line + 2, line + 3, strlen(line + 3) + 1);   // the font has no ↳ (the file keeps it)
        int keyLen;
        uint16_t c = lineColour(line, front && !first, keyLen);
        if (!first && front && !strncmp(line, "---", 3)) front = false;   // the front matter ends
        first = false;
        const bool cut = k < n;   // longer than the copy: drawn from the text itself, as it is
        const char *txt = cut ? p : line;
        const int tl = cut ? n : -1;
        int nl = k ? paragraphLines(FONT12, txt, w, tl) : 1;
        if (nl < 1) nl = 1;
        if (linked) {   // its links, in order; the block a link pointed at
            for (const char *q = strstr(line, "[["); q && nLinks < LINKS; q = strstr(q, "[[")) {
                const char *end = strstr(q + 2, "]]");
                if (!end) break;
                Link &L = links[nLinks];
                int tl = (int)(end - q - 2) < (int)sizeof L.target - 1 ? (int)(end - q - 2) : (int)sizeof L.target - 1;
                memcpy(L.target, q + 2, (size_t)tl), L.target[tl] = 0;
                L.line = (int16_t)li;
                nLinks++;
                q = end + 2;
            }
            if (anchor[0] && anchorV < 0) {
                char a[20];
                snprintf(a, sizeof a, "^%s", anchor);
                if (strstr(line, a)) anchorV = v, anchorLine = li;
            }
        }
        if (v + nl > top && drawn < shown) {
            int skip = top > v ? top - v : 0, yy = y + drawn * 13;
            if (linked && li == cursorLine) {   // the cursor's line, all its rows; with a link, as a selected row
                int f, rows = nl - skip < shown - drawn ? nl - skip : shown - drawn;
                g.fill(0, yy - 1, W, rows * 13 + 1, linksAt(li, f) ? T.accD : T.bg3);
            }
            bool hasLink = linked && strstr(line, "[[");
            if (keyLen && nl == 1 && !hasLink && !cut) {   // key blue, value orange
                char key[64];
                int kl = keyLen < (int)sizeof key - 1 ? keyLen : (int)sizeof key - 1;
                memcpy(key, line, (size_t)kl), key[kl] = 0;
                int kw = g.text(FONT12, key, x, yy, SYN_BLUE);
                g.text(FONT12, line + kl, x + kw, yy, c, AL_L, w - kw);
                drawn += 1;
            } else if (hasLink) {   // links coloured and underlined: they can be opened (D43, the user)
                int f, pick = li == cursorLine && linksAt(li, f) ? linkSel - f : -1;   // the chosen one of its links: yellow
                drawn += paragraphLinked(g, FONT12, txt, x, yy, w, shown - drawn, c, SYN_TEAL, 13, skip, tl, pick, T.warn);
            } else if (k)
                drawn += paragraph(g, FONT12, txt, x, yy, w, shown - drawn, c, 13, skip, tl);
            else
                drawn += 1;
        }
        if (linked && li == cursorLine) curV = v, curNL = nl;
        v += nl, ++li;
        if (!e) break;
    }
    if (linked) nSrc = li;
    return v;
}

// the entry page and the reading page share the reader's buffer: whose text is in it now
const void *readerOwner = nullptr;

class TextPage : public Page {
public:
    int top = 0, lines = 0;
    bool animated() const override { return herBusy(); }
    virtual void load() = 0;
    virtual const char *title() const = 0;
    enum { A_UP = 1, A_DOWN, A_NUM };
    void reload() {
        textReady = false, readerOwner = this;
        load();
    }
    void enter(App &) override {
        top = 0;
        reload();
    }
    bool scroll(App &a, int action) {
        const int shown = (FOOT_Y - BODY_Y - 2) / 13;
        if (action == A_UP) top = top > 0 ? top - 1 : 0;
        else if (action == A_DOWN) top = top + shown < lines ? top + 1 : top;
        else return false;
        a.invalidate();
        return true;
    }
    void build(App &a, NodeList &n) override {
        if (readerOwner != this && !strcmp(a.route(), route())) reload();   // only on top (a page wiped out is drawn a moment more)   // back from the page above, which filled the buffer: ours again (scroll kept)
        int cap;
        n.add("text.title", Role::Header, title());
        n.add("text.body", Role::Text, textReady ? worker::readerBuf(cap) : tr("读取中…", "Reading…"));
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        int cap;
        const char *s = textReady ? worker::readerBuf(cap) : tr("读取中…", "Reading…");
        g.clear(T.bg);
        header(g, IC_INFO, title(), nullptr, a.status);
        const int shown = (FOOT_Y - BODY_Y - 2) / 13;
        if (linked())   // where the cursor's line is first, then the page put where it shows (D43)
            follow(shown, markdown(g, s, 4, BODY_Y + 1, W - 12, 0, top, true));
        lines = markdown(g, s, 4, BODY_Y + 1, W - 12, shown, top, linked());
        scrollMarks(g, W - 5, BODY_Y + 1, FOOT_Y - 2, top > 0, top + shown < lines);
        int fT = -1, fB = -1;
        if (linked()) fT = BODY_Y + 1 + (curV - top) * 13, fB = fT + curNL * 13;   // the cursor's line
        herCorner(a, g, false, fT, fB);
        bar(a, g);
    }
    virtual bool linked() const { return false; }
    virtual void follow(int, int) {}
    virtual void bar(App &a, Gfx &g) { hints(g, keys(a)); }
};

class EntryPage : public TextPage {
public:
    const char *route() const override { return "entry"; }
    const char *title() const override {
        static char t[24];
        snprintf(t, sizeof t, tr("第 %d 条", "No. %d"), openSeq);
        return t;
    }
    void load() override {
        if (!tasks::storage(loadEntry, "")) textReady = true;
    }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "上滚", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下滚", "Down", 0},
            {K_CHAR, '1', FN_NO, A_NUM, "1-8", "打开笔记", "Open note", KB_BAR | KB_RANGE},
        };
        return {B, 3, '8'};
    }
    bool act(App &a, int action, const KeyEvent &k) override {
        if (scroll(a, action)) return true;
        int i = k.ch - '1';
        if (action != A_NUM || i < 0 || i >= nEntryNotes) return a.shake(), true;
        snprintf(readPath, sizeof readPath, "%s", entryNotes[i]);
        a.navigate("read");
        return true;
    }
};

class ReadPage : public TextPage {
public:
    // links followed from here (D37): ` goes back through them before it leaves the page
    static constexpr int HIST = 8;
    struct Was {
        char path[sizeof readPath];
        int top, cur;
    } hist[HIST];
    int cur = 0;   // the cursor, a line of the text (D43)
    int came = 0;  // the cursor just moved onto its line: +1 from above, -1 from below
    int nHist = 0;
    enum { A_OPEN = A_NUM + 1, A_LEFT, A_RIGHT, A_BACK };
    const char *route() const override { return "read"; }
    const char *title() const override {
        const char *s = strrchr(readPath, '/');
        return s ? s + 1 : readPath;
    }
    bool linked() const override { return true; }
    void load() override {
        nLinks = 0, linkSel = -1, anchorV = -1;
        if (!tasks::storage(loadFile, "")) textReady = true;
    }
    void enter(App &a) override {
        nHist = 0, anchor[0] = 0, cur = 0;
        TextPage::enter(a);
    }
    // the link on the cursor's row (the first, or the one chosen with left / right)
    void pick(int dir = 0) {
        int f, k = linksAt(cur, f);
        if (!k) linkSel = -1;
        else if (linkSel < f || linkSel >= f + k) linkSel = f;
        else if (dir) linkSel = linkSel + dir < f ? f + k - 1 : linkSel + dir >= f + k ? f : linkSel + dir;
    }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, ";.", "上下一行", "Line up / down", KB_BAR},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下一行", "Line down", 0},
            {K_LEFT, 0, FN_NO, A_LEFT, ",/", "同一行的链接", "Links on the line", 0},
            {K_RIGHT, 0, FN_NO, A_RIGHT, nullptr, "同一行下一个链接", "Next link on the line", 0},
            {K_OK, 0, FN_NO, A_OPEN, "ENT", "打开链接", "Open link", 0},
            {K_DEL, 0, FN_NO, A_BACK, "DEL", "返回", "Back", 0},
        };
        return {B, 6};
    }
    // the page follows the cursor: its whole line on screen, above 大肥鱼 in the corner while the text goes on
    // below (D45); a line taller than the screen from the end it came in by. `total`: the text's lines
    void follow(int shown, int total) override {
        const int clear = (herTop(false) - (BODY_Y + 1)) / 13, room = clear > 0 ? clear : 1;
        if (curNL <= room) {
            if (curV < top) top = curV;
            if (curV + curNL > top + room) top = curV + curNL - room;
        } else if (curNL <= shown) {
            if (curV < top) top = curV;
            if (curV + curNL > top + shown) top = curV + curNL - shown;
        } else if (came) top = came > 0 ? curV : curV + curNL - shown;
        else if (curV + curNL <= top || curV >= top + shown) top = curV;
        const int last = total > shown ? total - shown : 0;   // at the end the text stays down: she steps aside
        if (top > last && curV + curNL <= last + shown) top = last;
        came = 0;
    }
    void follow(const char *target) {
        if (nHist == HIST) memmove(hist, hist + 1, sizeof hist[0] * (HIST - 1)), nHist--;
        snprintf(hist[nHist].path, sizeof hist[0].path, "%s", readPath);
        hist[nHist].cur = cur;
        hist[nHist++].top = top;
        snprintf(pendingLink, sizeof pendingLink, "%s", target);
        anchor[0] = 0, top = 0, cur = 0;
        reload();
    }
    bool onBack(App &a) override {
        if (!nHist) return false;
        --nHist;
        snprintf(readPath, sizeof readPath, "%s", hist[nHist].path);
        top = hist[nHist].top, cur = hist[nHist].cur, anchor[0] = 0, pendingLink[0] = 0;
        reload();
        a.invalidate();
        return true;
    }
    bool act(App &a, int action, const KeyEvent &) override {
        const int shown = (FOOT_Y - BODY_Y - 2) / 13;
        if (action == A_BACK) {   // Del: back, like ` (D43)
            if (!onBack(a)) a.back();
            return true;
        }
        if (action == A_OPEN) {
            pick();
            if (linkSel < 0) return a.shake(), true;
            follow(links[linkSel].target);
            a.invalidate();
            return true;
        }
        // the cursor on a line of the text (to its newline): up / down move it a line, a line taller than the screen
        // scrolls through first; on a link it is chosen (D43, the user)
        if (action == A_DOWN) {
            if (curV + curNL > top + shown) ++top;
            else if (cur + 1 < nSrc) ++cur, came = 1;
        } else if (action == A_UP) {
            if (curV < top) --top;
            else if (cur > 0) --cur, came = -1;
        }
        pick(action == A_LEFT ? -1 : action == A_RIGHT ? 1 : 0);
        a.invalidate();
        return true;
    }
    void build(App &a, NodeList &n) override {
        TextPage::build(a, n);
        if (anchor[0] && anchorV >= 0) top = anchorV, cur = anchorLine, anchor[0] = 0, anchorV = -1;   // a block linked to: its line on top, the cursor on it
        cursorLine = cur;
        pick();
        static char c[8];
        snprintf(c, sizeof c, "%d", cur);
        n.add("text.cursor", Role::Status, c);
        if (linkSel >= 0 && linkSel < nLinks) n.add("text.link", Role::Status, links[linkSel].target);
    }
    void bar(App &a, Gfx &g) override {
        if (linkSel < 0 || linkSel >= nLinks) return hints(g, keys(a));
        char b[140], name[64];
        const char *t = links[linkSel].target, *sl = strrchr(t, '/');
        snprintf(name, sizeof name, "%s", sl ? sl + 1 : t);
        if (char *h = strchr(name, '#')) snprintf(h, sizeof name - (size_t)(h - name), "%s", h[1] == '^' ? tr(" 原话", " entry") : "");   // a block in a log: what it is
        if (char *bar = strchr(name, '|')) *bar = 0;
        if (portrait()) name[0] = 0;   // narrow: the row is lit, Enter is what matters
        int f;
        if (linksAt(cur, f) > 1) snprintf(b, sizeof b, "ENT|%s %s|,/|%s", tr("打开", "Open"), name, tr("换", "Next"));   // several on the line: left / right; Enter first (portrait is narrow)
        else snprintf(b, sizeof b, "ENT|%s %s|;.|%s", tr("打开", "Open"), name, tr("移动", "Move"));
        hints(g, b);
    }
};

// ------------------------------------------------------------------ the vault's folders
struct DirRow {
    char name[64];
    bool dir;
};
constexpr int DIR_ROWS = 40;
DirRow dirRows[DIR_ROWS];
int nDirRows = 0;
char dirPath[96] = "";   // the folder shown (book::VAULT when entered)
std::atomic<bool> dirReady{false};

struct DirSink : fs::Sink {
    char line[96];
    int len = 0, n = 0;
    void put(const char *s, size_t k, bool eol) override {
        for (size_t i = 0; i < k && len < (int)sizeof line - 1; ++i) line[len++] = s[i];
        if (!eol) return;
        line[len] = 0, len = 0;
        if (n >= DIR_ROWS || !line[0] || line[0] == '.') return;
        DirRow &r = dirRows[n];
        char *sp = strrchr(line, ' ');
        r.dir = line[strlen(line) - 1] == '/';
        if (r.dir) line[strlen(line) - 1] = 0;
        else if (sp) *sp = 0;
        snprintf(r.name, sizeof r.name, "%s", line);
        ++n;
    }
};

void loadDir(const char *) {
    book::ensure();
    DirSink s;
    fs::list(sysId(), dirPath, s);
    nDirRows = s.n;
    dirReady = true;
    redraw();
}

class DirPage : public Page {
public:
    int sel = 0;
    const char *route() const override { return "dir"; }
    bool animated() const override { return herBusy(); }
    enum { A_UP = 1, A_DOWN, A_OPEN, A_CATS };
    void reload() {
        dirReady = false, sel = 0;
        if (!tasks::storage(loadDir, "")) dirReady = true;
    }
    void enter(App &) override {
        if (!dirPath[0]) snprintf(dirPath, sizeof dirPath, "%s", book::VAULT);
        reload();
    }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "上", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下", "Down", 0},
            {K_OK, 0, FN_NO, A_OPEN, "ENT", "打开", "Open", KB_BAR},
            {K_CHAR, 'c', FN_NO, A_CATS, "C", "分类表", "Categories", KB_BAR},
        };
        return {B, 4};
    }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action == A_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (action == A_DOWN) sel = sel + 1 < nDirRows ? sel + 1 : sel;
        else if (action == A_CATS) return a.navigate("cats"), true;
        else if (action == A_OPEN) {
            if (!dirReady || !nDirRows) return a.shake(), true;
            char p[96];
            if (snprintf(p, sizeof p, "%s/%s", dirPath, dirRows[sel].name) >= (int)sizeof p) return a.shake(), true;
            if (dirRows[sel].dir) {
                snprintf(dirPath, sizeof dirPath, "%s", p);
                reload();
            } else {
                snprintf(readPath, sizeof readPath, "%s", p);
                a.navigate("read");
            }
        }
        a.invalidate();
        return true;
    }
    bool onBack(App &a) override {   // ` : up a folder first
        if (!strcmp(dirPath, book::VAULT)) return false;
        *strrchr(dirPath, '/') = 0;
        reload();
        a.invalidate();
        return true;
    }
    void leave(App &) override { snprintf(dirPath, sizeof dirPath, "%s", book::VAULT); }
    void build(App &, NodeList &n) override {
        n.add("dir.path", Role::Header, dirPath);
        for (int i = 0; dirReady && i < nDirRows; ++i) {
            char key[16];
            snprintf(key, sizeof key, "dir.%d", i);
            n.add(key, Role::Item, dirRows[i].name, 0, 0, 0, 0, (uint8_t)(NF_FOCUSABLE | (i == sel ? NF_SELECTED : 0)));
        }
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        const char *rel = dirPath + strlen(book::VAULT);
        header(g, IC_SAVE, tr("笔记库", "Notes"), rel[0] ? rel + 1 : nullptr, a.status);
        const int shown = (FOOT_Y - BODY_Y) / ROW_H;
        if (dirReady && !nDirRows) g.text(FONT12, tr("空的", "Empty"), 6, BODY_Y + 6, T.dim);
        int top = sel >= shown ? sel - shown + 1 : 0;
        for (int i = top; dirReady && i < nDirRows && i < top + shown; ++i)
            row(g, 0, BODY_Y + (i - top) * ROW_H, W, ROW_H, dirRows[i].name, dirRows[i].dir ? ">" : "", dirRows[i].dir ? IC_SAVE : IC_INFO, i == sel);
        const int sy = BODY_Y + (sel - top) * ROW_H;
        herCorner(a, g, false, nDirRows ? sy : -1, nDirRows ? sy + ROW_H : -1);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ the category table
Cats catsShown;
std::atomic<bool> catsReady{false};
char catsMsg[64] = "";
char catsAdd[TextBox::ROOM + 1] = "";

void loadCats(const char *) {
    char why[64] = "";
    if (catsAdd[0]) {
        if (book::addCat(catsAdd, why, sizeof why)) snprintf(catsMsg, sizeof catsMsg, tr("加上了「%s」", "Added \"%s\""), catsAdd);
        else snprintf(catsMsg, sizeof catsMsg, "%s", why);
        catsAdd[0] = 0;
    }
    book::ensure();
    Cats c;
    book::cats(c);
    catsShown = c;
    catsReady = true;
    redraw();
}

class CatsPage : public Page {
public:
    TextBox box;
    bool typing = false;
    const char *route() const override { return "cats"; }
    bool animated() const override { return herBusy() || typing; }
    bool textMode() const override { return typing; }
    enum { A_NEW = 1 };
    void enter(App &) override {
        typing = false, catsMsg[0] = 0, catsReady = false;
        if (!tasks::storage(loadCats, "")) catsReady = true;
    }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {{K_CHAR, 'n', FN_NO, A_NEW, "N", "新增类别", "New", KB_BAR}};
        static const KeyBind T_[] = {{K_OK, 0, FN_NO, 0, "ENT", "加入", "Add", KB_BAR}, {K_BACK, 0, FN_NO, 0, "`", "不加了", "Cancel", KB_BAR}};
        return typing ? KeyTable{T_, 2} : KeyTable{B, 1};
    }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action != A_NEW || typing) return false;
        typing = true, catsMsg[0] = 0;
        box.clear();
        a.invalidate();
        return true;
    }
    bool key(App &a, const KeyEvent &k) override {
        if (!typing) return Page::key(a, k);
        if (box.key(k) == TextBox::SUBMIT) {
            text::copy(catsAdd, sizeof catsAdd, box.text());
            box.clear();
            typing = false, catsReady = false;
            if (!tasks::storage(loadCats, "")) catsReady = true, snprintf(catsMsg, sizeof catsMsg, "%s", tr("忙，稍后再试", "Busy, try again soon"));
        }
        a.invalidate();
        return true;
    }
    bool onBack(App &a) override {
        if (!typing) return false;
        if (!box.back()) typing = false;
        a.invalidate();
        return true;
    }
    void build(App &, NodeList &n) override {
        n.add("cats.msg", Role::Status, catsMsg);
        if (typing) {
            char v[256];
            box.value(v, sizeof v);
            n.add("cats.input", Role::Input, v);
        }
        for (int i = 0; catsReady && i < catsShown.n; ++i) {
            char key[16];
            snprintf(key, sizeof key, "cats.%d", i);
            n.add(key, Role::Item, catsShown.name[i]);
        }
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_STAR, tr("分类表", "Categories"), nullptr, a.status);
        int x = 6, y = BODY_Y + 4;
        for (int i = 0; catsReady && i < catsShown.n; ++i) {   // chips, wrapped
            int w = g.text(FONT12, catsShown.name[i], -1000, 0, T.text) + 10;
            if (x + w > W - 4) x = 6, y += 17;
            g.rrect(x, y, w, 15, T.bg3, 3);
            g.text(FONT12, catsShown.name[i], x + 5, y + 1, T.text);
            x += w + 4;
        }
        if (!typing) herCorner(a, g, false);
        if (catsMsg[0]) g.text(FONT8, catsMsg, 6, FOOT_Y - 30, T.acc);
        if (typing) {
            box.drawBar(g, 4, FOOT_Y - 16, W - 8);
            box.drawLine(g, 4, FOOT_Y - 15, W - 8, a.now, tr("新类别名（最多 5 个字）", "New category (5 characters at most)"));
        } else
            g.text(FONT8, tr("肥鱼只从这里选；在电脑上改 分类.md 也行", "Feiyu only picks from these; 分类.md on a computer too"), 6, FOOT_Y - 12, T.dim);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ typing a note
char typedText[TextBox::ROOM + 1] = "";
char typedMsg[64] = "";

void saveTyped(const char *) {
    char why[64];
    int seq;
    if (rec::typed(typedText, seq, why, sizeof why)) snprintf(typedMsg, sizeof typedMsg, tr("记下了（第 %d 条）", "Taken down (No. %d)"), seq);
    else snprintf(typedMsg, sizeof typedMsg, "%s", why);
    worker::say(typedMsg, false);
}

class TypePage : public Page {
public:
    TextBox box;
    const char *route() const override { return "type"; }
    bool textMode() const override { return true; }
    void enter(App &) override { box.clear(); }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {{K_OK, 0, FN_NO, 0, "ENT", "记下", "Save", KB_BAR}, {K_BACK, 0, FN_NO, 0, "`", "返回", "Back", KB_BAR}};
        return {B, 2};
    }
    bool key(App &a, const KeyEvent &k) override {
        if (box.key(k) == TextBox::SUBMIT && box.text()[0]) {
            text::copy(typedText, sizeof typedText, box.text());
            box.clear();
            if (!tasks::storage(saveTyped, "")) return a.shake(), true;
            a.back();
        }
        a.invalidate();
        return true;
    }
    bool onBack(App &a) override { return box.back() ? (a.invalidate(), true) : false; }
    void build(App &, NodeList &n) override {
        char v[256];
        box.value(v, sizeof v);
        n.add("type.input", Role::Input, v);
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_EDIT, tr("打字记", "Type"), nullptr, a.status);
        g.text(FONT12, tr("不方便说话时打字；Ctrl 切换中/英。", "When you cannot talk. Ctrl: 中 / EN."), 6, BODY_Y + 6, T.dim, AL_L, W - 12);
        box.drawBar(g, 4, FOOT_Y - 22, W - 8);
        box.drawLine(g, 4, FOOT_Y - 20, W - 8, a.now, tr("想记的事", "What to take down"));
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ the recording sheet (route "ask")
class RecPage : public Page {
public:
    const char *route() const override { return ROUTE_ASK; }
    bool overlay() const override { return true; }
    bool animated() const override { return true; }
    void enter(App &a) override {
        if (!rec::recording() && !rec::start()) a.shake();
    }
    bool key(App &, const KeyEvent &) override { return true; }   // nothing but letting go ends it
    bool talk(App &) override { return true; }
    bool onBack(App &) override { return true; }
    void build(App &, NodeList &n) override {
        char s[64];
        if (!rec::live()) snprintf(s, sizeof s, "%s", tr("准备录音…", "Getting ready…"));   // the microphone not on yet (D48)
        else snprintf(s, sizeof s, tr("在听 %u.%u 秒 · 第 %d 段", "Listening %u.%u s · part %d"), (unsigned)(rec::ms() / 1000), (unsigned)(rec::ms() / 100 % 10), rec::piece() + 1);
        n.add("rec.state", Role::Status, s);
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        if (!rec::recording()) return;   // done: the per-frame hook takes the sheet away (nb.cpp)
        if (rec::heldMs() < rec::MIN_MS) return;   // a tap so far (it opens or closes her page, D27): no sheet yet
        backdrop(g);
        // landscape: she on the left, the time and the level on her right; portrait (D24): one under another
        const bool tall = portrait();
        const int px = tall ? 10 : 30, pw = W - 2 * px, ph = tall ? 150 : 80, py = tall ? (H - ph) / 2 - 10 : 24;
        panel(g, px, py, pw, ph, tr("对肥鱼说", "Talk to Feiyu"));
        const int mx = tall ? px + (pw - 32) / 2 : px + 8, my = py + 20;
        mascot(g, Pose::Listen, mx, my, a.now);
        char s[48];
        snprintf(s, sizeof s, tr("%u.%u 秒  第 %d 段", "%u.%u s  part %d"), (unsigned)(rec::ms() / 1000), (unsigned)(rec::ms() / 100 % 10), rec::piece() + 1);
        const int tx = tall ? px + 8 : px + 50, ty = tall ? my + 40 : py + 22, bx = tall ? px + (pw - 42) / 2 : tx, by = tall ? ty + 34 : py + 50;
        g.text(FONT12, s, tall ? px + pw / 2 : tx, ty, T.text, tall ? AL_C : AL_L);
        for (int i = 0; i < 5; ++i) g.fill(bx + i * 9, by - i * 3, 6, 6 + i * 3, i < rec::level() ? T.acc : T.bg3);
        paragraph(g, FONT8, tr("松开就记下，可以一口气说好几件事", "Let go to take it down; several things at once is fine"), px + 8, py + ph - (tall ? 24 : 22), pw - 16, 2, T.dim, 10);
    }
};

// ------------------------------------------------------------------ the keys of the page under it
class KeysPage : public Page {
public:
    const char *route() const override { return ROUTE_KEYS; }
    bool overlay() const override { return true; }
    void build(App &, NodeList &n) override { n.add("keys", Role::Header, tr("按键", "Keys")); }
    void draw(App &a, Gfx &g, const NodeList &) override {
        backdrop(g);
        panel(g, 10, 8, W - 20, H - 26, tr("按键", "Keys"));
        int y = 22;
        auto line = [&](const char *cap, const char *what) {
            if (y > H - 30) return;
            g.text(FONT8, keyName(cap), 18, y, T.acc);
            g.text(FONT8, what, 70, y, T.text, AL_L, W - 90);
            y += 10;
        };
        line("TAB", tr("点一下开关肥鱼页，按住对她说", "Tap: her page · hold: talk"));
        Page *under = a.beneath(this);
        if (under) {
            KeyTable t = under->keys(a);
            for (int i = 0; i < t.n; ++i)
                if (t.b[i].cap && strcmp(t.b[i].cap, "TAB")) line(t.b[i].cap, tr(t.b[i].zh, t.b[i].en));
        }
        line("`", tr("返回上一层", "Back"));
        line("H", tr("回今天（首页），打字时除外；Fn+M 也行", "Today (home), but not when typing; Fn+M too"));
        line("Fn+S", tr("设置", "Settings"));
        line("Fn+R", tr("横屏 / 竖屏", "Turn the screen"));
        g.text(FONT8, tr("开机或复位时别按着侧键 G0（会进下载模式）", "Don't hold G0 while it starts (download mode)"), 18, H - 30, T.warn, AL_L, W - 36);
        hints(g, tr("`|关闭", "`|Close"));
    }
};

// ------------------------------------------------------------------ 肥鱼's page (D27): Tab or G0 tapped anywhere
// opens it over the page you are on, tapped again closes it. The last few questions and her replies from the core's transcript (/agent/chat.log), newest at the
// bottom; while she works, what she is doing. She stands at the bottom right over the words.
struct Turn {
    bool mine;
    char text[260];
};
constexpr int TURNS = 8;

class FeiyuPage : public Page {
public:
    int up = 0;   // lines scrolled up from the newest
    Turn turns[TURNS];
    int nTurns = 0;
    const char *route() const override { return ROUTE_FEIYU; }
    bool animated() const override { return app().waiting || rec::recording() || worker::busy() || worker::activity()[0]; }
    enum { A_UP = 1, A_DOWN };
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "往前翻", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "往后翻", "Down", 0},
            {K_TAB, 0, FN_NO, 0, "TAB", "关掉 · 按住说", "Close · hold", KB_BAR},
        };
        return {B, 3};
    }
    void enter(App &) override { up = 0; }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action == A_UP) up++;
        else if (action == A_DOWN) up = up > 0 ? up - 1 : 0;
        a.invalidate();
        return true;
    }
    // the turns from the transcript's window: what the person said (a voice entry without its
    // "[语音 条目=N …]" head) and what she replied
    void load(App &a) {
        nTurns = 0;
        transcript::View v;
        int n = transcript::count();
        for (int i = 0; i < n; ++i) {
            transcript::Entry e;
            if (!transcript::at(i, e) || !e.nf) continue;
            bool mine = e.kind == transcript::ASK || e.kind == transcript::SAID;
            if (!mine && e.kind != transcript::SAY && e.kind != transcript::HELP) continue;
            char t[240];
            transcript::unescape(e.f[0].p, e.f[0].n, t, sizeof t);
            const char *body = t, *who = mine ? tr("你：", "You: ") : tr("肥鱼：", "Feiyu: ");
            if (mine && !strncmp(t, "[语音", strlen("[语音"))) {
                const char *k = strstr(t, "] ");
                if (k) body = k + 2, who = tr("你（语音）：", "You (said): ");
            }
            if (nTurns == TURNS) memmove(turns, turns + 1, sizeof turns[0] * (TURNS - 1)), nTurns--;
            turns[nTurns].mine = mine;
            snprintf(turns[nTurns].text, sizeof turns[0].text, "%s%s", who, body);
            nTurns++;
        }
        if (a.waiting && nTurns < TURNS) {   // her step now
            turns[nTurns].mine = false;
            snprintf(turns[nTurns].text, sizeof turns[0].text, "%s%s", tr("肥鱼：", "Feiyu: "), a.progress[0] ? a.progress : tr("想一想…", "Thinking…"));
            nTurns++;
        }
    }
    void build(App &a, NodeList &n) override {
        load(a);
        char key[16];
        for (int i = 0; i < nTurns; ++i) snprintf(key, sizeof key, "feiyu.%d", i), n.add(key, Role::Message, turns[i].text);
        n.add("feiyu.status", Role::Status, worker::activity()[0] ? worker::activity() : worker::said().text);
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_EDIT, tr("肥鱼", "Feiyu"), tr("问答", "Chat"), a.status);
        const int x = 4, w = W - 8, top = BODY_Y + 2, rows = (SAY_Y - 2 - top) / TURN_LH;
        if (!nTurns)
            paragraph(g, FONT12, tr("按住侧键或 Tab 对我说：记一件事、找一篇笔记、问个问题。", "Hold G0 or Tab and tell me: something to take down, a note to find, a question."), x, top + 4, w - 40, 6, T.dim, TURN_LH);
        int lines[TURNS], total = 0;
        for (int i = 0; i < nTurns; ++i) lines[i] = paragraphLines(FONT12, turns[i].text, w), total += lines[i];
        if (up > total - rows) up = total > rows ? total - rows : 0;
        int first = total - rows - up;   // the first line on screen
        if (first < 0) first = 0;
        for (int i = 0, L = 0; i < nTurns; L += lines[i++]) {
            if (L + lines[i] <= first || L >= first + rows) continue;
            int skip = first > L ? first - L : 0;
            int y = top + (L + skip - first) * TURN_LH;
            int most = first + rows - (L + skip);
            paragraph(g, FONT12, turns[i].text, x, y, w, most, turns[i].mine ? T.accL : T.text, TURN_LH, skip);
        }
        scrollMarks(g, W - 3, top, SAY_Y - 2, first > 0, up > 0);
        herCorner(a, g, true);   // standing at the bottom right, over the words
        sayLine(g);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ home: 今天 (D27)
// The todos not ticked in the notes (dated first, the overdue in the warning colour), then the
// inbox's latest few. Read by a storage job from the latest notes the index lists (/agent/nb/index.txt).
struct Todo {
    char text[100];
    char date[11];   // "" when it has none
    char rel[96];    // the note, in the vault
};
constexpr int TODOS = 10, NOTES = 30;   // the latest NOTES notes are looked through
Todo todos[TODOS];
int nTodos = 0;
bool todosReady = false;
std::atomic<bool> todosLoading{false};
std::atomic<uint32_t> vaultSeen{0};   // refresh() bumps vaultVer: the lists are read again
std::atomic<uint32_t> vaultVer{1};


// the todos not ticked in the latest NOTES notes (up to TODOS * 2), dated first, earliest first; the
// storage task only (eachLine's buffer, the static tables)
int collectTodos(Todo *got) {
    static char rels[NOTES][96];   // oldest first; a note written again moves to the end
    int nRel = 0;
    eachLine(book::INDEX, [&](char *l) {   // cat \t title \t head, the latest last
        char *t = strchr(l, '\t');
        if (!t) return;
        *t++ = 0;
        char *e = strchr(t, '\t');
        if (e) *e = 0;
        char rel[96];
        if (!*l || !*t || snprintf(rel, sizeof rel, "笔记/%s/%s.md", l, t) >= (int)sizeof rel) return;
        int at = nRel;
        for (int i = 0; i < nRel; ++i)
            if (!strcmp(rels[i], rel)) at = i;
        if (at == nRel && nRel == NOTES) at = 0;   // full: the oldest goes
        if (at < nRel) memmove(rels[at], rels[at + 1], sizeof rels[0] * (size_t)(nRel - at - 1)), --nRel;
        memcpy(rels[nRel++], rel, sizeof rel);
    });
    int n = 0;
    for (int i = 0; i < nRel; ++i) {
        tasks::storageService();   // a recording's writes between two notes (docs/11)
        char p[112];
        snprintf(p, sizeof p, "%s/%s", book::VAULT, rels[i]);
        eachLine(p, [&](char *l) {
            if (strncmp(l, "- [ ] ", 6) || n >= TODOS * 2) return;
            Todo &t = got[n++];
            t = Todo{};
            char *d = strstr(l, "📅 ");
            if (d) text::copyN(t.date, sizeof t.date, d + strlen("📅 "), 10), *d = 0;
            char *e = l + strlen(l);
            while (e > l + 6 && e[-1] == ' ') *--e = 0;
            snprintf(t.text, sizeof t.text, "%s", l + 6);
            t.text[text::whole(t.text, strlen(t.text))] = 0;
            snprintf(t.rel, sizeof t.rel, "%s", rels[i]);
        });
    }
    // dated first, earliest first; then the rest in the order found
    for (int i = 1; i < n; ++i)
        for (int j = i; j > 0; --j) {
            const Todo &a = got[j - 1], &b = got[j];
            bool swap = (!a.date[0] && b.date[0]) || (a.date[0] && b.date[0] && strcmp(a.date, b.date) > 0);
            if (!swap) break;
            Todo t = got[j];
            got[j] = got[j - 1], got[j - 1] = t;
        }
    return n;
}

Todo todoBuf[TODOS * 2];   // collectTodos's result: the home page and nb todos, both on the storage task

void loadTodos(const char *) {
    Todo *got = todoBuf;
    int n = collectTodos(got);
    {
        os::Lock l(rowsLock);
        nTodos = n < TODOS ? n : TODOS;
        memcpy(todos, got, sizeof(Todo) * (size_t)nTodos);
        todosReady = true;
    }
    todosLoading = false;
    redraw();
}

struct TodoAsk {
    char *out;
    int cap, n;
};
void todoJob(void *v) {   // one line a todo: date｜text｜note; whole lines only
    TodoAsk &q = *static_cast<TodoAsk *>(v);
    Todo *got = todoBuf;
    int n = collectTodos(got), k = 0;
    q.out[0] = 0, q.n = 0;
    for (int i = 0; i < n; ++i) {
        char l[220];
        int m = snprintf(l, sizeof l, "%s｜%s｜%s\n", got[i].date[0] ? got[i].date : tr("无日期", "no date"), got[i].text, got[i].rel);
        if (m >= (int)sizeof l || k + m >= q.cap) break;
        memcpy(q.out + k, l, (size_t)m + 1), k += m, q.n++;
    }
}

// ------------------------------------------------------------------ the boot screen (D47): on the home page
// for its first moments and until the card is up; what is wrong with the card is said here
constexpr uint32_t BOOT_MS = 1500;
bool booting() { return hal::ms() < BOOT_MS || card::state() != card::State::Mounted; }
void bootScreen(App &a, Gfx &g) {
    g.clear(T.bg);
    const int cx = W / 2, top = H / 2 - 52;
    g.text(FONT12, tr("肥鱼笔记本", "Feiyu Notebook"), cx, top, T.hi, AL_C, 0, 2);
    g.text(FONT12, tr("随身灵感仓库", "A pocket vault for ideas"), cx, top + 30, T.acc, AL_C);
    mascot(g, Pose::Wave, cx - 16, top + 50, a.now);
    const char *st = nullptr;
    switch (card::state()) {
    case card::State::Starting: case card::State::Mounted: st = tr("读卡中…", "Reading the card…"); break;
    case card::State::Failed: st = tr("TF 卡读不了：请用 FAT32 格式化后重启", "The TF card cannot be read: format it FAT32, restart"); break;
    default: st = tr("没插 TF 卡：插上后重启", "No TF card: put one in, restart"); break;
    }
    g.text(FONT8, st, cx, top + 92, card::state() == card::State::Starting || card::state() == card::State::Mounted ? T.dim : T.warn, AL_C, W - 8);
    g.text(FONT8, "v" FY_VERSION, cx, H - 12, T.dim, AL_C);
}

class TodayPage : public Page {
public:
    int sel = 0;
    uint32_t seenRows = 0xFFFFFFFF;
    const char *route() const override { return "home"; }
    bool animated() const override { return herBusy() || booting(); }
    enum { A_UP = 1, A_DOWN, A_OPEN, A_INBOX, A_DIR, A_TYPE };
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "上一条", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下一条", "Down", 0},
            {K_OK, 0, FN_NO, A_OPEN, "ENT", "打开", "Open", KB_BAR},
            {K_CHAR, 'i', FN_NO, A_INBOX, "I", "收件箱", "Inbox", KB_BAR},
            {K_CHAR, 'o', FN_NO, A_DIR, "O", "笔记库", "Notes", KB_BAR},
            {K_CHAR, 'n', FN_NO, A_TYPE, "N", "打字记", "Type", KB_BAR},
        };
        return {B, 6};
    }
    void enter(App &) override { vaultSeen = 0, seenRows = 0xFFFFFFFF; }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action == A_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (action == A_DOWN) sel = sel + 1 < nTodos ? sel + 1 : sel;
        else if (action == A_OPEN) {
            if (!nTodos) return a.shake(), true;
            snprintf(readPath, sizeof readPath, "%s/%s", book::VAULT, todos[sel].rel);
            a.navigate("read");
        } else
            a.navigate(action == A_INBOX ? "inbox" : action == A_DIR ? "dir" : "type");
        a.invalidate();
        return true;
    }
    void build(App &, NodeList &n) override {
        // not while recording: the card is the recording's (D48); its end draws the page again
        if (vaultSeen != vaultVer + worker::changes() && !todosLoading && !rec::recording()) {   // a note written, or she edited one
            vaultSeen = vaultVer + worker::changes();
            todosLoading = true;
            if (!tasks::storage(loadTodos, "")) todosLoading = false;
        }
        if (worker::changes() != seenRows && !rowsLoading && !rec::recording()) {   // the inbox's latest
            seenRows = worker::changes();
            rowsLoading = true;
            if (!tasks::storage(loadRows, "")) rowsLoading = false;
        }
        const char *setup = guide::hint();   // as the say line: what she does, what is not set up, what she said
        n.add("today.status", Role::Status, doing(true)[0] ? doing(true) : setup[0] ? setup : worker::said().text);
        os::Lock l(rowsLock);
        if (sel >= nTodos) sel = nTodos ? nTodos - 1 : 0;
        char key[16], label[160];
        for (int i = 0; i < nTodos; ++i) {
            snprintf(key, sizeof key, "today.todo.%d", i);
            snprintf(label, sizeof label, "%s%s%s", todos[i].text, todos[i].date[0] ? tr(" 截止 ", " due ") : "", todos[i].date);
            n.add(key, Role::Item, label, 0, 0, 0, 0, (uint8_t)(NF_FOCUSABLE | (i == sel ? NF_SELECTED : 0)));
        }
        for (int i = 0; i < nRows && i < 3; ++i) {
            snprintf(key, sizeof key, "today.inbox.%d", rows[i].seq);
            n.add(key, Role::Text, rows[i].text);
        }
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        if (booting()) return bootScreen(a, g);
        g.clear(T.bg);
        char today[16] = "";
        uint32_t now = clock::now();
        if (now) {
            clock::Local L = clock::local(now);
            snprintf(today, sizeof today, "%04d-%02d-%02d", L.y, L.mo, L.d);
        }
        header(g, IC_EDIT, tr("今天", "Today"), today[0] ? today + 5 : "", a.status);
        int y = BODY_Y + 2;
        os::Lock l(rowsLock);
        section(g, 4, y, tr("待办", "To do"));
        y += 11;
        if (!nTodos) g.text(FONT12, todosReady ? tr("没有没勾的待办", "Nothing left to do") : tr("读取中…", "Reading…"), 8, y + 1, T.dim), y += ROW_H;
        const int inboxRows = nRows < 3 ? nRows : 3;
        const int room = (SAY_Y - 2 - y - (inboxRows ? 11 + inboxRows * ROW_H : 0)) / ROW_H;
        int top = sel >= room ? sel - room + 1 : 0, fT = -1, fB = -1;
        for (int i = top; i < nTodos && i < top + room; ++i, y += ROW_H) {
            const Todo &t = todos[i];
            if (i == sel) fT = y, fB = y + ROW_H;
            bool late = t.date[0] && today[0] && strcmp(t.date, today) < 0;
            row(g, 0, y, W, ROW_H, t.text, t.date[0] ? t.date + 5 : "", IC_NONE, i == sel, late);
        }
        if (inboxRows) {
            y += 2;
            section(g, 4, y, tr("收件箱", "Inbox"));
            y += 11;
            for (int i = 0; i < inboxRows; ++i, y += ROW_H) {
                row(g, 0, y, W, ROW_H, rows[i].text, inbox::label(rows[i].state, rows[i].her), rows[i].src == 'k' ? IC_EDIT : IC_SPEAKER, false);
            }
        }
        herCorner(a, g, true, fT, fB);
        sayLine(g, true);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ settings (D30): Fn+S anywhere
// The language, the screen's turn, the brightness; the phone setup (Wi-Fi and keys); what Wi-Fi is
// up; the version. A value changes with left / right or Enter, at once, kept (config / NVS).
class SettingsPage : public Page {
public:
    int sel = 0;
    enum Row { R_LANG, R_TURN, R_LIGHT, R_PHONE, R_WIFI, R_LLM, R_ASR, R_ABOUT, ROWS };
    enum { A_UP = 1, A_DOWN, A_LEFT, A_RIGHT, A_OK };
    const char *route() const override { return ROUTE_SETTINGS; }
    bool animated() const override { return wifi::state() == wifi::State::Connecting || herBusy(); }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_NO, A_UP, nullptr, "上一项", "Up", 0},
            {K_DOWN, 0, FN_NO, A_DOWN, nullptr, "下一项", "Down", 0},
            {K_LEFT, 0, FN_NO, A_LEFT, "<>", "改", "Change", KB_BAR},
            {K_RIGHT, 0, FN_NO, A_RIGHT, nullptr, "改", "Change", 0},
            {K_OK, 0, FN_NO, A_OK, "ENT", "改 / 打开", "Change / open", KB_BAR},
        };
        return {B, 5};
    }
    static const char *wifiText() {
        static char b[64];
        const char *st;
        switch (wifi::state()) {
        case wifi::State::Up: st = tr("已连接", "on"); break;
        case wifi::State::Connecting: st = tr("连接中", "joining"); break;
        case wifi::State::NotSet: st = tr("没设置", "not set"); break;
        case wifi::State::Failed: st = tr("连不上", "failed"); break;
        default: st = tr("关", "off");
        }
        const char *ss = wifi::ssid();
        snprintf(b, sizeof b, "%s%s%s", ss[0] ? ss : "", ss[0] ? " · " : "", st);
        return b;
    }
    // each row: its label and value now
    void rowText(int r, const char *&label, const char *&value) const {
        static char v[24];
        switch (r) {
        case R_LANG: label = tr("语言", "Language"), value = LANG == LANG_EN ? "English" : "中文"; break;
        case R_TURN: label = tr("屏幕方向", "Screen"), value = orient::name(orient::mode(), false); break;
        case R_LIGHT:
            snprintf(v, sizeof v, "%d / 10", config::getInt("brightness", 7));
            label = tr("亮度", "Brightness"), value = v;
            break;
        case R_PHONE: label = tr("手机设置", "Phone setup"), value = ">"; break;
        case R_WIFI: label = "Wi-Fi", value = wifiText(); break;
        case R_LLM:   // only whether it is filled in (D53)
        case R_ASR: {
            guide::Have h = guide::have();
            bool set = r == R_LLM ? h.llm : h.asr;
            label = r == R_LLM ? tr("DeepSeek 密钥", "DeepSeek key") : tr("通义千问密钥", "Qwen key");
            value = !h.known ? "…" : set ? tr("已填", "set") : tr("没填", "not set");
            break;
        }
        default: label = tr("版本", "Version"), value = FY_VERSION;
        }
    }
    void change(App &a, int dir) {
        if (sel == R_LANG) {
            config::set("language", LANG == LANG_EN ? "zh" : "en");
            config::apply();
            refresh();   // every page's words again
        } else if (sel == R_TURN) {
            int m = ((int)orient::mode() + (dir < 0 ? 2 : 1)) % 3;
            orient::set((orient::Mode)m, false);
        } else if (sel == R_LIGHT) {
            int b = config::getInt("brightness", 7) + (dir < 0 ? -1 : 1);
            config::setInt("brightness", b < 0 ? 0 : b > 10 ? 10 : b);
            config::apply();
        } else if (sel == R_PHONE && dir == 0)
            a.navigate(ROUTE_PHONE);
        else
            a.shake();   // Wi-Fi, the keys and the version are only shown
    }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action == A_UP) sel = sel > 0 ? sel - 1 : 0;
        else if (action == A_DOWN) sel = sel + 1 < ROWS ? sel + 1 : sel;
        else change(a, action == A_LEFT ? -1 : action == A_RIGHT ? 1 : 0);
        a.invalidate();
        return true;
    }
    void build(App &, NodeList &n) override {
        char key[24];
        static const char *const K[] = {"lang", "turn", "light", "phone", "wifi", "llmkey", "asrkey", "version"};
        for (int r = 0; r < ROWS; ++r) {
            const char *l, *v;
            rowText(r, l, v);
            char lb[96];
            snprintf(lb, sizeof lb, "%s：%s", l, v);
            snprintf(key, sizeof key, "settings.%s", K[r]);
            n.add(key, Role::Item, lb, 0, 0, 0, 0, (uint8_t)(NF_FOCUSABLE | (r == sel ? NF_SELECTED : 0)));
        }
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_STAR, tr("设置", "Settings"), nullptr, a.status);
        int y = BODY_Y + 3;
        int fT = -1, fB = -1;
        const int fit = (SAY_Y - y - 4) / ROW_H;   // landscape holds 7 of the 8: the list moves with the selection
        const int top = sel >= fit ? sel - fit + 1 : 0;
        for (int r = top; r < ROWS && y + ROW_H <= SAY_Y; ++r, y += ROW_H) {
            if (r == R_WIFI) y += 4;   // the shown-only rows, a little apart
            const char *l, *v;
            rowText(r, l, v);
            const bool under = y + ROW_H > herTop(true) && r != sel;   // a row under her: its value moves left of her
            row(g, 0, y, under ? W - HER_W : W, ROW_H, l, v, IC_NONE, r == sel);
            if (r == sel) fT = y, fB = y + ROW_H;
        }
        herCorner(a, g, true, fT, fB);
        sayLine(g);
        hints(g, keys(a));
    }
};

// ------------------------------------------------------------------ the phone setup (D31): the core's hotspot
// and page (core/net/setup.h). One code at a time, as FeiyuOS (D56): the hotspot's first; once a phone
// has joined, the page's (most phones open it by themselves: the hotspot answers their connectivity
// check with the page). ;. turns to the other one. The hotspot closes when this page is left
// (nb.cpp) or the phone says done; then Wi-Fi is joined.
class PhonePage : public Page {
    enum : uint8_t { A_SWAP = 1 };   // ;. the other code

public:
    const char *route() const override { return ROUTE_PHONE; }
    bool animated() const override { return true; }   // phones join, the state moves
    void enter(App &) override {
        showUrl = false, seen = 0;
        if (setup::state() == setup::State::Off || setup::state() == setup::State::Failed) setup::start();
    }
    static const char *stateText(bool url) {
        switch (setup::state()) {
        case setup::State::Starting: return tr("正在开热点…", "Opening the hotspot…");
        case setup::State::On:
            return url ? tr("设置页没自动打开？扫这张码，或在浏览器打开下面的地址", "No page yet? Scan this, or open the address below")
                       : tr("扫码连上热点，手机会自动打开设置页", "Scan to join the hotspot: the page opens by itself");
        case setup::State::Joining: return tr("好了，去连 Wi-Fi", "Done: joining Wi-Fi");
        case setup::State::Restarting: return tr("设置已保存，重启一下", "Settings saved: restarting");
        case setup::State::Failed: return tr("热点开不了，按 ` 返回再试", "No hotspot: ` and try again");
        default: return tr("热点已关", "Hotspot off");
        }
    }
    void build(App &a, NodeList &n) override {
        const setup::Shown &s = setup::shown();
        if (s.clients > seen && !showUrl) showUrl = true, a.invalidate();   // a phone joined: on to the page's code
        seen = s.clients;
        n.add("phone.state", Role::Status, stateText(showUrl));
        if (setup::state() != setup::State::On) return;
        char b[96];
        setup::joinCode(b, sizeof b);
        n.add("phone.join", Role::Text, b);
        setup::pageUrl(b, sizeof b);
        n.add("phone.url", Role::Text, b);
        n.add("phone.code", Role::Status, showUrl ? "page" : "join");
        snprintf(b, sizeof b, "%s %s", s.ssid, s.pass);
        n.add("phone.hotspot", Role::Text, b);
        if (s.last[0]) n.add("phone.last", Role::Text, s.last);
    }
    KeyTable keys(App &) const override {
        static const KeyBind B[] = {
            {K_UP, 0, FN_ANY, A_SWAP, ";.", "换二维码", "Other code", KB_BAR},
            {K_DOWN, 0, FN_ANY, A_SWAP, nullptr, nullptr, nullptr, 0},
            {K_BACK, 0, FN_NO, 0, "`", "关热点", "Close", KB_BAR},
        };
        return {B, 3};
    }
    bool act(App &a, int action, const KeyEvent &) override {
        if (action != A_SWAP || setup::state() != setup::State::On) return false;
        showUrl = !showUrl;
        a.invalidate();
        return true;
    }
    void draw(App &a, Gfx &g, const NodeList &) override {
        g.clear(T.bg);
        header(g, IC_STAR, tr("设置", "Settings"), tr("手机", "Phone"), a.status);
        const setup::Shown &s = setup::shown();
        const bool on = setup::state() == setup::State::On;
        const bool tall = portrait();
        const int top = BODY_Y + 3, bottom = SAY_Y - 2;
        char code[96] = "", url[64] = "";
        if (on) {
            setup::pageUrl(url, sizeof url);
            if (showUrl) snprintf(code, sizeof code, "%s", url);
            else setup::joinCode(code, sizeof code);
        }
        const char *step = showUrl ? tr("2. 打开设置页", "2. Open the page") : tr("1. 连热点", "1. Join the hotspot");
        int side, tx, ty;
        if (tall) {   // the code on top, the words below
            side = W - 40;
            if (side > (bottom - top) / 2) side = (bottom - top) / 2;
            int x = (W - side) / 2;
            if (on) qr(g, code, x, top, side), g.text(FONT8, step, W / 2, top + side + 1, T.dim, AL_C);
            tx = 6, ty = top + side + 14;
        } else {   // the code on the left, the words on the right
            side = bottom - top - 11;
            if (on) qr(g, code, 4, top, side), g.text(FONT8, step, 4 + side / 2, top + side + 1, T.dim, AL_C);
            tx = 12 + side, ty = top;
        }
        const int tw = W - tx - 4;
        ty += paragraph(g, FONT8, stateText(showUrl), tx, ty, tw, 3, setup::state() == setup::State::Failed ? T.warn : T.text, 10) * 10 + 4;
        if (on) {
            char b[64];
            if (showUrl) {
                g.text(FONT8, url, tx, ty, T.hi, AL_L, tw), ty += 12;
            } else {   // to join by hand
                snprintf(b, sizeof b, "%s %s", tr("热点", "Hotspot"), s.ssid);
                g.text(FONT8, b, tx, ty, T.dim), ty += 10;
                snprintf(b, sizeof b, "%s %s", tr("密码", "Password"), s.pass);
                g.text(FONT8, b, tx, ty, T.dim), ty += 12;
            }
            snprintf(b, sizeof b, "%s %d", tr("已连手机", "Phones"), s.clients);
            g.text(FONT8, b, tx, ty, s.clients ? T.ok : T.dim), ty += 12;
            if (s.last[0]) paragraph(g, FONT8, s.last, tx, ty, tw, 2, T.acc, 10);
        }
        sayLine(g);
        hints(g, keys(a));
    }

private:
    bool showUrl = false;
    int seen = 0;
};

FeiyuPage feiyuPage;
TodayPage todayPage;
InboxPage inboxPage;
EntryPage entryPage;
ReadPage readPage;
DirPage dirPage;
CatsPage catsPage;
TypePage typePage;
RecPage recPage;
KeysPage keysPage;
SettingsPage settingsPage;
PhonePage phonePage;

}  // namespace

void registerPages() {
    registerPage("inbox", [](const char *) -> Page * { return &inboxPage; });
    registerPage(ROUTE_HOME, [](const char *) -> Page * { return &todayPage; });
    registerPage(ROUTE_FEIYU, [](const char *) -> Page * { return &feiyuPage; });
    registerPage("entry", [](const char *) -> Page * { return &entryPage; });
    registerPage("read", [](const char *) -> Page * { return &readPage; });
    registerPage("dir", [](const char *) -> Page * { return &dirPage; });
    registerPage("cats", [](const char *) -> Page * { return &catsPage; });
    registerPage("type", [](const char *) -> Page * { return &typePage; });
    registerPage(ROUTE_ASK, [](const char *) -> Page * { return &recPage; });
    registerPage(ROUTE_KEYS, [](const char *) -> Page * { return &keysPage; });
    registerPage(ROUTE_SETTINGS, [](const char *) -> Page * { return &settingsPage; });
    registerPage(ROUTE_PHONE, [](const char *) -> Page * { return &phonePage; });
}

void openEntry(int seq) { openSeq = seq; }

void refresh() {   // the vault changed under the pages (she edited a note): read again what they show
    vaultVer++;
    readerOwner = nullptr;
    redraw();
}

// the page the person is on: under her page and the recording sheet
const char *underRoute() {
    App &a = app();
    Page *p = a.top();
    while (p && (!strcmp(p->route(), ROUTE_FEIYU) || !strcmp(p->route(), ROUTE_ASK))) p = a.beneath(p);
    return p ? p->route() : "";
}

const char *currentNote() { return !strcmp(underRoute(), "read") ? readPath : ""; }


bool openNote(const char *rel, char *why, int cap) {
    while (*rel == '/') rel++;
    size_t vl = strlen(book::VAULT) - 1;
    if (!strncmp(rel, book::VAULT + 1, vl) && rel[vl] == '/') rel += vl + 1;
    char p[96];
    if (snprintf(p, sizeof p, "%s/%s", book::VAULT, rel) >= (int)sizeof p) return snprintf(why, cap, "路径太长"), false;   // whether it is there: nb open looked
    snprintf(readPath, sizeof readPath, "%s", p);
    readerOwner = nullptr;   // the reading page already on the stack reads the new one
    app().navigate("read");
    return true;
}

int todoLines(char *out, int cap) {
    TodoAsk q{out, cap, 0};
    if (tasks::onStorage()) todoJob(&q);
    else if (!tasks::storageWait(todoJob, &q)) return -1;
    return q.n;
}

bool show(const char *what, char *why, int cap) {
    static const char *const R[][2] = {{"home", FIRST_ROUTE}, {"inbox", "inbox"}, {"dir", "dir"}, {"cats", "cats"}, {"settings", ROUTE_SETTINGS}};
    for (auto &r : R)
        if (!strcmp(what, r[0])) {
            app().navigate(r[1]);   // one already on the stack (home always is): back down to it
            return true;
        }
    return snprintf(why, cap, "没有页面 %s（home inbox dir cats settings）", what), false;
}

}  // namespace fy::nb
