// Logs and the boot record (D39). /sys/log/out and /sys/log/err are the global standard output
// and error; /sys/log/boot has one line per boot with its reset reason. Lines wait in small RAM
// buffers and reach the card in few, small appends (card safety: no write per line). Each file is
// capped; past the cap it is renamed to <name>.1 (one older generation is kept) and starts again.
// Without a card the lines stay in RAM (newest dropped when full) and are what the reader gets.
// Never give these anything from /secrets.
#pragma once
#include <stdint.h>

#include "stream.h"

namespace fy::logs {

enum Stream : uint8_t { OUT, ERR, BOOT, STREAMS };
constexpr uint32_t CAP_BYTES[STREAMS] = {16 * 1024, 16 * 1024, 4 * 1024};
constexpr int LINE = 200;   // a log line, its time stamp in; longer is cut and marked (D125 R6)
constexpr int RAM_BYTES[STREAMS] = {640, 512, 256};   // lines waiting for the card (all of them without one)
static_assert(RAM_BYTES[0] > LINE && RAM_BYTES[1] > LINE && RAM_BYTES[2] > LINE, "a ring holds at least one whole line");
constexpr uint32_t FLUSH_MS = 10000;         // pending lines reach the card at most this late

const char *name(Stream s);                   // out err boot
const char *cardPath(Stream s);              // /feiyu-notebook/log/<name>
bool byName(const char *n, Stream &out);

void put(Stream s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));   // any task; never blocks
void poll(uint32_t now);                     // front task, every loop: hands a flush to the storage task
void flush();                                // storage task: append what is pending
void bootRecord(const char *version, const char *reset, const char *card);   // storage task, once per boot
void ram(Stream s, fs::TextOut &out);        // lines not on the card (all of them without a card)
uint32_t dropped();

}  // namespace fy::logs
