// Taking things down (the edge before the inbox): hold G0 or Tab and talk (D6). The recording runs on
// a task of its own, so it starts at once even while the inbox is being worked on: 16 kHz mono from
// the microphone's public hal interface (D9), two 4 KB halves, each written to the card while the
// other fills; a new piece every 2 minutes, at most 5 (10 minutes).
#pragma once
#include <stdint.h>

namespace fy::nb::rec {

constexpr uint32_t MIN_MS = 300;   // shorter is a tap, not speech: Tab / G0 tapped opens or closes 肥鱼's page (D27)

void begin();                      // after App::begin: the task and its buffers
bool start();                      // front task: record while the talk key is held; false when busy
void setHeld(bool held);           // front task, every frame: the talk key (G0 or Tab) is down
bool recording();
bool live();                       // the microphone gives sound (before: getting ready, D48)
uint32_t ms();                     // so far
uint32_t heldMs();                 // how long the talk key was (or is) down: under MIN_MS it is a tap, whatever was recorded
int level();                       // 0..5, the last ~0.1 s
int piece();                       // the piece being written (0..4)
const char *note();                // the last problem, "" when none
uint32_t noteAt();
void setPieceMs(uint32_t ms);      // tests: shorter pieces (default 120000)
uint32_t pieceMs();
// typed instead of said (any task but front): an entry whose words are there already
bool typed(const char *text, int &seq, char *why, int cap);
// tests: WAV files on the card (16 kHz mono 16-bit), end to end, as one recording; not the front task
bool inject(const char *files, int &seq, char *why, int cap);

}  // namespace fy::nb::rec
