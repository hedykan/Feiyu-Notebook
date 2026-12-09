// Cross-task commands (D35). UI and page state change only on the front task; another task
// that needs something done there queues a call and waits for its result. The front task runs
// queued calls between frames and never waits on anyone.
#pragma once
#include <stdint.h>

namespace fy::front {

// runs on the front task; arg is a copy of what the caller passed; write any result text to out
using Fn = bool (*)(const char *arg, char *out, int cap);

enum class Result : uint8_t { Ok, Failed, Busy, Timeout };
const char *resultName(Result r);

constexpr int CALL_ARG = 160, CALL_OUT = 160, SLOTS = 4;

// From any task. From the front task itself fn runs at once (waiting would deadlock).
// Busy: all slots in use. Timeout: the call may still run later; its result is dropped.
Result call(Fn fn, const char *arg, char *out, int cap, uint32_t timeoutMs);

// The same with a context the caller keeps (a stream to write into, say). A call that times out
// before the front task picks it up is dropped; one already running is waited for, so ctx is
// never used after this returns.
using CtxFn = bool (*)(void *ctx);
Result callCtx(CtxFn fn, void *ctx, uint32_t timeoutMs);

// Front task, once per loop: run up to budget queued calls; returns how many ran.
int drain(int budget = SLOTS);

struct Stats {
    uint32_t calls, timeouts, busy;
    uint32_t maxQueuedMs;   // longest a call waited before the front task picked it up
};
Stats stats();

}  // namespace fy::front
