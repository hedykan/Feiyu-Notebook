#include "mem.h"

#include <stdio.h>

#include "../hal/hal.h"
#include "../hal/os.h"

namespace fy::mem {

namespace {

Arena arenas[COUNT];
void *blocks[COUNT];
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
    static const Id order[] = {TLS, WORK, TURN, REC, READ};
    for (Id id : order) {
        Region &r = regions[id];
        void *b = hal::allocRegion(r.size);
        if (!b) {
            all = false;
            continue;
        }
        blocks[id] = b;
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
        r.peak = arenas[id].peak();
    }
    return r;
}

void *block(Id id) { return regions[id].kind == BLOCK ? blocks[id] : nullptr; }

Arena &arena(Id id) { return arenas[id]; }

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
                 (unsigned)peak, KIND[r.kind], r.kind != RESERVE && !blocks[i] ? " missing" : "");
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
