// The command table: registry, parser, permission and task rules, output helpers.
#include "cmd.h"

#include "../text/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fs/log.h"
#include "../hal/os.h"
#include "../task/front.h"
#include "../task/tasks.h"

namespace fy::cmd {

namespace {

struct Table {
    const Cmd *cmds;
    uint8_t n;
};
Table tables[12];   // every module's table (full: said in the log, D125)
int ntables = 0;
Out *consoleOut = nullptr;

int unescape(char c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '\\': return '\\';
    case '"': return '"';
    default: return -1;
    }
}

// the next token: "quoted" (spaces kept) or a bare word; \n \t \\ \" escapes in both.
// Returns its length, -1 at the end of the line.
int token(const char *&s, char *out, int cap) {
    while (*s == ' ') s++;
    if (!*s) return -1;
    bool quoted = *s == '"';
    if (quoted) s++;
    int n = 0;
    while (*s && (quoted ? *s != '"' : *s != ' ')) {
        char c = *s++;
        if (c == '\\' && *s && unescape(*s) >= 0) c = (char)unescape(*s++);
        if (n < cap - 1) out[n++] = c;
    }
    if (quoted && *s == '"') s++;
    out[n] = 0;
    return n;
}

// the rest of the line as one argument (escapes applied; one pair of enclosing quotes dropped)
int rest(const char *s, char *out, int cap) {
    while (*s == ' ') s++;
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        s++;
        len -= 2;
    }
    int n = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        if (c == '\\' && i + 1 < len && unescape(s[i + 1]) >= 0) c = (char)unescape(s[++i]);
        if (n < cap - 1) out[n++] = c;
    }
    out[n] = 0;
    return n;
}

bool isInt(const char *s) {
    if (*s == '-' || *s == '+') s++;
    if (!*s) return false;
    for (; *s; ++s)
        if (*s < '0' || *s > '9') return false;
    return true;
}

// a TextOut into a fixed buffer (usage strings)
struct BufOut : fs::TextOut {
    char *b;
    int cap, n = 0;
    BufOut(char *buf, int c) : b(buf), cap(c) { b[0] = 0; }
    void write(const char *s, size_t len) override {
        while (len-- && n < cap - 1) b[n++] = *s++;
        b[n] = 0;
    }
};

void whoList(uint8_t who, char *out, int cap) {
    snprintf(out, cap, "%s%s%s", who & HUMAN ? " human" : "", who & AGENT ? " agent" : "", who & CART ? " cart" : "");
}

bool permit(Call &c) {
    if (c.cmd->who & whoBit(c.id.who)) return true;
    char w[24];
    whoList(c.cmd->who, w, sizeof w);
    c.fail("denied", "%s is not available to %s (it is for:%s)", c.cmd->name, fs::whoName(c.id.who), w);
    return false;
}

Res usage(Call &c, const char *what) {
    char u[96];
    BufOut o(u, sizeof u);
    writeUsage(o, *c.cmd);
    return c.fail("usage", "%s: %s (help %s)", u, what, c.cmd->name);
}

// checks shared by run() and invoke(): arity and whole numbers
bool argsOk(Call &c) {
    const Cmd &d = *c.cmd;
    char what[48];
    if (c.argc > d.nargs) {
        usage(c, "too many arguments");
        return false;
    }
    if (c.argc < minArgs(d)) {
        snprintf(what, sizeof what, "missing <%s>", d.args[c.argc].name);
        usage(c, what);
        return false;
    }
    for (int i = 0; i < c.argc; ++i)
        if (d.args[i].kind == Kind::Int && !isInt(c.argv[i])) {
            snprintf(what, sizeof what, "<%s> is a whole number", d.args[i].name);
            usage(c, what);
            return false;
        }
    return true;
}

