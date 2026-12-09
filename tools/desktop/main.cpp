// Desktop harness for the notebook: FEIYU-8's harness (feiyu-game/tools/desktop/main.cpp) with the
// notebook in place of the game. The card is the directory $FY_CARD (default build/card).
//   notebook-desktop < script   each line a console command, or
//     wait <ms>                 the simulated clock moves on (the app loops every 5 ms)
//     await nb                  until the recording and the worker are done (real time, up to 2 min)
//     shot <file.ppm>           the frame after 500 ms
//     snap <file.ppm>           the frame now (an animation half way)
//     reboot                    the harness starts again on the same card, with what NVS keeps
#include <chrono>
#include <string>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/app/app.h"
#include "core/console/console.h"
#include "core/hal/os.h"
#include "core/task/front.h"
#include "core/net/setup.h"
#include "core/task/tasks.h"
#include "nb/nb.h"
#include "nb/rec.h"
#include "nb/worker.h"
#include "nb/talk.h"
#include "core/agent/agent.h"

namespace fy::hal {
extern uint32_t simNow;
extern uint16_t lastFrame[PIXELS];
std::string keptText();
}  // namespace fy::hal

static bool readLine(std::string &out) {
    out.clear();
    char c;
    for (;;) {
        ssize_t n = read(0, &c, 1);
        if (n <= 0) return !out.empty();
        if (c == '\n') return true;
        out += c;
    }
}

// with the clock stopped, until the tasks' queued jobs are done (the worker's rounds are jobs)
static void settle() {
    // the phone setup's hotspot serves its page on the feiyu task for as long as it is on: not waited for
    for (int i = 0; fy::tasks::pending() > 0 && fy::setup::state() != fy::setup::State::On && i < 20000; ++i) {
        fy::front::drain();
        fy::consolePoll(fy::app());
        fy::os::sleepMs(1);
    }
    fy::consolePoll(fy::app());
}

static void advance(uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 5) {
        fy::hal::simNow += 5;
        fy::app().loop();
        settle();
    }
}

static void shot(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        printf("ERR cannot write %s\n", path);
        return;
    }
    fprintf(f, "P6 %d %d 255\n", fy::W, fy::H);
    for (int i = 0; i < fy::W * fy::H; ++i) {
        uint32_t hex = fy::hexOf(fy::hal::lastFrame[i]);
        unsigned char p[3] = {(unsigned char)(hex >> 16), (unsigned char)(hex >> 8), (unsigned char)hex};
        fwrite(p, 1, 3, f);
    }
    fclose(f);
    printf("SHOT %s\n", path);
}

int main(int argc, char **argv) {
    fy::nb::registerNotebook();
    fy::app().begin(fy::nb::FIRST_ROUTE);
    fy::nb::afterBegin();
    settle();
    advance(40);
    std::string text;
    while (readLine(text)) {
        char *line = text.data();
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        printf("> %s\n", line);
        if (!strncmp(line, "wait ", 5)) advance((uint32_t)atoi(line + 5));
        else if (!strcmp(line, "await nb")) {
            auto until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
            advance(20);
            auto busy = [] {   // recording, the worker, 肥鱼, or an entry still with her
                return fy::nb::rec::recording() || fy::nb::worker::busy() || fy::tasks::pending() || !fy::agent::idle() || fy::nb::talk::pending();
            };
            while (busy() && std::chrono::steady_clock::now() < until) {
                advance(5);
                fy::os::sleepMs(1);
            }
            if (busy()) printf("AWAIT gave up\n");
            advance(20);
        } else if (!strcmp(line, "reboot")) {
            settle();
            fflush(stdout);
            setenv("FY_KEPT", fy::hal::keptText().c_str(), 1);
            char *args[] = {argv[0], (char *)"--rebooted", nullptr};
            execv("/proc/self/exe", args);
            execv(argv[0], args);
            printf("ERR reboot: cannot start the harness again\n");
        } else if (!strncmp(line, "shot ", 5)) {
            advance(500);
            shot(line + 5);
        } else if (!strncmp(line, "snap ", 5)) {
            shot(line + 5);
        } else {
            fy::consoleRun(fy::app(), line);
            settle();
            advance(5);
        }
        fflush(stdout);
    }
    fflush(stdout);
    _exit(0);
}
