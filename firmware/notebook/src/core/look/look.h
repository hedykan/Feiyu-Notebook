// look (D145, docs/DESIGN-look.md): the screen as a picture for a model that sees. Her model reads
// text only, and /sys/screen is a grid of characters; `look [问题]` sends the frame to the vision
// model of the qwen service (core/net/services.h) and gives back what it sees, in Chinese.
//
//   look [问题]        the screen now
//   look test [问题]   the last test run's last frame (run <cart> --ticks N)
//
// The frame is first captured to the card as a PNG (/tmp/look/screen.png, test.png): the screen is
// held for that moment (App::hold, ~50 ms on the device), so what is sent is one frame, and the same
// bytes again on a retry. The request streams it from there, 2x larger by whole pixels and base64'd
// piece by piece; nothing holds the whole picture. A test run's last frame is captured when the run
// ends (keepTest), since the system pages paint over it on the next frame.
#pragma once
#include <stdint.h>

namespace fy::look {

constexpr const char *SCREEN_PNG = "/tmp/look/screen.png";
constexpr const char *TEST_PNG = "/tmp/look/test.png";
constexpr const char *LOG = "/agent/look.log";     // a day a line: "2026-12-02 looks=5"
constexpr int TEXT_MAX = 2400;                     // the reply's text given back (cut beyond, said)
constexpr int SHOWN_MAX = 900;                     // ... and kept in her transcript (chat page entry)
constexpr uint32_t HOLD_MS = 3000;                 // the longest the screen is held for a capture

void registerCommands();   // look (console)
void begin();              // front task, at boot: today's count read once the card is up

// front task, when a test run ends: its last frame (in the frame buffer now) captured to TEST_PNG;
// frame false: the run ended without one (look test says so)
void keepTest(const char *cart, uint32_t ticks, bool frame);

// /sys/status: "look today=N/M last=<screen|test|-> <ok|err-kind> png=… sent=… ms=…"
int statusLine(char *out, int cap);

}  // namespace fy::look
