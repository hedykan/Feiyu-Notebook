#include <stdio.h>
#include "../text/text.h"
#include "tasks.h"

#include <string.h>

#include "../hal/hal.h"
#include "../hal/os.h"
#include "xqueue.h"

namespace fy::tasks {

namespace {

struct Job {
    JobFn fn;
    void (*cfn)(void *);   // or: a call with a context, signalled when done
    void *ctx;
    os::Signal *done;
    char arg[JOB_ARG];
};

using Inbox = XQueue<Job, 4>;
Inbox feiyuInbox, storageInbox;
// The recording's card work (storageFirst) has slots of its own: at boot the inbox above is full of
// page loads, and a write that had to wait for room there waited 5 s and lost the recording (D54).
// The storage task looks here before each job, and between a long job's steps (storageService).
XQueue<Job, 2> storageUrgent;
bool started = false;
os::Mutex countM;
int inFlight = 0;

void count(int d) {
    os::Lock g(countM);
    inFlight += d;
}

// A task with a long run of jobs (pix saving 64 pictures, each open scanning a grown folder) never
// waited, and core 0's idle task did not run for 5 s: the task watchdog restarted the device (D111).
// After BUSY_MS of jobs back to back it rests a millisecond.
constexpr uint32_t BUSY_MS = 100;
constexpr uint32_t SLOW_MS = 300;

void runner(void *p) {
    Inbox &in = *static_cast<Inbox *>(p);
    Job j;
    uint32_t busySince = 0;
    for (;;)
        if ((&in == &storageInbox && storageUrgent.tryPop(j)) || in.pop(j, os::FOREVER)) {
            if (!busySince) busySince = hal::ms() | 1;
            const uint32_t t0 = hal::ms();
            if (j.fn) j.fn(j.arg);
            if (j.cfn) j.cfn(j.ctx);
            // a storage job that holds the card long keeps the recording's writes waiting (docs/11):
            // which one (addr2line on the address) and how long
            if (&in == &storageInbox && hal::ms() - t0 > SLOW_MS) {
                char l[96];
                snprintf(l, sizeof l, "TASK slow storage fn=%p ms=%u arg=%.24s", j.fn ? (void *)j.fn : (void *)j.cfn,
                         (unsigned)(hal::ms() - t0), j.fn ? j.arg : "");
                hal::writeLine(l);
            }
            count(-1);
            if (j.done) j.done->give();
            if (!in.size() && !storageUrgent.size()) busySince = 0;   // the queue is empty: it waits in pop, the idle task runs
            else if (hal::ms() - busySince > BUSY_MS) os::sleepMs(1), busySince = 0;
        }
}

bool post(Inbox &in, JobFn fn, const char *arg) {
    Job j;
    j.fn = fn;
    j.cfn = nullptr;
    j.ctx = nullptr;
    j.done = nullptr;
    j.arg[0] = 0;
    if (arg && !text::copy(j.arg, sizeof j.arg, arg)) return false;   // whole or not at all (D125)
    count(1);
    if (in.push(j)) return true;
    count(-1);
    return false;
}

}  // namespace

void begin() {
    if (started) return;
    started = true;
    os::spawn({"feiyu", runner, &feiyuInbox, FEIYU_STACK, 0, 2});
    // priority 0, as core 0's idle task: the SD driver waits for a busy card by spinning (a card
    // tidying itself after many writes answered after seconds), and at a higher priority the idle
    // task never ran and the task watchdog restarted the device (D111); sharing its level, they
    // take turns. Everything else on core 0 (Wi-Fi, the feiyu task) still goes first.
    os::spawn({"storage", runner, &storageInbox, STORAGE_STACK, 0, 0});
}

bool fits(const char *arg) { return !arg || strlen(arg) < (size_t)JOB_ARG; }

bool feiyu(JobFn fn, const char *arg) { return post(feiyuInbox, fn, arg); }
bool storage(JobFn fn, const char *arg) { return post(storageInbox, fn, arg); }

char firstName[16] = "";   // the task whose storage waits go first (one: the recording)
void storageFirst() { snprintf(firstName, sizeof firstName, "%s", os::currentName()); }

bool storageWait(void (*fn)(void *), void *ctx) {
    os::Signal done;
    Job j;
    j.fn = nullptr;
    j.cfn = fn;
    j.ctx = ctx;
    j.done = &done;
    j.arg[0] = 0;
    count(1);
    int tries = 0;
    const bool first = firstName[0] && !strcmp(os::currentName(), firstName);
    while (!(first ? storageUrgent.push(j) : storageInbox.push(j))) {
        if (++tries > 5000) {
            count(-1);
            return false;
        }
        os::sleepMs(1);
    }
    if (first) storageInbox.wake();   // a storage task waiting for work looks at the urgent slots
    done.take(os::FOREVER);
    return true;
}

bool onStorage() { return !strcmp(os::currentName(), "storage"); }

void storageService() {
    if (!onStorage()) return;
    Job j;
    while (storageUrgent.tryPop(j)) {
        if (j.cfn) j.cfn(j.ctx);
        count(-1);
        if (j.done) j.done->give();
    }
}
bool onFeiyu() { return !strcmp(os::currentName(), "feiyu"); }

int queued(int which) { return which ? storageInbox.size() : feiyuInbox.size(); }

int pending() {
    os::Lock g(countM);
    return inFlight;
}

}  // namespace fy::tasks
