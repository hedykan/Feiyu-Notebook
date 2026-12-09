#include "run.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <initializer_list>

#include "../app/app.h"
#include "../bus.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../lua/lua.hpp"
#include "../mem/mem.h"
#include "../task/front.h"
#include "../task/tasks.h"

namespace fy::run {

void markBaseGlobals(lua_State *L);   // below: the globals before the cartridge's code runs
void freeBaseGlobals();
bool isBaseGlobal(const char *s, size_t n);

// ---------------------------------------------------------------- packs

namespace {
constexpr int MAX_PACKS = 8;
const Pack *packs[MAX_PACKS];
int npacks = 0;
}  // namespace

bool addPack(const Pack *p) {
    for (int i = 0; i < npacks; ++i)
        if (packs[i] == p) return true;
    if (npacks >= MAX_PACKS) {
        logs::put(logs::ERR, "pack table full: %d packs; %s is not registered", npacks, p->name);
        return false;
    }
    packs[npacks++] = p;
    return true;
}
int packCount() { return npacks; }
const Pack *pack(int i) { return i >= 0 && i < npacks ? packs[i] : nullptr; }
const Pack *findPack(const char *name) {
    for (int i = 0; i < npacks; ++i)
        if (!strcmp(packs[i]->name, name)) return packs[i];
    return nullptr;
}

const char *stateName(State s) {
    static const char *const N[] = {"idle", "running", "failed"};
    return N[(int)s];
}

// ---------------------------------------------------------------- the run

namespace {

struct Run {
    lua_State *L = nullptr;
    State state = State::Idle;
    char id[24] = "";
    char err[ERROR_LEN] = "";
    int fps = 30;
    uint32_t tickUs = 33333;
    uint64_t lastUs = 0;
    uint32_t ticks = 0, draws = 0, skipped = 0;
    uint32_t luaBytes = 0;
    uint32_t luaPeak = 0;   // the most Lua held during this run (kept after it ends)
    uint32_t room = 0;      // free in the game arena when Lua started (after the cartridge's files)
    uint32_t oomAsk = 0, oomLargest = 0, oomUsed = 0;   // the first allocation Lua was refused this run
    bool (*more)(uint32_t need) = nullptr;               // Program::more
    bool quiet = false;                                  // Program::quiet
    size_t moreAsk = 0;                                  // the refusal before (Lua collects, then asks again)
    void *morePtr = nullptr;
    // supervision of the current call
    uint32_t callStartUs = 0, callInstr = 0;
    // the last second's timing
    uint32_t winStartMs = 0, winSumUs = 0, winCount = 0, winMaxUs = 0, winTicks = 0;
    uint32_t avgUs = 0, maxUs = 0, tps10 = 0;   // tps10: updates per second over the last window, times 10
    // keys pressed since the last update
    struct Press {
        uint8_t code;
        char ch;
    } presses[8];
    int npresses = 0;
    // the generator (sys pack)
    uint32_t rng = 1;
    const char *saved = "";
    const Pack *open[MAX_PACKS];
    const Pack *want[MAX_PACKS];   // the packs this cartridge asked for (opened by begin)
    int nwant = 0;
    int nopen = 0;
    // a save on its way to the card
    char *saveBuf = nullptr;
    bool saving = false;
    char *savePend = nullptr;   // the newest save that came while one was on its way (its size; last wins)
    uint8_t held = 0;    // hold(): no update or draw until release() (D116); a bit per holder
};
Run R;

// a recording being played (test runs): the text, where it has got to, what it holds down
struct Replay {
    bool on = false;
    const char *at = nullptr;
    char held[12][8];
    int nheld = 0;
} RP;

// a recording being captured (live runs)
struct Capture {
    char *buf = nullptr;
    uint32_t cap = 0, n = 0;
    bool was[6] = {};
    bool full = false;      // stopped: the rest of the run is not in it (said in the recording and the log)
    uint32_t fullAt = 0;
} RC;
// the game's buttons (D125 B57): one table for btn / btnp, the held keys, recordings and replays
// (the b = x and a = Enter pairs were written out in four places)
struct Button {
    const char *name;
    uint8_t code;
    char ch;
};
const Button BUTTONS[6] = {{"left", K_LEFT, 0}, {"right", K_RIGHT, 0}, {"up", K_UP, 0},
                           {"down", K_DOWN, 0}, {"a", K_OK, 0},       {"b", K_CHAR, 'x'}};
char lowerCh(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
// a button by its name, or a one-letter key; false: neither
bool keyOf(const char *name, uint8_t &code, char &ch) {
    for (const Button &b : BUTTONS)
        if (!strcmp(b.name, name)) return code = b.code, ch = b.ch, true;
    if (!name[0] || name[1]) return false;
    code = K_CHAR, ch = lowerCh(name[0]);
    return true;
}
// a key's button name ("b" for x), nullptr for the rest
const char *buttonName(uint8_t code, char ch) {
    for (const Button &b : BUTTONS)
        if (b.code == code && (code != K_CHAR || lowerCh(ch) == b.ch)) return b.name;
    return nullptr;
}

const uint16_t *screenPal = nullptr;
int screenPalN = 0;

void *luaAlloc(void *, void *ptr, size_t osize, size_t nsize) {
    Arena &a = mem::arena(mem::GAME);
    if (!nsize) {
        if (ptr) {
            a.free(ptr);
            R.luaBytes -= (uint32_t)osize;
        }
        return nullptr;
    }
    void *p = a.realloc(ptr, (uint32_t)nsize);
    // refused: Lua collects all it can and asks again with the same block and size. Refused again,
    // the room lent by others comes in (D98: the Wi-Fi goes off for it, so only when collecting was
    // not enough)
    if (!p && R.more) {
        if (R.moreAsk == nsize && R.morePtr == ptr) {
            while (!p && R.more((uint32_t)nsize)) p = a.realloc(ptr, (uint32_t)nsize);
            R.moreAsk = 0, R.morePtr = nullptr;
        } else R.moreAsk = nsize, R.morePtr = ptr;
    }
    if (!p && !R.oomAsk) {
        R.oomAsk = (uint32_t)nsize;
        R.oomLargest = a.largestFree();
        R.oomUsed = R.luaBytes;
#ifndef ARDUINO
        if (getenv("FY_ARENA_DUMP")) {   // desktop diagnostics: where the room was when Lua was refused
            fprintf(stderr, "ARENA refused=%u (old %u)\n", (unsigned)nsize, (unsigned)osize);
            a.walk([](uint32_t off, uint32_t size, bool used, void *) {
                if ((!used && size >= 64) || size >= 2048) fprintf(stderr, "ARENA %c %6u %6u\n", used ? 'U' : 'F', (unsigned)off, (unsigned)size);
            }, nullptr);
        }
#endif
    }
    if (p) {
        R.luaBytes += (uint32_t)nsize - (ptr ? (uint32_t)osize : 0);
        if (R.luaBytes > R.luaPeak) R.luaPeak = R.luaBytes;
    }
    return p;
}

void hook(lua_State *L, lua_Debug *ar) {
    R.callInstr += 1000;
    uint32_t us = hal::us() - R.callStartUs;
    if (R.callInstr <= CALL_INSTRUCTIONS && us <= CALL_MS * 1000u) return;
    // where it is stuck: the function running now (luaL_error would name its caller)
    char where[64] = "";
    if (lua_getinfo(L, "Sl", ar) && ar->currentline > 0) snprintf(where, sizeof where, "%s:%d: ", ar->short_src, ar->currentline);
    lua_pushfstring(L, "%sthe cartridge did not return for %d ms (%d instructions): an endless loop?", where, (int)(us / 1000),
                    (int)R.callInstr);
    lua_error(L);
}

void fail(const char *msg) {
    snprintf(R.err, sizeof R.err, "%s", msg ? msg : "error");
    // with the numbers of a refused allocation: too much held, or the room in pieces (11-21: the log
    // said only "not enough memory")
    if (R.quiet) {
    } else if (R.oomAsk)
        logs::put(logs::ERR, "cart %s: %s (refused=%u largest=%u held=%u)", R.id, R.err, (unsigned)R.oomAsk,
                  (unsigned)R.oomLargest, (unsigned)R.oomUsed);
    else
        logs::put(logs::ERR, "cart %s: %s", R.id, R.err);
    R.state = State::Failed;
}

// call a global function of the cartridge if it has one; false when it failed (the run ends)
bool callGlobal(const char *name) {
    lua_State *L = R.L;
    if (lua_getglobal(L, name) != LUA_TFUNCTION) {
        lua_pop(L, 1);
        return true;
    }
    R.callStartUs = hal::us();
    R.callInstr = 0;
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        fail(lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    return true;
}

// the safe libraries (no io, os, package, debug: acceptance 4.7), then the cartridge's packs.
// These now; the rarer ones and every pack function the first time the cartridge names them
// (lazyGlobal, D99)
const luaL_Reg LIBS[] = {
    {LUA_GNAME, luaopen_base}, {LUA_MATHLIBNAME, luaopen_math}, {LUA_STRLIBNAME, luaopen_string},   // strings' methods
};
const luaL_Reg LAZY_LIBS[] = {
    {LUA_COLIBNAME, luaopen_coroutine}, {LUA_TABLIBNAME, luaopen_table}, {LUA_UTF8LIBNAME, luaopen_utf8},
};

// _G's __index (D99): a global not set yet. A pack function or a library the cartridge may use is
// made now and set in _G (the next lookup finds it there, as fast as any global); anything else is
// nil, as without it. Registering all of them up front held ~4 KB of names and table slots (desktop)
// in every run, most never used.
int lazyGlobal(lua_State *L) {
    size_t n;
    const char *name = lua_type(L, 2) == LUA_TSTRING ? lua_tolstring(L, 2, &n) : nullptr;
    if (!name) return 0;
    for (const luaL_Reg &l : LAZY_LIBS)
        if (!strcmp(l.name, name)) {
            luaL_requiref(L, l.name, l.func, 1);   // sets the global
            return 1;
        }
    for (int i = 0; i < R.nwant; ++i) {
        const Pack *k = R.want[i];
        for (int f = 0; f < k->nfns; ++f)
            if (!strcmp(k->fns[f].name, name)) {
                lua_pushcfunction(L, k->fns[f].fn);   // 3
                lua_pushvalue(L, 2);
                lua_pushvalue(L, 3);
                lua_rawset(L, 1);                      // _G[name] = it
                return 1;
            }
    }
    // a table of functions ("net" for net.chat, net.get ...): all of them, from every pack asked for
    bool made = false;
    for (int i = 0; i < R.nwant; ++i) {
        const Pack *k = R.want[i];
        for (int f = 0; f < k->nfns; ++f) {
            const char *fn = k->fns[f].name;
            if (strncmp(fn, name, n) || fn[n] != '.') continue;
            if (!made) lua_newtable(L), made = true;   // 3
            lua_pushcfunction(L, k->fns[f].fn);
            lua_setfield(L, 3, fn + n + 1);
        }
    }
    if (!made) return 0;
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, 1);
    return 1;
}

// require("enemies"): the cartridge's own enemies.lua, compiled before the run (module(); D124: up
// to CODE_FILES files, the run never reads the card); run once, its result kept for the next
// require. Nothing outside the cartridge can be named: only what module() registered is there.
constexpr const char *MODULES = "fy.modules", *LOADED = "fy.loaded";
int requireFn(lua_State *L) {
    size_t n;
    const char *name = luaL_checklstring(L, 1, &n);
    char key[32];
    if (n > 4 && !strcmp(name + n - 4, ".lua")) n -= 4;   // "enemies.lua" and "enemies" are the same file
    if (n == 0 || n >= sizeof key) return luaL_error(L, "require: \"%s\" is not a file name of this cartridge", name);
    memcpy(key, name, n), key[n] = 0;
    lua_getfield(L, LUA_REGISTRYINDEX, LOADED);   // 2
    if (lua_getfield(L, 2, key) != LUA_TNIL) {
        if (lua_toboolean(L, -1) && lua_type(L, -1) == LUA_TLIGHTUSERDATA) return luaL_error(L, "require: %s.lua requires itself (a loop)", key);
        return 1;
    }
    lua_pop(L, 1);
    if (lua_getfield(L, LUA_REGISTRYINDEX, MODULES) != LUA_TTABLE || lua_getfield(L, -1, key) != LUA_TFUNCTION)
        return luaL_error(L, "require: no %s.lua in this cartridge (a .lua file beside main.lua)", key);
    lua_pushlightuserdata(L, (void *)LOADED);   // under way: a second require of it is a loop
    lua_setfield(L, 2, key);
    lua_pushstring(L, key);
    lua_call(L, 1, 1);
    if (lua_isnil(L, -1)) lua_pop(L, 1), lua_pushboolean(L, 1);
    lua_pushvalue(L, -1);
    lua_setfield(L, 2, key);
    return 1;
}

void openLibs(lua_State *L) {
    for (const luaL_Reg &l : LIBS) {
        luaL_requiref(L, l.name, l.func, 1);
        lua_pop(L, 1);
    }
    lua_newtable(L), lua_setfield(L, LUA_REGISTRYINDEX, MODULES);
    lua_newtable(L), lua_setfield(L, LUA_REGISTRYINDEX, LOADED);
    lua_register(L, "require", requireFn);
    // nothing that reaches files or compiles text or bytecode at run time
    for (const char *g : {"dofile", "loadfile", "load"}) {
        lua_pushnil(L);
        lua_setglobal(L, g);
    }
    lua_getglobal(L, LUA_STRLIBNAME);
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
}

bool wants(const Program &p, const Pack *k) {
    if (k->always) return true;
    for (int i = 0; i < 4 && p.kits[i]; ++i)
        if (!strcmp(p.kits[i], k->name)) return true;
    return false;
}

void closeState() {
    for (int i = R.nopen - 1; i >= 0; --i)
        if (R.open[i]->close) R.open[i]->close();
    R.nopen = 0;
    if (R.L) lua_close(R.L);
    R.L = nullptr;
    freeBaseGlobals();
}

bool matches(const char *name, uint8_t code, char ch) {
    uint8_t c;
    char h;
    return keyOf(name, c, h) && c == code && (c != K_CHAR || lowerCh(ch) == h);
}

}  // namespace

bool compile(const Program &p) {
    closeState();   // a previous state, if any (the reserved save buffer stays)
    memset(R.err, 0, sizeof R.err);
    snprintf(R.id, sizeof R.id, "%s", p.id);
    R.fps = p.fps >= 1 && p.fps <= 60 ? p.fps : 30;
    R.tickUs = 1000000u / (uint32_t)R.fps;
    R.ticks = R.draws = R.skipped = 0;
    R.held = 0;
    R.winStartMs = R.winSumUs = R.winCount = R.winMaxUs = R.winTicks = R.avgUs = R.maxUs = R.tps10 = 0;
    R.npresses = 0;
    R.rng = p.seed ? p.seed : 1;
    R.saved = p.saved ? p.saved : "";
    R.more = p.more, R.moreAsk = 0, R.morePtr = nullptr;
    R.quiet = p.quiet;
    R.luaBytes = R.luaPeak = R.oomAsk = R.oomLargest = R.oomUsed = 0;
    R.room = mem::arena(mem::GAME).capacity() - mem::arena(mem::GAME).used();
    lua_State *L = lua_newstate(luaAlloc, nullptr);
    if (!L) {
        fail("not enough memory in the game arena to start Lua");
        return false;
    }
    R.L = L;
    R.state = State::Running;
    // collect early: Lua's default waits for memory to double before a new cycle, which in an
    // 80 KB arena means waiting for the wall (measured 2026-11-19: a 12 KB cartridge failed to
    // compile; generational mode did no better). A new cycle at 110%, collecting twice as fast.
    lua_gc(L, LUA_GCINC, 110, 200, 10);
    openLibs(L);
    R.nwant = 0;
    for (int i = 0; i < npacks; ++i) {
        const Pack *k = packs[i];
        if (!wants(p, k)) continue;
        R.want[R.nwant++] = k;   // its functions: lazyGlobal, but those that replace one (print) now
        for (int f = 0; f < k->nfns; ++f) {
            if (lua_getglobal(L, k->fns[f].name) != LUA_TNIL) lua_register(L, k->fns[f].name, k->fns[f].fn);
            lua_pop(L, 1);
        }
    }
    lua_pushglobaltable(L);
    lua_newtable(L);
    lua_pushcfunction(L, lazyGlobal);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_pop(L, 1);
    markBaseGlobals(L);
    lua_sethook(L, hook, LUA_MASKCOUNT, 1000);
    char chunk[40];
    snprintf(chunk, sizeof chunk, "@%s", p.chunk ? p.chunk : "main.lua");
    R.callStartUs = hal::us();
    R.callInstr = 0;
    int loaded = luaL_loadbufferx(L, p.source, p.len, chunk, "t");
    // the text is compiled: its buffer can go back before anything else is loaded
    if (p.compiled) p.compiled(p.ctx);
    if (loaded != LUA_OK) {
        fail(lua_tostring(L, -1));
        closeState();
        return false;
    }
    // what the compile left behind goes back before the sheet and the map are loaded in its place
    // (11-21, the grown mistisle on the device: Lua's peak was the compile, and the map then found
    // no room)
    lua_gc(L, LUA_GCCOLLECT);
    return true;   // the compiled chunk waits on the stack for begin()
}

bool module(const char *name, const char *source, size_t len) {
    lua_State *L = R.L;
    if (!L) return false;
    char chunk[40];
    snprintf(chunk, sizeof chunk, "@%s.lua", name);
    if (luaL_loadbufferx(L, source, len, chunk, "t") != LUA_OK) {   // [main, error]
        fail(lua_tostring(L, -1));
        closeState();
        return false;
    }
    lua_getfield(L, LUA_REGISTRYINDEX, MODULES);   // [main, fn, modules]
    lua_insert(L, -2);                             // [main, modules, fn]
    lua_setfield(L, -2, name);
    lua_pop(L, 1);                                 // [main]: begin() runs it
    lua_gc(L, LUA_GCCOLLECT);
    return true;
}

bool begin() {
    lua_State *L = R.L;
    if (!L) return false;
    for (int i = 0; i < R.nwant; ++i) {
        const Pack *k = R.want[i];
        char why[96] = "";
        if (k->open && !k->open(L, why, sizeof why)) {
            char m[ERROR_LEN];
            snprintf(m, sizeof m, "pack %s: %s", k->name, why);
            fail(m);
            closeState();
            return false;
        }
        R.open[R.nopen++] = k;
    }
    R.callStartUs = hal::us();
    R.callInstr = 0;
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
        fail(lua_tostring(L, -1));
        closeState();
        return false;
    }
    if (!callGlobal("init")) {
        closeState();
        return false;
    }
    R.lastUs = 0;
    return true;
}

bool start(const Program &p) { return compile(p) && begin(); }

namespace {

// one event line of a recording: false on a bad line (why set)
bool parseEvent(const char *&p, uint32_t &tick, char *name, char &op, bool &end, char *why, int cap) {
    for (;;) {
        while (*p == '\n' || *p == '\r' || *p == ' ') p++;
        if (!*p) {
            end = true;
            return true;
        }
        if (*p != '#') break;
        while (*p && *p != '\n') p++;
    }
    end = false;
    char *e;
    long t = strtol(p, &e, 10);
    if (e == p || t < 0 || *e != ' ') {
        snprintf(why, cap, "expected <tick> <key>+|-|!");
        return false;
    }
    p = e + 1;
    int k = 0;
    while (*p && *p != '+' && *p != '-' && *p != '!' && *p != '\n' && k < 7) name[k++] = *p++;
    name[k] = 0;
    op = *p;
    if (!k || (op != '+' && op != '-' && op != '!')) {
        snprintf(why, cap, "expected <tick> <key>+|-|!");
        return false;
    }
    p++;
    bool known = k == 1;
    for (const Button &b : BUTTONS) known = known || !strcmp(b.name, name);
    if (!known) {
        snprintf(why, cap, "unknown key %s (left right up down a b, or one letter or digit)", name);
        return false;
    }
    tick = (uint32_t)t;
    return true;
}

void applyReplay() {
    for (;;) {
        const char *save = RP.at;
        uint32_t t;
        char name[8], op;
        bool end;
        char why[8];
        if (!parseEvent(RP.at, t, name, op, end, why, sizeof why) || end || t != R.ticks) {
            RP.at = save;   // a later update's event
            return;
        }
        if (op == '+' && RP.nheld < (int)(sizeof RP.held / sizeof RP.held[0])) snprintf(RP.held[RP.nheld++], 8, "%s", name);   // checked by replay()
        else if (op == '-') {
            for (int i = 0; i < RP.nheld; ++i)
                if (!strcmp(RP.held[i], name)) {
                    memmove(RP.held[i], RP.held[i + 1], (size_t)(RP.nheld - i - 1) * 8);
                    RP.nheld--;
                    break;
                }
        } else if (op == '!' && R.npresses < (int)(sizeof R.presses / sizeof R.presses[0])) {
            uint8_t code;
            char ch;
            if (keyOf(name, code, ch)) R.presses[R.npresses++] = {code, ch};
        }
    }
}

// room kept back for the release of every held key and the line that says it stopped
constexpr uint32_t CAPTURE_RESERVE = 6 * 16 + 80;

// a line into the capture; when only the reserve is left, the held keys are let go and the capture
// stops, said in it (D125 A5: it stopped quietly with keys held, and the replay held them for ever)
void emit(const char *line, int k) {
    if (RC.full) return;
    if (RC.n + (uint32_t)k + CAPTURE_RESERVE < RC.cap) {
        memcpy(RC.buf + RC.n, line, (size_t)k), RC.n += (uint32_t)k;
        return;
    }
    char end[80];
    for (int i = 0; i < 6; ++i)
        if (RC.was[i]) {
            int e = snprintf(end, sizeof end, "%u %s-\n", (unsigned)R.ticks, BUTTONS[i].name);
            memcpy(RC.buf + RC.n, end, (size_t)e), RC.n += (uint32_t)e;
            RC.was[i] = false;
        }
    int e = snprintf(end, sizeof end, "# full at update %u (%u bytes): the rest of the run is not recorded\n", (unsigned)R.ticks,
                     (unsigned)RC.cap);
    memcpy(RC.buf + RC.n, end, (size_t)e), RC.n += (uint32_t)e;
    RC.full = true, RC.fullAt = R.ticks;
}

void capture() {
    if (!RC.buf || RC.full) return;
    char line[24];
    for (int i = 0; i < 6; ++i) {
        bool now = held(BUTTONS[i].name);
        if (now != RC.was[i]) {
            int k = snprintf(line, sizeof line, "%u %s%c\n", (unsigned)R.ticks, BUTTONS[i].name, now ? '+' : '-');
            RC.was[i] = now;   // before: a full capture lets go of what it holds
            emit(line, k);
        }
    }
    // presses too (btnp), once per key and update: replayed, they give the same btnp and btn
    char seen[8][8];
    int nseen = 0;
    for (int i = 0; i < R.npresses; ++i) {
        const Run::Press &p = R.presses[i];
        char name[8];
        if (const char *n = buttonName(p.code, p.ch)) snprintf(name, sizeof name, "%s", n);
        else if (p.code == K_CHAR && p.ch > ' ' && p.ch < 127) snprintf(name, sizeof name, "%c", p.ch);
        else continue;
        bool dup = false;
        for (int j = 0; j < nseen; ++j) dup = dup || !strcmp(seen[j], name);
        if (dup || nseen >= 8) continue;
        snprintf(seen[nseen++], 8, "%s", name);
        int k = snprintf(line, sizeof line, "%u %s!\n", (unsigned)R.ticks, name);
        emit(line, k);
    }
}

// the packs' tick hooks (the tick boundary, D24); false: the run failed
bool boundary() {
    for (int i = 0; i < R.nopen; ++i) {
        const Pack *k = R.open[i];
        if (!k->tick) continue;
        char why[96] = "";
        if (!k->tick(R.L, why, sizeof why)) {
            char m[ERROR_LEN];
            snprintf(m, sizeof m, "pack %s: %s", k->name, why);
            fail(m);
            return false;
        }
    }
    return true;
}

// one update: the tick boundary, the recording's events for this tick, the capture, update(), then
// the next tick. A pack may hold the run at the boundary: no update then (true, ticks unchanged)
bool doUpdate() {
    if (!boundary()) return false;
    if (R.held) return true;
    if (RP.on) applyReplay();
    capture();
    if (!callGlobal("update")) return false;
    R.ticks++, R.winTicks++;
    R.npresses = 0;
    return true;
}

}  // namespace

void frame(uint32_t nowMs, bool live) {
    if (R.state != State::Running) return;
    if (R.held || !live) {   // held or paused: what comes from outside still comes in (a reply never waits on a pause)
        pump();
        if (R.held || R.state != State::Running) return;
    }
    uint64_t nowUs = (uint64_t)nowMs * 1000u;
    uint32_t t0 = hal::us();
    if (!live || !R.lastUs) R.lastUs = nowUs;   // paused (an overlay on top): no updates, time stands still
    else {
        int n = 0;
        while (nowUs - R.lastUs >= R.tickUs && n < MAX_CATCHUP) {
            if (!doUpdate()) {
                closeState();
                return;
            }
            n++;
            R.lastUs += R.tickUs;
            if (R.held) {   // an update asked for a pause (bank()): not even this frame's draw (D116)
                R.lastUs = 0;
                return;
            }
        }
        if (nowUs - R.lastUs >= R.tickUs) {   // too far behind: drop updates rather than spiral (D16)
            R.skipped += (uint32_t)((nowUs - R.lastUs) / R.tickUs);
            R.lastUs = nowUs;
        }
    }
    if (!callGlobal("draw")) {
        closeState();
        return;
    }
    R.draws++;
    uint32_t us = hal::us() - t0;
    if (!R.winStartMs) R.winStartMs = nowMs;
    R.winSumUs += us, R.winCount++;
    if (us > R.winMaxUs) R.winMaxUs = us;
    if (nowMs - R.winStartMs >= 1000) {
        R.avgUs = R.winCount ? R.winSumUs / R.winCount : 0;
        R.maxUs = R.winMaxUs;
        R.tps10 = live ? R.winTicks * 10000u / (nowMs - R.winStartMs) : 0;
        R.winStartMs = nowMs, R.winSumUs = R.winCount = R.winMaxUs = R.winTicks = 0;
    }
}

void key(uint8_t code, char ch) {
    if (R.state != State::Running || R.npresses >= (int)(sizeof R.presses / sizeof R.presses[0])) return;
    R.presses[R.npresses++] = {code, ch};
}

void stop() {
    R.held = 0;
    closeState();
    releaseSaveBuffer();
    RP = Replay{};
    RC = Capture{};
    if (R.state == State::Running) R.state = State::Idle;
}

void hold() { holdFor(HOLD_HOST); }
void release() { releaseFor(HOLD_HOST); }
void holdFor(uint8_t who) {
    if (R.state == State::Running) R.held |= who;
}
void releaseFor(uint8_t who) {
    if (!(R.held & who)) return;
    R.held &= (uint8_t)~who;
    if (!R.held) R.lastUs = 0;   // time stood still: no updates to catch up
}
bool held() { return R.held != 0; }
void pump() {
    if (R.state == State::Running && R.L && !boundary()) closeState();
}
uint32_t runMs() { return (uint32_t)((uint64_t)R.ticks * 1000u / (uint32_t)R.fps); }
void failWith(const char *why) {
    if (R.state != State::Running) return;
    R.held = 0;
    fail(why);
    closeState();
}

State state() { return R.state; }
const char *error() { return R.err; }
const char *cartId() { return R.id; }
uint32_t ticks() { return R.ticks; }
int fps() { return R.fps; }
uint32_t seedNow() { return R.rng; }
uint32_t &rngState() { return R.rng; }
const char *savedText() { return R.saved; }

Stats stats() { return {R.ticks, R.draws, R.skipped, R.avgUs, R.maxUs, R.luaBytes, R.luaPeak, R.room, R.oomAsk}; }

// " refused=2048 largest=1904 held=50001": the first allocation Lua was refused in this run (it may
// have recovered by collecting garbage; the run failed if error= is there too)
static const char *oomText() {
    static char t[96];
    if (!R.oomAsk) return "";
    snprintf(t, sizeof t, " refused=%u largest=%u held=%u", (unsigned)R.oomAsk, (unsigned)R.oomLargest, (unsigned)R.oomUsed);
    return t;
}

int statusLine(char *out, int cap) {
    return snprintf(out, cap, "cart %s state=%s fps=%d ticks=%u tps=%u.%u skipped=%u tick_us=%u tick_max_us=%u lua=%u lua_peak=%u room=%u%s%s%s",
                    R.id[0] ? R.id : "-", stateName(R.state), R.fps, (unsigned)R.ticks, (unsigned)(R.tps10 / 10), (unsigned)(R.tps10 % 10),
                    (unsigned)R.skipped, (unsigned)R.avgUs,
                    (unsigned)R.maxUs, (unsigned)R.luaBytes, (unsigned)R.luaPeak, (unsigned)R.room, R.err[0] ? " error=" : "", R.err, oomText());
}

void logLine(bool err, const char *s) { logs::put(err ? logs::ERR : logs::OUT, "cart %s: %s", R.id, s); }

bool pressed(const char *name) {
    for (int i = 0; i < R.npresses; ++i)
        if (matches(name, R.presses[i].code, R.presses[i].ch)) return true;
    return false;
}

bool held(const char *name) {
    if (pressed(name)) return true;   // a press counts as held for its update (injected keys have no release)
    if (RP.on) {   // a recording plays: it alone decides
        for (int i = 0; i < RP.nheld; ++i)
            if (!strcmp(RP.held[i], name)) return true;
        return false;
    }
    uint8_t code;
    char ch;
    return keyOf(name, code, ch) && hal::keyHeld(code, ch);
}

// ---------------------------------------------------------------- saving

namespace {
constexpr int SAVE_MAX = 4096;
void (*landed)() = nullptr;

void saveJob(const char *id);

bool saveDone(const char *arg, char *, int) {
    R.saving = false;
    if (*arg) logs::put(logs::ERR, "cart %s: save: %s", R.id, arg);
    if (R.savePend) {   // a newer save came meanwhile: it goes now (also when the run has ended: the last state)
        strcpy(R.saveBuf, R.savePend);
        mem::arena(mem::GAME).free(R.savePend);
        R.savePend = nullptr;
        R.saving = true;
        if (tasks::storage(saveJob, R.id)) return true;
        R.saving = false;
        logs::put(logs::ERR, "cart %s: save: the storage task is busy", R.id);
    }
    if (R.state != State::Running && R.saveBuf) {   // the run ended while the save was on its way
        mem::arena(mem::GAME).free(R.saveBuf);
        R.saveBuf = nullptr;
        if (landed) {
            void (*f)() = landed;
            landed = nullptr;
            f();
        }
    }
    return true;
}

void saveJob(const char *id) {
    char path[fs::PATH_LEN], why[112] = "", none[1];
    snprintf(path, sizeof path, "/saves/%s/save.txt", id);
    fs::Result r = fs::write(fs::Id{fs::Who::Cart, id}, path, R.saveBuf, strlen(R.saveBuf));
    if (!r.ok()) snprintf(why, sizeof why, "%s", r.why);
    front::call(saveDone, why, none, sizeof none, 10000);
}
}  // namespace

bool saveText(const char *s, size_t n, char *why, int cap) {
    if (n >= SAVE_MAX) {
        snprintf(why, cap, "a save holds up to %d bytes (this one %u)", SAVE_MAX - 1, (unsigned)n);
        return false;
    }
    if (R.saving) {   // the one on its way lands first, this one follows it; an older waiting one is dropped
        char *p = static_cast<char *>(mem::arena(mem::GAME).alloc((uint32_t)n + 1));
        if (!p) {
            snprintf(why, cap, "no room in the game arena for the save");
            return false;
        }
        memcpy(p, s, n);
        p[n] = 0;
        if (R.savePend) mem::arena(mem::GAME).free(R.savePend);
        R.savePend = p;
        return true;
    }
    if (!R.saveBuf) R.saveBuf = static_cast<char *>(mem::arena(mem::GAME).alloc(SAVE_MAX));
    if (!R.saveBuf) {
        snprintf(why, cap, "no room in the game arena for the save");
        return false;
    }
    memcpy(R.saveBuf, s, n);
    R.saveBuf[n] = 0;
    R.saving = true;
    if (!tasks::storage(saveJob, R.id)) {
        R.saving = false;
        snprintf(why, cap, "the storage task is busy");
        return false;
    }
    return true;
}

bool saving() { return R.saving; }

void onSaveLanded(void (*fn)()) { landed = fn; }

bool reserveSave() {
    if (!R.saveBuf) R.saveBuf = static_cast<char *>(mem::arena(mem::GAME).alloc(SAVE_MAX));
    return R.saveBuf != nullptr;
}

void releaseSaveBuffer() {
    if (!R.saving && R.saveBuf) {
        mem::arena(mem::GAME).free(R.saveBuf);
        R.saveBuf = nullptr;
    }
}

// ---------------------------------------------------------------- tests and recordings

bool replay(const char *text, char *why, int cap) {
    RP = Replay{};
    if (!text) return true;
    const char *p = text;
    uint32_t last = 0, t;
    char name[8], op;
    bool end;
    auto lineOf = [&](const char *at) {
        int n = 1;   // the line breaks before at
        for (const char *q = text; q < at; ++q) n += *q == '\n';
        return n;
    };
    // what a replay can hold at once is checked here, before the run (D125 A23: past 12 held keys or
    // 8 presses an update, events were ignored as it played)
    constexpr int HELD = (int)(sizeof RP.held / sizeof RP.held[0]), PRESSES = (int)(sizeof R.presses / sizeof R.presses[0]);
    char held[HELD][8];
    int nheld = 0, npress = 0;
    uint32_t pressTick = 0;
    for (;;) {
        const char *at = p;
        if (!parseEvent(p, t, name, op, end, why, cap)) {
            char w[96];
            snprintf(w, sizeof w, "line %d: %s", lineOf(p), why);
            snprintf(why, cap, "%s", w);
            return false;
        }
        if (end) break;
        if (t < last) {
            snprintf(why, cap, "the events are not in tick order (%u after %u)", (unsigned)t, (unsigned)last);
            return false;
        }
        last = t;
        while (*at == '\n' || *at == '\r' || *at == ' ') at++;
        if (op == '+') {
            bool there = false;
            for (int i = 0; i < nheld; ++i) there = there || !strcmp(held[i], name);
            if (!there && nheld == HELD) return snprintf(why, cap, "line %d: more than %d keys held at once", lineOf(at), HELD), false;
            if (!there) snprintf(held[nheld++], 8, "%s", name);
        } else if (op == '-') {
            for (int i = 0; i < nheld; ++i)
                if (!strcmp(held[i], name)) {
                    memmove(held[i], held[i + 1], (size_t)(nheld - i - 1) * 8);
                    nheld--;
                    break;
                }
        } else {
            if (t != pressTick) pressTick = t, npress = 0;
            if (++npress > PRESSES) return snprintf(why, cap, "line %d: more than %d presses in update %u", lineOf(at), PRESSES, (unsigned)t), false;
        }
    }
    RP.on = true;
    RP.at = text;
    return true;
}

void record(char *buf, uint32_t cap) {
    RC = Capture{};
    RC.buf = buf, RC.cap = cap;
    if (buf && cap) buf[0] = 0;
}

const char *recorded(uint32_t &n, uint32_t *fullAt) {
    n = RC.n;
    if (fullAt) *fullAt = RC.full ? RC.fullAt : 0;
    if (RC.buf && RC.n < RC.cap) RC.buf[RC.n] = 0;
    return RC.buf;
}

int step(int maxUpdates, uint32_t maxUs) {
    if (R.state != State::Running) return 0;
    uint32_t t0 = hal::us();
    int n = 0;
    while (n < maxUpdates && hal::us() - t0 < maxUs && !R.held) {
        if (!doUpdate()) {
            closeState();
            break;
        }
        n++;
    }
    return n;
}

bool drawNow() {
    if (R.state != State::Running || R.held) return false;
    if (!callGlobal("draw")) {
        closeState();
        return false;
    }
    R.draws++;
    return true;
}

namespace {

struct Fnv {
    uint32_t h = 2166136261u;
    void add(const void *p, size_t n) {
        for (size_t i = 0; i < n; ++i) h = (h ^ ((const uint8_t *)p)[i]) * 16777619u;
    }
    void str(const char *s) { add(s, strlen(s)); }
};

// the value at the top of the stack, canonically: numbers, strings, booleans; tables with their
// keys sorted (depth 4); functions and other values by their type only
void digestValue(lua_State *L, Fnv &f, int depth);

int keyCompare(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

void digestTable(lua_State *L, Fnv &f, int depth, int base) {
    // keys as strings with a type prefix, sorted; values looked up again by key
    int t = lua_absindex(L, -1);
    lua_newtable(L);   // key text -> key
    int keys = lua_absindex(L, -1);
    int n = 0;
    lua_pushnil(L);
    while (lua_next(L, t) && n < 2000) {
        lua_pop(L, 1);
        bool skip = false;
        if (base && lua_type(L, -1) == LUA_TSTRING) {   // the globals: leave out what existed before the cartridge ran
            size_t kl;
            const char *ks = lua_tolstring(L, -1, &kl);
            skip = isBaseGlobal(ks, kl);
        }
        if (skip) continue;
        char k[80];
        int kt = lua_type(L, -1);
        if (kt == LUA_TSTRING) snprintf(k, sizeof k, "s:%s", lua_tostring(L, -1));
        else if (kt == LUA_TNUMBER) {
            if (lua_isinteger(L, -1)) snprintf(k, sizeof k, "i:%ld", (long)lua_tointeger(L, -1));
            else snprintf(k, sizeof k, "n:%.9g", (double)lua_tonumber(L, -1));
        } else if (kt == LUA_TBOOLEAN) snprintf(k, sizeof k, "b:%d", lua_toboolean(L, -1));
        else continue;   // tables or functions as keys: left out
        lua_pushstring(L, k);
        lua_pushvalue(L, -2);
        lua_rawset(L, keys);
        n++;
    }
    const char **names = static_cast<const char **>(lua_newuserdatauv(L, sizeof(char *) * (size_t)(n ? n : 1), 0));
    int i = 0;
    lua_pushnil(L);
    while (lua_next(L, keys) && i < n) {
        lua_pop(L, 1);
        names[i++] = lua_tostring(L, -1);   // the key text stays alive in `keys`
    }
    qsort(names, (size_t)i, sizeof(char *), keyCompare);
    for (int j = 0; j < i; ++j) {
        f.str(names[j]);
        f.add("=", 1);
        lua_pushstring(L, names[j]);
        lua_rawget(L, keys);
        lua_rawget(L, t);
        digestValue(L, f, depth + 1);
        lua_pop(L, 1);
        f.add(";", 1);
    }
    lua_pop(L, 2);   // names, keys
}

void digestValue(lua_State *L, Fnv &f, int depth) {
    char v[40];
    switch (lua_type(L, -1)) {
    case LUA_TNUMBER:
        if (lua_isinteger(L, -1)) snprintf(v, sizeof v, "%ld", (long)lua_tointeger(L, -1));
        else snprintf(v, sizeof v, "%.9g", (double)lua_tonumber(L, -1));
        f.str(v);
        break;
    case LUA_TSTRING: {
        size_t n;
        const char *s = lua_tolstring(L, -1, &n);
        f.add("\"", 1);
        f.add(s, n);
        break;
    }
    case LUA_TBOOLEAN: f.str(lua_toboolean(L, -1) ? "true" : "false"); break;
    case LUA_TTABLE:
        if (depth >= 4) f.str("{...}");
        else {
            f.add("{", 1);
            digestTable(L, f, depth, 0);
            f.add("}", 1);
        }
        break;
    default: f.str(lua_typename(L, lua_type(L, -1)));
    }
}

}  // namespace

// The names of the globals that exist before the cartridge's code runs (libraries, packs), as
// sorted FNV-1a hashes in the game arena: a Lua table of them would take ~6 KB of the cartridge's
// memory, this takes 4 bytes a name.
uint32_t *baseHash = nullptr;
int nbase = 0;

uint32_t nameHash(const char *s, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

int hashCompare(const void *a, const void *b) {
    uint32_t x = *static_cast<const uint32_t *>(a), y = *static_cast<const uint32_t *>(b);
    return x < y ? -1 : x > y ? 1 : 0;
}

void freeBaseGlobals() {
    if (baseHash) mem::arena(mem::GAME).free(baseHash);
    baseHash = nullptr;
    nbase = 0;
}

void markBaseGlobals(lua_State *L) {
    freeBaseGlobals();
    int n = 0;
    lua_pushglobaltable(L);
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) == LUA_TSTRING) n++;
    }
    // and what lazyGlobal makes when it is first named (D99): there before the cartridge, too
    int lazy = (int)(sizeof LAZY_LIBS / sizeof LAZY_LIBS[0]);
    for (int i = 0; i < R.nwant; ++i) lazy += R.want[i]->nfns;
    n += lazy;
    if (n && (baseHash = static_cast<uint32_t *>(mem::arena(mem::GAME).alloc((uint32_t)n * 4)))) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            lua_pop(L, 1);
            if (lua_type(L, -1) == LUA_TSTRING && nbase < n) {
                size_t kl;
                const char *ks = lua_tolstring(L, -1, &kl);
                baseHash[nbase++] = nameHash(ks, kl);
            }
        }
        for (const luaL_Reg &l : LAZY_LIBS)
            if (nbase < n) baseHash[nbase++] = nameHash(l.name, strlen(l.name));
        for (int i = 0; i < R.nwant; ++i)
            for (int f = 0; f < R.want[i]->nfns && nbase < n; ++f) {
                const char *fn = R.want[i]->fns[f].name, *dot = strchr(fn, '.');   // net.chat: the table net
                baseHash[nbase++] = nameHash(fn, dot ? (size_t)(dot - fn) : strlen(fn));
            }
        qsort(baseHash, (size_t)nbase, 4, hashCompare);
    }
    lua_pop(L, 1);
}

