#include "mem.h"

#include <stdio.h>

#include "../hal/hal.h"
#include "../hal/os.h"

namespace fy::mem {

namespace {

Arena arenas[COUNT];
void *blocks[COUNT];
// an arena region taken back in pieces (D56): every piece, to give them back on the next lend
void *pieces[COUNT][Arena::MAX_POOLS];
bool lentOut[COUNT];
Region regions[COUNT] = {
    {"rec", REC_BYTES, BLOCK, 0, 0},     {"tls", TLS_BYTES, ARENA, 0, 0},       {"turn", TURN_BYTES, ARENA, 0, 0},
    {"work", WORK_BYTES, BLOCK, 0, 0},   {"read", READ_BYTES, BLOCK, 0, 0},     {"net", NET_BYTES, RESERVE, 0, 0},
    {"storage", STORAGE_BYTES, RESERVE, 0, 0},
};
const char *const KIND[] = {"block", "arena", "reserve"};
bool ok = false;
int bootHeap[BOOT_STAGES], bootLargest[BOOT_STAGES];

}  // namespace

void noteBoot(Stage s) {
    bootHeap[s] = hal::freeHeap();
    bootLargest[s] = hal::heapLargest();
}

bool begin() {
    if (ok) return true;
    bool all = true;
    // the biggest first, while the heap is still in one piece
    static const Id order[] = {TLS, REC, READ};
    lentOut[TURN] = lentOut[WORK] = true;   // taken while used (D59)
    for (Id id : order) {
        Region &r = regions[id];
        void *b = hal::allocRegion(r.size);
        if (!b) {
            all = false;
            continue;
        }
        blocks[id] = b;
        pieces[id][0] = b;
        if (r.kind == ARENA) arenas[id].init(b, r.size);
    }
    ok = all;
    return all;
}

bool ready() { return ok; }

Region region(Id id) {
    Region r = regions[id];
    if (r.kind == ARENA && blocks[id]) {
        r.used = arenas[id].used();
        if (arenas[id].peak() > r.peak) r.peak = arenas[id].peak();
    }
    return r;
}

bool take(Id id) { return regions[id].kind == ARENA && (lentOut[id] ? reclaim(id) : blocks[id] != nullptr); }

void give(Id id) {
    if (lentOut[id] || !blocks[id]) return;
    if (arenas[id].peak() > regions[id].peak) regions[id].peak = arenas[id].peak();
    lend(id);
}

void *block(Id id) { return regions[id].kind == BLOCK ? blocks[id] : nullptr; }

Arena &arena(Id id) { return arenas[id]; }

bool lent(Id id) { return lentOut[id]; }

bool lend(Id id) {
    if (regions[id].kind != ARENA || !blocks[id] || lentOut[id] || arenas[id].used()) return false;
    arenas[id] = Arena();
    for (void *&p : pieces[id])
        if (p) hal::freeRegion(p), p = nullptr;
    blocks[id] = nullptr;
    lentOut[id] = true;
    return true;
}

bool reclaim(Id id) {
    if (!lentOut[id]) return true;
    void *got[Arena::MAX_POOLS] = {};
    uint32_t size[Arena::MAX_POOLS] = {}, need = regions[id].size;
    int n = 0;
    while (need && n < Arena::MAX_POOLS) {
        // the first piece at least RECLAIM_FIRST, or the whole of a region smaller than that (D59: the turn)
        const uint32_t least = n ? RECLAIM_PIECE : need < RECLAIM_FIRST ? need : RECLAIM_FIRST;
        int big = hal::heapLargest();
        uint32_t want = need;
        if (big >= 0 && (uint32_t)big < want + 64) want = big > 64 ? ((uint32_t)big - 64) & ~7u : 0;   // the heap's header and the alignment
        if (want < least && want < need) break;
        for (int t = 0; t < 4 && !(got[n] = hal::allocRegion(want)) && want >= 512; ++t) want -= 256;   // a little less
        if (!got[n] || want < least) {
            if (got[n]) hal::freeRegion(got[n]), got[n] = nullptr;
            break;
        }
        size[n++] = want;
        need -= want;
    }
    if (need) {
        for (int i = 0; i < n; ++i) hal::freeRegion(got[i]);
        return false;
    }
    arenas[id].init(got[0], size[0]);
    for (int i = 1; i < n; ++i) arenas[id].addPool(got[i], size[i]);
    for (int i = 0; i < n; ++i) pieces[id][i] = got[i];
    blocks[id] = got[0];
    lentOut[id] = false;
    return true;
}

void report(Id id, uint32_t used) {
    Region &r = regions[id];
    r.used = used;
    if (used > r.peak) r.peak = used;
}

void dump(LineFn out) {
    dump([](const char *l, void *f) { reinterpret_cast<LineFn>(f)(l); }, reinterpret_cast<void *>(out));
}

void dump(LineCtxFn emit, void *ctx) {
    auto out = [&](const char *l) { emit(l, ctx); };
    char line[128];
    for (int i = 0; i < COUNT; ++i) {
        Region r = region((Id)i);
        // the net reserve's use is the radio's share too, as the budget below counts it (D111)
        uint32_t used = (Id)i == NET && hal::radioHeap() > r.used ? hal::radioHeap() : r.used;
        uint32_t peak = r.peak > used ? r.peak : used;
        snprintf(line, sizeof line, "MEM %s size=%u used=%u peak=%u kind=%s%s", r.name, (unsigned)r.size, (unsigned)used,
                 (unsigned)peak, KIND[r.kind], lentOut[i] ? " in-heap" : r.kind != RESERVE && !blocks[i] ? " missing" : "");
        out(line);
    }
    snprintf(line, sizeof line, "MEM boot hal=%d/%d regions=%d/%d tasks=%d/%d", bootHeap[BOOT_HAL], bootLargest[BOOT_HAL],
             bootHeap[BOOT_REGIONS], bootLargest[BOOT_REGIONS], bootHeap[BOOT_TASKS], bootLargest[BOOT_TASKS]);
    out(line);
    // what the reserves may still take from the heap, against what the heap has
    uint32_t need = 0;
    for (int i = 0; i < COUNT; ++i)
        if (regions[i].kind == RESERVE) {
            uint32_t used = (Id)i == NET && hal::radioHeap() > regions[i].used ? hal::radioHeap() : regions[i].used;
            need += regions[i].size > used ? regions[i].size - used : 0;
        }
    int freeNow = hal::freeHeap();
    snprintf(line, sizeof line, "MEM budget reserves=%u free=%d fits=%s", (unsigned)need, freeNow,
             freeNow < 0 ? "unknown" : freeNow >= (int)need ? "yes" : "no");
    out(line);
    snprintf(line, sizeof line, "MEM heap free=%d largest=%d min=%d up=%ums", hal::freeHeap(), hal::heapLargest(), hal::heapMinFree(),
             (unsigned)hal::ms());
    out(line);
    uint32_t conns, fallbacks;
    hal::tlsStats(conns, fallbacks);
    snprintf(line, sizeof line, "MEM tls connections=%u heap_fallbacks=%u", (unsigned)conns, (unsigned)fallbacks);
    out(line);
    for (int i = 0; i < os::taskCount(); ++i) {
        os::TaskInfo t = os::taskInfo(i);
        snprintf(line, sizeof line, "MEM task %s core=%d stack=%u peak=%d", t.name ? t.name : "?", t.core, (unsigned)t.stack,
                 (int)t.peak);
        out(line);
    }
}

}  // namespace fy::mem