bool parse(Call &c, const char *s, char *buf, int bufCap) {
    const Cmd &d = *c.cmd;
    if ((int)strlen(s) >= bufCap - MAX_ARGS) {
        usage(c, "line too long");
        return false;
    }
    int at = 0;
    for (int i = 0; i < d.nargs; ++i) {
        while (*s == ' ') s++;
        if (!*s) break;
        char *dst = buf + at;
        int cap = bufCap - at, n;
        Kind k = d.args[i].kind;
        if (k == Kind::Text) {
            n = rest(s, dst, cap);
            s += strlen(s);
        } else if (k == Kind::Line) {
            n = snprintf(dst, cap, "%s", s);
            s += strlen(s);
        } else
            n = token(s, dst, cap);
        c.argv[i] = dst;
        c.argc = i + 1;
        at += n + 1;
    }
    while (*s == ' ') s++;
    if (*s) c.argc = d.nargs + 1;   // reported by argsOk
    return argsOk(c);
}

// quote one argument for a job line
int quote(const char *s, char *out, int cap) {
    int n = 0;
    auto put = [&](char ch) {
        if (n < cap - 1) out[n] = ch;
        n++;
    };
    put('"');
    for (; *s; ++s) {
        char e = *s == '\n' ? 'n' : *s == '\t' ? 't' : *s == '\r' ? 'r' : *s == '"' ? '"' : *s == '\\' ? '\\' : 0;
        if (e) {
            put('\\');
            put(e);
        } else
            put(*s);
    }
    put('"');
    if (cap > 0) out[n < cap ? n : cap - 1] = 0;
    return n;
}

// "<who> <name> <args>": what the storage job runs again
bool encode(const Call &c, char *out, int cap) {
    int n = c.id.who == fs::Who::Cart ? snprintf(out, cap, "cart:%s %s", c.id.cart ? c.id.cart : "", c.cmd->name)
                                      : snprintf(out, cap, "%s %s", fs::whoName(c.id.who), c.cmd->name);
    for (int i = 0; i < c.argc && n < cap; ++i) {
        out[n++] = ' ';
        if (n >= cap) break;
        if (c.cmd->args[i].kind == Kind::Line) n += snprintf(out + n, cap - n, "%s", c.argv[i]);
        else n += quote(c.argv[i], out + n, cap - n);
    }
    return n < cap;
}

// a queued command on the storage task: "<who> <line>", output to the console
void storageJob(const char *job) {
    char who[40];
    const char *s = job;
    token(s, who, sizeof who);
    while (*s == ' ') s++;
    fs::Id id;
    if (!strncmp(who, "cart:", 5)) {
        id.who = fs::Who::Cart;
        id.cart = who + 5;
    } else
        fs::whoByName(who, id.who);
    Out *o = console();
    if (o) run(s, id, *o);
}

struct Pending {
    Call *c;
    Res r;
};

// a queued command on the feiyu task (F_FEIYU): "<who> <line>", output to the console
void feiyuJob(const char *job) { storageJob(job); }

bool onFront(void *ctx) {
    Pending &p = *static_cast<Pending *>(ctx);
    p.r = p.c->cmd->fn(*p.c);
    return true;
}

void onStorageTask(void *ctx) {
    Pending &p = *static_cast<Pending *>(ctx);
    p.r = p.c->cmd->fn(*p.c);
}

Res defer(Call &c) {
    if (tasks::onStorage()) return c.fail("busy", "%s asked for the storage task while on it", c.cmd->name);
    if (os::isFront()) {
        char job[tasks::JOB_ARG];
        if (!encode(c, job, sizeof job))
            return c.fail("too-long", "%s: the line is too long for a job on the storage task (at most %d bytes)", c.cmd->name, tasks::JOB_ARG - 1);
        if (!tasks::storage(storageJob, job)) return c.fail("busy", "the storage task's queue is full");
        return Res::Queued;
    }
    Pending p{&c, Res::Failed};
    if (!tasks::storageWait(onStorageTask, &p)) return c.fail("busy", "the storage task's queue stayed full");
    if (p.r == Res::Defer) return c.fail("busy", "%s deferred twice", c.cmd->name);
    return p.r;
}

