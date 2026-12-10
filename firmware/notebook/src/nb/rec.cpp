#include "rec.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../core/ui/i18n.h"
#include "../core/clock/clock.h"
#include "../core/console/console.h"
#include "../core/hal/hal.h"
#include "../core/hal/os.h"
#include "../core/mem/mem.h"
#include "../core/task/tasks.h"
#include "inbox.h"
#include "worker.h"

namespace fy::nb::rec {

namespace {

constexpr uint32_t RATE = 16000;
constexpr int HALF = 2048;     // samples in each half: 128 ms, 4 KB
constexpr int WARMUP = 1024;   // the codec settles: the first 64 ms are dropped
constexpr int FADE = 64;       // the first samples kept fade in (no click)

int16_t *buf = nullptr;        // 2 x HALF, from the voice block (the agent's, unused here), taken once
os::Signal go;
std::atomic<bool> busy{false}, held{false}, isLive{false};
std::atomic<uint32_t> recMs{0}, perPiece{120000};
std::atomic<int> lvl{0}, pieceNo{0};
std::atomic<uint32_t> downAt{0}, upAt{0};   // the talk key: a tap is told by the clock (the first half is 128 ms of samples, more on the desktop)
char noteText[64] = "";
std::atomic<uint32_t> noteMs{0};

void setNote(const char *s) {
    snprintf(noteText, sizeof noteText, "%s", s);
    noteMs = hal::ms() | 1;
}

constexpr int16_t MARK = 0x7FF7;   // a sample the microphone's warm-up all but never leaves
bool heard(const volatile int16_t *last, uint32_t ms) {
    uint32_t t0 = hal::ms();
    while ((last[0] == MARK && last[-1] == MARK) || hal::micBusy())
        if (hal::ms() - t0 > ms) return false;
        else os::sleepMs(2);
    return true;
}

// D48: now and then (the first recording after a boot, every time on 12-10) the microphone's I2S gives
// nothing at all: its task reads, each read times out after 100 ms, and a buffer takes minutes; its end
// waits for that. Begun again it answers. So two samples are asked for first: back at once when it
// answers, in at most ~400 ms when it does not, the task then idle and its end quick
constexpr int MIC_TRIES = 3, PROBE = 2;
bool answers() {
    buf[0] = buf[1] = MARK;
    if (!hal::micQueue(buf, PROBE)) return false;
    if (heard(buf + PROBE - 1, 300)) return true;
    uint32_t t0 = hal::ms();
    while (hal::micBusy() && hal::ms() - t0 < 1500) os::sleepMs(5);   // the probe ends (timed-out reads)
    return false;
}

bool waitFilled(int below, uint32_t ms) {
    uint32_t t0 = hal::ms();
    while (hal::micBusy() >= below)
        if (hal::ms() - t0 > ms) return false;
        else os::sleepMs(2);
    return true;
}

void say(const char *f, int a, int b, uint32_t c) {
    char l[96];
    snprintf(l, sizeof l, f, a, b, (unsigned)c);
    consoleWrite(l);
}

// the recording task: one recording per start()
void run(void *) {
    tasks::storageFirst();   // its card writes go ahead of the pages' (D48)
    for (;;) {
        go.take(os::FOREVER);
        inbox::Entry e;
        e.seq = inbox::newSeq();
        e.src = 'v', e.state = inbox::REC;
        e.at = clock::now(), e.up = hal::ms(), e.boot = inbox::bootNo();
        bool ok = inbox::save(e);
        char p[48], why[96] = "";
        if (!ok) snprintf(why, sizeof why, "could not write the inbox entry");
        int tries = 0;
        bool on = false;
        while (ok && !on && tries < MIC_TRIES) {   // begun again when it does not answer (D48)
            ++tries;
            if (!hal::micBegin(RATE)) ok = false, snprintf(why, sizeof why, "the microphone did not start");
            else if (!(on = answers())) hal::micEnd();
        }
        if (ok && !on) ok = false, snprintf(why, sizeof why, "the microphone gave nothing (%d tries)", tries);
        if (tries > 1) say("NB rec mic tries=%d answered=%d ms=%u", tries, (int)on, 0);
        // the microphone's task has taken the warm-up when its last two samples are no longer the mark; until it
        // runs, its "busy" says 0 (D48: on 12-10 it never did, and the next queue waited forever)
        for (int i = 0; i < WARMUP; ++i) buf[i] = MARK;
        if (ok && (!hal::micQueue(buf, WARMUP) || !heard(buf + WARMUP - 1, 1000))) ok = false, snprintf(why, sizeof why, "the microphone gave nothing");
        if (ok) isLive = true;
        int16_t *half[2] = {buf, buf + HALF};
        if (ok) hal::micQueue(half[0], HALF), hal::micQueue(half[1], HALF);
        say("NB rec start seq=%d piece=%d ms=%u", e.seq, 0, 0);
        uint32_t samples = 0, inPiece = 0, t0 = hal::ms();
        int cur = 0, k = 0;
        bool full = false;
        while (ok) {
            if (!waitFilled(2, 1000)) {
                ok = false, snprintf(why, sizeof why, "the microphone gave nothing for 1 s");
                break;
            }
            int16_t *h = half[cur];
            if (!samples)
                for (int i = 0; i < FADE; ++i) h[i] = (int16_t)((int32_t)h[i] * i / FADE);
            int pk = 0;
            for (int i = 0; i < HALF; ++i) pk = abs(h[i]) > pk ? abs(h[i]) : pk;
            lvl = pk < 400 ? 0 : (int)fminf(5, log2f(pk / 400.0f) + 1);
            if (inPiece >= perPiece.load() * (RATE / 1000)) {   // the next piece
                if (k + 1 >= inbox::MAX_SEGS) {
                    full = true;
                    break;
                }
                ++k, inPiece = 0, pieceNo = k;
            }
            inbox::segPath(e.seq, k, "pcm", p, sizeof p);
            if (!fs::append(sysId(), p, reinterpret_cast<const char *>(h), HALF * sizeof(int16_t)).ok()) {
                ok = false, snprintf(why, sizeof why, "could not write %s", p);
                break;
            }
            samples += HALF, inPiece += HALF;
            recMs = samples * 1000 / RATE;
            if (!held) break;
            // never ahead of the clock (the desktop's microphone has no pace of its own)
            while (samples * 1000 / RATE > hal::ms() - t0 + 300) os::sleepMs(5);
            hal::micQueue(h, HALF);
            cur ^= 1;
        }
        hal::micEnd();
        lvl = 0, isLive = false;
        e.ms = samples * 1000 / RATE;
        e.segs = samples ? k + 1 : 0;
        if (!ok) {
            say("NB rec failed seq=%d pieces=%d ms=%u", e.seq, e.segs, e.ms);
            consoleWrite(why);
            setNote(tr("录音失败", "Recording failed"));
        }
        if (heldMs() < MIN_MS) {   // a tap: it opens or closes her page (D27), nothing to say about it
            inbox::remove(e.seq);
            say("NB rec dropped seq=%d pieces=%d ms=%u", e.seq, e.segs, e.ms);
        } else {
            e.state = inbox::ASR;
            if (!inbox::save(e)) setNote(tr("录音失败：写不进收件箱", "Recording failed: inbox not written"));
            if (full) setNote(tr("录到 10 分钟上限，后面的没录到", "10 minutes at most: the rest was not recorded"));
            say("NB rec done seq=%d pieces=%d ms=%u", e.seq, e.segs, e.ms);
            worker::kick();
        }
        busy = false;
        worker::changed();
    }
}

}  // namespace

void begin() {
    // from the notebook's own cut of the game block, not VOICE: VOICE is the agent's block, which she
    // resets at every question (a recording made while she works would be written over)
    Arena &ar = mem::arena(mem::GAME);
    buf = static_cast<int16_t *>(ar.alloc(HALF * 2 * sizeof(int16_t)));
    // core 1, away from Wi-Fi and the feiyu task (D48): the microphone's interrupt and task go with it
    if (!buf || os::spawn({"nbrec", run, nullptr, 6 * 1024, 1, 2}) < 0) consoleWrite("ERR nb: no recording task");
}

bool start() {
    bool expected = false;
    if (!buf || !busy.compare_exchange_strong(expected, true)) return false;
    held = true, recMs = 0, pieceNo = 0, noteText[0] = 0;
    downAt = hal::ms(), upAt = 0;
    go.give();
    return true;
}

void setHeld(bool h) {
    if (held && !h && busy && !upAt) upAt = hal::ms() | 1;
    held = h;
}
uint32_t heldMs() { return (upAt ? upAt.load() : hal::ms()) - downAt; }
bool recording() { return busy; }
bool live() { return isLive; }
uint32_t ms() { return recMs; }
int level() { return lvl; }
int piece() { return pieceNo; }
const char *note() { return noteText; }
uint32_t noteAt() { return noteMs; }
void setPieceMs(uint32_t v) { perPiece = v < 1000 ? 1000 : v; }
uint32_t pieceMs() { return perPiece; }

bool typed(const char *text, int &seq, char *why, int cap) {
    inbox::Entry e;
    e.seq = seq = inbox::newSeq();
    e.src = 'k', e.state = inbox::ASR, e.at = clock::now(), e.up = hal::ms(), e.boot = inbox::bootNo();
    char p[48];
    inbox::path(e.seq, "text", p, sizeof p);
    if (!text[0]) return snprintf(why, cap, "没有字"), false;
    if (!fs::write(sysId(), p, text, strlen(text)).ok() || !inbox::save(e)) return inbox::remove(e.seq), snprintf(why, cap, "写不进收件箱"), false;
    say("NB typed seq=%d pieces=%d ms=%u", e.seq, 0, 0);
    worker::kick();
    worker::changed();
    return true;
}

bool inject(const char *files, int &seq, char *why, int cap) {
    inbox::Entry e;
    e.seq = seq = inbox::newSeq();
    e.src = 'v', e.state = inbox::REC, e.at = clock::now(), e.up = hal::ms(), e.boot = inbox::bootNo();
    if (!inbox::save(e)) return snprintf(why, cap, "could not write the inbox entry"), false;
    char chunk[1024], name[96], p[48];
    uint32_t samples = 0, inPiece = 0, limit = perPiece.load() * (RATE / 1000);
    int k = 0;
    for (const char *s = files; *s;) {
        while (*s == ' ') ++s;
        int n = (int)strcspn(s, " ");
        if (!n) break;
        snprintf(name, sizeof name, "%.*s", n, s);
        s += n;
        // a WAV: find its "data" chunk (after "fmt "), check the format
        fs::Result r;
        uint8_t h[12];
        if (fs::readAt(sysId(), name, 0, reinterpret_cast<char *>(h), 12, r) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
            return inbox::remove(e.seq), snprintf(why, cap, "%s: not a WAV file", name), false;
        uint32_t at = 12, dataAt = 0, dataLen = 0;
        while (!dataAt) {
            uint8_t c[8];
            if (fs::readAt(sysId(), name, at, reinterpret_cast<char *>(c), 8, r) != 8) break;
            uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t)c[7] << 24;
            if (!memcmp(c, "fmt ", 4)) {
                uint8_t f[16];
                fs::readAt(sysId(), name, at + 8, reinterpret_cast<char *>(f), 16, r);
                uint32_t rate = f[4] | f[5] << 8 | f[6] << 16 | (uint32_t)f[7] << 24;
                if (f[0] != 1 || f[2] != 1 || rate != RATE || f[14] != 16)
                    return inbox::remove(e.seq), snprintf(why, cap, "%s: not 16 kHz mono 16-bit PCM", name), false;
            } else if (!memcmp(c, "data", 4))
                dataAt = at + 8, dataLen = len;
            at += 8 + len + (len & 1);
        }
        if (!dataAt) return inbox::remove(e.seq), snprintf(why, cap, "%s: no audio", name), false;
        for (uint32_t off = 0; off + 1 < dataLen;) {
            if (inPiece >= limit && k + 1 < inbox::MAX_SEGS) ++k, inPiece = 0;
            uint32_t room = limit > inPiece ? (limit - inPiece) * 2 : sizeof chunk;
            int want = (int)(dataLen - off < sizeof chunk ? dataLen - off : sizeof chunk);
            if ((uint32_t)want > room) want = (int)room;
            want &= ~1;
            int got = fs::readAt(sysId(), name, dataAt + off, chunk, want, r);
            if (got <= 0) return inbox::remove(e.seq), snprintf(why, cap, "%s: read failed", name), false;
            inbox::segPath(e.seq, k, "pcm", p, sizeof p);
            if (!fs::append(sysId(), p, chunk, (size_t)got).ok()) return inbox::remove(e.seq), snprintf(why, cap, "could not write %s", p), false;
            off += (uint32_t)got, samples += (uint32_t)got / 2, inPiece += (uint32_t)got / 2;
        }
    }
    e.segs = samples ? k + 1 : 0;
    e.ms = samples * 1000 / RATE;
    if (!samples) return inbox::remove(e.seq), snprintf(why, cap, "no audio in %s", files), false;
    e.state = inbox::ASR;
    if (!inbox::save(e)) return snprintf(why, cap, "could not write the inbox entry"), false;
    say("NB rec done seq=%d pieces=%d ms=%u", e.seq, e.segs, e.ms);
    worker::kick();
    worker::changed();
    return true;
}

}  // namespace fy::nb::rec
