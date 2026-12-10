#include "../task/tasks.h"
#include "card.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <initializer_list>

#include <atomic>

#include "../hal/hal.h"
#include "../mem/mem.h"
#include "log.h"

namespace fy::card {

namespace {

std::atomic<uint8_t> st{(uint8_t)State::Starting};
uint64_t capacity = 0;

// storage task only: one window for reading, one for writing (edit reads and writes at once), and
// the full paths of a safe write (kept off the storage task's stack: FATFS renames are deep)
char io[512];
char ob[256];
int obn = 0;
constexpr int FULL = 160;   // card root + "/feiyu-notebook" + a file tree path + suffix
constexpr int PATH_FULL_MAX = 3 + 15 + fs::PATH_LEN + 7;   // "/sd" "/feiyu-notebook" path ".fy-new" (desktop roots are longer)
char F[FULL], FN[FULL], FO[FULL];   // target, X.fy-new, X.fy-old

// what the storage region holds (D36): the mounted driver plus each open file, measured
uint32_t driverBytes = 0, openBytes = 0;
void account() { mem::report(mem::STORAGE, driverBytes + openBytes); }

struct File {
    int fd = -1;
    uint32_t cost = 0;
};

int openFile(const char *full, int flags, File &f) {
    int before = hal::freeHeap();
    f.fd = ::open(full, flags, 0644);
    int after = hal::freeHeap();
    f.cost = f.fd >= 0 && before > after && after >= 0 ? (uint32_t)(before - after) : 0;
    openBytes += f.cost;
    account();
    return f.fd;
}

void closeFile(File &f) {
    if (f.fd < 0) return;
    ::close(f.fd);
    f.fd = -1;
    openBytes -= f.cost;
    f.cost = 0;
    account();
}

void full(const char *path, char *out, const char *suffix = "") { snprintf(out, FULL, "%s%s%s", hal::cardRoot(), path, suffix); }

// The file appended to last stays open (docs/11): a recording appends a chunk every few hundred ms,
// and each open of a file walks its folder from the start (the inbox's 220 long names: ~120 ms an
// append, as long as a chunk lasts). Anything else the card is asked to do closes it first: the
// driver has STORAGE_FILES slots, and nothing else sees a file that is open for appending.
File kept;
char keptPath[FULL] = "";
void dropKept() {
    if (kept.fd < 0) return;
    closeFile(kept);
    keptPath[0] = 0;
}
// a read, a listing or a log line takes one slot: the kept file stays unless it is the one asked for
void dropKeptIf(const char *path) {
    if (kept.fd < 0) return;
    char f[FULL];
    full(path, f);
    if (!strcmp(f, keptPath)) dropKept();
}

// the file tree name of a card path, for messages; nothing under /secrets is named
void shown(const char *path, char *out, int cap) {
    const char *p = !strncmp(path, ROOT, strlen(ROOT)) ? path + strlen(ROOT) : path;
    if (!strncmp(p, "/secrets", 8) && (p[8] == 0 || p[8] == '/')) p = "/secrets/...";
    snprintf(out, cap, "%s", p);
}

// an I/O error means the card or its file system is not well: stop touching it until reboot
fs::Result fail(const char *what, const char *path, int e) {
    fs::Result r;
    char name[64];
    shown(path, name, sizeof name);
    if (e == ENOENT) {
        r.err = fs::Err::NotFound;
        snprintf(r.why, sizeof r.why, "%s: no such file", name);
        return r;
    }
    if (e == EISDIR) {
        r.err = fs::Err::IsDir;
        snprintf(r.why, sizeof r.why, "%s is a directory", name);
        return r;
    }
    if (e == ENOTDIR) {
        r.err = fs::Err::NotDir;
        snprintf(r.why, sizeof r.why, "%s: a part of the path is a file", name);
        return r;
    }
    if (e == ENOTEMPTY || e == EEXIST) {
        r.err = fs::Err::IO;
        snprintf(r.why, sizeof r.why, "%s: directory not empty", name);
        return r;
    }
    r.err = fs::Err::IO;
    snprintf(r.why, sizeof r.why, "card %s failed on %s (errno %d); card set aside until reboot", what, name, e);
    logs::put(logs::ERR, "card: %s failed on %s errno=%d; card set aside until reboot", what, name, e);
    st = (uint8_t)State::Failed;
    return r;
}

bool statOf(const char *fullPath, struct stat &s) { return ::stat(fullPath, &s) == 0; }

// the directories leading to path (a card path), created where missing
bool parents(const char *path) {
    char p[FULL];
    full(path, p);
    size_t base = strlen(hal::cardRoot()) + strlen(ROOT);
    for (char *c = p + base + 1; *c; ++c) {
        if (*c != '/') continue;
        *c = 0;
        struct stat s;
        if (!statOf(p, s) && ::mkdir(p, 0755) != 0 && errno != EEXIST) return false;
        *c = '/';
    }
    return true;
}

bool flushOut(int fd) {
    if (obn && ::write(fd, ob, obn) != obn) return false;
    obn = 0;
    return true;
}
bool out(int fd, const char *s, size_t n) {
    while (n) {
        size_t k = sizeof ob - obn < n ? sizeof ob - obn : n;
        memcpy(ob + obn, s, k);
        obn += (int)k;
        s += k;
        n -= k;
        if (obn == (int)sizeof ob && !flushOut(fd)) return false;
    }
    return true;
}

// steps 2-4 of a safe write, once fn (complete, synced) holds the new content
fs::Result commit(const char *path, const char *f, const char *fn, bool existed, int cut) {
    fs::Result r;
    char *fo = FO;
    full(path, fo, OLD_SUFFIX);
    if (!existed) {
        if (::rename(fn, f) != 0) return fail("rename", path, errno);
        return r;
    }
    if (::rename(f, fo) != 0) {
        int e = errno;
        ::unlink(fn);
        return fail("rename", path, e);
    }
    if (cut == 2) {
        snprintf(r.why, sizeof r.why, "cut after step 2: the old file moved aside, the new one not in place");
        return r;
    }
    if (::rename(fn, f) != 0) {
        int e = errno;
        ::rename(fo, f);
        return fail("rename", path, e);
    }
    ::unlink(fo);
    return r;
}

// KMP without a table: the longest proper border of p[0..k), found by comparison (no memory
// beyond the pattern itself, which the caller holds)
size_t border(const char *p, size_t k) {
    for (size_t j = k - 1; j > 0; --j)
        if (!memcmp(p, p + k - j, j)) return j;
    return 0;
}
size_t advance(const char *p, size_t m, size_t k, char c) {
    if (k == m) k = border(p, k);
    while (k > 0 && p[k] != c) k = border(p, k);
    return p[k] == c ? k + 1 : 0;
}

}  // namespace

State state() { return (State)st.load(); }

const char *stateName(State s) {
    switch (s) {
    case State::Starting: return "starting";
    case State::Off: return "off";
    case State::Absent: return "absent";
    case State::Mounted: return "mounted";
    case State::Failed: return "failed";
    }
    return "?";
}

uint64_t bytes() { return state() == State::Mounted ? capacity : 0; }

bool reservedName(const char *path) {
    size_t n = strlen(path), a = strlen(TEMP_SUFFIX), b = strlen(OLD_SUFFIX);
    return (n >= a && !strcmp(path + n - a, TEMP_SUFFIX)) || (n >= b && !strcmp(path + n - b, OLD_SUFFIX));
}

static char failWhy[96] = "";   // why the card was set aside, when it was not an I/O error

bool usable(fs::Result &r) {
    switch (state()) {
    case State::Mounted: return true;
    case State::Off: snprintf(r.why, sizeof r.why, "no card: the card is switched off (sd on)"); break;
    case State::Failed: snprintf(r.why, sizeof r.why, "%s", failWhy[0] ? failWhy : "card set aside after an I/O error; reboot to try again"); break;
    case State::Starting: snprintf(r.why, sizeof r.why, "card not ready yet"); break;
    default: snprintf(r.why, sizeof r.why, "no card: insert a TF card"); break;
    }
    r.err = fs::Err::NoCard;
    return false;
}

static void layout() {
    static const char *const DIRS[] = {"", "/carts", "/assets", "/saves", "/agent", "/tmp", "/config", "/secrets", "/log"};
    char p[FULL];
    for (const char *d : DIRS) {
        snprintf(p, sizeof p, "%s%s%s", hal::cardRoot(), ROOT, d);
        struct stat s;
        if (!statOf(p, s)) ::mkdir(p, 0755);
    }
}

static void mountNow() {
    int before = hal::freeHeap();
    if (!hal::cardMount(mem::STORAGE_FILES)) {
        st = (uint8_t)State::Absent;
        logs::put(logs::OUT, "card: none");
        return;
    }
    // every path built here fits (D125 A11: a long card root, on the desktop, cut the temp suffix
    // off and the safe write wrote over the file it was keeping)
    size_t most = strlen(hal::cardRoot()) + strlen(ROOT) + fs::PATH_LEN + strlen(TEMP_SUFFIX);
    if (most >= (size_t)FULL) {
        st = (uint8_t)State::Failed;
        snprintf(failWhy, sizeof failWhy, "card set aside: its root path is %u bytes, full paths would reach %u (at most %d)",
                 (unsigned)strlen(hal::cardRoot()), (unsigned)most, FULL - 1);
        logs::put(logs::ERR, "card: %s", failWhy);
        return;   // the driver stays mounted; nothing is read or written
    }
    int after = hal::freeHeap();
    driverBytes = before > after && after >= 0 ? (uint32_t)(before - after) : 0;
    capacity = hal::cardBytes();
    st = (uint8_t)State::Mounted;
    account();
    layout();
    cleanup();
    logs::put(logs::OUT, "card: mounted, %u MB, driver %u bytes", (unsigned)(capacity >> 20), (unsigned)driverBytes);
}

void boot() {
    dropKept();
    if (hal::keepGet("sdoff", 0)) {
        st = (uint8_t)State::Off;
        logs::put(logs::OUT, "card: switched off (sd on to use it)");
        return;
    }
    mountNow();
}

void setOn(bool on) {
    dropKept();
    hal::keepSet("sdoff", on ? 0 : 1);
    if (!on) {
        if (state() == State::Mounted) {
            logs::flush();
            hal::cardUnmount();
        }
        driverBytes = openBytes = 0;
        account();
        st = (uint8_t)State::Off;
        return;
    }
    if (state() == State::Off || state() == State::Absent) mountNow();   // a failed card waits for a reboot
}

int readAt(const char *path, uint32_t off, char *out, int cap) {
    dropKeptIf(path);
    fs::Result r;
    if (!usable(r) || cap < 1) return -1;
    char f[FULL];
    full(path, f);
    File fd;
    if (openFile(f, O_RDONLY, fd) < 0) return -1;
    int n = -1;
    if (::lseek(fd.fd, (off_t)off, SEEK_SET) == (off_t)off) {
        n = 0;
        while (n < cap) {
            int k = (int)::read(fd.fd, out + n, (size_t)(cap - n));
            if (k <= 0) break;
            n += k;
        }
    }
    closeFile(fd);
    return n;
}

long size(const char *path) {
    dropKeptIf(path);
    fs::Result r;
    if (!usable(r)) return -1;
    char f[FULL];
    full(path, f);
    struct stat s;
    return statOf(f, s) ? (long)s.st_size : -1;
}

fs::Result readTo(const char *path, fs::LineWindow &w, uint32_t *more) {
    dropKeptIf(path);
    fs::Result r;
    if (more) *more = 0;
    if (!usable(r)) return r;
    char f[FULL];
    full(path, f);
    struct stat s;
    if (!statOf(f, s)) return fail("stat", path, errno);
    if (S_ISDIR(s.st_mode)) return fail("open", path, EISDIR);
    File fd;
    if (openFile(f, O_RDONLY, fd) < 0) return fail("open", path, errno);
    uint32_t consumed = 0;
    for (;;) {
        int n = (int)::read(fd.fd, io, sizeof io);
        if (n < 0) {
            int e = errno;
            closeFile(fd);
            return fail("read", path, e);
        }
        if (n == 0) break;
        consumed += (uint32_t)n;
        w.write(io, (size_t)n);
        if (w.full()) break;
    }
    closeFile(fd);
    if (more) *more = (uint32_t)s.st_size > consumed ? (uint32_t)s.st_size - consumed : 0;
    return r;
}

fs::Result writeSafe(const char *path, Source &src, int cut) {
    dropKept();
    fs::Result r;
    if (!usable(r)) return r;
    char *f = F, *fn = FN;
    full(path, f);
    full(path, fn, TEMP_SUFFIX);
    struct stat s;
    bool existed = statOf(f, s);
    if (existed && S_ISDIR(s.st_mode)) return fail("write", path, EISDIR);
    if (!parents(path)) return fail("mkdir", path, errno);
    File fd;
    if (openFile(fn, O_WRONLY | O_CREAT | O_TRUNC, fd) < 0) return fail("create", path, errno);
    uint32_t total = 0;
    int lines = 0;
    for (;;) {
        int n = src.next(io, sizeof io);
        if (n < 0) {
            closeFile(fd);
            ::unlink(fn);
            r.err = fs::Err::IO;
            const char *why = src.error();
            snprintf(r.why, sizeof r.why, "%s: not written (%s)", path, why && *why ? why : "the content could not be produced");
            return r;
        }
        if (n == 0) break;
        if (::write(fd.fd, io, n) != n) {
            int e = errno;
            closeFile(fd);
            ::unlink(fn);
            return fail("write", path, e);
        }
        total += (uint32_t)n;
        for (int i = 0; i < n; ++i) lines += io[i] == '\n';
    }
    if (::fsync(fd.fd) != 0) {
        int e = errno;
        closeFile(fd);
        ::unlink(fn);
        return fail("fsync", path, e);
    }
    closeFile(fd);
    r.bytes = total;
    r.line = lines;
    if (cut == 1) {
        snprintf(r.why, sizeof r.why, "cut after step 1: the temp file written, nothing renamed");
        return r;
    }
    fs::Result c = commit(path, f, fn, existed, cut);
    if (!c.ok()) return c;
    if (c.why[0]) snprintf(r.why, sizeof r.why, "%s", c.why);
    return r;
}

fs::Result edit(const char *path, const char *p, size_t m, const char *nt, size_t nn) {
    dropKept();
    fs::Result r;
    if (!usable(r)) return r;
    if (!m) {
        r.err = fs::Err::NotFoundText;
        snprintf(r.why, sizeof r.why, "the old text is empty");
        return r;
    }
    char *f = F, *fn = FN;
    full(path, f);
    full(path, fn, TEMP_SUFFIX);
    struct stat s;
    if (!statOf(f, s)) return fail("stat", path, errno);
    if (S_ISDIR(s.st_mode)) return fail("edit", path, EISDIR);
    // pass 1: count (overlapping ones too); nothing is written unless there is exactly one
    File in;
    if (openFile(f, O_RDONLY, in) < 0) return fail("open", path, errno);
    int found = 0;
    size_t k = 0;
    for (;;) {
        int n = (int)::read(in.fd, io, sizeof io);
        if (n < 0) {
            int e = errno;
            closeFile(in);
            return fail("read", path, e);
        }
        if (n == 0) break;
        for (int i = 0; i < n; ++i) {
            k = advance(p, m, k, io[i]);
            if (k == m) found++;
        }
    }
    closeFile(in);
    if (found != 1) {
        r.err = found ? fs::Err::NotUnique : fs::Err::NotFoundText;
        if (found) snprintf(r.why, sizeof r.why, "the old text is in the file %d times; give more of it so it is unique", found);
        else snprintf(r.why, sizeof r.why, "the old text is not in the file (it must match exactly)");
        return r;
    }
    // pass 2: copy with the one match replaced, into the temp file
    if (openFile(f, O_RDONLY, in) < 0) return fail("open", path, errno);
    File o;
    if (openFile(fn, O_WRONLY | O_CREAT | O_TRUNC, o) < 0) {
        int e = errno;
        closeFile(in);
        return fail("create", path, e);
    }
    obn = 0;
    k = 0;
    int newlines = 0, line = 0;
    uint32_t total = 0;
    bool ok = true;
    auto emit = [&](const char *s, size_t n) {
        for (size_t i = 0; i < n; ++i) newlines += s[i] == '\n';
        total += (uint32_t)n;
        ok = ok && out(o.fd, s, n);
    };
    for (;;) {
        int n = (int)::read(in.fd, io, sizeof io);
        if (n <= 0) {
            ok = ok && n == 0;
            break;
        }
        for (int i = 0; i < n && ok; ++i) {
            char c = io[i];
            size_t nk = advance(p, m, k, c);
            // pending was p[0..k) + c; it keeps its last nk bytes, the rest is settled
            size_t settle = k + 1 - nk;
            if (settle <= k) emit(p, settle);
            else {
                emit(p, k);
                emit(&c, 1);
            }
            if (nk == m) {
                line = newlines + 1;
                emit(nt, nn);
                k = 0;
            } else
                k = nk;
        }
    }
    emit(p, k);
    ok = ok && flushOut(o.fd) && ::fsync(o.fd) == 0;
    int e = errno;
    closeFile(in);
    closeFile(o);
    if (!ok) {
        ::unlink(fn);
        return fail("edit", path, e);
    }
    fs::Result c = commit(path, f, fn, true, 0);
    if (!c.ok()) return c;
    r.line = line;
    r.bytes = total;
    return r;
}

fs::Result list(const char *path, fs::Sink &sink) {
    dropKeptIf(path);
    fs::Result r;
    if (!usable(r)) return r;
    char f[FULL];
    full(path, f);
    DIR *d = ::opendir(f);
    if (!d) return fail("list", path, errno);
    int count = 0;
    while (struct dirent *e = ::readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        // a name of up to 255 bytes (FAT's longest) whole, its path and its line (D125 A20: cut at
        // 160, the stat of the cut path failed and the entry read as size 0, its "/" gone)
        char p[FULL + 256], line[256 + 24];
        snprintf(p, sizeof p, "%s/%s", f, e->d_name);
        struct stat s;
        bool dir = e->d_type == DT_DIR;
        long size = 0;
        if (statOf(p, s)) {
            dir = S_ISDIR(s.st_mode);
            size = (long)s.st_size;
        }
        int n = dir ? snprintf(line, sizeof line, "%s/", e->d_name) : snprintf(line, sizeof line, "%s %ld", e->d_name, size);
        if (n >= (int)sizeof line) n = (int)sizeof line - 1;   // FAT: never (255 bytes at most)
        sink.put(line, (size_t)n, true);
        count++;
    }
    ::closedir(d);
    r.line = count;
    return r;
}

fs::Result remove(const char *path) {
    dropKept();
    fs::Result r;
    if (!usable(r)) return r;
    char f[FULL];
    full(path, f);
    struct stat s;
    if (!statOf(f, s)) return fail("stat", path, errno);
    if (S_ISDIR(s.st_mode)) {
        // FATFS answers rmdir of a non-empty directory with EACCES, which would read as a sick card
        // (set aside until reboot): look first
        DIR *d = ::opendir(f);
        if (!d) return fail("list", path, errno);
        bool empty = true;
        while (struct dirent *e = ::readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
                empty = false;
                break;
            }
        ::closedir(d);
        if (!empty) return fail("remove", path, ENOTEMPTY);
    }
    if ((S_ISDIR(s.st_mode) ? ::rmdir(f) : ::unlink(f)) != 0) return fail("remove", path, errno);
    return r;
}

fs::Result keep(const char *path, const char *dir, const char *flat, bool move, int perName, int total, char *kept, int cap) {
    dropKept();
    fs::Result r;
    kept[0] = 0;
    if (!usable(r)) return r;
    struct Work {   // on the heap: the storage task's stack is FatFS's
        char f[FULL], d[FULL], t[FULL], buf[512];
        int seq[64];
        char name[64][72];
    } *w = static_cast<Work *>(malloc(sizeof(Work)));
    if (!w) {
        r.err = fs::Err::Busy;
        snprintf(r.why, sizeof r.why, "no memory to keep %s", path);
        return r;
    }
    full(path, w->f);
    full(dir, w->d);
    struct stat s;
    if (!statOf(w->f, s) || S_ISDIR(s.st_mode)) {   // nothing to keep
        free(w);
        return r;
    }
    ::mkdir(w->d, 0777);   // there already: fine
    int n = 0, top = 0;
    if (DIR *dp = ::opendir(w->d)) {
        while (struct dirent *e = ::readdir(dp)) {
            int q = 0, at = 0;
            if (n < 64 && sscanf(e->d_name, "%d-%n", &q, &at) == 1 && at > 0 && strlen(e->d_name) < sizeof w->name[0]) {
                w->seq[n] = q;
                snprintf(w->name[n++], sizeof w->name[0], "%s", e->d_name);
                if (q > top) top = q;
            }
        }
        ::closedir(dp);
    }
    // room: the oldest of this name past perName - 1, then the oldest of all past total - 1
    for (int pass = 0; pass < 2; ++pass)
        for (;;) {
            int count = 0, oldest = -1;
            for (int i = 0; i < n; ++i) {
                if (w->seq[i] < 0) continue;
                if (pass == 0 && strcmp(strchr(w->name[i], '-') + 1, flat)) continue;
                count++;
                if (oldest < 0 || w->seq[i] < w->seq[oldest]) oldest = i;
            }
            if (count < (pass == 0 ? perName : total) || oldest < 0) break;
            snprintf(w->t, FULL, "%s/%s", w->d, w->name[oldest]);
            ::unlink(w->t);
            w->seq[oldest] = -1;
        }
    snprintf(w->t, FULL, "%s/%04d-%s", w->d, top + 1, flat);
    bool done;
    if (move) done = ::rename(w->f, w->t) == 0;
    else {
        File in, out;
        done = openFile(w->f, O_RDONLY, in) >= 0;
        if (done && openFile(w->t, O_WRONLY | O_CREAT | O_TRUNC, out) < 0) closeFile(in), done = false;
        if (done) {
            for (;;) {
                int k = (int)::read(in.fd, w->buf, sizeof w->buf);
                if (k <= 0) {
                    done = k == 0;
                    break;
                }
                if (::write(out.fd, w->buf, k) != k) {
                    done = false;
                    break;
                }
            }
            done = done && ::fsync(out.fd) == 0;
            closeFile(in), closeFile(out);
            if (!done) ::unlink(w->t);
        }
    }
    if (done) snprintf(kept, cap, "%s/%04d-%s", dir, top + 1, flat);
    else {
        r.err = fs::Err::IO;
        snprintf(r.why, sizeof r.why, "%s not kept in the trash (errno %d)", path, errno);
    }
    free(w);
    return r;
}

fs::Result rename(const char *from, const char *to) {
    dropKept();
    fs::Result r;
    if (!usable(r)) return r;
    char f[FULL], t[FULL];
    full(from, f);
    full(to, t);
    if (::rename(f, t) != 0) return fail("rename", from, errno);
    return r;
}

fs::Result append(const char *path, const char *s, size_t n, uint32_t cap) {
    fs::Result r;
    if (!usable(r)) return r;
    char f[FULL], f1[FULL];
    full(path, f);
    full(path, f1, ".1");
    if (kept.fd >= 0 && !strcmp(keptPath, f) && cap == 0xFFFFFFFFu) {   // the same file again: no open
        bool ok = ::write(kept.fd, s, n) == (int)n && ::fsync(kept.fd) == 0;
        int e = errno;
        if (!ok) dropKept();
        return ok ? r : fail("append", path, e);
    }
    if (cap == 0xFFFFFFFFu) dropKept();   // another file to keep open instead
    else dropKeptIf(path);               // a log line beside it
    struct stat st0;
    if (cap != 0xFFFFFFFFu && statOf(f, st0) && (uint32_t)st0.st_size + n > cap) {
        ::unlink(f1);
        if (::rename(f, f1) != 0) return fail("rotate", path, errno);
    }
    if (!parents(path)) return fail("mkdir", path, errno);
    File fd;
    if (openFile(f, O_WRONLY | O_CREAT | O_APPEND, fd) < 0) return fail("open", path, errno);
    bool ok = ::write(fd.fd, s, n) == (int)n;
    int e = errno;
    // without a cap (a recording's pieces) it stays open for the next append; capped files (logs) rotate
    if (ok && cap == 0xFFFFFFFFu && ::fsync(fd.fd) == 0 && strlen(f) < sizeof keptPath) {
        kept = fd;
        snprintf(keptPath, sizeof keptPath, "%s", f);
        return r;
    }
    closeFile(fd);
    if (!ok) return fail("append", path, e);
    return r;
}

int readSmall(const char *path, char *outBuf, int cap) {
    dropKeptIf(path);
    fs::Result r;
    if (!usable(r) || cap < 1) return -1;
    char f[FULL];
    full(path, f);
    File fd;
    if (openFile(f, O_RDONLY, fd) < 0) return -1;
    int n = 0;
    for (;;) {
        int k = (int)::read(fd.fd, outBuf + n, cap - 1 - n);
        if (k <= 0) break;
        n += k;
        if (n == cap - 1) {
            char extra;
            if (::read(fd.fd, &extra, 1) == 1) n = -1;   // bigger than cap: refuse rather than cut
            break;
        }
    }
    closeFile(fd);
    if (n < 0) return -1;
    outBuf[n] = 0;
    return n;
}

// ---- boot cleanup

namespace {

char walk[FULL];   // the directory being cleaned (full path), grown and cut back in place

bool endsWith(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcmp(s + a - b, suf);
}

void note(const char *what, const char *fullPath) {
    char name[64];
    shown(fullPath + strlen(hal::cardRoot()), name, sizeof name);
    logs::put(logs::OUT, "cleanup: %s %s", what, name);
}

// one leftover: X.fy-new or X.fy-old, full path; the order of the safe write tells what to do
void settle(const char *left) {
    char target[FULL], other[FULL];
    bool isNew = endsWith(left, TEMP_SUFFIX);
    size_t n = strlen(left) - strlen(isNew ? TEMP_SUFFIX : OLD_SUFFIX);
    snprintf(target, sizeof target, "%.*s", (int)n, left);
    snprintf(other, sizeof other, "%s%s", target, isNew ? OLD_SUFFIX : TEMP_SUFFIX);
    struct stat s;
    bool hasTarget = statOf(target, s), hasOther = statOf(other, s);
    if (hasTarget) {   // the write finished or never started: the leftover is surplus
        ::unlink(left);
        note("removed", left);
    } else if (isNew && hasOther) {   // cut between the renames: the new file is complete
        ::rename(left, target);
        note("completed", target);
    } else if (!isNew) {   // the old file was moved aside and nothing replaced it
        ::rename(left, target);
        note("restored", target);
    } else {   // an unfinished new file
        ::unlink(left);
        note("removed", left);
    }
}

void cleanDir(int depth) {
    // leftovers (collected, then settled with the directory closed): every X.fy-new of the directory
    // before any X.fy-old, since settling an X.fy-old first would restore the old file over a complete
    // new one. One read of the directory when there are none (D54: it was two, ~0.2 s each for a
    // folder of 129 long names). They are collected in the read window (free during the boot).
    constexpr int SLOT = sizeof io / 4;
    static_assert(SLOT >= PATH_FULL_MAX, "a leftover's full path must fit a slot");
    char (*found)[SLOT] = reinterpret_cast<char (*)[SLOT]>(io);
    for (int round = 0; round < 128; ++round) {
        int nf = 0;
        bool more = false, news = false;
        size_t len0 = strlen(walk);
        DIR *d = ::opendir(walk);
        if (!d) return;
        while (struct dirent *e = ::readdir(d)) {
            bool isNew = endsWith(e->d_name, TEMP_SUFFIX);
            if (!isNew && !endsWith(e->d_name, OLD_SUFFIX)) continue;
            if (len0 + 1 + strlen(e->d_name) >= (size_t)SLOT) continue;   // not one of ours: too long
            if (!isNew && news) continue;   // the olds wait for a round without news
            if (isNew && !news) nf = 0, more = false, news = true;   // olds collected so far: dropped
            if (nf == 4) {
                more = true;
                if (news) break;
                continue;
            }
            snprintf(found[nf++], SLOT, "%s/%s", walk, e->d_name);
        }
        ::closedir(d);
        for (int i = 0; i < nf; ++i) settle(found[i]);
        if (!news && !more) break;   // nothing new left, every old settled
    }
    if (depth >= 6) return;
    DIR *d = ::opendir(walk);
    if (!d) return;
    size_t len = strlen(walk);
    while (struct dirent *e = ::readdir(d)) {
        if (e->d_type != DT_DIR || !strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (len + 1 + strlen(e->d_name) >= sizeof walk) continue;
        snprintf(walk + len, sizeof walk - len, "/%s", e->d_name);
        cleanDir(depth + 1);
        walk[len] = 0;
        tasks::storageService();   // a recording's writes between two folders (the read window is free here)
    }
    ::closedir(d);
}

}  // namespace

void cleanup() {
    dropKept();
    fs::Result r;
    if (!usable(r)) return;
    // only where the notebook writes (D54): a card that held FeiyuOS had its carts, assets and saves
    // beside ours under /feiyu (before D55), and walking them made the boot's first storage job last 5 to 11 s
    static const char *const MINE[] = {"/agent", "/saves/nb", "/config", "/secrets", "/tmp"};
    for (const char *m : MINE) {
        snprintf(walk, sizeof walk, "%s%s%s", hal::cardRoot(), ROOT, m);
        cleanDir(0);
        tasks::storageService();
    }
}

}  // namespace fy::card
