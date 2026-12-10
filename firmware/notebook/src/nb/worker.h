// The background worker (design §4): on the feiyu task, one entry at a time in the order they came,
// one network request at a time. It moves each entry along: pieces recognised -> words joined ->
// logged -> organised into notes. Without a network it waits and tries again every 20 s.
// It also owns the memory the notebook works in: the game block (no cartridges here) cut once at
// boot into fixed parts (TLS's loan, the worker's buffers, the reader's page), never allocated again.
#pragma once
#include <stdint.h>

namespace fy::nb::worker {

void begin();                // after App::begin, front task: the memory parts, the TLS lender, the first round
void kick();                 // any task: a round soon
void tick(uint32_t now);     // front task, every frame: waiting work is tried again now and then
bool busy();                 // a round is queued or running
const char *activity();      // what it does now ("转写 #12 第 1/2 段"), "" when idle
enum class Phase : uint8_t { None, Net, Hear, Organise };   // the same as a kind: waiting for the network / the time, hearing, organising
Phase phase();
uint32_t changes();          // counts changes to the inbox (inbox::version): pages reload when it moves
void changed();              // any task: something shown changed (her line, what the worker does): a redraw

// what she said last (the bottom line, design §6)
struct Said {
    char text[160] = "";
    uint32_t at = 0;         // hal::ms(), 0: nothing yet
    bool bad = false;        // worried (a failure), else glad
};
const Said &said();
void say(const char *text, bool bad);

char *readerBuf(int &cap);   // the reader page's buffer (front task and storage jobs it starts)

// her nb commands (D23), on the feiyu task: msg says what came of it
bool note(int seq, char *msg, int cap);    // log it and organise it now
bool drop(int seq, char *msg, int cap);    // words to her, not a note: not logged
bool retry(int seq, char *msg, int cap);   // a failed entry organised again
int find(const char *words, char *out, int cap);   // notes holding any of the words: "笔记/分类/标题.md｜开头" lines

}  // namespace fy::nb::worker
