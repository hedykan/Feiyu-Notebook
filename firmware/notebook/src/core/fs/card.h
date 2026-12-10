// The TF card, seen from the storage task (D35): the only code that touches it. Paths here are
// card paths under our folder ("/feiyu-notebook/tmp/a.txt"); fs.h maps the file tree onto them and checks
// permissions first. Everything except state() / bytes() runs on the storage task.
//
// Safe write (D38). FAT cannot rename over an existing file, so a write is:
//   1. write X.fy-new, fsync, close          (power cut: X intact; the boot deletes X.fy-new)
//   2. rename X -> X.fy-old                  (cut: X missing, both complete; the boot renames X.fy-new -> X)
//   3. rename X.fy-new -> X                  (cut: X new; the boot deletes X.fy-old)
//   4. delete X.fy-old
// A new file skips 2 and 4 (a lone X.fy-new without X.fy-old is an unfinished create: deleted).
// Logs are the one exception: they are appended (and rotated by rename), never rewritten.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "fs.h"

namespace fy::card {

enum class State : uint8_t { Starting, Off, Absent, Mounted, Failed };
State state();                    // any task
const char *stateName(State s);   // starting off absent mounted failed
uint64_t bytes();                 // capacity, 0 when not mounted

constexpr const char *ROOT = "/feiyu-notebook";   // its own folder, apart from FeiyuOS's /feiyu (D55)
constexpr const char *TEMP_SUFFIX = ".fy-new", *OLD_SUFFIX = ".fy-old";
bool reservedName(const char *path);   // ends in one of the suffixes

// storage task only below
void boot();                      // mount unless switched off, lay out /feiyu-notebook/, finish or drop leftovers
void setOn(bool on);              // sd on / off: kept across reboots (hal::keepSet) and applied now
bool usable(fs::Result &r);       // mounted; otherwise r says why

using Source = fs::Source;        // bytes for a write

fs::Result readTo(const char *path, fs::LineWindow &w, uint32_t *more);   // more: bytes after the window
// cut (tests, `sd cut`): 1 stops after step 1, 2 after step 2, as a power cut would
fs::Result writeSafe(const char *path, Source &src, int cut = 0);
fs::Result edit(const char *path, const char *oldText, size_t oldLen, const char *newText, size_t newLen);
fs::Result list(const char *path, fs::Sink &sink);
fs::Result remove(const char *path);
// The trash (D147): the file at path (when there is one, and not a folder) into the folder dir as
// NNNN-<flat>: moved (a removal: it is gone from path then) or copied (before an overwrite). At most
// perName of one flat name and total in all are kept, the oldest going first. kept: the card path it
// went to, "" when there was nothing to keep. Its failure is the caller's to weigh (an overwrite goes on).
fs::Result keep(const char *path, const char *dir, const char *flat, bool move, int perName, int total, char *kept, int cap);
fs::Result rename(const char *from, const char *to);   // a file, at once (the target must not exist)
fs::Result append(const char *path, const char *s, size_t n, uint32_t cap);   // past cap: path -> path.1 first
int readSmall(const char *path, char *out, int cap);   // a whole small file, NUL-terminated; -1 on failure
// up to cap bytes from offset off; -1 when the file is missing or unreadable
int readAt(const char *path, uint32_t off, char *out, int cap);
long size(const char *path);        // bytes; -1 when missing
void cleanup();                   // the boot's pass over /feiyu-notebook/ for X.fy-new / X.fy-old

}  // namespace fy::card
