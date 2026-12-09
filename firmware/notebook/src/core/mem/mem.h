// Memory partitioner (D36, FOUNDATION section 12). At boot, before the radio starts, the owned
// regions are carved out of the heap in one piece each and never returned; each runs an Arena.
// The reserved regions are budgets for memory that libraries take from the heap themselves
// (Wi-Fi and TLS, the card driver): their owners report what they use.
// A shared region has no block of its own: it is a budget inside its host's block, for a user
// that never runs at the same time as the host's own user, and its owner reports what it holds.
#pragma once
#include <stdint.h>

#include "arena.h"

namespace fy::mem {

enum Id : uint8_t { GAME, NET, STORAGE, AGENT, VOICE, COUNT };

// Sizes in bytes, each from a measurement (FOUNDATION section 12.1, 2026-11-18).
// GAME_KB is what is left once every other budget is kept; `make firmware GAME_KB=<n>` overrides it.
#ifndef FY_GAME_KB
// The device's 80 KB (M0). A 64-bit host (the desktop harness) gets half as much again: Lua's
// objects are made of pointers, twice as wide there (measured 2026-11-19: a cartridge's Lua takes
// ~1.5x what it takes on the device), so a cartridge fits on the desktop where it fits on the device.
// Byte data (sheets, maps, buffers) is the same size on both: for it the device's margins count.
#if UINTPTR_MAX > 0xFFFFFFFFu
#define FY_GAME_KB 120
#else
#define FY_GAME_KB 80
#endif
#endif
constexpr uint32_t GAME_BYTES = FY_GAME_KB * 1024u;
// reserve: radio 46.4 + association 11.6 + lwIP data in flight 6.4 + slack 4.8 (D40). A TLS
// connection's record buffers (17.8) were counted here until 11-22: since D79 they live in the game
// block lent to TLS, not the heap (measured since: the heap's lowest point while she works stays
// over 30 KB).
constexpr uint32_t NET_BYTES = 69 * 1024u;
// reserve: the card driver mounted with STORAGE_FILES slots, measured 17840 bytes on the device
// (M1, 2026-11-19). It includes both slots' 4 KB sector caches (CONFIG_FATFS_PER_FILE_CACHE:
// allocated at mount, not at open); an open file adds about 110 bytes, a directory being listed
// a few hundred. 20 KB keeps about 2.5 KB of that headroom.
constexpr int STORAGE_FILES = 2;                 // file slots the card is mounted with (at most open at once)
// 24 KB since 11-25: check's parsers and listings moved to the heap off the storage task's stack
// (DESIGN-pages §14.1); the 64 KB read of m1 1.9 then peaked at 22 KB
constexpr uint32_t STORAGE_BYTES = 24 * 1024u;
constexpr uint32_t AGENT_BYTES = 16 * 1024u;     // owned: streaming read / write windows
// shared with the agent block: the recording buffer (audio streams to the card). Recording ends
// before its request is sent, and no recording starts while an agent request holds the windows.
constexpr uint32_t VOICE_BYTES = 8 * 1024u;
// the block of the game region a TLS connection borrows (D79): the two record buffers (16.7 + 4.4 KB)
// and what the handshake leaves (~5 KB). The cartridge store must leave this much free beside it
// (D85, D137: it did not, 11-26, and every request of hers emptied the home shelf and the workbench)
constexpr uint32_t TLS_LEND_BYTES = 26 * 1024u;

enum Kind : uint8_t { OWNED, RESERVE, SHARED };

struct Region {
    const char *name;
    uint32_t size;
    Kind kind;
    Id host;          // SHARED: the owned region whose block it uses; COUNT otherwise
    uint32_t used, peak;
    Arena *arena;     // OWNED and SHARED regions (SHARED: the host's)
};
static_assert(VOICE_BYTES <= AGENT_BYTES, "the voice budget must fit in the agent block");

bool begin();                    // carve the owned regions; false if one did not fit
bool ready();
Region region(Id id);            // a snapshot, used/peak current
Arena &arena(Id id);             // GAME, AGENT; VOICE gets the agent arena
void report(Id id, uint32_t used);   // a reserve's or shared region's owner tells what it holds now

// The game block lent to the network while it has a TLS connection (D79): the handshake and the
// record buffers (~40 KB at the peak) come from one idle piece of the game block instead of the
// heap, which Wi-Fi leaves at ~44 KB and splits in pieces too small for them after a while (M7
// device runs). The game layer decides whether it can lend (no cartridge holds the block: it
// suspends its store) and registers how; nothing is lent while a cartridge runs.
using LendFn = void *(*)(uint32_t bytes);   // front task: a block, or nullptr
using GiveBackFn = void (*)(void *block);   // front task
void setLender(LendFn lend, GiveBackFn giveBack);
void *borrow(uint32_t bytes);   // not the front task: asks it (waits up to 2 s); nullptr when not lent
void giveBack(void *block);     // not the front task
bool lent();                    // a block is out now

// free heap at the boot stages, for the "MEM boot" line
// Lending to the game (D98): while a cartridge is played, memory nobody else is using joins the
// game arena as more pools (Arena::addPool), and it all comes back when the cartridge stops. What
// decides who can lend (the mascot idle, the radio off) is the game's (game/cart/borrow).
bool lendToGame(Id id);               // front task: an owned region's block (AGENT); its users wait (away)
uint32_t heapToGame(uint32_t keep);   // front task: up to two blocks from the heap, leaving keep bytes; bytes added
bool takeBack();                      // front task: all of it back; false while something is still in a lent pool
bool away(Id id);                     // its block is lent to the game now (any task)
uint32_t lentToGame();                // bytes lent to the game now

enum Stage : uint8_t { BOOT_HAL, BOOT_REGIONS, BOOT_TASKS, BOOT_STAGES };
void noteBoot(Stage s);

// "MEM <name> size=.. used=.. peak=.. kind=owned|reserve|shared[ host=..]" lines, then heap and task stacks
using LineFn = void (*)(const char *line);
void dump(LineFn out);
using LineCtxFn = void (*)(const char *line, void *ctx);
void dump(LineCtxFn out, void *ctx);

}  // namespace fy::mem
