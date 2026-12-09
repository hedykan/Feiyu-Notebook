#include "front.h"

#include <string.h>

#include "../hal/hal.h"
#include "../hal/os.h"
#include "xqueue.h"

namespace fy::front {

namespace {

enum State : uint8_t { FREE, QUEUED, RUNNING, DONE, ABANDONED };

struct Slot {
    State state = FREE;
    Fn fn = nullptr;
    CtxFn cfn = nullptr;
    void *ctx = nullptr;
    bool ok = false;
    uint32_t queuedAt = 0;
    char arg[CALL_ARG];
    char out[CALL_OUT];
    os::Signal done;
};

Slot slots[SLOTS];
os::Mutex m;   // guards slot states and stats
XQueue<uint8_t, SLOTS> queue;
Stats st{};

void copy(char *dst, int cap, const char *src) {
    if (cap <= 0) return;
    int n = src ? (int)strlen(src) : 0;
    if (n > cap - 1) n = cap - 1;
    if (n) memcpy(dst, src, n);
    dst[n] = 0;
}

}  // namespace

const char *resultName(Result r) {
    switch (r) {
    case Result::Ok: return "ok";
    case Result::Failed: return "failed";
    case Result::Busy: return "busy";
    case Result::Timeout: return "timeout";
    }
    return "?";
}

namespace {

// queue a call in a free slot; -1 when none is free
int enqueue(Fn fn, const char *arg, CtxFn cfn, void *ctx) {
    int idx = -1;
    {
        os::Lock g(m);
        for (int i = 0; i < SLOTS && idx < 0; ++i)
            if (slots[i].state == FREE) idx = i;
        if (idx < 0) {
            st.busy++;
            return -1;
        }
        Slot &s = slots[idx];
        s.state = QUEUED;
        s.fn = fn;
        s.cfn = cfn;
        s.ctx = ctx;
        s.ok = false;
        s.queuedAt = hal::ms();
        copy(s.arg, sizeof s.arg, arg);
        s.out[0] = 0;
        st.calls++;
    }
    slots[idx].done.take(0);           // clear a signal left by a call that timed out as it finished
    queue.push((uint8_t)idx);          // cannot fail: one queue entry per slot
    return idx;
}

// wait for a queued call; out (may be null) gets its text
Result wait(int idx, char *out, int cap, uint32_t timeoutMs) {
    Slot &s = slots[idx];
    bool got = s.done.take(timeoutMs);
    if (!got) {
        bool running;
        {
            os::Lock g(m);
            running = s.state == RUNNING;
            if (!running && s.state != DONE) {
                s.state = ABANDONED;   // the front task frees it when it gets to it
                st.timeouts++;
                return Result::Timeout;
            }
        }
        if (running) s.done.take(os::FOREVER);   // the front task is in it now: never long
    }
    os::Lock g(m);
    if (out) copy(out, cap, s.out);
    bool ok = s.ok;
    s.state = FREE;
    return ok ? Result::Ok : Result::Failed;
}

}  // namespace

Result call(Fn fn, const char *arg, char *out, int cap, uint32_t timeoutMs) {
    if (out && cap > 0) out[0] = 0;
    if (os::isFront()) {
        char tmp[CALL_ARG];
        copy(tmp, sizeof tmp, arg);
        char res[CALL_OUT] = "";
        bool ok = fn(tmp, res, sizeof res);
        if (out) copy(out, cap, res);
        return ok ? Result::Ok : Result::Failed;
    }
    int idx = enqueue(fn, arg, nullptr, nullptr);
    if (idx < 0) return Result::Busy;
    return wait(idx, out, cap, timeoutMs);
}

Result callCtx(CtxFn fn, void *ctx, uint32_t timeoutMs) {
    if (os::isFront()) return fn(ctx) ? Result::Ok : Result::Failed;
    int idx = enqueue(nullptr, "", fn, ctx);
    if (idx < 0) return Result::Busy;
    return wait(idx, nullptr, 0, timeoutMs);
}

int drain(int budget) {
    int ran = 0;
    uint8_t idx;
    while (ran < budget && queue.tryPop(idx)) {
        Slot &s = slots[idx];
        {
            os::Lock g(m);
            uint32_t waited = hal::ms() - s.queuedAt;
            if (waited > st.maxQueuedMs) st.maxQueuedMs = waited;
            if (s.state == ABANDONED) {
                s.state = FREE;
                continue;
            }
            s.state = RUNNING;
        }
        bool ok = s.cfn ? s.cfn(s.ctx) : s.fn(s.arg, s.out, sizeof s.out);
        {
            os::Lock g(m);
            s.ok = ok;
            s.state = DONE;
        }
        s.done.give();
        ran++;
    }
    return ran;
}

Stats stats() {
    os::Lock g(m);
    return st;
}

}  // namespace fy::front
