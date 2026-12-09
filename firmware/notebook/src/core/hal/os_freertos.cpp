// os.h on the device: FreeRTOS objects created in static storage (no heap after boot).
#ifdef ARDUINO
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "os.h"

namespace fy::os {

namespace {

struct MutexState {
    StaticSemaphore_t buf;
    SemaphoreHandle_t h;
};
struct SignalState {
    StaticSemaphore_t buf;
    SemaphoreHandle_t h;
};

struct Task {
    const char *name = nullptr;
    TaskHandle_t h = nullptr;
    uint32_t stack = 0;
    int core = -1;
};
Task tasks[MAX_TASKS];
int ntasks = 1;   // slot 0 is the front task

TickType_t ticks(uint32_t ms) { return ms == FOREVER ? portMAX_DELAY : pdMS_TO_TICKS(ms); }

}  // namespace

Mutex::Mutex() {
    static_assert(sizeof(MutexState) <= sizeof(s_), "Mutex storage too small");
    auto *m = reinterpret_cast<MutexState *>(s_);
    m->h = xSemaphoreCreateMutexStatic(&m->buf);
}
Mutex::~Mutex() { vSemaphoreDelete(reinterpret_cast<MutexState *>(s_)->h); }
void Mutex::lock() { xSemaphoreTake(reinterpret_cast<MutexState *>(s_)->h, portMAX_DELAY); }
bool Mutex::tryLock() { return xSemaphoreTake(reinterpret_cast<MutexState *>(s_)->h, 0) == pdTRUE; }
void Mutex::unlock() { xSemaphoreGive(reinterpret_cast<MutexState *>(s_)->h); }

Signal::Signal() {
    static_assert(sizeof(SignalState) <= sizeof(s_), "Signal storage too small");
    auto *s = reinterpret_cast<SignalState *>(s_);
    s->h = xSemaphoreCreateBinaryStatic(&s->buf);
}
Signal::~Signal() { vSemaphoreDelete(reinterpret_cast<SignalState *>(s_)->h); }
void Signal::give() { xSemaphoreGive(reinterpret_cast<SignalState *>(s_)->h); }
bool Signal::take(uint32_t timeoutMs) { return xSemaphoreTake(reinterpret_cast<SignalState *>(s_)->h, ticks(timeoutMs)) == pdTRUE; }

void markFront(const char *name, uint32_t stack) {
    tasks[0].name = name;
    tasks[0].h = xTaskGetCurrentTaskHandle();
    tasks[0].stack = stack;
    tasks[0].core = xPortGetCoreID();
}

bool isFront() { return tasks[0].h && xTaskGetCurrentTaskHandle() == tasks[0].h; }

int spawn(const TaskSpec &s) {
    if (ntasks >= MAX_TASKS) return -1;
    Task &t = tasks[ntasks];
    BaseType_t core = s.core < 0 ? tskNO_AFFINITY : s.core;
    if (xTaskCreatePinnedToCore(s.fn, s.name, s.stack, s.arg, s.prio, &t.h, core) != pdPASS) return -1;
    t.name = s.name;
    t.stack = s.stack;
    t.core = s.core;
    return ntasks++;
}

int taskCount() { return ntasks; }

TaskInfo taskInfo(int id) {
    TaskInfo i{"?", 0, -1, -1};
    if (id < 0 || id >= ntasks || !tasks[id].h) return i;
    i.name = tasks[id].name;
    i.stack = tasks[id].stack;
    i.core = tasks[id].core;
    // ESP-IDF counts the high-water mark in bytes
    i.peak = (int32_t)tasks[id].stack - (int32_t)uxTaskGetStackHighWaterMark(tasks[id].h);
    return i;
}

const char *currentName() { return pcTaskGetName(nullptr); }
int currentCore() { return xPortGetCoreID(); }
void sleepMs(uint32_t ms) { vTaskDelay(ticks(ms)); }

}  // namespace fy::os
#endif
