// The command table (FOUNDATION 2.2, D13). Every command is described once: name, arguments,
// who may call it, category, summary, description, examples and handler. From that one
// description come
//   - dispatch: run() for the serial console and the agent's `sh` (same parser, any task);
//   - help and help <name>;
//   - the manuals under /docs (README.md index, cmd/<name>.md), generated on read (manual.cpp);
//   - lookups for later milestones: find() / check() for the save-time check of a cartridge
//     (M3/M4) and invoke() with ready-split arguments for the Lua bindings of `cart` commands (M4).
//
// Results (the contract the agent relies on): a command writes data lines and ends with exactly
// one status line, "OK[ detail]" or "ERR <kind>: <reason>". Data lines of files and listings
// start with "| " ("+ " continues a line too long for one output line).
//
// Where a command runs. F_FRONT commands touch UI state and run on the front task (from another
// task the call is queued there and waited for). A handler that needs the card returns
// Res::Defer when called on the front task (which never waits for the card): from the front task
// the command is then queued to the storage task and its output (status line included) arrives
// later on the console; from any other task it runs on the storage task while the caller waits.
#pragma once
#include <stdint.h>

#include "../fs/fs.h"

namespace fy::cmd {

constexpr int LINE = 224;        // longest output line (the console's line)
constexpr int MAX_ARGS = 6;
constexpr int BUF = 256;         // parsed arguments of one command line (on the stack)
constexpr int LONG_LINE = 4096;  // a longer line is parsed in a block of its own, up to this
constexpr uint32_t FRONT_TIMEOUT_MS = 2000;   // a call queued to the front task from another task

// who may call a command (bits)
enum : uint8_t { HUMAN = 1, AGENT = 2, CART = 4 };
uint8_t whoBit(fs::Who w);   // System counts as everyone

enum class Cat : uint8_t { Ui, Files, Run, System, Debug, Count };
const char *catName(Cat c);    // ui files run system debug
const char *catTitle(Cat c);   // the heading in the manuals

// Word: one token ("quoted" may hold spaces). Int: a whole number. Text: the rest of the line
// (\n \t \\ \" escapes; one pair of enclosing quotes dropped). Line: the rest of the line as is
// (a command line). Text and Line come last.
enum class Kind : uint8_t { Word, Int, Text, Line };
const char *kindName(Kind k);

struct Arg {
    const char *name;
    Kind kind;
    bool optional;   // optional arguments follow the required ones
    const char *about;
};

enum class Res : uint8_t {
    Ok,       // status line written
    Failed,   // status line written
    Defer,    // handler only: run me on the storage task
    Queued,   // the command went to another task; its status line comes later
};
const char *resName(Res r);   // ok failed defer queued

// Output of a command: whole lines without '\n'
class Out {
public:
    virtual ~Out() {}
    virtual void line(const char *s) = 0;
    // the result is for a person to look at before more is done (D125 S1: pix style's anchors): the
    // mascot's round stops after it and she reports in words
    bool review = false;
    void fmt(const char *f, ...) __attribute__((format(printf, 2, 3)));   // one line, cut at LINE bytes
};

struct Cmd;

// One invocation: the command, who calls it, its arguments and where its output goes.
struct Call {
    const Cmd *cmd = nullptr;
    fs::Id id;
    Out *out = nullptr;
    int argc = 0;
    const char *argv[MAX_ARGS] = {};
    bool said = false;   // the status line was written

    bool has(int i) const { return i < argc; }
    const char *arg(int i, const char *def = "") const { return i < argc && argv[i] ? argv[i] : def; }
    int num(int i, int def) const;
    void line(const char *s) { out->line(s); }
    void fmt(const char *f, ...) __attribute__((format(printf, 2, 3)));
    Res ok(const char *f = nullptr, ...) __attribute__((format(printf, 2, 3)));            // "OK[ ...]"
    Res fail(const char *kind, const char *f, ...) __attribute__((format(printf, 3, 4)));  // "ERR kind: ..."
    Res fsErr(const fs::Result &r);   // "ERR <fs error>: <why>"; Defer for Err::WouldBlock
};

using Handler = Res (*)(Call &c);

enum Flag : uint8_t {
    F_FRONT = 1,   // runs on the front task (UI state, settings, the radio)
    F_LOOK = 2,    // only looks: reads, changes and runs nothing (D125 S5: her "only looked" step, from here)
    F_FEIYU = 4,   // waits (for the network, or for a person to answer): runs on the feiyu task, typed or hers
};

struct Cmd {
    const char *name;
    const Arg *args;
    uint8_t nargs;
    uint8_t who;        // HUMAN | AGENT | CART
    Cat cat;
    uint8_t flags;
    const char *summary;    // one line, for the index
    const char *details;    // paragraphs ('\n' separated)
    const char *examples;   // one command line per line, at least one; "  # ..." after it explains
    Handler fn;
};

// ---- the table

// Register a table of commands (const, in flash). Core tables are added by the console
// (registerCommands); game/ adds its own the same way. A table is added once (repeats ignored).
bool addTable(const Cmd *cmds, int n);
int count();                    // all registered commands
const Cmd *at(int i);           // registration order
const Cmd *find(const char *name);
int minArgs(const Cmd &c);
int maxArgs(const Cmd &c);
bool indexed(const Cmd &c);     // in the index: not Cat::Debug
// A description is complete: name, summary, details, an example that starts with the name, and
// arguments with names and abouts, optional ones last. why says what is missing.
bool valid(const Cmd &c, char *why, int cap);

// Save-time check (M3/M4): the command exists, `who` may call it and it takes nargs arguments.
enum class Check : uint8_t { Ok, Unknown, Denied, Arity };
Check check(const char *name, int nargs, uint8_t who, char *why, int cap);

// ---- running

// A command line as `id` (console, agent sh, xtask). Writes the output and the status line to out.
Res run(const char *line, const fs::Id &id, Out &out);
// The same with the arguments already split (the Lua bindings of `cart` commands, M4): no parsing,
// the same permission, arity and task rules. argv strings must stay valid until it returns.
Res invoke(const Cmd &c, int argc, const char *const *argv, const fs::Id &id, Out &out);

// Where queued output goes (front task deferrals, xtask): the console. Set by the console.
void setConsole(Out *out);
Out *console();

// Data lines of a read or listing: "<tag> <path>[ from=<n>]" before the first one (tag may be
// null: no header), then "| text", continued with "+ " past LINE bytes; a cut never splits a
// UTF-8 character.
class LineSink : public fs::Sink {
public:
    LineSink(Out &out, const char *tag, const char *path, int start);
    void put(const char *s, size_t n, bool eol) override;
    void header();
    void flush();   // a last part without its end of line

private:
    Out &out_;
    const char *tag_, *path_;
    int start_;
    bool said_ = false;
    char buf_[LINE];
    size_t len_ = 0;
    void reset(char c);
    void emit();
};

// ---- manuals (manual.cpp)

void writeIndex(fs::TextOut &o, bool debug);     // the command index of README.md (debug: the debug commands)
void writeManual(fs::TextOut &o, const Cmd &c);  // /docs/cmd/<name>.md
void writeUsage(fs::TextOut &o, const Cmd &c);   // "go <route>", "read <path> [start] [count]"
void registerDocs();                              // /docs on the file tree

}  // namespace fy::cmd
