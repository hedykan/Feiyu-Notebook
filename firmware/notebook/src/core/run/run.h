// The cartridge runtime (FOUNDATION 7.6, D14-D16, D48): one Lua 5.4 state that lives in the game
// arena while a cartridge runs (the exclusive run state), ticking update() and draw() at the
// cartridge's fps on the front task.
//
// What a cartridge may call comes in packs (D48). A pack lists its functions once, each with its
// signature, what it does and an example; the same list registers the functions in Lua and
// writes the manual /docs/api/<pack>.md, so the two cannot drift. Core packs: gfx (M5GFX drawing),
// input (keys), sys (time, random numbers, logging), save (one small save per cartridge). The
// game adds its kits (pixel) the same way.
//
// Supervision (D14): a call into the cartridge that runs past CALL_MS of real time or
// CALL_INSTRUCTIONS Lua instructions is stopped with an error; errors (with file and line) end
// the run, go to /sys/log/err and are kept for the run page to show. Lua's memory comes from the
// game arena only (D36); running out is an error like any other.
#pragma once
#include <stddef.h>
#include <stdint.h>

struct lua_State;

namespace fy::run {

// ---- packs

struct Fn {
    const char *name;      // a global; "net.chat": chat in the table net (made when the cartridge first names it)
    int (*fn)(lua_State *L);
    const char *sig;       // "fillCircle(x, y, r, color)"
    const char *about;     // one or two sentences (Chinese, like the other manuals)
    const char *example;   // a line of Lua
};

struct Pack {
    const char *name;      // gfx input sys save pixel
    const char *title;     // one line for the index
    const char *about;     // the manual's opening paragraph
    const Fn *fns;
    int nfns;
    bool always;           // every cartridge gets it; otherwise only when the program asks for it (kit)
    // optional hooks around a run: open after the functions are registered (set up state, may
    // fail with why), close when the run ends
    bool (*open)(lua_State *L, char *why, int cap);
    void (*close)();
    // optional: the tick boundary, before each update and while the run is held or paused: what came
    // from outside since (a request's reply, D141) goes into Lua here, so an update sees it at a tick
    // boundary only (D24). false with why: the run fails
    bool (*tick)(lua_State *L, char *why, int cap);
};

bool addPack(const Pack *p);   // before App::begin (registration order = manual order)
int packCount();
const Pack *pack(int i);
const Pack *findPack(const char *name);
void registerDocs();           // /docs/api/README.md and /docs/api/<pack>.md
void registerCore();           // the core packs (gfx input sys save) and their manuals

// ---- a run

constexpr uint32_t CALL_MS = 1500;                  // one call into the cartridge, real time (device)
constexpr uint32_t CALL_INSTRUCTIONS = 20000000;    // and in Lua instructions (deterministic: the desktop's clock is simulated)
constexpr int MAX_CATCHUP = 2;                      // updates per frame when the frames fall behind
constexpr int ERROR_LEN = 160;

struct Program {
    char id[24];                // the cartridge
    const char *chunk;          // "main.lua": error messages name it
    const char *source;         // the Lua text (any size; kept by the caller until compiled() is called)
    size_t len;
    void (*compiled)(void *ctx);   // optional: the text has been compiled and is no longer read (free it)
    void *ctx;
    int fps;
    const char *kits[4];        // packs beyond the `always` ones, by name (nullptr-terminated)
    const char *saved;          // the save file's text ("" when none), parsed by the save pack
    uint32_t seed;              // the random number generator's seed (D24)
    // optional: Lua was refused need bytes; true when the game arena got more room (D98: memory lent
    // while a person plays), and the allocation is tried again
    bool (*more)(uint32_t need);
    // her test runs: a failure is hers to read in the report (and the chat), not /sys/log/err's
    // (11-22: a few hundred of them buried a person's errors past what a read shows)
    bool quiet;
};

enum class State : uint8_t { Idle, Running, Failed };
const char *stateName(State s);   // idle running failed

// front task
bool start(const Program &p);         // compile, open packs, run the top level and init(); false: error()
// after compile(): another of the cartridge's files (name without ".lua"), compiled now and run the
// first time the game requires it (D124); false: a syntax error, the run failed (error())
bool module(const char *name, const char *source, size_t len);
// the same in two steps, so a cartridge's assets can be read into the arena after its text is
// compiled and freed (the compile is the run's memory peak): compile() builds the state and the
// chunk; begin() opens the packs (the pixel kit wants its sheet by then), runs the top level, init()
bool compile(const Program &p);
bool begin();
void frame(uint32_t nowMs, bool live);   // the run page, once per frame: updates when live, then draw()
void key(uint8_t code, char ch);      // a key press for btnp()/btn() (the run page passes them on)
void stop();                          // close the state; everything it allocated returns to the arena

// A pause between updates that a pack asks for (D116: bank() reads sprites from the card): no
// update and no draw until the host calls release(). The ticks do not move while held, so a run or
// a test stays deterministic; time stands still as when paused (nothing to catch up afterwards).
void hold();                          // from a pack, during an update
void release();                       // the host: what was asked for is there
bool held();
// the same for a pack that holds the run itself (the net pack in a test run: a request is finished
// before the next update); each holder its own bit, the run held while any is
constexpr uint8_t HOLD_HOST = 1, HOLD_NET = 2;
void holdFor(uint8_t who);
void releaseFor(uint8_t who);
void pump();                          // the host, while held or paused: the packs' tick hooks run (nothing else)
uint32_t runMs();                     // the run's time: ticks / fps, in ms (deterministic, D24)
void failWith(const char *why);       // the host's error ends the run (state Failed, the state closed)

State state();
const char *error();                  // the error that ended the last run ("" when none)
const char *cartId();                 // the cartridge running (or last run)
uint32_t ticks();                     // updates since start: time() == ticks / fps

struct Stats {
    uint32_t ticks, draws, skipped;   // skipped: updates dropped to catch up (D16)
    uint32_t tickUsAvg, tickUsMax;    // update + draw, over the last second
    uint32_t luaBytes;                // memory Lua holds now
    uint32_t luaPeak, room;           // the most it held this run, and what it could have (the game arena after the kit)
    uint32_t oomAsk;                  // the first allocation refused (0: none)
};
Stats stats();
int statusLine(char *out, int cap);   // one line for /sys/status

// ---- test runs and recordings (M5)
//
// A recording is text, one event a line ('#' starts a comment), in tick order:
//   <tick> <key>+    held from this update on          <tick> <key>-    released
//   <tick> <key>!    pressed once (btnp and btn for that update only)
// keys: left right up down a b, or one letter or digit. While a recording plays, btn/btnp see
// only it (the keyboard is ignored), so the same recording gives the same run anywhere.
bool replay(const char *text, char *why, int cap);   // checks the whole text first; nullptr text: none
void record(char *buf, uint32_t cap);                 // capture what is held and pressed, update by update
// the capture so far (nullptr when none); fullAt: the update it stopped at, full, or 0
const char *recorded(uint32_t &n, uint32_t *fullAt = nullptr);
// Updates without drawing, as fast as allowed: at most maxUpdates, stopping after maxUs. Returns
// the updates done; the run may have failed meanwhile (state()).
int step(int maxUpdates, uint32_t maxUs);
bool drawNow();                       // one draw() into the frame buffer (a test's last frame)
uint32_t stateDigest();               // FNV-1a of the cartridge's own globals, canonically written
uint32_t screenDigest();              // FNV-1a of the frame's RGB565 pixels, row by row
// An assertion over the cartridge's globals: 1 true, 0 false, -1 error. detail: "score=3 x=112".
int check(const char *expr, char *detail, int cap);
// Lua run once in the cartridge's state (a test's --setup: put the game in a scene); false with why
bool exec(const char *src, char *why, int cap);

// The running cartridge's palette (the pixel kit sets it): /sys/screen can then name every pixel
// by its palette index, losslessly.
void setScreenPalette(const uint16_t *pal, int n);
const uint16_t *screenPalette(int &n);

// for packs
uint32_t seedNow();                   // the generator's state (sys pack)
void logLine(bool err, const char *s);   // a cartridge's output: /sys/log/out or /sys/log/err
bool pressed(const char *name);       // btnp(): pressed since the last update
bool held(const char *name);          // btn(): held now
int fps();
const char *savedText();              // the save file's text given at start
// Saving is asynchronous: the text goes to the storage task, which writes /saves/<id>/save.txt.
bool saveText(const char *s, size_t n, char *why, int cap);
bool saving();                        // a save is on its way: its buffer stays until it lands
// called once (front task) when the last save of a run that has ended landed and its buffer
// left the game arena; set by whoever waits for the arena to be whole (the cartridge store)
void onSaveLanded(void (*fn)());
// The save buffer, taken when the program's text has been compiled and freed (the cartridge runner
// does it then): it lands where the text was, near the arena's start, so that a save still on its
// way when the run ends never splits the space behind it, and the compile (the run's memory peak)
// does not carry it.
bool reserveSave();
void releaseSaveBuffer();             // after a run: give the save buffer back (once no save is on its way)

}  // namespace fy::run
