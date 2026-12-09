// os.h on the desktop: std::thread, std::mutex, std::condition_variable.
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <thread>

#include "../../firmware/notebook/src/core/hal/os.h"

namespace fy::os {

namespace {

struct SignalState {
    std::mutex m;
    std::condition_variable cv;
    bool set = false;
};

struct Task {
    const char *name = nullptr;
    std::thread::id id;
};
Task tasks[MAX_TASKS];
int ntasks = 1;
std::mutex tasksM;

}  // namespace

Mutex::Mutex() {
    static_assert(sizeof(std::mutex) <= sizeof(s_), "Mutex storage too small");
    new (s_) std::mutex();
}
Mutex::~Mutex() { reinterpret_cast<std::mutex *>(s_)->~mutex(); }
void Mutex::lock() { reinterpret_cast<std::mutex *>(s_)->lock(); }
bool Mutex::tryLock() { return reinterpret_cast<std::mutex *>(s_)->try_lock(); }
void Mutex::unlock() { reinterpret_cast<std::mutex *>(s_)->unlock(); }

Signal::Signal() {
    static_assert(sizeof(SignalState) <= sizeof(s_), "Signal storage too small");
    new (s_) SignalState();
}
Signal::~Signal() { reinterpret_cast<SignalState *>(s_)->~SignalState(); }

void Signal::give() {
    auto *s = reinterpret_cast<SignalState *>(s_);
    // notified under the lock: a waiter can only return (and a Signal on its stack - storageWait's
    // - be destroyed and another built in the same place) once this is done with it. Notifying
    // after unlocking let a spuriously woken waiter leave first, and the late notify hit the next
    // Signal there: now and then that one's waiter never woke (compact.txt hung on fs::append).
    std::lock_guard<std::mutex> g(s->m);
    s->set = true;
    s->cv.notify_one();
}

bool Signal::take(uint32_t timeoutMs) {
    auto *s = reinterpret_cast<SignalState *>(s_);
    std::unique_lock<std::mutex> g(s->m);
    if (timeoutMs == FOREVER) s->cv.wait(g, [s] { return s->set; });
    else if (!s->cv.wait_for(g, std::chrono::milliseconds(timeoutMs), [s] { return s->set; })) return false;
    s->set = false;
    return true;
}

void markFront(const char *name, uint32_t) {
    std::lock_guard<std::mutex> g(tasksM);
    tasks[0].name = name;
    tasks[0].id = std::this_thread::get_id();
}

bool isFront() {
    std::lock_guard<std::mutex> g(tasksM);
    return tasks[0].name && tasks[0].id == std::this_thread::get_id();
}

int spawn(const TaskSpec &s) {
    std::lock_guard<std::mutex> g(tasksM);
    if (ntasks >= MAX_TASKS) return -1;
    int id = ntasks++;
    tasks[id].name = s.name;
    std::thread t(s.fn, s.arg);
    tasks[id].id = t.get_id();
    t.detach();   // tasks run until the process ends, as on the device
    return id;
}

int taskCount() {
    std::lock_guard<std::mutex> g(tasksM);
    return ntasks;
}

TaskInfo taskInfo(int id) {
    std::lock_guard<std::mutex> g(tasksM);
    if (id < 0 || id >= ntasks) return {"?", 0, -1, -1};
    return {tasks[id].name, 0, -1, -1};
}

const char *currentName() {
    std::lock_guard<std::mutex> g(tasksM);
    for (int i = 0; i < ntasks; ++i)
        if (tasks[i].name && tasks[i].id == std::this_thread::get_id()) return tasks[i].name;
    return "?";
}

int currentCore() { return -1; }
void sleepMs(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

}  // namespace fy::os