Res exec(Call &c) {
    Res r;
    if ((c.cmd->flags & F_FEIYU) && !tasks::onFeiyu()) {   // who typed it stays who runs it
        if (!os::isFront()) return c.fail("task", "%s runs on the feiyu task (it waits); not from this one", c.cmd->name);
        char job[tasks::JOB_ARG];
        if (!encode(c, job, sizeof job))
            return c.fail("too-long", "%s: the line is too long for a job on the feiyu task (at most %d bytes)", c.cmd->name, tasks::JOB_ARG - 1);
        if (!tasks::feiyu(feiyuJob, job)) return c.fail("busy", "the feiyu task's queue is full");
        return c.ok("queued");
    }
    if ((c.cmd->flags & F_FRONT) && !os::isFront()) {
        Pending p{&c, Res::Failed};
        front::Result fr = front::callCtx(onFront, &p, FRONT_TIMEOUT_MS);
        if (fr == front::Result::Busy || fr == front::Result::Timeout)
            return c.fail("busy", "the front task did not take %s (%s)", c.cmd->name, front::resultName(fr));
        r = p.r;
    } else
        r = c.cmd->fn(c);
    if (r == Res::Defer) r = defer(c);
    if ((r == Res::Ok || r == Res::Failed) && !c.said) {   // a handler that forgot its status line
        if (r == Res::Ok) c.ok();
        else c.fail("failed", "%s", c.cmd->name);
    }
    return r;
}

}  // namespace

uint8_t whoBit(fs::Who w) {
    switch (w) {
    case fs::Who::Human: return HUMAN;
    case fs::Who::Agent: return AGENT;
    case fs::Who::Cart: return CART;
    case fs::Who::System: return HUMAN | AGENT | CART;
    }
    return 0;
}

const char *catName(Cat c) {
    static const char *const N[] = {"ui", "files", "run", "system", "debug"};
    return c < Cat::Count ? N[(int)c] : "?";
}

const char *catTitle(Cat c) {
    static const char *const N[] = {"界面", "文件", "运行", "系统", "调试"};
    return c < Cat::Count ? N[(int)c] : "?";
}

const char *kindName(Kind k) {
    static const char *const N[] = {"词", "整数", "文本（行尾为止）", "命令行（行尾为止）"};
    return N[(int)k];
}

const char *resName(Res r) {
    static const char *const N[] = {"ok", "failed", "defer", "queued"};
    return N[(int)r];
}

// output lines longer than LINE are cut on a whole character and marked "…(+N)" (D125 R6, A21)
void Out::fmt(const char *f, ...) {
    char l[LINE];
    va_list ap;
    va_start(ap, f);
    text::vline(l, sizeof l, f, ap);
    va_end(ap);
    line(l);
}

int Call::num(int i, int def) const { return has(i) ? atoi(argv[i]) : def; }

void Call::fmt(const char *f, ...) {
    char l[LINE];
    va_list ap;
    va_start(ap, f);
    text::vline(l, sizeof l, f, ap);
    va_end(ap);
    out->line(l);
}

Res Call::ok(const char *f, ...) {
    char l[LINE] = "OK";
    if (f && *f) {
        l[2] = ' ';
        va_list ap;
        va_start(ap, f);
        text::vline(l + 3, sizeof l - 3, f, ap);
        va_end(ap);
    }
    out->line(l);
    said = true;
    return Res::Ok;
}

Res Call::fail(const char *kind, const char *f, ...) {
    char l[LINE];
    int n = snprintf(l, sizeof l, "ERR %s: ", kind);
    va_list ap;
    va_start(ap, f);
    text::vline(l + n, sizeof l - n, f, ap);
    va_end(ap);
    out->line(l);
    said = true;
    return Res::Failed;
}

