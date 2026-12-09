// Threads, locks and signals behind one small interface: FreeRTOS on the device
// (os_freertos.cpp), std::thread on the desktop (tools/desktop/os_desktop.cpp).
// Objects keep their native state inline (no heap), so they can be static.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::os {

constexpr uint32_t FOREVER = 0xFFFFFFFFu;

// inline storage for the native objects (checked by static_assert in each implementation)
#ifdef ARDUINO
constexpr size_t MUTEX_BYTES = 96, SIGNAL_BYTES = 96;
#else
constexpr size_t MUTEX_BYTES = 128, SIGNAL_BYTES = 192;
#endif

class Mutex {
public:
    Mutex();
    ~Mutex();
    Mutex(const Mutex &) = delete;
    Mutex &operator=(const Mutex &) = delete;
    void lock();
    bool tryLock();   // taken now, or false at once
    void unlock();

private:
    alignas(8) unsigned char s_[MUTEX_BYTES];
};

class Lock {
public:
    explicit Lock(Mutex &m) : m_(m) { m_.lock(); }
    ~Lock() { m_.unlock(); }
    Lock(const Lock &) = delete;
    Lock &operator=(const Lock &) = delete;

private:
    Mutex &m_;
};

// A binary signal: give() wakes one take(); a give with nobody waiting is kept until the next take.
class Signal {
public:
    Signal();
    ~Signal();
    Signal(const Signal &) = delete;
    Signal &operator=(const Signal &) = delete;
    void give();
    bool take(uint32_t timeoutMs);   // false on timeout

private:
    alignas(8) unsigned char s_[SIGNAL_BYTES];
};

using TaskFn = void (*)(void *arg);

struct TaskSpec {
    const char *name;
    TaskFn fn;
    void *arg;
    uint32_t stack;   // bytes
    int core;         // -1: any
    int prio;
};

constexpr int MAX_TASKS = 6;

struct TaskInfo {
    const char *name;
    uint32_t stack;   // bytes, 0 when unknown (the desktop)
    int32_t peak;     // most stack ever used, bytes; -1 when unknown
    int core;
};

void markFront(const char *name, uint32_t stack);   // the calling thread is the front task
bool isFront();                                      // called from the front task
int spawn(const TaskSpec &spec);                     // task id (>= 0), -1 on failure
int taskCount();                                     // the front task is id 0 once marked
TaskInfo taskInfo(int id);
const char *currentName();                           // name of the calling task, "?" when not ours
int currentCore();                                   // -1 when unknown
void sleepMs(uint32_t ms);

}  // namespace fy::os
