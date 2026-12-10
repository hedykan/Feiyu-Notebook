// The file tree (FOUNDATION 2.1, 3; D9-D12, D33, D35, D38). One namespace of paths for people
// (keys, serial), the agent and cartridges; permissions are enforced here, by identity.
//
//   /carts /saves /agent /tmp /config /secrets   on the TF card under /feiyu-notebook/ (card path = "/feiyu-notebook" + path)
//   /docs                                         read-only manuals, generated on read (core/cmd)
//   /sys/page /sys/screen /sys/status             virtual: generated on the front task between frames
//   /sys/log/out /sys/log/err /sys/log/boot       virtual views of size-capped files in /feiyu-notebook/log/
//
// Nothing outside /feiyu-notebook/ on the card is ever read, listed or written.
//
// Threads. Only the storage task touches the card (D35). The calls below block their caller
// until the work is done: card work runs on the storage task, /sys/page /sys/screen /sys/status
// on the front task. The front task never waits for the card: for a path on the card it gets
// Err::WouldBlock and hands the work to the storage task as a job (tasks::storage), hearing back
// through Bus::post or the console. Any other task (the agent) simply calls and waits.
//
// Writes go to a temp file that replaces the old one by renames (writeSafe in card.h); a power
// cut leaves the old or the new file, and the boot cleans up or completes what it finds.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "stream.h"

