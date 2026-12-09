#include "mem.h"

#include <stdio.h>

#include <atomic>

#include "../hal/hal.h"
#include "../hal/os.h"
#include "../task/front.h"

namespace fy::mem {

namespace {

Arena arenas[COUNT];
void *blocks[COUNT];   // the owned regions' blocks
// lent to the game (D98)
std::atomic<bool> awayNow[COUNT];
constexpr int HEAP_LENDS = 2;
void *heapLent[HEAP_LENDS];
uint32_t heapLentBytes[HEAP_LENDS];
Region regions[COUNT] = {
    {"game", GAME_BYTES, OWNED, COUNT, 0, 0, nullptr},       {"net", NET_BYTES, RESERVE, COUNT, 0, 0, nullptr},
    {"storage", STORAGE_BYTES, RESERVE, COUNT, 0, 0, nullptr}, {"agent", AGENT_BYTES, OWNED, COUNT, 0, 0, nullptr},
    {"voice", VOICE_BYTES, SHARED, AGENT, 0, 0, nullptr},
};
const char *const KIND[] = {"owned", "reserve", "shared"};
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
    static const Id order[] = {GAME, AGENT};
    for (Id id : order) {
        Region &r = regions[id];
        void *block = hal::allocRegion(r.size);
        if (!block) {
            all = false;
            continue;
        }
        blocks[id] = block;
        arenas[id].init(block, r.size);
        r.arena = &arenas[id];
    }
    for (Region &r : regions)
        if (r.kind == SHARED) r.arena = regions[r.host].arena;
    ok = all;
    return all;
}

bool ready() { return ok; }

Region region(Id id) {
    Region r = regions[id];
    if (r.kind == OWNED && r.arena) {
        r.used = r.arena->used();
        r.peak = r.arena->peak();
    }
    return r;
}

Arena &arena(Id id) { return arenas[regions[id].kind == SHARED ? regions[id].host : id]; }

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
        char host[24] = "";
        if (r.kind == SHARED) snprintf(host, sizeof host, " host=%s", regions[r.host].name);
        // the net reserve's use is the radio's share too, as the budget below counts it (D111)
        uint32_t used = (Id)i == NET && hal::radioHeap() > r.used ? hal::radioHeap() : r.used;
        uint32_t peak = r.peak > used ? r.peak : used;
        snprintf(line, sizeof line, "MEM %s size=%u used=%u peak=%u kind=%s%s%s", r.name, (unsigned)r.size, (unsigned)used,
                 (unsigned)peak, KIND[r.kind], host, r.kind != RESERVE && !r.arena ? " missing" : "");
        out(line);
    }
    snprintf(line, sizeof line, "MEM boot hal=%d/%d regions=%d/%d tasks=%d/%d", bootHeap[BOOT_HAL], bootLargest[BOOT_HAL],
             bootHeap[BOOT_REGIONS], bootLargest[BOOT_REGIONS], bootHeap[BOOT_TASKS], bootLargest[BOOT_TASKS]);
    out(line);
    // what the reserves may still take from the heap, against what the heap has
    uint32_t need = 0;
    for (int i = 0; i < COUNT; ++i)
        if (regions[i].kind == RESERVE) {
            // the radio's share of the net reserve is taken whichever way it started (D111: Wi-Fi
            // connects at boot since D92, and only `radio on` reported it, so it read 0 and the budget "did not fit")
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
    for (int i = 0; i < COUNT; ++i)
        if (awayNow[i]) {
            snprintf(line, sizeof line, "MEM lend %s->game bytes=%u", regions[i].name, (unsigned)regions[i].size);
            out(line);
        }
    for (int i = 0; i < HEAP_LENDS; ++i)
        if (heapLent[i]) {
            snprintf(line, sizeof line, "MEM lend heap->game bytes=%u", (unsigned)heapLentBytes[i]);
            out(line);
        }
    uint32_t tt, tp, tf;
    hal::tlsLent(tt, tp, tf);
    if (tt) {   // TLS connections on a lent game block (D79)
        snprintf(line, sizeof line, "MEM tls lent=%u peak=%u heap_fallbacks=%u out=%s", (unsigned)tt, (unsigned)tp, (unsigned)tf, lent() ? "yes" : "no");
        out(line);
    }
    for (int i = 0; i < os::taskCount(); ++i) {
        os::TaskInfo t = os::taskInfo(i);
        snprintf(line, sizeof line, "MEM task %s core=%d stack=%u peak=%d", t.name ? t.name : "?", t.core, (unsigned)t.stack,
                 (int)t.peak);
        out(line);
    }
}

