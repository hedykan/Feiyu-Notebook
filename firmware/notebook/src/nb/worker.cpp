#include "worker.h"

#include <stdio.h>
#include <string.h>

#include <atomic>
#include <new>

#include "../core/ui/i18n.h"
#include "../core/app/app.h"
#include "../core/clock/clock.h"
#include "../core/console/console.h"
#include "../core/hal/hal.h"
#include "../core/mem/mem.h"
#include "../core/net/net.h"
#include "../core/task/tasks.h"
#include "book.h"
#include "helper.h"
#include "inbox.h"
#include "rec.h"
#include "talk.h"

namespace fy::nb::worker {

namespace {

// ---- the work region (mem::WORK), taken from the heap while an entry is organised (D59), and the
// reading text (mem::READ), carved at boot (docs/11)
// Requests are sent as they are put together (helper.cpp), so none is held here. The words of the
// entry being organised are read while its request is sent; the model's reply then lands over them
// (the items point into it until they are written). A piece's reply lands there too.
constexpr int TEXT = 12 * 1024;       // the words, then the reply
constexpr int WORDS = 6 * 1024;       // the words of the entry being organised (about 5 minutes said)
constexpr int SCRATCH = book::SCRATCH;   // the notebook's (recents, the log, a note); an error reply; a piece's audio
constexpr int READER = (int)mem::READ_BYTES;
static_assert(WORDS <= TEXT, "the words fit where the reply lands");
// four pieces taken from the heap one by one, the largest first (D59): the heap, with Wi-Fi up, has
// room for them but seldom 27 KB in one piece
struct Block {
    char *text;
    char *scratch;
    Recent *rec;
    Items *items;
};
constexpr uint32_t WORK_NEED = TEXT + SCRATCH + sizeof(Recent) * MAX_RECENT + sizeof(Items);
static_assert(WORK_NEED <= mem::WORK_BYTES, "the inbox work fits its budget");
Block work{};
Block *blk = nullptr;
char *reader = nullptr;
bool ready = false;   // begun: the reading text is there and the inbox counted

// the work region held while a job uses it (the feiyu task only: a round, nb note, a search; nb note
// and a search run inside her turn, so they nest)
int depth = 0;
void freeWork() {
    void *p[] = {work.text, work.scratch, work.rec, work.items};
    for (void *q : p)
        if (q) hal::freeRegion(q);
    work = Block{};
}
bool hold() {
    if (depth++) return true;
    work.text = static_cast<char *>(hal::allocRegion(TEXT));
    work.scratch = static_cast<char *>(hal::allocRegion(SCRATCH));
    work.rec = static_cast<Recent *>(hal::allocRegion(sizeof(Recent) * MAX_RECENT));
    void *it = hal::allocRegion(sizeof(Items));
    work.items = it ? new (it) Items() : nullptr;
    if (!work.text || !work.scratch || !work.rec || !work.items) return freeWork(), depth = 0, false;
    blk = &work;
    mem::report(mem::WORK, WORK_NEED);
    return true;
}
void release() {
    if (--depth) return;
    blk = nullptr;
    freeWork();
    mem::report(mem::WORK, 0);
}
struct Hold {
    bool ok = hold();
    ~Hold() {
        if (ok) release();
    }
};

std::atomic<bool> queued{false}, running{false}, waiting{false};
uint32_t lastTry = 0;
char act[64] = "";
std::atomic<uint8_t> ph{0};   // Phase
Said lastSaid;
bool firstRound = true;

void setAct(Phase p, const char *f, int a = 0, int b = 0, int c = 0) {
    ph = (uint8_t)p;
    snprintf(act, sizeof act, f, a, b, c);
    changed();
}

void line(const char *f, int seq, const char *s) {
    char l[240];
    snprintf(l, sizeof l, f, seq, s);
    consoleWrite(l);
}

bool online(char *why, int cap) { return helper::scripted() || net::up(20000, why, cap); }

// "2026-12-08（周二）": the day the words were said (relative dates count from it)
void today(uint32_t at, char *out, int cap) {
    static const char *const W[] = {"日", "一", "二", "三", "四", "五", "六"};
    clock::Local L = clock::local(at);
    snprintf(out, cap, "%04d-%02d-%02d（周%s）", L.y, L.mo, L.d, W[(L.wday + 6) % 7]);
}

enum Step { NEXT, STOP, HERS };   // STOP: no network or no time yet: the round ends, tried again later; HERS: with 肥鱼 (wait for her)

Step recognise(inbox::Entry &e) {
    char why[120] = "", p[48];
    for (int k = 0; k < e.segs; ++k) {
        fs::Result r;
        inbox::segPath(e.seq, k, "txt", p, sizeof p);
        if (fs::size(sysId(), p, r) >= 0) continue;
        if (!online(why, sizeof why)) return setAct(Phase::Net, tr("等网络", "Waiting for Wi-Fi")), STOP;
        setAct(Phase::Hear, tr("转写 #%d 第 %d/%d 段", "Hearing #%d part %d/%d"), e.seq, k + 1, e.segs);
        char pcm[48];
        inbox::segPath(e.seq, k, "pcm", pcm, sizeof pcm);
        helper::Work w{blk->scratch, SCRATCH, blk->text, TEXT};
        const char *out;
        int len;
        helper::Got g = helper::transcribe(pcm, w, out, len, why, sizeof why);
        if (g == helper::FAILED) {
            snprintf(e.err, sizeof e.err, "%s", why);
            inbox::save(e);
            line("NB asr failed seq=%d %s", e.seq, why);
            return STOP;
        }
        if (!fs::write(sysId(), p, out, (size_t)len).ok()) return snprintf(e.err, sizeof e.err, "could not write %s", p), inbox::save(e), STOP;
        line("NB asr seq=%d %s", e.seq, len ? out : "(silent)");
    }
    return NEXT;
}

// the pieces' words joined into the entry's words file (once)
bool join(inbox::Entry &e, char *why, int cap, bool &silent) {
    char p[48];
    silent = false;
    inbox::path(e.seq, "text", p, sizeof p);
    fs::Result r;
    if (fs::size(sysId(), p, r) >= 0) return true;
    int n = 0;
    for (int k = 0; k < e.segs; ++k) {
        char sp[48];
        int got;
        inbox::segPath(e.seq, k, "txt", sp, sizeof sp);
        if (!inbox::readAll(sp, blk->text + n, WORDS - n, got)) return snprintf(why, cap, "the words are over %d bytes", WORDS - 1), false;
        n += got;
    }
    if (!n) return silent = true, true;
    return fs::write(sysId(), p, blk->text, (size_t)n).ok() || (snprintf(why, cap, "could not write %s", p), false);
}

bool words(const inbox::Entry &e, char *why, int cap) {
    char p[48];
    int n;
    inbox::path(e.seq, "text", p, sizeof p);
    if (inbox::readAll(p, blk->text, WORDS, n)) return true;
    return snprintf(why, cap, "the words are missing or over %d bytes", WORDS - 1), false;
}

Step logIt(inbox::Entry &e);

Step toLog(inbox::Entry &e) {
    char why[120] = "";
    bool silent;
    if (e.src == 'v') {
        if (recognise(e) == STOP) return STOP;
        if (!join(e, why, sizeof why, silent)) return snprintf(e.err, sizeof e.err, "%s", why), inbox::save(e), STOP;
        if (silent) {
            e.state = inbox::FAIL;
            snprintf(e.err, sizeof e.err, "%s", tr("没听清，没有记下任何话", "Heard nothing, nothing taken down"));
            inbox::save(e);
            line("NB failed seq=%d %s", e.seq, e.err);
            say(tr("没听清，再说一次", "Didn't catch that, say it again"), true);
            return NEXT;
        }
    }
    if (e.src == 'v' && e.state == inbox::ASR) {   // she decides what it is (D23): a note, or words to her
        if (!words(e, why, sizeof why)) return snprintf(e.err, sizeof e.err, "%s", why), inbox::save(e), STOP;
        e.state = inbox::GIVE;
        inbox::save(e);
        changed();
        if (talk::hand(e, blk->text)) {
            line("NB given seq=%d %s", e.seq, "to 肥鱼");
            return HERS;
        }
    }
    return logIt(e);
}

// the words into the day's log (once), then on to organising
Step logIt(inbox::Entry &e) {
    char why[120] = "";
    if (!e.logged) {
        if (!e.at) {   // said before the clock was known, on an earlier boot: the time it is logged
            if (!clock::now() && !helper::scripted() && !helper::syncClock(why, sizeof why)) return setAct(Phase::Net, tr("等时间（联网后继续）", "Waiting for the time (Wi-Fi)")), STOP;
            if (!clock::now()) return setAct(Phase::Net, tr("等时间（联网后继续）", "Waiting for the time (Wi-Fi)")), STOP;
            e.at = clock::now();
        }
        if (!words(e, why, sizeof why)) return snprintf(e.err, sizeof e.err, "%s", why), inbox::save(e), STOP;
        if (!book::logWords(e, blk->text, e.at, blk->scratch, why, sizeof why)) return snprintf(e.err, sizeof e.err, "%s", why), inbox::save(e), STOP;
        e.logged = true;
        line("NB logged seq=%d %s", e.seq, e.block);
    }
    e.state = inbox::ORG, e.err[0] = 0;
    inbox::save(e);
    changed();
    return NEXT;
}

Step organise(inbox::Entry &e) {
    char why[120] = "";
    if (!online(why, sizeof why)) return setAct(Phase::Net, tr("等网络", "Waiting for Wi-Fi")), STOP;
    setAct(Phase::Organise, tr("整理 #%d", "Organising #%d"), e.seq);
    if (!words(e, why, sizeof why)) return snprintf(e.err, sizeof e.err, "%s", why), inbox::save(e), STOP;
    book::rollback(e.seq);   // what a cut attempt left
    Cats cats;
    book::ensure();
    book::cats(cats);
    int nrec = book::recents(blk->rec, MAX_RECENT, blk->scratch);
    char day[40];
    today(e.at, day, sizeof day);
    helper::Work w{blk->scratch, SCRATCH, blk->text, TEXT};
    bool ok = helper::organize(blk->text, day, cats, blk->rec, nrec, w, *blk->items, why, sizeof why) == helper::OK;
    if (ok) ok = book::apply(e, *blk->items, blk->rec, nrec, blk->scratch, why, sizeof why);
    if (!ok) {
        snprintf(e.err, sizeof e.err, "%s", why);
        if (++e.tries >= 3) e.state = inbox::FAIL;
        inbox::save(e);
        line(e.state == inbox::FAIL ? "NB failed seq=%d %s" : "NB retry seq=%d %s", e.seq, why);
        if (e.state == inbox::FAIL) say(tr("整理失败了，原文在日志里", "Could not organise it; the words are in the log"), true);
        return NEXT;
    }
    e.state = inbox::DONE, e.err[0] = 0;
    inbox::save(e);
    line("NB organized seq=%d %s", e.seq, e.said);
    say(e.said, false);
    return NEXT;
}

void round(const char *) {
    queued = false;
    running = true;
    talk::record();   // what she did with the last entry handed to her (D39)
    bool wait = false;
    if (firstRound) {
        int top;
        if (inbox::list(&top, 1, true)) inbox::floorSeq(top);
    }
    int seqs[64];
    int n = inbox::list(seqs, 64, false);
    Hold h;
    if (n && !h.ok) {   // no room in the heap now: the entries wait, tried again in 20 s (D59)
        setAct(Phase::Net, tr("等内存", "Waiting for memory"));
        waiting = true;
        running = false;
        changed();
        return;
    }
    if (!h.ok) n = 0;
    // Heard first (docs/11 §3.2): every recording waiting goes to the recogniser before any entry goes
    // on to the model, so a round changes host once instead of twice an entry (each change: a new TLS
    // handshake). Where it stopped (no network, a failure), that entry and the ones after it wait.
    int unheard = n;   // the first entry (index) not heard
    for (int i = 0; i < n; ++i) {
        inbox::Entry e;
        if (!inbox::load(seqs[i], e) || e.state != inbox::ASR || e.src != 'v') continue;
        if (recognise(e) == STOP) {
            unheard = i;
            break;
        }
    }
    for (int i = 0; i < n && !wait; ++i) {
        inbox::Entry e;
        if (!inbox::load(seqs[i], e)) continue;
        if (e.state == inbox::REC) {
            if (!firstRound || rec::recording()) continue;   // being recorded now
            // cut short by a reset: the pieces there are the recording
            char p[48];
            fs::Result r;
            e.segs = 0;
            for (int k = 0; k < inbox::MAX_SEGS; ++k)
                if (inbox::segPath(e.seq, k, "pcm", p, sizeof p), fs::size(sysId(), p, r) > 0) e.segs = k + 1;
            if (!e.segs) {
                inbox::remove(e.seq);
                continue;
            }
            e.state = inbox::ASR;
            inbox::save(e);
        }
        if (!e.at && e.boot == inbox::bootNo() && clock::now()) e.at = clock::now() - (hal::ms() - e.up) / 1000;
        Step st = NEXT;
        if (e.state == inbox::ASR) st = e.src == 'v' && i >= unheard ? STOP : toLog(e);
        else if (e.state == inbox::GIVE) st = talk::over(e.seq) ? logIt(e) : HERS;   // she left it undecided: noted
        if (st == NEXT && e.state == inbox::ORG) st = organise(e);
        if (st == STOP) wait = true;
        if (st == HERS) break;   // in order: what comes after waits for her (her end kicks a round)
    }
    firstRound = false;
    waiting = wait;
    if (!wait) act[0] = 0, ph = 0;
    running = false;
    changed();
}

}  // namespace

// what she does with an entry (nb note / drop / retry), on the feiyu task, between rounds
bool note(int seq, char *msg, int cap) {
    inbox::Entry e;
    Hold h;
    if (!h.ok) return snprintf(msg, cap, "%s", tr("内存不够，稍后再试", "No memory now; try again later")), false;
    if (!inbox::load(seq, e)) return snprintf(msg, cap, "没有条目 %d", seq), false;
    if (e.state == inbox::DONE) return snprintf(msg, cap, "已经记过：%s", e.said), true;
    if (e.state == inbox::REC || (e.state == inbox::ASR && e.src == 'v')) return snprintf(msg, cap, "条目 %d 还没转写完", seq), false;
    if (e.state == inbox::FAIL) e.state = inbox::ORG, e.tries = 0;
    Step st = e.state == inbox::ORG ? NEXT : logIt(e);
    if (st == NEXT) st = organise(e);
    inbox::load(seq, e);
    if (e.state == inbox::DONE) return snprintf(msg, cap, "%s", e.said), true;
    return snprintf(msg, cap, "没记成（%s），原文%s，后台会再试", e.err[0] ? e.err : "等网络", e.logged ? "已在日志里" : "还在收件箱"), false;
}

bool drop(int seq, char *msg, int cap) {
    inbox::Entry e;
    if (!inbox::load(seq, e)) return snprintf(msg, cap, "没有条目 %d", seq), false;
    if (e.state != inbox::GIVE) return snprintf(msg, cap, "条目 %d 不是交给你的那条（%s）", seq, inbox::stateName(e.state)), false;
    e.state = inbox::DONE;
    e.her = true, e.said[0] = 0;   // the lists show the words; what she does goes to <seq>.her (D39)
    inbox::save(e);
    changed();
    return snprintf(msg, cap, "OK"), true;
}

bool retry(int seq, char *msg, int cap) {
    inbox::Entry e;
    if (!inbox::load(seq, e)) return snprintf(msg, cap, "没有条目 %d", seq), false;
    if (e.state != inbox::FAIL) return snprintf(msg, cap, "条目 %d 没有失败（%s）", seq, inbox::stateName(e.state)), false;
    e.state = e.logged ? inbox::ORG : inbox::ASR, e.tries = 0, e.err[0] = 0;
    inbox::save(e);
    kick();
    return snprintf(msg, cap, "OK，后台会重新整理"), true;
}

// notes whose title, category or start hold any of the words (the latest MAX_RECENT), one a line
int find(const char *q, char *out, int cap) {
    Hold h;
    if (!h.ok) return 0;
    int nrec = book::recents(blk->rec, MAX_RECENT, blk->scratch), n = 0, hits = 0;
    out[0] = 0;
    for (int i = 0; i < nrec && hits < 10; ++i) {
        const Recent &r = blk->rec[i];
        bool hit = false;
        char w[64];
        for (const char *p = q; *p && !hit;) {   // each word of q
            while (*p == ' ') p++;
            int k = 0;
            while (p[k] && p[k] != ' ' && k < (int)sizeof w - 1) w[k] = p[k], k++;
            w[k] = 0, p += k;
            hit = k && (strstr(r.title, w) || strstr(r.cat, w) || strstr(r.head, w));
        }
        if (!hit) continue;
        n += snprintf(out + n, cap - n, "笔记/%s/%s.md｜%s\n", r.cat, r.title, r.head);
        if (n >= cap) break;
        hits++;
    }
    return hits;
}

void begin() {
    reader = static_cast<char *>(mem::block(mem::READ));
    if (!reader) {
        consoleWrite("ERR nb: no memory for the reading text (mem regions)");
        return;
    }
    ready = true;
    mem::report(mem::READ, READER);
    inbox::countBoot();
    char l[96];
    snprintf(l, sizeof l, "NB ready boot=%u work=%u bytes", (unsigned)inbox::bootNo(), (unsigned)WORK_NEED);
    consoleWrite(l);
    kick();
}

void kick() {
    if (!ready) return;
    bool expected = false;
    if (!queued.compare_exchange_strong(expected, true)) return;
    if (!tasks::feiyu(round, "")) queued = false;
}

void tick(uint32_t now) {
    if (waiting && !queued && !running && now - lastTry > 20000) {
        lastTry = now;
        kick();
    }
}

bool busy() { return queued || running; }
const char *activity() { return act; }
Phase phase() { return (Phase)ph.load(); }
// D48: a round waiting for the network said "等网络" again every 13-28 s; counted as an inbox change, it
// sent the home page to list the inbox and scan the todos again each time (2.5 s of the card), and a
// recording started then stood at 0.0 s
uint32_t changes() { return inbox::version(); }
void changed() {
    Event ev;
    ev.type = Ev::Redraw;
    app().bus.post(ev);
}
const Said &said() { return lastSaid; }
void say(const char *text, bool bad) {
    snprintf(lastSaid.text, sizeof lastSaid.text, "%s", text);
    lastSaid.bad = bad;
    lastSaid.at = hal::ms() | 1;
    changed();
}
char *readerBuf(int &cap) {
    cap = READER;
    return reader;
}

}  // namespace fy::nb::worker
