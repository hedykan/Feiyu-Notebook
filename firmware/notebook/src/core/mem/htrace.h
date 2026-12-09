// Heap tracing for the memory hunt (11-21): which allocations are alive at the free heap's lowest
// point while it is on. Only in a build against libs with CONFIG_HEAP_TRACING_STANDALONE (the
// debug libs, `make flash ESP32_LIBS=.../heaptrace`); elsewhere every call says so and does nothing.
// The records and the sampling task's stack come from the game arena (nothing from the heap).
#pragma once
#include <stdint.h>

namespace fy::htrace {

bool available();
bool start(char *why, int cap);   // records every allocation from now; a task samples the free heap
void stop();
// one line a live allocation at the lowest point: "HT <size> <pc> <pc> ..." after a head line
using LineFn = void (*)(const char *line, void *ctx);
void dump(LineFn fn, void *ctx);

}  // namespace fy::htrace
