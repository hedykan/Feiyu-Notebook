// A cartridge's requests (docs/DESIGN-net.md, D141): what the net pack (core/run/pack_net.cpp)
// asks for, carried out on the feiyu task's queue with the mascot's requests and the recogniser's
// (D40: one connection), one at a time. A cartridge never touches the network, a key or the bytes
// of a reply: it gets an id at once and, at each tick boundary (D24), what has arrived since.
//
//   net.chat   the model services of the device (core/net/services.h, D63): the key is added for
//              the service's own host only; streamed (D139: json::Stream reads the SSE), the text
//              of the reply only; search = DeepSeek's web search (deepseek_web_search), its sources
//   net.get / net.post   https to the hosts the cartridge declared in cart.cfg [net] (no key ever)
//
// What arrives goes through a small queue per request (FIFO_BYTES, in the game block beside the
// TLS block, D141 §4) that the front task empties into Lua at the tick boundary; the request waits
// while it is full. Limits: SLOTS in flight (busy), PER_MINUTE requests (limit), a day's model
// chats (Settings netchats, CHATS_A_DAY; limit), TEXT_MAX of reply text (too-big, what came
// kept), BODY_MAX of request body (too-big). A day's use is in /saves/<cart>/net.log.
//
// Test runs (run --ticks) never use the network (D142): with run --net <dir> the replies come from
// <dir>/<n>.http on the card (as FY_NET does on the desktop), read on the storage task, and each
// request is finished before the next update, so the same script gives the same run; without it
// every request fails with no-wifi.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::cartnet {

constexpr int SLOTS = 2;                 // a cartridge's requests in flight at once
constexpr int HOSTS = 6;                 // hosts a cartridge may declare
constexpr int HOST_LIST = 160;           // ... space separated (a cart.cfg line holds 160 bytes)
constexpr int SOURCES = 8;               // a search's sources kept
constexpr int PER_MINUTE = 6;
constexpr int CHATS_A_DAY = 100;         // the default of Settings netchats
constexpr uint32_t TEXT_MAX = 8 * 1024;  // a reply's text
constexpr uint32_t BODY_MAX = 8 * 1024;  // a request's body (net.post's, net.chat's messages)
constexpr uint32_t FIFO_BYTES = 1024;    // per request, between the network and the tick boundary
constexpr uint32_t STAGE_BYTES = (SLOTS + 1) * FIFO_BYTES;   // and the front task's copy of one while it is handed over
constexpr int SCRIPT_DIR = 64;

enum class Kind : uint8_t { Chat, Get, Post };
enum class St : uint8_t { Wait, Run, Search, Done, Fail };
const char *stName(St s);   // wait run search done fail
enum class Allow : uint8_t { Ask, Yes, No };   // the person's answer to the first-run question

// a run as the cartridge runner sets it up (every run: the clock of a test run is the run's own)
struct Setup {
    char cart[24] = "";
    bool net = false;               // the cartridge declared [net]
    char hosts[HOST_LIST] = "";     // "api.deepseek.com news.example.com"
    int chat = -1;                  // the service net.chat starts with (services.h); -1: no chat declared
    bool test = false;              // a test run (D24)
    char script[SCRIPT_DIR] = "";   // replies from <script>/<n>.http on the card ("": the network; a test run: none)
    Allow allow = Allow::Ask;
    bool asAgent = false;           // the script is read as who asked for the run (her test runs: as her)
    const char *usage = "";         // net.log's text as read when the run was loaded (a day a line)
};

// front task
void start(const Setup &s, char *stage);   // stage: STAGE_BYTES in the game block (nullptr when not a net cartridge)
void stop();                               // the run ended: requests under way are cancelled, the stage let go
void setAllow(Allow a);                    // the person answered (requests waiting for it go or fail with denied)
Allow allow();
bool active();                             // a net cartridge runs
bool test();
bool scripted();                           // replies come from a script (run --net)
const char *cart();

struct Req {
    Kind kind;
    const char *url;          // get / post (nullptr for chat)
    const char *body;         // post: the body; chat: the messages as a JSON array (kept by the caller until done)
    size_t bodyLen;
    const char *headers;      // "name\0value\0..." (kept by the caller until done)
    int nheaders;
    int max;                  // chat: max_tokens
    bool search;              // chat: the model may search the web (DeepSeek)
};
// a request goes into a slot; -1 with err set when it is refused now (denied limit busy no-wifi
// bad-url too-big); nowMs: the run's time (a test run's ticks, D24)
int request(const Req &r, uint32_t nowMs, const char *&err);

// The tick boundary: what arrived for slot i since the last call. fn gets each piece in order:
// kind 'T' text (a and an), 'S' a source (title a/an, url b/bn). Then the state now; final: the
// request has ended and everything is handed over (the slot is free again after release()).
using Piece = void (*)(void *ctx, char kind, const char *a, size_t an, const char *b, size_t bn);
struct Now {
    St st;
    const char *err;   // "" unless failed (or too-big: done with the text so far, err too-big)
    int status;        // the HTTP status (0 none)
    bool final;
};
Now drain(int slot, Piece fn, void *ctx);
void release(int slot);   // after a final drain, or to drop it (cancel)
void cancel(int slot);    // the cartridge does not want it any more: it stops, the slot is free
bool busy(int slot);      // the slot holds a request
int inFlight();
int jobs();               // a cartridge's requests on a task's queue or being worked on (the desktop's clock does not wait for them)
void boundary(uint32_t runMs);   // the tick boundary's time (a test run's clock takes a scripted Date from here)

// sys.now() (D141 §3): the console's clock in a live run; in a test run the run's own, from the
// Date of its scripted replies and the ticks since (unknown before: 0), so it repeats exactly
uint32_t now(uint32_t runMs);

// /sys/status: "net cart=<id> allow=ask|yes|no chats_today=N/100 requests_today=M in_flight=K"
int statusLine(char *out, int cap);

}  // namespace fy::cartnet