Res Call::fsErr(const fs::Result &r) {
    if (r.err == fs::Err::WouldBlock) return Res::Defer;
    return fail(fs::errName(r.err), "%s", r.why);
}

bool addTable(const Cmd *cmds, int n) {
    for (int i = 0; i < ntables; ++i)
        if (tables[i].cmds == cmds) return true;
    if (ntables == (int)(sizeof tables / sizeof tables[0])) {
        // a programming error, said loudly: its commands would otherwise just not exist
        logs::put(logs::ERR, "command table full: %d tables; %s and the rest of its table are not registered", ntables, n ? cmds[0].name : "?");
        return false;
    }
    tables[ntables++] = {cmds, (uint8_t)n};
    return true;
}

int count() {
    int n = 0;
    for (int i = 0; i < ntables; ++i) n += tables[i].n;
    return n;
}

const Cmd *at(int i) {
    for (int t = 0; t < ntables; ++t) {
        if (i < tables[t].n) return &tables[t].cmds[i];
        i -= tables[t].n;
    }
    return nullptr;
}

const Cmd *find(const char *name) {
    for (int t = 0; t < ntables; ++t)
        for (int i = 0; i < tables[t].n; ++i)
            if (!strcmp(tables[t].cmds[i].name, name)) return &tables[t].cmds[i];
    return nullptr;
}

int minArgs(const Cmd &c) {
    int n = 0;
    while (n < c.nargs && !c.args[n].optional) n++;
    return n;
}

int maxArgs(const Cmd &c) { return c.nargs; }

bool indexed(const Cmd &c) { return c.cat != Cat::Debug; }

bool valid(const Cmd &c, char *why, int cap) {
    auto bad = [&](const char *what) {
        snprintf(why, cap, "%s: %s", c.name && *c.name ? c.name : "(no name)", what);
        return false;
    };
    if (!c.name || !*c.name || strlen(c.name) > 15) return bad("name missing or longer than 15 characters");
    if (!c.fn) return bad("no handler");
    if (!c.summary || !*c.summary || strchr(c.summary, '\n')) return bad("summary missing or not one line");
    if (!c.details || !*c.details) return bad("details missing");
    size_t nl = strlen(c.name);
    if (!c.examples || strncmp(c.examples, c.name, nl) || (c.examples[nl] && c.examples[nl] != ' ' && c.examples[nl] != '\n'))
        return bad("no example starting with the command");
    if (!c.who) return bad("nobody may call it");
    if (c.cat >= Cat::Count) return bad("no category");
    if (c.nargs > MAX_ARGS || (c.nargs && !c.args)) return bad("argument list");
    bool opt = false;
    for (int i = 0; i < c.nargs; ++i) {
        const Arg &a = c.args[i];
        if (!a.name || !*a.name || !a.about || !*a.about) return bad("an argument without name or about");
        if (opt && !a.optional) return bad("a required argument after an optional one");
        if ((a.kind == Kind::Text || a.kind == Kind::Line) && i != c.nargs - 1) return bad("Text or Line not last");
        opt = opt || a.optional;
    }
    if (find(c.name) != &c) return bad("name registered twice");
    return true;
}

Check check(const char *name, int nargs, uint8_t who, char *why, int cap) {
    const Cmd *c = find(name);
    if (!c) {
        snprintf(why, cap, "%s: no such command", name);
        return Check::Unknown;
    }
    if (!(c->who & who)) {
        char w[24];
        whoList(c->who, w, sizeof w);
        snprintf(why, cap, "%s is not available here (it is for:%s)", name, w);
        return Check::Denied;
    }
    if (nargs < minArgs(*c) || nargs > maxArgs(*c)) {
        char u[96];
        BufOut o(u, sizeof u);
        writeUsage(o, *c);
        if (minArgs(*c) == maxArgs(*c)) snprintf(why, cap, "%s takes %d argument(s), not %d: %s", name, maxArgs(*c), nargs, u);
        else snprintf(why, cap, "%s takes %d to %d arguments, not %d: %s", name, minArgs(*c), maxArgs(*c), nargs, u);
        return Check::Arity;
    }
    if (why && cap) why[0] = 0;
    return Check::Ok;
}

