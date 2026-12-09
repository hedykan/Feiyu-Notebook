// The serial console: one of the callers of the command table (core/cmd/cmd.h). Each line is run
// as `human` through cmd::run; the commands themselves, their arguments and manuals are in the
// table (help, /docs/README.md, /docs/cmd/<name>.md).
//
// Besides command output the console prints events: PAGE <route> when a page shows, and when the
// user asks the mascot, ASK <text> followed by the page as a "CONTEXT /sys/page" block of
// "| " lines and an END line (what /sys/page gives at that moment).
//
// Core commands are registered by registerCommands() (cmds_ui.cpp, cmds_files.cpp, cmds_sys.cpp).
#pragma once
#include <stdint.h>

namespace fy {

class App;
constexpr uint32_t XTASK_TIMEOUT_MS = 2000;
void registerCommands();   // the core command tables and the /docs manuals (idempotent)
void consoleBegin(App &app);
void consolePoll(App &app);
bool consoleRun(App &app, const char *line);   // also used by the desktop harness; false when it failed
// one output line from any task; lines from other tasks are printed by the front task
constexpr int CONSOLE_LINE = 224;
void consoleWrite(const char *s);

namespace console {
void registerUi();      // cmds_ui.cpp
void registerFiles();   // cmds_files.cpp
void registerSys();     // cmds_sys.cpp
}  // namespace console

}  // namespace fy
