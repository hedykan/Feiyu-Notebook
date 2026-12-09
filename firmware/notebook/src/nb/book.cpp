#include "book.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../core/ui/i18n.h"
#include "../core/clock/clock.h"
#include "../core/fs/stream.h"
#include "../core/text/text.h"

namespace fy::nb {

bool Cats::has(const char *s, int len) const {
    for (int i = 0; i < n; ++i)
        if ((int)strlen(name[i]) == len && !memcmp(name[i], s, (size_t)len)) return true;
    return false;
}

namespace book {

namespace {

const char CATS_FILE[] = "/saves/nb/分类.md";
const char *const FIRST_CATS[] = {"想法", "项目", "待办", "摘录", "知识", "生活", UNSORTED};
const char TMP[] = "/agent/nb/cut.tmp";

// text put together in a fixed buffer; too long is remembered, not cut silently
struct Buf {
    char *b;
    int cap, n = 0;
    bool over = false;
    Buf(char *buf, int c) : b(buf), cap(c) { b[0] = 0; }
    void add(const char *s, int len) {
        if (n + len >= cap) {
            over = true;
            return;
        }
        memcpy(b + n, s, (size_t)len);
        n += len;
        b[n] = 0;
    }
    void add(const char *s) { add(s, (int)strlen(s)); }
    void add(const Str &s) { add(s.p, s.n); }
    void fmt(const char *f, ...) __attribute__((format(printf, 2, 3))) {
        char t[256];
        va_list ap;
        va_start(ap, f);
        int k = vsnprintf(t, sizeof t, f, ap);
        va_end(ap);
        if (k > 0) add(t, k < (int)sizeof t ? k : (int)sizeof t - 1);
    }
};

bool exists(const char *p) {
    fs::Result r;
    return fs::size(sysId(), p, r) >= 0;
}

// a title made a file name: characters a path or a link cannot hold dropped, spaces at the ends
// trimmed, cut to whole characters within TITLE_BYTES
void fileName(const Str &in, char *out) {
    int n = 0;
    for (int i = 0; i < in.n && n < TITLE_BYTES; ++i) {
        char c = in.p[i];
        if ((unsigned char)c < 0x20 || strchr("/\\:*?\"<>|#^[]", c)) continue;
        if (c == ' ' && n == 0) continue;
        out[n++] = c;
    }
    out[n] = 0;
    n = (int)text::whole(out, (size_t)n);
    out[n] = 0;
    while (n && out[n - 1] == ' ') out[--n] = 0;
    if (!n) snprintf(out, TITLE_BYTES + 1, "%s", "无题");
}

// "笔记/项目/标题" (a link's target) from a full path "/saves/nb/笔记/项目/标题.md"
void linkOf(const char *path, char *out, int cap) {
    const char *r = path + strlen(VAULT) + 1;
    int n = (int)strlen(r) - 3;
    snprintf(out, cap, "%.*s", n < 0 ? 0 : n, r);
}

void dayOf(uint32_t at, char *day, char *block, char *hm) {
    clock::Local L = clock::local(at);
    if (day) snprintf(day, 11, "%04d-%02d-%02d", L.y, L.mo, L.d);
    if (block) snprintf(block, 16, "%04d%02d%02d-%02d%02d%02d", L.y, L.mo, L.d, L.h, L.mi, L.s);
    if (hm) snprintf(hm, 6, "%02d:%02d", L.h, L.mi);
}

void logPath(const char *day, char *out, int cap) { snprintf(out, cap, "%s/日志/%.7s/%s.md", VAULT, day, day); }

// the source of a piece of a note: its block in the log
void sourceLink(const inbox::Entry &e, char *out, int cap) { snprintf(out, cap, "日志/%.7s/%s#^%s", e.day, e.day, e.block); }

struct FileSource : fs::Source {
    const char *path;
    uint32_t at = 0;
    explicit FileSource(const char *p) : path(p) {}
    int next(char *buf, int cap) override {
        fs::Result r;
        int k = fs::readAt(sysId(), path, at, buf, cap, r);
        if (k > 0) at += (uint32_t)k;
        return k < 0 ? -1 : k;
    }
};

// the file back to its first len bytes (there is no truncate: the bytes go through a temp file)
bool cut(const char *path, long len) {
    fs::remove(sysId(), TMP);
    if (!fs::write(sysId(), TMP, "", 0).ok()) return false;
    char buf[1024];
    for (long at = 0; at < len;) {
        fs::Result r;
        int want = len - at < (long)sizeof buf ? (int)(len - at) : (int)sizeof buf;
        int k = fs::readAt(sysId(), path, (uint32_t)at, buf, want, r);
        if (k <= 0 || !fs::append(sysId(), TMP, buf, (size_t)k).ok()) return false;
        at += k;
    }
    FileSource src(TMP);
    bool ok = fs::writeFrom(sysId(), path, src, (size_t)len).ok();
    fs::remove(sysId(), TMP);
    return ok;
}

void todos(Buf &b, const Item &it, const char *heading) {
    if (!it.ntodos) return;
    b.fmt("\n%s\n", heading);
    for (int i = 0; i < it.ntodos; ++i) {
        b.add("- [ ] ");
        b.add(it.todos[i].text);
        if (it.todos[i].date[0]) b.fmt(" 📅 %s", it.todos[i].date);
        b.add("\n");
    }
}

void related(Buf &b, const Item &it, const Recent *rec, const char *heading) {
    if (!it.nrelated) return;
    b.fmt("\n%s\n", heading);
    for (int i = 0; i < it.nrelated; ++i) {
        const Recent &r = rec[it.related[i]];
        b.fmt("- [[笔记/%s/%s]]\n", r.cat, r.title);
    }
}

void bodyOf(Buf &b, const Str &body) {
    if (!body.n) return;   // a bare todo: only the 待办 list
    b.add(body);
    if (!body.n || body.p[body.n - 1] != '\n') b.add("\n");
}

// a tag as YAML takes it inside [ ]: no separators, no spaces
void tag(Buf &b, const Str &t, bool first) {
    char s[40];
    int n = 0;
    for (int i = 0; i < t.n && n < (int)sizeof s - 1; ++i)
        if (!strchr(" ,[]#:\"'{}\n\t", t.p[i])) s[n++] = t.p[i];
    s[n] = 0;
    n = (int)text::whole(s, (size_t)n), s[n] = 0;
    if (!n) return;
    if (!first) b.add(", ");
    b.add(s);
}

void headOf(const Str &body, char *out) {
    int n = 0;
    for (int i = 0; i < body.n && n < HEAD_BYTES - 1; ++i) out[n++] = body.p[i] == '\n' ? ' ' : body.p[i];
    out[n] = 0;
    n = (int)text::whole(out, (size_t)n), out[n] = 0;
}

}  // namespace

void notePath(const char *cat, const char *title, char *out, int cap) { snprintf(out, cap, "%s/笔记/%s/%s.md", VAULT, cat, title); }

bool ensure() {
    if (exists(CATS_FILE)) return true;
    char buf[320];
    Buf b(buf, sizeof buf);
    b.add("# 分类\n\n肥鱼整理时只从这里选一个；一行一个，可以在设备上或电脑上新增。\n\n");
    for (const char *c : FIRST_CATS) b.fmt("- %s\n", c);
    return fs::write(sysId(), CATS_FILE, buf, (size_t)b.n).ok();
}

bool cats(Cats &out) {
    out.n = 0;
    char buf[1024];
    int n;
    if (!inbox::readAll(CATS_FILE, buf, sizeof buf, n)) return false;
    for (char *line = buf; line && *line && out.n < MAX_CATS;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        if (line[0] == '-' && line[1] == ' ') {
            char *s = line + 2;
            int len = (int)strlen(s);
            while (len && (s[len - 1] == ' ' || s[len - 1] == '\r')) s[--len] = 0;
            if (len > 0 && len < CAT_BYTES && !out.has(s, len)) memcpy(out.name[out.n++], s, (size_t)len + 1);
        }
        line = end ? end + 1 : nullptr;
    }
    if (!out.has(UNSORTED, (int)strlen(UNSORTED)) && out.n < MAX_CATS) snprintf(out.name[out.n++], CAT_BYTES, "%s", UNSORTED);
    return true;
}

bool addCat(const char *name, char *why, int cap) {
    int len = (int)strlen(name);
    if (!len || len >= CAT_BYTES) return snprintf(why, cap, "类别名要 1～5 个字"), false;
    for (int i = 0; i < len; ++i)
        if ((unsigned char)name[i] < 0x20 || strchr("/\\:*?\"<>|#^[] ", name[i])) return snprintf(why, cap, "类别名里不能有符号和空格"), false;
    Cats c;
    if (!ensure() || !cats(c)) return snprintf(why, cap, "读不到分类表"), false;
    if (c.has(name, len)) return snprintf(why, cap, "已经有「%s」了", name), false;
    if (c.n >= MAX_CATS) return snprintf(why, cap, "类别最多 %d 个", MAX_CATS), false;
    char line[40];
    snprintf(line, sizeof line, "- %s\n", name);
    if (!fs::append(sysId(), CATS_FILE, line, strlen(line)).ok()) return snprintf(why, cap, "写分类表失败"), false;
    return true;
}

int recents(Recent *out, int cap, char *scratch) {
    // the index's last SCRATCH bytes (about 100 writes), read backwards line by line, each note once
    char *buf = scratch;
    const long room = SCRATCH;
    fs::Result r;
    long size = fs::size(sysId(), INDEX, r);
    if (size <= 0) return 0;
    long from = size > room - 1 ? size - (room - 1) : 0;
    int n = 0;
    while (from + n < size) {
        int k = fs::readAt(sysId(), INDEX, (uint32_t)(from + n), buf + n, (int)(size - from - n), r);
        if (k <= 0) break;
        n += k;
    }
    buf[n] = 0;
    char *start = buf;
    if (from > 0) {   // the first line is cut
        char *nl = strchr(buf, '\n');
        start = nl ? nl + 1 : buf + n;
    }
    int got = 0;
    for (char *end = buf + n; end > start && got < cap;) {
        if (end[-1] == '\n') *--end = 0;
        char *line = end;
        while (line > start && line[-1] != '\n') --line;
        end = line;
        char *f[3] = {line, nullptr, nullptr};
        for (int i = 1; i < 3; ++i) {
            char *t = f[i - 1] ? strchr(f[i - 1], '\t') : nullptr;
            if (t) *t = 0, f[i] = t + 1;
        }
        if (!f[1] || !f[2]) continue;
        char *head = strchr(f[2], '\t');
        if (head) *head++ = 0;
        bool seen = false;
        for (int i = 0; i < got && !seen; ++i) seen = !strcmp(out[i].cat, f[0]) && !strcmp(out[i].title, f[1]);
        if (seen || strlen(f[0]) >= CAT_BYTES || strlen(f[1]) > TITLE_BYTES) continue;
        Recent &o = out[got++];
        snprintf(o.cat, sizeof o.cat, "%s", f[0]);
        snprintf(o.title, sizeof o.title, "%s", f[1]);
        snprintf(o.head, sizeof o.head, "%s", head ? head : "");
    }
    return got;
}

bool logWords(inbox::Entry &e, const char *words, uint32_t at, char *scratch, char *why, int cap) {
    char hm[6], p[96];
    dayOf(at, e.day, e.block, hm);
    logPath(e.day, p, sizeof p);
    char head[96];
    int h = 0;
    if (!exists(p)) h = snprintf(head, sizeof head, "# %s\n\n", e.day);
    h += snprintf(head + h, sizeof head - h, "### %s · %s ^%s\n", hm, e.src == 'k' ? "键盘" : "语音", e.block);
    // one append, so a retry never finds half a block: header, words and the blank line together
    size_t wl = strlen(words);
    char *buf = scratch;
    if ((size_t)h + wl + 2 >= (size_t)SCRATCH) return snprintf(why, cap, "the words are too long for the log (%u bytes)", (unsigned)wl), false;
    memcpy(buf, head, (size_t)h);
    memcpy(buf + h, words, wl);
    memcpy(buf + h + wl, "\n\n", 2);
    fs::Result r = fs::append(sysId(), p, buf, (size_t)h + wl + 2);
    if (!r.ok()) return snprintf(why, cap, "log %s: %s", p, r.why), false;
    return true;
}

bool rollback(int seq) {
    char jp[48], buf[1024];
    int n;
    inbox::path(seq, "notes", jp, sizeof jp);
    if (!inbox::readAll(jp, buf, sizeof buf, n)) return true;   // nothing was written
    bool ok = true;
    for (char *line = buf; line && *line;) {
        char *end = strchr(line, '\n');
        if (end) *end = 0;
        char *tab = strchr(line, '\t');
        if (tab) {
            *tab = 0;
            long len = atol(tab + 1);
            fs::Result r;
            long now = fs::size(sysId(), line, r);
            if (len < 0) {
                if (now >= 0) ok = fs::remove(sysId(), line).ok() && ok;
            } else if (now > len)
                ok = cut(line, len) && ok;
        }
        line = end ? end + 1 : nullptr;
    }
    if (ok) fs::remove(sysId(), jp);
    return ok;
}

bool apply(inbox::Entry &e, const Items &items, const Recent *rec, int nrec, char *scratch, char *why, int cap) {
    // where each item goes, written down before anything else (the record rollback follows)
    char paths[MAX_ITEMS][96];
    long lens[MAX_ITEMS];
    char titles[MAX_ITEMS][TITLE_BYTES + 4];
    Buf j(scratch, SCRATCH);
    for (int i = 0; i < items.n; ++i) {
        const Item &it = items.it[i];
        fs::Result r;
        if (it.target >= 0 && it.target < nrec) {
            notePath(rec[it.target].cat, rec[it.target].title, paths[i], sizeof paths[i]);
            snprintf(titles[i], sizeof titles[i], "%s", rec[it.target].title);
            lens[i] = fs::size(sysId(), paths[i], r);
            if (lens[i] < 0) return snprintf(why, cap, "the note to add to is gone: %s", paths[i]), false;
        } else {
            char base[TITLE_BYTES + 1];
            fileName(it.title, base);
            for (int k = 1; k <= 9; ++k) {   // the same title in the category: a number after it
                if (k == 1) snprintf(titles[i], sizeof titles[i], "%s", base);
                else snprintf(titles[i], sizeof titles[i], "%s %d", base, k);
                notePath(it.cat, titles[i], paths[i], sizeof paths[i]);
                bool taken = exists(paths[i]);
                for (int q = 0; q < i && !taken; ++q) taken = !strcmp(paths[q], paths[i]);
                if (!taken) break;
                if (k == 9) return snprintf(why, cap, "too many notes named %s", base), false;
            }
            lens[i] = -1;
        }
        j.fmt("%s\t%ld\n", paths[i], lens[i]);
    }
    char jp[48];
    inbox::path(e.seq, "notes", jp, sizeof jp);
    if (j.over || !fs::write(sysId(), jp, scratch, (size_t)j.n).ok()) return snprintf(why, cap, "could not write %s", jp), false;

    char src[64], when[20];
    sourceLink(e, src, sizeof src);
    clock::Local L = clock::local(e.at);
    snprintf(when, sizeof when, "%04d-%02d-%02dT%02d:%02d", L.y, L.mo, L.d, L.h, L.mi);
    for (int i = 0; i < items.n; ++i) {
        const Item &it = items.it[i];
        Buf b(scratch, SCRATCH);
        fs::Result r;
        if (lens[i] < 0) {
            b.fmt("---\n创建: %s\n来源: \"[[%s]]\"\n分类: %s\n标签: [", when, src, it.cat);
            for (int t = 0; t < it.ntags; ++t) tag(b, it.tags[t], b.b[b.n - 1] == '[');
            b.add("]\n整理: 大肥鱼（DeepSeek）\n---\n");
            bodyOf(b, it.body);
            todos(b, it, "## 待办");
            related(b, it, rec, "## 相关");
            if (!b.over) r = fs::write(sysId(), paths[i], b.b, (size_t)b.n);
        } else {
            b.fmt("\n## 补充 · %s %s\n来源：[[%s]]\n\n", e.day, when + 11, src);
            bodyOf(b, it.body);
            todos(b, it, "### 待办");
            related(b, it, rec, "### 相关");
            if (!b.over) r = fs::append(sysId(), paths[i], b.b, (size_t)b.n);
        }
        if (b.over || !r.ok()) {
            snprintf(why, cap, "%s: %s", paths[i], b.over ? "the note is too long" : r.why);
            rollback(e.seq);
            return false;
        }
    }

    // the log says where its words went: a line of its own at the end (only appended, never inserted)
    Buf l(scratch, SCRATCH);
    const char *made = "整理成 ", *added = "补充到 ";
    int nNew = 0, nAdd = 0;
    l.fmt("↳ %.5s ", when + 11);
    for (int pass = 0; pass < 2; ++pass) {
        bool first = true;
        for (int i = 0; i < items.n; ++i) {
            if ((lens[i] < 0) != (pass == 0)) continue;
            char link[96];
            linkOf(paths[i], link, sizeof link);
            if (first) {
                if (pass && nNew) l.add("，");
                l.add(pass ? added : made);
            } else
                l.add("、");
            l.fmt("[[%s]]", link);
            first = false;
            (pass ? nAdd : nNew)++;
        }
    }
    l.add("\n\n");
    char lp[96];
    logPath(e.day, lp, sizeof lp);
    if (l.over || !fs::append(sysId(), lp, l.b, (size_t)l.n).ok()) {
        snprintf(why, cap, "could not write the log line");
        rollback(e.seq);
        return false;
    }

    // the index learns the notes just written (the latest last), so the next words can find them
    for (int i = 0; i < items.n; ++i) {
        const Item &it = items.it[i];
        char head[HEAD_BYTES];
        const char *cat = it.target >= 0 ? rec[it.target].cat : it.cat;
        if (it.target >= 0) snprintf(head, sizeof head, "%s", rec[it.target].head);
        else headOf(it.body.n ? it.body : it.todos[0].text, head);   // a bare todo: its first todo
        char line[160];
        int k = snprintf(line, sizeof line, "%s\t%s\t%s\n", cat, titles[i], head);
        fs::append(sysId(), INDEX, line, (size_t)(k < (int)sizeof line ? k : (int)sizeof line - 1));
    }

    // what she says (design §6): 新建《A》《C》，补充到《B》; more than 3: 新建 2 篇、补充 2 篇
    Buf s(e.said, sizeof e.said);
    if (items.n > 3) {
        if (nNew) s.fmt(tr("新建 %d 篇", "%d new"), nNew);
        if (nAdd) s.fmt(tr("%s补充 %d 篇", "%s%d added to"), nNew ? tr("、", ", ") : "", nAdd);
    } else
        for (int pass = 0; pass < 2; ++pass) {
            bool first = true;
            for (int i = 0; i < items.n; ++i) {
                if ((lens[i] < 0) != (pass == 0)) continue;
                if (first) s.add(pass ? (nNew ? tr("，补充到", "; added to ") : tr("补充到", "Added to ")) : tr("新建", "New "));
                s.fmt(tr("《%s》", "\"%s\" "), titles[i]);
                first = false;
            }
        }
    return true;
}

}  // namespace book
}  // namespace fy::nb