bool isBaseGlobal(const char *s, size_t n) {
    uint32_t h = nameHash(s, n);
    return baseHash && bsearch(&h, baseHash, (size_t)nbase, 4, hashCompare);
}

uint32_t stateDigest() {
    if (!R.L) return 0;
    lua_State *L = R.L;
    Fnv f;
    lua_pushglobaltable(L);
    digestTable(L, f, 0, 1);
    return f.h;
}

uint32_t screenDigest() {
    Fnv f;   // the colours, a row at a time: the same digest whichever layout the frame has (D144)
    uint16_t tmp[W];
    for (int y = 0; y < H; ++y) f.add(app().screen().row(y, tmp), sizeof tmp);
    return f.h;
}

int check(const char *expr, char *detail, int cap) {
    detail[0] = 0;
    if (!R.L) {
        snprintf(detail, cap, "no cartridge state");
        return -1;
    }
    lua_State *L = R.L;
    char src[300];
    snprintf(src, sizeof src, "return (%s)", expr);   // expr: up to 119 characters (run's --assert)
    R.callStartUs = hal::us();
    R.callInstr = 0;
    if (luaL_loadbufferx(L, src, strlen(src), "=assert", "t") != LUA_OK || lua_pcall(L, 0, 1, 0) != LUA_OK) {
        snprintf(detail, cap, "%s", lua_tostring(L, -1));
        lua_pop(L, 1);
        return -1;
    }
    int ok = lua_toboolean(L, -1);
    lua_pop(L, 1);
    // the values of the names it uses, for the report
    int n = 0;
    static const char *const KW[] = {"and", "or", "not", "nil", "true", "false"};
    for (const char *p = expr; *p && n < cap - 1;) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || *p == '_') {
            const char *b = p;
            while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.') p++;
            char name[48];
            int k = (int)(p - b) < 47 ? (int)(p - b) : 47;
            memcpy(name, b, k);
            name[k] = 0;
            bool kw = false;
            for (const char *w : KW) kw = kw || !strcmp(w, name);
            // each name once, matched whole (11-21: "A" was skipped when "AN=" was there already)
            char seen[52];
            snprintf(seen, sizeof seen, " %s=", name);
            if (kw || strstr(detail, seen) || (!strncmp(detail, seen + 1, strlen(seen + 1)))) continue;
            snprintf(src, sizeof src, "return %s", name);
            if (luaL_loadbufferx(L, src, strlen(src), "=value", "t") == LUA_OK && lua_pcall(L, 0, 1, 0) == LUA_OK) {
                if (lua_istable(L, -1))   // a table says how long it is, not where it is
                    n += snprintf(detail + n, cap - n, "%s%s=table(#%d)", n ? " " : "", name, (int)luaL_len(L, -1));
                else {
                    const char *v = luaL_tolstring(L, -1, nullptr);
                    n += snprintf(detail + n, cap - n, "%s%s=%s", n ? " " : "", name, v);
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            } else lua_pop(L, 1);
        } else p++;
    }
    return ok;
}

bool exec(const char *src, char *why, int cap) {
    if (!R.L) return snprintf(why, cap, "no cartridge state"), false;
    lua_State *L = R.L;
    R.callStartUs = hal::us();
    R.callInstr = 0;
    if (luaL_loadbufferx(L, src, strlen(src), "=setup", "t") != LUA_OK || lua_pcall(L, 0, 0, 0) != LUA_OK) {
        snprintf(why, cap, "%s", lua_tostring(L, -1));
        lua_pop(L, 1);
        return false;
    }
    return true;
}

void setScreenPalette(const uint16_t *pal, int n) { screenPal = pal, screenPalN = pal ? n : 0; }
const uint16_t *screenPalette(int &n) {
    n = R.state == State::Running ? screenPalN : 0;
    return n ? screenPal : nullptr;
}

}  // namespace fy::run