namespace {
LendFn lender = nullptr;
GiveBackFn returner = nullptr;
std::atomic<bool> out{false};
struct LendCall {
    uint32_t bytes;
    void *block;
};
}  // namespace

void setLender(LendFn lend, GiveBackFn giveBack) { lender = lend, returner = giveBack; }

void *borrow(uint32_t bytes) {
    if (!lender) return nullptr;
    LendCall c{bytes, nullptr};
    if (front::callCtx([](void *ctx) {
            auto &k = *static_cast<LendCall *>(ctx);
            k.block = lender(k.bytes);
            return true;
        }, &c, 2000) != front::Result::Ok)
        return nullptr;
    if (c.block) out = true;
    return c.block;
}

void giveBack(void *block) {
    if (!block || !returner) return;
    // waited for: the block must not be used after this returns, and the front task must not lose it
    while (front::callCtx([](void *b) {
               returner(b);
               return true;
           }, block, 2000) != front::Result::Ok) {
    }
    out = false;
}

bool lent() { return out; }

// ---- lending to the game (D98) ----

bool lendToGame(Id id) {
    if (regions[id].kind != OWNED || id == GAME || !blocks[id] || awayNow[id]) return false;
    awayNow[id] = true;   // first: its users see it before the game writes into it
    if (!arenas[GAME].addPool(blocks[id], regions[id].size)) {
        awayNow[id] = false;
        return false;
    }
    return true;
}

uint32_t heapToGame(uint32_t keep) {
    uint32_t added = 0;
    for (int i = 0; i < HEAP_LENDS; ++i) {
        if (heapLent[i]) continue;
        int freeNow = hal::freeHeap(), largest = hal::heapLargest();
        uint32_t want;
        if (freeNow < 0) want = 48 * 1024u;   // the desktop: no heap numbers; about what the device lends (x1.5)
        else {
            if (freeNow - (int)keep <= 0) break;
            want = (uint32_t)(largest < freeNow - (int)keep ? largest : freeNow - (int)keep);
            want = want > 64 ? (want - 64) & ~7u : 0;   // the allocator's own header
        }
        if (want < 4096) break;
        void *b = hal::allocRegion(want);
        if (!b) break;
        if (!arenas[GAME].addPool(b, want)) {
            hal::freeRegion(b);
            break;
        }
        heapLent[i] = b, heapLentBytes[i] = want;
        added += want;
        if (freeNow < 0) break;   // the desktop: one block
    }
    return added;
}

bool takeBack() {
    bool all = true;
    for (int i = 0; i < HEAP_LENDS; ++i) {
        if (!heapLent[i]) continue;
        if (!arenas[GAME].removePool(heapLent[i])) {
            all = false;
            continue;
        }
        hal::freeRegion(heapLent[i]);
        heapLent[i] = nullptr, heapLentBytes[i] = 0;
    }
    for (int id = 0; id < COUNT; ++id) {
        if (!awayNow[id]) continue;
        if (!arenas[GAME].removePool(blocks[id])) {
            all = false;
            continue;
        }
        arenas[id].init(blocks[id], regions[id].size);   // the game wrote over its allocator's table
        awayNow[id] = false;
    }
    return all;
}

bool away(Id id) { return awayNow[regions[id].kind == SHARED ? regions[id].host : id]; }

uint32_t lentToGame() {
    uint32_t n = 0;
    for (int i = 0; i < COUNT; ++i)
        if (awayNow[i]) n += regions[i].size;
    for (int i = 0; i < HEAP_LENDS; ++i) n += heapLentBytes[i];
    return n;
}

}  // namespace fy::mem
