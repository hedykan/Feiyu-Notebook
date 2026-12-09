#include "../run/run.h"
#include "console.h"

#include "../text/text.h"
#include "../voice/voice.h"
#include "../look/look.h"

#include <stdio.h>
#include <string.h>

#include <atomic>

#include "../app/app.h"
#include "../cmd/cmd.h"
#include "../hal/os.h"
#include "../task/xqueue.h"

namespace fy {

static_assert(CONSOLE_LINE == cmd::LINE, "the console prints whole command output lines");

// Lines from other tasks reach the serial port through the front task, so only one task ever
// writes to it (writes from core 0 to the USB serial were seen cut short on the device).
struct Line {
    char s[CONSOLE_LINE];
};
static XQueue<Line, 4> pendingOut;
static std::atomic<uint32_t> outDropped{0};   // lines that waited 2 s and were not taken: said next (D125 R6)

void consoleWrite(const char *s) {
    if (os::isFront()) {
        hal::writeLine(s);
        return;
    }
    Line l;
    size_t n = strlen(s);
    memcpy(l.s, s, n < sizeof l.s ? n + 1 : sizeof l.s - 1);
    l.s[sizeof l.s - 1] = 0;
    text::markCut(l.s, sizeof l.s, n);   // a longer line is cut on a whole character, marked
    // full: the front task drains it every loop; a stream of lines (a long read) waits its turn
    for (int i = 0; i < 2000; ++i) {
        if (pendingOut.push(l)) return;
        os::sleepMs(1);
    }
    outDropped++;
}

namespace {

struct ConsoleOut : cmd::Out {
    void line(const char *s) override { consoleWrite(s); }
};
ConsoleOut out;

void onEvent(const Event &e, void *) {
    static char line[400];   // front task only; a whole question (the front stack has little to spare)
    if (e.type == Ev::PageShown) {
        snprintf(line, sizeof line, "PAGE %s", e.s);
        hal::writeLine(line);
    } else if (e.type == Ev::AgentAsk || e.type == Ev::AgentSay) {
        // the conversation on the console: the question, and the mascot's words on screen
        snprintf(line, sizeof line, "%s %s", e.type == Ev::AgentAsk ? "ASK" : "SAY", e.type == Ev::AgentAsk ? app().lastAsk : e.s);
        hal::writeLine(line);
    }
}

}  // namespace

void registerCommands() {
    console::registerUi();
    console::registerFiles();
    console::registerSys();
    voice::registerCommands();
    look::registerCommands();
    cmd::registerDocs();
    run::registerCore();   // the cartridge packs and /docs/api/ (after the command manuals)
    cmd::setConsole(&out);
}

void consoleBegin(App &app) {
    registerCommands();
    look::begin();
    app.bus.subscribe(evBit(Ev::PageShown) | evBit(Ev::AgentAsk) | evBit(Ev::AgentSay), onEvent, nullptr);
}

bool consoleRun(App &, const char *line) { return cmd::run(line, fs::Id{}, out) != cmd::Res::Failed; }

void consolePoll(App &app) {
    Line l;
    while (pendingOut.tryPop(l)) hal::writeLine(l.s);
    if (uint32_t d = outDropped.exchange(0)) {
        char m[80];
        snprintf(m, sizeof m, "(%u console line(s) dropped: the serial port did not take them within 2 s)", (unsigned)d);
        hal::writeLine(m);
    }
    static char line[hal::CONSOLE_IN];   // front task only (its stack has little to spare)
    while (hal::readLine(line, sizeof line))
        if (line[0]) consoleRun(app, line);
}

}  // namespace fy
