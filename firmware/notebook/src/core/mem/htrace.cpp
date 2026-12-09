#include "htrace.h"

#include <stdio.h>
#include <string.h>

#include "arena.h"
#include "mem.h"

#if defined(ARDUINO) && __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif

#if CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_caps.h"
#include "esp_heap_trace.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

namespace fy::htrace {

#if CONFIG_HEAP_TRACING_STANDALONE

namespace {

constexpr int RECORDS = 240;   // live allocations kept while tracing
constexpr int DEPTH = CONFIG_HEAP_TRACING_STACK_DEPTH;
constexpr uint32_t STACK = 3072;

struct Snap {
    uint32_t size;
    void *by[DEPTH];
};

heap_trace_record_t *records = nullptr;
Snap *snap = nullptr;
StackType_t *stack = nullptr;
StaticTask_t *tcb = nullptr;
TaskHandle_t task = nullptr;
volatile bool on = false;
volatile int snapN = 0;
volatile uint32_t lowFree = 0, lowAt = 0, lowCount = 0;

void sampler(void *) {
    while (on) {
        uint32_t f = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (f < lowFree) {   // a new low: what is alive now
            lowFree = f, lowAt = xTaskGetTickCount() * portTICK_PERIOD_MS;
            size_t n = heap_trace_get_count();
            if (n > (size_t)RECORDS) n = RECORDS;
            int k = 0;
            for (size_t i = 0; i < n; ++i) {
                heap_trace_record_t r;
                if (heap_trace_get(i, &r) != ESP_OK || !r.address) continue;
                snap[k].size = r.size;
                memcpy(snap[k].by, r.alloced_by, sizeof snap[k].by);
                k++;
            }
            snapN = k, lowCount = (uint32_t)n;
        }
        vTaskDelay(1);
    }
    task = nullptr;
    vTaskDelete(nullptr);
}

void release() {
    Arena &a = mem::arena(mem::GAME);
    if (records) a.free(records), records = nullptr;
    if (snap) a.free(snap), snap = nullptr;
    if (stack) a.free(stack), stack = nullptr;
    if (tcb) a.free(tcb), tcb = nullptr;
}

}  // namespace

bool available() { return true; }

bool start(char *why, int cap) {
    if (on) return snprintf(why, cap, "already tracing"), false;
    Arena &a = mem::arena(mem::GAME);
    records = static_cast<heap_trace_record_t *>(a.alloc(sizeof(heap_trace_record_t) * RECORDS));
    snap = static_cast<Snap *>(a.alloc(sizeof(Snap) * RECORDS));
    stack = static_cast<StackType_t *>(a.alloc(STACK));
    tcb = static_cast<StaticTask_t *>(a.alloc(sizeof(StaticTask_t)));
    if (!records || !snap || !stack || !tcb) {
        release();
        return snprintf(why, cap, "no %u bytes in the game arena", (unsigned)(sizeof(heap_trace_record_t) * RECORDS + sizeof(Snap) * RECORDS + STACK)), false;
    }
    if (heap_trace_init_standalone(records, RECORDS) != ESP_OK || heap_trace_start(HEAP_TRACE_LEAKS) != ESP_OK) {
        release();
        return snprintf(why, cap, "heap_trace could not start"), false;
    }
    snapN = 0, lowFree = UINT32_MAX, lowCount = 0;
    on = true;
    task = xTaskCreateStaticPinnedToCore(sampler, "htrace", STACK / sizeof(StackType_t), nullptr, configMAX_PRIORITIES - 2, stack, tcb, 1);
    return true;
}

void stop() {
    if (!on) return;
    on = false;
    while (task) vTaskDelay(2);
    heap_trace_stop();
}

void dump(LineFn fn, void *ctx) {
    char l[160];
    snprintf(l, sizeof l, "HT low=%u at=%u live=%u kept=%d", (unsigned)lowFree, (unsigned)lowAt, (unsigned)lowCount, snapN);
    fn(l, ctx);
    for (int i = 0; i < snapN; ++i) {
        int n = snprintf(l, sizeof l, "HT %u", (unsigned)snap[i].size);
        for (int d = 0; d < DEPTH && n < (int)sizeof l - 12; ++d) n += snprintf(l + n, sizeof l - n, " %p", snap[i].by[d]);
        fn(l, ctx);
    }
    if (!on) release();
}

#else

bool available() { return false; }
bool start(char *why, int cap) { return snprintf(why, cap, "not in this build (needs the heap-tracing libs)"), false; }
void stop() {}
void dump(LineFn, void *) {}

#endif

}  // namespace fy::htrace