Res run(const char *line, const fs::Id &id, Out &out) {
    Call c;
    c.id = id;
    c.out = &out;
    while (*line == ' ') line++;
    char name[16];
    int n = 0;
    while (line[n] && line[n] != ' ' && n < 15) {
        name[n] = line[n];
        n++;
    }
    name[n] = 0;
    const char *s = line + n;
    if (*s && *s != ' ') {   // longer than any command name
        n = (int)strcspn(line, " ");
        return c.fail("unknown", "%.*s: no such command, see help", n > 40 ? 40 : n, line);
    }
    c.cmd = find(name);
    if (!c.cmd) return c.fail("unknown", "%s: no such command, see help", name);
    if (!permit(c)) return Res::Failed;
    // a short line parses on the stack (the front task has little to spare); a long one - the
    // mascot appending a piece of a file - in a block of its own, up to LONG_LINE
    size_t need = strlen(s) + MAX_ARGS + 1;
    if (need <= (size_t)BUF) {
        char buf[BUF];
        if (!parse(c, s, buf, BUF)) return Res::Failed;
        return exec(c);
    }
    if (need > (size_t)LONG_LINE) return c.fail("usage", "%s: the line is %u bytes, at most %d", name, (unsigned)strlen(s), LONG_LINE - MAX_ARGS - 1);
    char *buf = static_cast<char *>(malloc(need));
    if (!buf) return c.fail("busy", "no memory for a %u-byte line", (unsigned)need);
    Res r = parse(c, s, buf, (int)need) ? exec(c) : Res::Failed;
    free(buf);
    return r;
}

Res invoke(const Cmd &cmd, int argc, const char *const *argv, const fs::Id &id, Out &out) {
    Call c;
    c.cmd = &cmd;
    c.id = id;
    c.out = &out;
    if (!permit(c)) return Res::Failed;
    c.argc = argc < 0 ? 0 : argc > MAX_ARGS ? MAX_ARGS + 1 : argc;
    for (int i = 0; i < argc && i < MAX_ARGS; ++i) c.argv[i] = argv[i] ? argv[i] : "";
    if (c.argc > MAX_ARGS) c.argc = cmd.nargs + 1;
    if (!argsOk(c)) return Res::Failed;
    return exec(c);
}

void setConsole(Out *out) { consoleOut = out; }
Out *console() { return consoleOut; }

// ---- LineSink

LineSink::LineSink(Out &out, const char *tag, const char *path, int start) : out_(out), tag_(tag), path_(path), start_(start) {
    reset('|');
}

void LineSink::reset(char c) {
    buf_[0] = c;
    buf_[1] = ' ';
    len_ = 2;
}

void LineSink::emit() {
    buf_[len_] = 0;
    out_.line(buf_);
}

void LineSink::header() {
    if (said_) return;
    said_ = true;
    if (!tag_) return;
    char l[LINE];
    if (start_ > 0) snprintf(l, sizeof l, "%s %s from=%d", tag_, path_, start_);
    else snprintf(l, sizeof l, "%s %s", tag_, path_);
    out_.line(l);
}

void LineSink::put(const char *s, size_t n, bool eol) {
    header();
    while (n) {
        size_t room = sizeof buf_ - 1 - len_;
        size_t k = n < room ? n : room;
        if (k < n)   // will not fit: cut at a character boundary
            while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
        memcpy(buf_ + len_, s, k);
        len_ += k;
        s += k;
        n -= k;
        if (n) {
            emit();
            reset('+');
        }
    }
    if (eol) {
        emit();
        reset('|');
    }
}

void LineSink::flush() {
    if (len_ > 2) {
        emit();
        reset('|');
    }
}

}  // namespace fy::cmd
