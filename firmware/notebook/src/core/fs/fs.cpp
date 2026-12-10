// The file tree: paths, identities and permissions, and where each read or write runs.
#include "fs.h"
#include "../limits.h"

#include <stdio.h>
#include <string.h>

#include <atomic>
#include <initializer_list>

#include "../hal/os.h"
#include "../task/front.h"
#include "../task/tasks.h"
#include "card.h"
#include "log.h"

namespace fy::fs {

namespace {

const char *const MOUNTS[M_COUNT] = {"", "carts", "assets", "saves", "agent", "tmp", "config", "secrets", "docs", "sys"};
const char *const ABOUT[M_COUNT] = {
    "文件树的根：列出各挂载点",
    "卡带：每张一个文件夹，纯文本",
    "资产区：每张卡带一个文件夹，PixelLab 画的原图和 asset.txt；bind 之后才进卡带（D126）",
    "存档、输入录制、测试结果，每张卡带一个文件夹",
    "肥鱼的对话记录、任务文件、长期记忆、提示词与策略",
    "临时文件",
    "设置：settings.cfg（key = value）",
    "密钥：只有设备内部的网络代码按名字取用（D33）",
    "说明书：由固件里的命令表现生成",
    "虚拟文件：读的时候现生成的页面、画面、状态和日志",
};
bool cardMount(Mount m) { return m >= M_CARTS && m <= M_SECRETS; }

struct SysFile {
    const char *name;
    GenFn gen;
    const char *about;
};
SysFile sysFiles[6];
int nsys = 0;
const char *const LOGS[] = {"out", "err", "boot"};

std::atomic<int> battery{-1};
std::atomic<bool> charging{false};
ChangeFn changed = nullptr;
// /docs providers in registration order; a doc's index runs across all of them
constexpr int DOC_PROVIDERS = 4;
const Docs *docs[DOC_PROVIDERS] = {};
int ndocs = 0;

int docCount() {
    int n = 0;
    for (int k = 0; k < ndocs; ++k) n += docs[k]->count();
    return n;
}

// the provider holding doc i, and i within it
const Docs *docAt(int &i) {
    for (int k = 0; k < ndocs; ++k) {
        int n = docs[k]->count();
        if (i < n) return docs[k];
        i -= n;
    }
    return nullptr;
}

// the doc at i: its path under /docs
bool docPath(int i, char *out, int cap) {
    const Docs *d = docAt(i);
    return d && d->path(i, out, cap);
}

void docGen(int i, TextOut &out) {
    const Docs *d = docAt(i);
    if (d) d->gen(i, out);
}

struct Count : TextOut {
    uint32_t n = 0;
    void write(const char *, size_t len) override { n += (uint32_t)len; }
};

int findDoc(const char *rest) {
    char d[PATH_LEN];
    for (int i = 0, n = docCount(); i < n; ++i)
        if (docPath(i, d, sizeof d) && !strcmp(d, rest)) return i;
    return -1;
}

void say(Result &r, Err e, const char *fmt, const char *a = "", const char *b = "") {
    r.err = e;
    snprintf(r.why, sizeof r.why, fmt, a, b);
}

// card path of a card-backed file tree path (and of /sys/log/<name>)
void cardPathOf(const Path &p, char *out, int cap) { snprintf(out, cap, "%s%s", card::ROOT, p.p); }

bool isLog(const Path &p, logs::Stream *s) {
    if (p.mount != M_SYS || strncmp(p.rest(), "/log/", 5)) return false;
    logs::Stream st;
    if (!logs::byName(p.rest() + 5, st)) return false;
    if (s) *s = st;
    return true;
}

const SysFile *sysFile(const Path &p) {
    if (p.mount != M_SYS || p.rest()[0] != '/') return nullptr;
    for (int i = 0; i < nsys; ++i)
        if (!strcmp(p.rest() + 1, sysFiles[i].name)) return &sysFiles[i];
    return nullptr;
}

// where a call runs: card work on the storage task, generated /sys files on the front task
bool viaStorage(void (*fn)(void *), void *ctx, Result &r) {
    if (tasks::onStorage()) {
        fn(ctx);
        return true;
    }
    if (os::isFront()) {
        say(r, Err::WouldBlock, "the front task never waits for the card: hand this to the storage task");
        return false;
    }
    if (!tasks::storageWait(fn, ctx)) {
        say(r, Err::Busy, "the storage task's queue stayed full");
        return false;
    }
    return true;
}

bool viaFront(front::CtxFn fn, void *ctx, Result &r) {
    if (front::callCtx(fn, ctx, 5000) == front::Result::Ok) return true;
    if (r.ok()) say(r, Err::Busy, "the front task did not take the call");
    return false;
}

void finishRead(LineWindow &w, uint32_t unread, ReadEnd *end) {
    w.finish();
    if (!end) return;
    end->start = w.start();
    end->lines = w.delivered();
    end->more = w.after() + unread;
    end->next = end->more ? w.start() + w.delivered() : 0;
}

// ---- jobs: a call's arguments and result, run on the storage or front task

struct ReadJob {
    const Path *p;
    LineWindow *w;
    uint32_t unread;
    Result r;
};

void readCard(void *c) {
    ReadJob &j = *static_cast<ReadJob *>(c);
    char cp[PATH_LEN + 16];
    logs::Stream ls;
    if (isLog(*j.p, &ls)) {
        Result probe;
        if (!card::usable(probe)) {   // no card: what this boot has kept in RAM
            logs::ram(ls, *j.w);
            return;
        }
        logs::flush();
        // the older generation first, then the current file
        snprintf(cp, sizeof cp, "%s.1", logs::cardPath(ls));
        uint32_t more = 0;
        if (card::size(cp) >= 0) {
            j.r = card::readTo(cp, *j.w, &more);
            if (!j.r.ok()) return;
        }
        long cur = card::size(logs::cardPath(ls));
        if (j.w->full()) j.unread = more + (uint32_t)(cur > 0 ? cur : 0);
        else if (cur >= 0) j.r = card::readTo(logs::cardPath(ls), *j.w, &j.unread);
        return;
    }
    cardPathOf(*j.p, cp, sizeof cp);
    j.r = card::readTo(cp, *j.w, &j.unread);
}

struct GenJob {
    const SysFile *f;
    const char *query;
    TextOut *out;
    Result r;
};

bool genOnFront(void *c) {
    GenJob &j = *static_cast<GenJob *>(c);
    if (j.f->gen(*j.out, j.query, j.r.why, sizeof j.r.why)) return true;
    j.r.err = Err::BadPath;
    return false;
}

struct BufSource : card::Source {
    const char *d;
    size_t n, at = 0;
    BufSource(const char *data, size_t len) : d(data), n(len) {}
    int next(char *buf, int cap) override {
        size_t k = n - at < (size_t)cap ? n - at : (size_t)cap;
        memcpy(buf, d + at, k);
        at += k;
        return (int)k;
    }
};

// numbered lines of printable filler, exactly n bytes
struct FillSource : card::Source {
    uint32_t n, at = 0, line = 0;
    explicit FillSource(uint32_t bytes) : n(bytes) {}
    int next(char *buf, int cap) override {
        int k = 0;
        while (at < n && k < cap - 80) {
            char l[80];
            int len = snprintf(l, sizeof l, "fill %06u abcdefghijklmnopqrstuvwxyz 0123456789 ABCDEFGHIJKLMNOP\n", (unsigned)++line);
            if ((uint32_t)len > n - at) {
                len = (int)(n - at);
                if (len > 0) l[len - 1] = '\n';
            }
            memcpy(buf + k, l, len);
            k += len;
            at += (uint32_t)len;
        }
        return k;
    }
};

struct WriteJob {
    const char *cp;
    card::Source *src;
    const char *oldT, *newT;
    size_t oldN, newN;
    int op;   // 0 write, 1 edit, 2 remove, 3 rename (to: newT)
    int cut;
    Result r;
    char flat[64] = "";   // kept in the trash first (D147): its name there, "" when not
};

// The trash (D147): what the mascot removes or overwrites in a cartridge is kept in /agent/trash
// first (12-03: she removed a cartridge's main.lua to "free sprite room", and nothing had a copy).
// An edit changes a part and is not kept. A few versions of a file, a few dozen in all
constexpr const char *TRASH = "/agent/trash";
constexpr int TRASH_PER_FILE = 3, TRASH_FILES = 40;

// "travel~assets~sprites.img" for /carts/travel/assets/sprites.img when the change is kept
void trashName(const Id &id, const Path &p, char *flat, int cap) {
    flat[0] = 0;
    if (id.who != Who::Agent || p.mount != M_CARTS) return;
    const char *s = p.rest();
    while (*s == '/') s++;
    int k = 0;
    for (; *s && k < cap - 1 && k < 60; ++s) flat[k++] = *s == '/' ? '~' : *s;
    flat[k] = 0;
}

void writeCard(void *c) {
    WriteJob &j = *static_cast<WriteJob *>(c);
    char kept[PATH_LEN + 16] = "";
    if (j.flat[0] && (j.op == 0 || j.op == 2)) {
        char dir[PATH_LEN];
        snprintf(dir, sizeof dir, "%s%s", card::ROOT, TRASH);
        Result k = card::keep(j.cp, dir, j.flat, j.op == 2, TRASH_PER_FILE, TRASH_FILES, kept, sizeof kept);
        if (!k.ok()) logs::put(logs::ERR, "fs: %s", k.why);
        size_t root = strlen(card::ROOT);
        if (j.op == 2 && kept[0]) {   // moved there: that was the removal
            j.r = Result{};
            snprintf(j.r.why, sizeof j.r.why, "kept in %s", kept + root);
            return;
        }
    }
    if (j.op == 0) {
        j.r = card::writeSafe(j.cp, *j.src, j.cut);
        if (j.r.ok() && kept[0] && !j.r.why[0]) snprintf(j.r.why, sizeof j.r.why, "the old one kept in %s", kept + strlen(card::ROOT));
    }
    else if (j.op == 1) j.r = card::edit(j.cp, j.oldT, j.oldN, j.newT, j.newN);
    else if (j.op == 3) j.r = card::rename(j.cp, j.newT);
    else j.r = card::remove(j.cp);
}

struct ListJob {
    const char *cp;
    Sink *sink;
    Result r;
};
void listCard(void *c) {
    ListJob &j = *static_cast<ListJob *>(c);
    j.r = card::list(j.cp, *j.sink);
}

bool lowBattery(size_t n, Result &r) {
    int b = battery.load();
    if (n <= LOW_BATTERY_BYTES || b < 0 || b >= LOW_BATTERY_PERCENT || charging.load()) return false;
    r.err = Err::LowBattery;
    snprintf(r.why, sizeof r.why, "battery at %d%%: writes over %u bytes wait for the charger", b, (unsigned)LOW_BATTERY_BYTES);
    return true;
}

Policy policies[8];
int npolicies = 0;
bool (*writeGuard)(const Id &, const char *, char *, int) = nullptr;

// "/carts/*/assets/map.txt" against a path: "*" is one name
bool matches(const char *pat, const char *path) {
    while (*pat && *path) {
        if (*pat == '*') {
            while (*path && *path != '/') path++;
            pat++;
            continue;
        }
        if (*pat++ != *path++) return false;
    }
    return !*pat && !*path;
}

// the common front half of every writing call: parse, check, map to the card
bool prepareWrite(const Id &id, const char *path, Path &p, char *cp, int cap, Result &r) {
    if (!parse(path, p, r.why, sizeof r.why)) {
        r.err = Err::BadPath;
        return false;
    }
    if (!allowed(id, p, Op::Write, r.why, sizeof r.why)) {
        r.err = Err::Denied;
        return false;
    }
    if (refuses(id, p.p, Op::Write, r.why, sizeof r.why)) {
        r.err = Err::UseCommands;
        return false;
    }
    if (writeGuard && writeGuard(id, p.p, r.why, sizeof r.why)) {
        r.err = Err::Denied;
        return false;
    }
    if (!p.rest()[0]) {
        say(r, Err::IsDir, "%s is a directory", p.p);
        return false;
    }
    cardPathOf(p, cp, cap);
    return true;
}

void notify(const Path &p, const Result &r) {
    if (r.ok() && changed) changed(p.p, r.line);
}

}  // namespace

const char *whoName(Who w) {
    switch (w) {
    case Who::Human: return "human";
    case Who::Agent: return "agent";
    case Who::Cart: return "cart";
    case Who::System: return "system";
    }
    return "?";
}

bool whoByName(const char *n, Who &out) {
    for (Who w : {Who::Human, Who::Agent, Who::Cart, Who::System})
        if (!strcmp(n, whoName(w))) {
            out = w;
            return true;
        }
    return false;
}

const char *errName(Err e) {
    static const char *const N[] = {"ok", "denied", "bad-path", "not-found", "is-dir", "not-dir", "no-card", "text-not-found",
                                    "not-unique", "low-battery", "would-block", "io", "busy", "exists", "use-commands"};
    return N[(int)e];
}

bool parse(const char *in, Path &o, char *why, int cap) {
    o.p[0] = 0;
    o.query[0] = 0;
    o.mount = M_ROOT;
    o.restAt = 1;
    if (!in || in[0] != '/') {
        snprintf(why, cap, "paths start with / (ls / shows the tree)");
        return false;
    }
    const char *q = strchr(in, '?');
    const char *end = q ? q : in + strlen(in);
    int n = 0;
    for (const char *s = in; s < end;) {
        while (s < end && *s == '/') s++;
        const char *c = s;
        while (s < end && *s != '/') s++;
        size_t cl = (size_t)(s - c);
        if (!cl) continue;
        if ((cl == 1 && c[0] == '.') || (cl == 2 && c[0] == '.' && c[1] == '.')) {
            snprintf(why, cap, "'.' and '..' are not allowed in paths");
            return false;
        }
        for (size_t i = 0; i < cl; ++i)
            if ((unsigned char)c[i] < 0x20 || strchr("\\:*\"<>|", c[i])) {
                snprintf(why, cap, "a path cannot hold the character '%c'", c[i] < 0x20 ? '?' : c[i]);
                return false;
            }
        if (n + 1 + (int)cl >= PATH_LEN) {
            snprintf(why, cap, "path too long (at most %d bytes)", PATH_LEN - 1);
            return false;
        }
        o.p[n++] = '/';
        memcpy(o.p + n, c, cl);
        n += (int)cl;
    }
    if (!n) o.p[n++] = '/';
    o.p[n] = 0;
    if (n > 1) {
        const char *name = o.p + 1;
        size_t len = strcspn(name, "/");
        int m = -1;
        for (int i = 1; i < M_COUNT && m < 0; ++i)
            if (strlen(MOUNTS[i]) == len && !strncmp(name, MOUNTS[i], len)) m = i;
        if (m < 0) {
            snprintf(why, cap, "no such place: /%.*s (ls / shows the tree)", (int)(len > 40 ? 40 : len), name);
            return false;
        }
        o.mount = (Mount)m;
        o.restAt = (uint8_t)(1 + len);
    }
    if (q) {
        if (o.mount != M_SYS) {
            snprintf(why, cap, "only /sys files take ?parameters");
            return false;
        }
        snprintf(o.query, sizeof o.query, "%s", q + 1);
        if (strlen(q + 1) >= sizeof o.query) {
            snprintf(why, cap, "parameters too long");
            return false;
        }
    }
    return true;
}

// cartridges (M4): only /docs, their own folder in /carts (read) and in /saves
static bool cartAllowed(const Id &id, const Path &p, Op op, char *why, int cap) {
    bool ok = false;
    if (p.mount == M_DOCS) ok = op != Op::Write;
    else if (id.cart && *id.cart && (p.mount == M_CARTS || p.mount == M_SAVES)) {
        const char *r = p.rest();
        size_t n = strlen(id.cart);
        bool own = r[0] == '/' && !strncmp(r + 1, id.cart, n) && (r[1 + n] == 0 || r[1 + n] == '/');
        ok = own && (p.mount == M_SAVES || op != Op::Write);
    }
    if (!ok) snprintf(why, cap, "a cartridge reaches only /docs, its own /carts/<name> (read) and /saves/<name>");
    return ok;
}

bool allowed(const Id &id, const Path &p, Op op, char *why, int cap) {
    if (p.mount == M_SECRETS) {   // D33: for nobody, not even a person on the serial console
        snprintf(why, cap, "/secrets is never readable, listable or writable through the file tree (D33)");
        return false;
    }
    if (op == Op::Write) {
        if (p.mount == M_ROOT || p.mount == M_DOCS || p.mount == M_SYS) {
            snprintf(why, cap, "%s is read-only", p.mount == M_ROOT ? "/" : p.mount == M_DOCS ? "/docs" : "/sys");
            return false;
        }
        if (card::reservedName(p.p)) {
            snprintf(why, cap, "names ending in %s or %s are kept for safe writes", card::TEMP_SUFFIX, card::OLD_SUFFIX);
            return false;
        }
    }
    if (id.who == Who::Cart) return cartAllowed(id, p, op, why, cap);
    if (op == Op::Write && id.who == Who::Agent && p.mount == M_CONFIG) {
        snprintf(why, cap, "the agent may write only /carts /saves /agent /tmp");
        return false;
    }
    return true;
}

int truncMarker(char *out, int cap, const char *path, const ReadEnd &e, int count) {
    if (!e.next) return snprintf(out, cap, "%s", "");
    return snprintf(out, cap, "[truncated: %u bytes after line %d; continue with: read %s %d %d]", (unsigned)e.more, e.next - 1, path,
                    e.next, count ? count : READ_DEFAULT_LINES);
}

void registerSys(const char *name, GenFn gen, const char *about) {
    for (int i = 0; i < nsys; ++i)
        if (!strcmp(sysFiles[i].name, name)) {
            sysFiles[i].gen = gen;
            sysFiles[i].about = about;
            return;
        }
    if (nsys < (int)(sizeof sysFiles / sizeof sysFiles[0])) sysFiles[nsys++] = {name, gen, about};
    else   // a programming error, said loudly (D125 A34): the file would just not be there
        logs::put(logs::ERR, "fs: /sys table full (%d); /sys/%s is not registered", (int)(sizeof sysFiles / sizeof sysFiles[0]), name);
}

int sysCount() { return nsys; }
const char *sysName(int i) { return i >= 0 && i < nsys ? sysFiles[i].name : ""; }
const char *sysAbout(int i) { return i >= 0 && i < nsys ? sysFiles[i].about : ""; }

void setWriteGuard(bool (*guard)(const Id &, const char *, char *, int)) { writeGuard = guard; }

bool addPolicy(const Policy &p) {
    if (npolicies == (int)(sizeof policies / sizeof policies[0])) {
        logs::put(logs::ERR, "fs: policy table full (%d); %s is not kept", npolicies, p.pattern);
        return false;
    }
    policies[npolicies++] = p;
    return true;
}

bool refuses(const Id &id, const char *path, Op op, char *why, int cap) {
    for (int i = 0; i < npolicies; ++i) {
        const Policy &p = policies[i];
        if (p.op != op || !(p.who & (1u << (unsigned)id.who)) || (op == Op::Write && id.structured) || !matches(p.pattern, path)) continue;
        if (why) snprintf(why, cap, "%s", p.how);
        return true;
    }
    return false;
}

void registerDocs(const Docs *d) {
    for (int k = 0; k < ndocs; ++k)
        if (docs[k] == d) return;
    if (ndocs < DOC_PROVIDERS) docs[ndocs++] = d;
    else logs::put(logs::ERR, "fs: %d /docs providers already; one more is not registered (its manuals are missing)", DOC_PROVIDERS);
}

const char *mountName(Mount m) { return m < M_COUNT ? MOUNTS[m] : ""; }
const char *mountAbout(Mount m) { return m < M_COUNT ? ABOUT[m] : ""; }

void setPower(int percent, bool chg) {
    battery = percent;
    charging = chg;
}

void onChange(ChangeFn fn) { changed = fn; }

bool onCard(const char *path) {
    Path p;
    char why[8];
    if (!parse(path, p, why, sizeof why)) return false;
    return cardMount(p.mount) || isLog(p, nullptr);
}

Result read(const Id &id, const char *path, int start, int count, Sink &sink, ReadEnd *end) {
    Result r;
    Path p;
    if (end) *end = ReadEnd{};
    if (!parse(path, p, r.why, sizeof r.why)) {
        r.err = Err::BadPath;
        return r;
    }
    if (!allowed(id, p, Op::Read, r.why, sizeof r.why) || refuses(id, p.p, Op::Read, r.why, sizeof r.why)) {
        r.err = Err::Denied;
        return r;
    }
    if (count <= 0) count = READ_DEFAULT_LINES;
    LineWindow w(sink, start, count);
    if (p.mount == M_DOCS) {
        // a manual can be changed without flashing (D125 B36: was develop.md alone): /agent/docs/<X>
        // on the card is read instead of /docs/<X> (not on the front task: the card is the storage task's)
        if (!os::isFront()) {
            char local[PATH_LEN];
            Result lr;
            if (snprintf(local, sizeof local, "/agent/docs%s", p.rest()) < (int)sizeof local && size(id, local, lr) >= 0)
                return read(id, local, start, count, sink, end);
        }
        int i = findDoc(p.rest());
        if (i >= 0) {
            docGen(i, w);
            finishRead(w, 0, end);
            return r;
        }
        bool dir = !p.rest()[0];
        char d[PATH_LEN];
        size_t rl = strlen(p.rest());
        for (int k = 0, n = docCount(); k < n && !dir; ++k)
            dir = docPath(k, d, sizeof d) && !strncmp(d, p.rest(), rl) && d[rl] == '/';
        say(r, dir ? Err::IsDir : Err::NotFound, dir ? "%s is a directory (ls it)" : "%s: no such file", p.p);
        return r;
    }
    if (p.mount == M_SYS && !isLog(p, nullptr)) {
        const SysFile *f = sysFile(p);
        if (!f) {
            bool dir = !p.rest()[0] || !strcmp(p.rest(), "/log");
            say(r, dir ? Err::IsDir : Err::NotFound, dir ? "%s is a directory (ls it)" : "%s: no such file", p.p);
            return r;
        }
        GenJob j{f, p.query, &w, Result{}};
        if (os::isFront()) genOnFront(&j);
        else viaFront(genOnFront, &j, j.r);
        if (!j.r.ok()) return j.r;
        finishRead(w, 0, end);
        return r;
    }
    if (p.mount == M_ROOT || !p.rest()[0]) {
        say(r, Err::IsDir, "%s is a directory (ls it)", p.p);
        return r;
    }
    ReadJob j{&p, &w, 0, Result{}};
    if (!viaStorage(readCard, &j, r)) return r;
    if (!j.r.ok()) return j.r;
    finishRead(w, j.unread, end);
    return r;
}

static Result writeWith(const Id &id, const char *path, card::Source &src, size_t n, int cut) {
    Result r;
    Path p;
    char cp[PATH_LEN + 16];
    if (!prepareWrite(id, path, p, cp, sizeof cp, r)) return r;
    if (lowBattery(n, r)) return r;
    WriteJob j{cp, &src, nullptr, nullptr, 0, 0, 0, cut, Result{}};
    trashName(id, p, j.flat, sizeof j.flat);
    if (!viaStorage(writeCard, &j, r)) return r;
    notify(p, j.r);
    return j.r;
}

Result writeFrom(const Id &id, const char *path, Source &src, size_t sizeHint) {
    return writeWith(id, path, src, sizeHint, 0);
}

Result write(const Id &id, const char *path, const char *data, size_t n) {
    BufSource src(data, n);
    return writeWith(id, path, src, n, 0);
}

// `sd cut`: a write stopped where a power cut would stop it (tests of the boot cleanup)
Result writeCut(const Id &id, const char *path, const char *data, size_t n, int cut) {
    BufSource src(data, n);
    return writeWith(id, path, src, n, cut);
}

Result fill(const Id &id, const char *path, uint32_t n) {
    FillSource src(n);
    return writeWith(id, path, src, n, 0);
}

Result edit(const Id &id, const char *path, const char *oldText, size_t oldLen, const char *newText, size_t newLen) {
    Result r;
    Path p;
    char cp[PATH_LEN + 16];
    if (!prepareWrite(id, path, p, cp, sizeof cp, r)) return r;
    if (lowBattery(newLen, r)) return r;
    WriteJob j{cp, nullptr, oldText, newText, oldLen, newLen, 1, 0, Result{}};
    if (!viaStorage(writeCard, &j, r)) return r;
    notify(p, j.r);
    return j.r;
}

Result remove(const Id &id, const char *path) {
    Result r;
    Path p;
    char cp[PATH_LEN + 16];
    if (!prepareWrite(id, path, p, cp, sizeof cp, r)) return r;
    WriteJob j{cp, nullptr, nullptr, nullptr, 0, 0, 2, 0, Result{}};
    trashName(id, p, j.flat, sizeof j.flat);
    if (!viaStorage(writeCard, &j, r)) return r;
    notify(p, j.r);   // a removal is a change too (line 0)
    return j.r;
}

Result rename(const Id &id, const char *from, const char *to) {
    Result r;
    Path p, q;
    char cp[PATH_LEN + 16], cq[PATH_LEN + 16];
    if (!prepareWrite(id, from, p, cp, sizeof cp, r) || !prepareWrite(id, to, q, cq, sizeof cq, r)) return r;
    WriteJob j{cp, nullptr, nullptr, cq, 0, 0, 3, 0, Result{}};
    if (!viaStorage(writeCard, &j, r)) return r;
    notify(p, j.r);
    notify(q, j.r);
    return j.r;
}

Result list(const Id &id, const char *path, Sink &sink) {
    Result r;
    Path p;
    if (!parse(path, p, r.why, sizeof r.why)) {
        r.err = Err::BadPath;
        return r;
    }
    if (!allowed(id, p, Op::List, r.why, sizeof r.why)) {
        r.err = Err::Denied;
        return r;
    }
    auto line = [&](const char *s) {
        sink.put(s, strlen(s), true);
        r.line++;
    };
    char b[PATH_LEN + 8];
    if (p.mount == M_ROOT) {
        for (int i = 1; i < M_COUNT; ++i) {
            snprintf(b, sizeof b, "%s/", MOUNTS[i]);
            line(b);
        }
        return r;
    }
    if (p.mount == M_DOCS) {
        // the docs one level below the path: files as "name size", folders once as "name/"
        const char *dir = p.rest();
        size_t dl = strlen(dir);
        char d[PATH_LEN], lastDir[PATH_LEN] = "";
        for (int i = 0, n = docCount(); i < n; ++i) {
            if (!docPath(i, d, sizeof d) || strncmp(d, dir, dl) || d[dl] != '/') continue;
            const char *name = d + dl + 1;
            const char *slash = strchr(name, '/');
            if (slash) {
                size_t len = (size_t)(slash - name);
                if (strlen(lastDir) == len && !strncmp(lastDir, name, len)) continue;
                snprintf(lastDir, sizeof lastDir, "%.*s", (int)len, name);
                snprintf(b, sizeof b, "%s/", lastDir);
            } else {
                Count c;
                docGen(i, c);
                snprintf(b, sizeof b, "%s %u", name, (unsigned)c.n);
            }
            line(b);
        }
        if (!r.line && dl) {
            bool file = findDoc(dir) >= 0;
            say(r, file ? Err::NotDir : Err::NotFound, file ? "%s is not a directory" : "%s: no such directory", p.p);
        }
        return r;
    }
    if (p.mount == M_SYS) {
        if (!p.rest()[0]) {
            for (int i = 0; i < nsys; ++i) line(sysFiles[i].name);
            line("log/");
        } else if (!strcmp(p.rest(), "/log")) {
            for (const char *l : LOGS) line(l);
        } else
            say(r, sysFile(p) || isLog(p, nullptr) ? Err::NotDir : Err::NotFound, "%s is not a directory", p.p);
        return r;
    }
    char cp[PATH_LEN + 16];
    cardPathOf(p, cp, sizeof cp);
    ListJob j{cp, &sink, Result{}};
    if (!viaStorage(listCard, &j, r)) return r;
    return j.r;
}

bool secretName(const char *name) {
    if (!name || !*name || strlen(name) > 40 || name[0] == '.') return false;
    for (const char *c = name; *c; ++c)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-'))
            return false;
    return !card::reservedName(name);
}

int secret(const char *name, char *out, int cap) {
    if (!secretName(name) || os::isFront()) return -1;
    struct Job {
        char path[64];
        char *out;
        int cap, n;
    } j;
    snprintf(j.path, sizeof j.path, "%s/secrets/%s", card::ROOT, name);
    j.out = out;
    j.cap = cap;
    j.n = -1;
    Result r;
    if (!viaStorage([](void *c) {
            Job &x = *static_cast<Job *>(c);
            x.n = card::readSmall(x.path, x.out, x.cap);
        }, &j, r))
        return -1;
    return j.n;
}

std::atomic<uint32_t> secretsVer{1};
Result setSecret(const char *name, const char *value, size_t n) {
    Result r;
    if (!secretName(name)) {
        say(r, Err::BadPath, "a secret's name is letters, digits, '.', '_' or '-' (up to 40)");
        return r;
    }
    if (n > (size_t)limits::SECRET) {   // every reader holds this many (D125 R4, A28)
        r.err = Err::BadPath;
        snprintf(r.why, sizeof r.why, "a secret is up to %d bytes; this one is %u", limits::SECRET, (unsigned)n);
        return r;
    }
    char cp[64];
    snprintf(cp, sizeof cp, "%s/secrets/%s", card::ROOT, name);
    BufSource src(value, n);
    WriteJob j{cp, &src, nullptr, nullptr, 0, 0, n ? 0 : 2, 0, Result{}};
    if (!viaStorage(writeCard, &j, r)) return r;
    if (j.r.ok()) secretsVer++;
    return j.r;
}
uint32_t secretsVersion() { return secretsVer; }

Result listSecrets(Sink &sink) {
    Result r;
    char cp[32];
    snprintf(cp, sizeof cp, "%s/secrets", card::ROOT);
    ListJob j{cp, &sink, Result{}};
    if (!viaStorage(listCard, &j, r)) return r;
    return j.r;
}

namespace {
// a file on the card that id may read: its card path
bool prepareRead(const Id &id, const char *path, char *cp, int cap, Result &r) {
    Path p;
    if (!parse(path, p, r.why, sizeof r.why)) {
        r.err = Err::BadPath;
        return false;
    }
    if (!allowed(id, p, Op::Read, r.why, sizeof r.why)) {
        r.err = Err::Denied;
        return false;
    }
    if (!cardMount(p.mount) || !p.rest()[0]) {
        say(r, Err::BadPath, "%s is not a file on the card", p.p);
        return false;
    }
    cardPathOf(p, cp, cap);
    return true;
}
}  // namespace

Result append(const Id &id, const char *path, const char *data, size_t n) {
    Result r;
    Path p;
    char cp[PATH_LEN + 16];
    if (!prepareWrite(id, path, p, cp, sizeof cp, r)) return r;
    struct J {
        const char *cp, *d;
        size_t n;
        Result r;
    } j{cp, data, n, Result{}};
    if (!viaStorage([](void *c) {
            J &x = *static_cast<J *>(c);
            x.r = card::append(x.cp, x.d, x.n, 0xFFFFFFFFu);
        }, &j, r))
        return r;
    notify(p, j.r);
    return j.r;
}

int readAt(const Id &id, const char *path, uint32_t off, char *buf, int cap, Result &r) {
    r = Result{};
    char cp[PATH_LEN + 16];
    if (!prepareRead(id, path, cp, sizeof cp, r)) return -1;
    struct J {
        const char *cp;
        uint32_t off;
        char *buf;
        int cap, n;
    } j{cp, off, buf, cap, -1};
    if (!viaStorage([](void *c) {
            J &x = *static_cast<J *>(c);
            x.n = card::readAt(x.cp, x.off, x.buf, x.cap);
        }, &j, r))
        return -1;
    if (j.n < 0) say(r, Err::NotFound, "%s cannot be read", path);
    return j.n;
}

long size(const Id &id, const char *path, Result &r) {
    r = Result{};
    char cp[PATH_LEN + 16];
    if (!prepareRead(id, path, cp, sizeof cp, r)) return -1;
    struct J {
        const char *cp;
        long n;
    } j{cp, -1};
    if (!viaStorage([](void *c) {
            J &x = *static_cast<J *>(c);
            x.n = card::size(x.cp);
        }, &j, r))
        return -1;
    if (j.n < 0) say(r, Err::NotFound, "%s does not exist", path);
    return j.n;
}

}  // namespace fy::fs