namespace fy::fs {

enum class Who : uint8_t { Human, Agent, Cart, System };
struct Id {
    Who who = Who::Human;
    const char *cart = nullptr;   // Who::Cart: the cartridge it runs as (rules in M4)
    bool structured = false;      // the write comes from a command made for the file (mset on a map): file policies let it through
};
const char *whoName(Who w);
bool whoByName(const char *name, Who &out);   // human, agent, cart, system

enum class Err : uint8_t { Ok, Denied, BadPath, NotFound, IsDir, NotDir, NoCard, NotFoundText, NotUnique, LowBattery, WouldBlock, IO, Busy, Exists, UseCommands };
const char *errName(Err e);

struct Result {
    Err err = Err::Ok;
    char why[112] = "";   // for people and the agent; never holds file content
    int line = 0;         // edit: line of the change; write: lines written
    uint32_t bytes = 0;   // write / edit: bytes now in the file
    bool ok() const { return err == Err::Ok; }
};

constexpr int PATH_LEN = 96;            // longest file tree path
constexpr int READ_DEFAULT_LINES = 200; // count 0 asks for this many (the reader may ask for any number)

struct ReadEnd {
    int start = 1;        // first line asked for
    int lines = 0;        // lines delivered
    int next = 0;         // first line not delivered; 0 when the end was reached
    uint32_t more = 0;    // bytes after the last line delivered
};
// "[truncated: 1234 bytes after line 200; continue with: read /x 201 200]", or "" at the end
int truncMarker(char *out, int cap, const char *path, const ReadEnd &e, int count);

Result read(const Id &id, const char *path, int start, int count, Sink &sink, ReadEnd *end = nullptr);
Result write(const Id &id, const char *path, const char *data, size_t n);
// the same, the content produced piece by piece (a file too big to hold in memory first);
// sizeHint is what the low-battery rule (D38) weighs
Result writeFrom(const Id &id, const char *path, Source &src, size_t sizeHint);
Result edit(const Id &id, const char *path, const char *oldText, size_t oldLen, const char *newText, size_t newLen);
Result list(const Id &id, const char *path, Sink &sink);   // one entry per line: "name size" or "name/"
Result remove(const Id &id, const char *path);
Result rename(const Id &id, const char *from, const char *to);   // a file, at once; the target must not exist
// a file of numbered text lines, n bytes (test data: the 64 KB read of acceptance 1.9)
Result fill(const Id &id, const char *path, uint32_t n);
// a write that stops where a power cut would (card.h): 1 after the temp file, 2 after the old one
// moved aside; for testing the boot cleanup (`sd cut`)
Result writeCut(const Id &id, const char *path, const char *data, size_t n, int cut);

// Byte access to files on the card (the agent's conversation window): a write appended to the end
// (no temp file: like the logs, a cut loses at most the last append), and bytes read from an
// offset. Same permissions as write / read. size: bytes, -1 when missing (r says why).
Result append(const Id &id, const char *path, const char *data, size_t n);
int readAt(const Id &id, const char *path, uint32_t off, char *buf, int cap, Result &r);
long size(const Id &id, const char *path, Result &r);

bool onCard(const char *path);    // the path needs the card (the front task must hand it over)

// D38: with the battery low and no charger, writes over LOW_BATTERY_BYTES are refused
constexpr int LOW_BATTERY_PERCENT = 10;
constexpr uint32_t LOW_BATTERY_BYTES = 4096;
void setPower(int batteryPercent, bool charging);   // the front task passes on what it reads

// after a write, edit or remove succeeds (on the storage task): path, line of the change (0: none)
using ChangeFn = void (*)(const char *path, int line);
void onChange(ChangeFn fn);

// Secrets (D33): not part of the tree for anyone. Only device-internal code (network) reads
// one, by name, through here; nothing in this path logs or prints. Not from the front task.
// Returns the length, or -1 (missing, no card, bad name, or too long for cap).
int secret(const char *name, char *out, int cap);
// Setting them: only the `secret` command (people, on the serial console) calls these; the value
// is never logged or echoed. n == 0 removes the secret. Not from the front task.
bool secretName(const char *name);                                  // [A-Za-z0-9._-], no leading dot, <= 40
Result setSecret(const char *name, const char *value, size_t n);
Result listSecrets(Sink &sink);                                     // "name bytes" per line
uint32_t secretsVersion();   // any task: moves on each change (setSecret), so a cache of which are set can tell

// virtual files: /sys/<name>, registered by whoever produces them (core/app). gen runs on the
// front task; query is what followed '?' in the path ("" when none); return false with why set
// for a bad query. about is one line for the manuals.
using GenFn = bool (*)(TextOut &out, const char *query, char *why, int cap);
void registerSys(const char *name, GenFn gen, const char *about);
int sysCount();
const char *sysName(int i);
const char *sysAbout(int i);

// /docs: read-only files generated on read by whoever registers them (core/cmd/manual.cpp: the
// manuals come from the command table, so they cannot drift from it; game/ adds the cartridge
// format). Paths are under /docs: "/README.md", "/cmd/go.md"; files of one folder are listed
// together. Up to 4 providers, listed in registration order.
struct Docs {
    int (*count)();
    bool (*path)(int i, char *out, int cap);
    void (*gen)(int i, TextOut &out);
};
void registerDocs(const Docs *docs);

// a path split into its mount (internal; exposed for tests)
enum Mount : uint8_t { M_ROOT, M_CARTS, M_ASSETS, M_SAVES, M_AGENT, M_TMP, M_CONFIG, M_SECRETS, M_DOCS, M_SYS, M_COUNT };
struct Path {
    char p[PATH_LEN];     // normalized: "/", "/tmp", "/tmp/a.txt"
    char query[48];       // after '?', /sys only
    Mount mount = M_ROOT;
    uint8_t restAt = 0;   // where the part within the mount starts
    const char *rest() const { return p + restAt; }   // "" or "/a.txt"
};
const char *mountName(Mount m);    // "carts" ... ("" for the root)
const char *mountAbout(Mount m);   // one line for the manuals
bool parse(const char *in, Path &out, char *why, int cap);
enum class Op : uint8_t { Read, Write, List };
bool allowed(const Id &id, const Path &p, Op op, char *why, int cap);

// File policies (D125 S5): a kind of file someone may not touch in some way, said once here and
// kept by the file tree for every caller (the mascot's tools, the console, a cartridge), instead of
// each caller checking names. pattern: a path with "*" for one name ("/carts/*/assets/map.txt").
// A refused write is Err::UseCommands with how; a write with Id::structured passes.
struct Policy {
    const char *pattern;
    uint8_t who;        // bit (1 << Who) for each identity it binds
    Op op;              // Write: only structured writes; Read: not read at all
    const char *how;    // what to do instead, for the error
};
bool addPolicy(const Policy &p);   // at startup; false (said) when the table is full
// the policy that refuses id this op on path; why gets its how (false: none does)
bool refuses(const Id &id, const char *path, Op op, char *why, int cap);
// a check that needs the file's own content to decide (D128: a cartridge talked over is not made into
// yet): true refuses the write with why; set once at startup
void setWriteGuard(bool (*guard)(const Id &id, const char *path, char *why, int cap));

}  // namespace fy::fs
