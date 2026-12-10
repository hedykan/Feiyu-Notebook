// The tasks besides the front one (D35):
//   feiyu    agent loop, network, voice upload (M6+); for now it runs queued jobs such as
//            the console's "xtask". Pinned to core 0.
//   storage  the only task that touches the TF card (D35, core/fs/card.h).
// Both take jobs through a queue and never touch UI state: anything for the screen goes
// through front::call or Bus::post.
#pragma once
#include "../limits.h"
#include <stdint.h>

namespace fy::tasks {

// FEIYU_STACK: a TLS 1.2 handshake with certificate verification peaks at 4.5 KB of stack and the
// rest of the request path (socket layer, streaming JSON parser D47, logging) is budgeted at about
// 5 KB more; 16 KB keeps a 1.7x margin (tools/probe/tlsprobe, FOUNDATION 12.1). Re-measure in M6
// with real HTTPS traffic. STORAGE_STACK: measured in M1 (2026-11-19) with the card: 5204 bytes
// peak streaming a 64 KB file to the console (FATFS keeps a 512 B long-name buffer on the stack
// in every call, under VFS and the SD SPI driver); 6 KB left under 1 KB, 8 KB keeps ~1.5x.
// `check` with the size table (D124 §6) ran 8 KB over on the device (11-25, 8864 bytes): the size
// table's work went to the heap and out of check's frame instead of a bigger stack (the stack is
// heap too, and her requests need the heap: at 10 KB they failed, DESIGN-pages §14).
constexpr uint32_t FEIYU_STACK = 16 * 1024, STORAGE_STACK = 8 * 1024;
constexpr int JOB_ARG = limits::JOB_ARG + 1;   // a console line (160) plus who runs it

using JobFn = void (*)(const char *arg);

void begin();                                   // front task, at boot: start both tasks
// arg travels whole or the job is refused (D125: it was cut at JOB_ARG - 1 and the cut line ran);
// callers check fits() first to tell "too long" from "the queue is full"
bool fits(const char *arg);
bool feiyu(JobFn fn, const char *arg);          // queue a job; false when the queue is full or arg does not fit
bool storage(JobFn fn, const char *arg);
// Run fn(ctx) on the storage task and wait until it has run (not from the front task: it never
// waits for the card). ctx stays the caller's. False when the queue stayed full for 5 s.
bool storageWait(void (*fn)(void *ctx), void *ctx);
// the calling task's waits on the storage task go ahead of the queue from now on, in slots of their own (D54) (D48: a recording
// writes 4 KB every 128 ms and has only 256 ms of buffer; behind a page's 1.5 s listing it lost audio
// and showed 0.0 s). It still waits for the job running then
void storageFirst();
// from a long storage job, between its steps (when it holds no file open): the first task's jobs
// waiting now run here, so a recording's writes wait for a step, not for the whole job (docs/11)
void storageService();
bool onStorage();                               // called from the storage task
bool onFeiyu();                                 // called from the feiyu task
int pending();
int queued(int which);   // jobs waiting in an inbox: 0 the feiyu task's, 1 the storage task's (diagnostics)                                  // jobs queued or running on either task

}  // namespace fy::tasks
