// The mascot's agent (D41, docs/AGENT.md): four operations the model sees (read / write / edit /
// sh) and around them the loop that talks to the model, the conversation window on the card
// (/agent/window.jsonl), the limits and the services. Runs on the feiyu task; everything it does
// goes through the file tree and the command table as Who::Agent, so it can do exactly what
// the permissions allow (no /secrets, no delete).
//
// A question arrives on the bus (Ev::AgentAsk, from App::ask on any page: Tab, the work page's
// chat, the console's `ask`) and is queued to the feiyu task with the page it was asked on; the
// final words go back as Ev::AgentSay.
#pragma once
#include <stddef.h>

#include <string>
#include <stdint.h>

namespace fy::agent {

// No limit on the rounds or the time of one question (D74: a long task runs until it is done or a
// person stops it; what it took is recorded). The window is kept small instead: past
// WINDOW_COMPACT the model writes a summary of the work so far and the window starts over from it
// (the task's own notes live in /agent/task.md, which survives that and a reboot).
constexpr uint32_t WINDOW_TRIM = 24 * 1024;       // the window is trimmed past this, at a question's start
constexpr uint32_t WINDOW_KEEP = 12 * 1024;       // down to at most this (whole turns)
// within a question: summarised past this. 64 KB: a cartridge's main.lua and design.md (20 KB as
// they are, more escaped) must fit together with the work on them - at 28 KB the M7 device run read
// mistisle's main.lua 481 times in an hour, each compaction forgetting it, and changed nothing
constexpr uint32_t WINDOW_COMPACT = 64 * 1024;
void setCompactAt(uint32_t bytes);   // tests: a smaller window (0: WINDOW_COMPACT)
constexpr int MAX_TOKENS = 8192;                  // a reply's length the model is asked for (D139)
constexpr int TOOL_ARGS = 5120;                    // a reply's tool calls together (a write's content within it)
constexpr int STUCK_REPEATS = 3;                   // the same error this many times in a row: she stops and asks
int stepBudget();                                  // her working steps a question (Settings > 每轮最多步数); 0: none
const char *builtinPrompt();
uint32_t questionNo();                             // which question she is on (a person's "allow all" lasts its length)                       // the system prompt built in (tests check what it no longer says)
constexpr int RESULT_MAX = 4 * 1024;              // one operation's result in the window

constexpr const char *WINDOW = "/agent/window.jsonl";
constexpr const char *PROMPT_FILE = "/agent/prompt.md";
// the way to make a game, edited on the card: when present the mascot is told to follow it instead of
// the built-in /docs/develop.md (the flow is text; changing it needs no flashing)

void begin();   // front task, at boot: subscribe to the questions

// What the firmware using her makes of her (before begin): the system prompt built in (/agent/prompt.md
// on the card still replaces it); the bracketed line put before each question (nullptr: the cartridge
// task's state from /agent/task.md); her tools - read write edit sh always, ask when asked for
// (DeepSeek's server-side web search cannot be declared with client tools: a search is a command).
void setPrompt(const char *p);
void setContext(bool (*fn)(char *out, int cap));
void setTools(bool ask);
bool idle();    // nothing asked of her is waiting or being worked on

// The pace (D125 S2): how often she stops, the "自主：" line at the head of /agent/task.md. The person
// sets it on the chat page (Fn+A) or by telling her; she changes the line when asked.
enum class Pace : uint8_t { Step, Result, All };
Pace pace();                    // as last read or set (the chat page shows it)
void setPace(Pace p);           // front task: the line written on the card (a storage job)
const char *paceName(Pace p);   // 每步都停 / 每个成果停 / 一口气做完
void stop();    // any task: the question under way ends after its current step (a person's word)

// any task: one line for /sys/status ("agent state=idle rounds=0 ...")
int statusLine(char *out, int cap);

// tests: what a string becomes inside the request body's JSON (invalid UTF-8 -> \\ufffd)
bool escapeForTest(const char *s, size_t n, std::string &out, bool more = false);
bool busy();    // a question is being worked on
// front task: the agent block is back from a game that borrowed it (D98); a question asked
// meanwhile starts now
void released();
// front task: she stops after the step under way and waits (paused), or goes on; words said while
// she works (a question asked meanwhile) go into her conversation at her next step and end a pause
void pause();
void resume();
bool paused();

// the feiyu task: work one question through ("[page=... base=...] text"); the final words go to
// App::reply (the screen) and the console ("SAY ...")
void answer(const char *question);
// A question asked while offline is kept (the latest, in RAM; a newer question replaces it): front
// task, now and then: while it waits and she is idle, a job tries the network and asks it again
// (quietly when still offline)
bool waitingForNet();
void retryOffline();
void forgetOffline();   // any task: the kept question is not to be asked again (its asker handles it)

}  // namespace fy::agent
