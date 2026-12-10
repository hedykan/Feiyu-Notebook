// The application: router (page stack with overlays), global keys, the frame loop and the
// AgentPort the mascot uses (read the page, navigate, focus, activate, talk). All of it runs on
// the front task; other tasks reach it through front::call and Bus::post.
// Pages are not known here: the layer above (game/) registers them by route name.
#pragma once
#include <atomic>

#include "../limits.h"
#include "../bus.h"
#include "../fs/stream.h"
#include "../gfx/gfx.h"
#include "../hal/hal.h"
#include "../ui/kit.h"
#include "../ui/node.h"
#include "page.h"

namespace fy {

// The route of the mascot sheet: Tab opens it from any page (D46). Whoever registers pages
// registers one under this name.
constexpr const char *ROUTE_ASK = "ask";
constexpr const char *ROUTE_HOME = "home";   // Fn+H (D104)
constexpr const char *ROUTE_KEYS = "keys";   // Fn+H: the page's keys (D104, D129)

// Route table. A route is "name" or "name/arg"; the factory gets arg ("" when absent) and
// returns the page, or nullptr when arg names nothing.
using PageFactory = Page *(*)(const char *arg);
bool registerPage(const char *name, PageFactory f);
Page *pageFor(const char *route);
bool routeExists(const char *route);   // its name is registered (the factory may still refuse its arg)
const char *routeName(int i);          // registered names in order; nullptr past the end

class App {
public:
    Bus bus;
    hal::Status status;
    uint32_t now = 0;
    uint32_t framesDrawn = 0;   // frames painted since boot
    // frames painted with more than the top page alone: an overlay, a transition, the toast, the full
    // screen badge. A page that leaves what it drew in the frame (the backdrop's overview, D148)
    // draws it again when this moved.
    uint32_t layered = 0;
    char lastAsk[limits::ASK + 1] = "";     // what the user last asked the mascot (whole: Ev::AgentAsk only says that it was asked)
    char heard[192] = "";       // the last thing said (M8 voice), for the ask sheet to type in (TextBox::ROOM + 1)
    uint32_t heardSeq = 0;      // counts what was heard: a page takes each one once
    char reply[768] = "";       // the mascot's last reply (pages show it scrolled: replyTop)
    uint32_t replyAt = 0;
    bool replyFailed = false;   // the last reply says she could not answer
    char thought[220] = "";     // thinking (D93): the end of her reasoning as it comes; "" when she does not think
    int replyTop = 0;           // the first line shown of a long reply (back to 0 with each reply)
    // keys go here before the page (and before Tab): true takes the key (the game's follow mode)
    // a system key's action that is not App's own (SK_PAUSE: the game pauses her); true: it acted
    using SysHandler = bool (*)(App &a, const KeyEvent &k);
    // a place in a cartridge (D123: "code:main.lua:160-175", "outline#主角", "sprite:48" ...): the
    // game's pages go there and mark it (go <place>); where: the place shown now (asked with each question)
    bool (*jumpHook)(App &a, const char *place, char *why, int cap) = nullptr;
    void (*whereHook)(App &a, char *out, int cap) = nullptr;
    void onSystem(SysAction a, SysHandler h) { sysHandlers_[a] = h; }
    bool waiting = false;       // asked, no reply yet
    char progress[96] = "";     // what the mascot is doing while it works ("第 3 步 · read /carts/x/main.lua")

    void begin(const char *firstRoute);   // hal, memory regions, tasks, console, then the first page
    void loop();

    // router
    bool navigate(const char *route);
    bool replace(const char *route);   // swap the top page (boot -> home)
    void back();
    // portrait or landscape (D24): W and H swap, the panel turns, and the old screen turns into the
    // new one (a third-size picture of it in 8-bit colour, 3.6 KB of heap while it moves, D56). Front task.
    void setPortrait(bool on);
    void system(SysAction act, const KeyEvent &k);   // a system key's action (SYSTEM_KEYS)
    Page *top() const { return depth_ ? stack_[depth_ - 1] : nullptr; }
    Page *beneath(const Page *p) const;   // the page under p on the stack (nullptr: none)
    bool has(const Page *p) const;     // the page is on the stack
    const char *route() const;
    const char *baseRoute() const;     // the page under the overlays

    // AgentPort
    // /sys/page (D11, D46): every page on screen (the base page and the overlays over it), their
    // nodes streamed whole. Front task, between frames.
    void writePage(fs::TextOut &out);
    void fresh();                              // draw now if something changed, so reads see what is true
    Screen &screen();                          // the frame on screen (screen.h), a running cartridge draws into it too (D3; front task)
    Gfx &gfx();                                // the system's drawing layer on it
    bool exclusive() const;                    // a running cartridge owns the screen (D14)
    bool focusKey(const char *key);
    bool activateKey(const char *key);
    void say(const char *text, bool failed = false);   // failed: she could not answer (her face says so)
    bool ask(const char *text);   // false (said) when it is longer than lastAsk holds

    // profiling: frames and time spent since the last perfReport (console "perf"); frameMs caps the rate
    struct Perf {
        uint32_t since = 0, frames = 0, drawUs = 0, presentUs = 0, maxUs = 0;
    } perf;
    uint32_t frameMs = FRAME_MS;
    // the screen off after a while without keys (config "sleep"): the panel is not fed and the
    // backlight is out; everything else runs on. A key on the keyboard only wakes it; keys from
    // the console and the mascot's words wake it too and still count.
    bool dark = false;
    uint32_t lastInput = 0;
    void wake();
    int perfReport(char *out, int cap);

    void shake(uint32_t ms = SHAKE_MS) { shakeUntil_ = now + ms, shakes++; }   // the whole screen jitters 1 px (errors, bumps)
    uint32_t shakes = 0;   // how many so far (/sys/status: the key walk tells a refused key from a dead one)
    void invalidate() { dirty_ = true; }

    // Holding the frame (D145, look): while held nothing draws into the frame buffer (no page, no
    // cartridge frame, no test's last frame), so another task can read it whole, a capture to the
    // card. hold(): front task, for at most ms; drawFirst: what changed is drawn first (false: the
    // frame as it is, a test's last frame). The token says whose hold it is; any task releases it or
    // asks whether it still holds.
    uint32_t hold(uint32_t ms, bool drawFirst = true);
    void release(uint32_t token);
    bool holding(uint32_t token) const;
    bool held() const;
    NodeList &nodes() { return nodes_; }

private:
    SysHandler sysHandlers_[SK_COUNT] = {};
    Page *stack_[6] = {};
    int depth_ = 0;
    bool dirty_ = true;
    NodeList nodes_, base_;
    uint32_t lastFrame_ = 0, lastStatus_ = 0;
    // page transition (rules from launcher_orbit): the old stack stays drawable until it ends
    enum TrKind : uint8_t { TR_NONE, TR_WIPE, TR_FADE, TR_TURN };
    struct Trans {
        uint8_t kind = TR_NONE;
        bool fwd = true;
        uint32_t t0 = 0, dur = 0;
        Page *from[6] = {};
        int fromDepth = 0;
        uint8_t *pic = nullptr;    // TR_TURN: the old screen at a third, picW x picH, RGB332
        int picW = 0, picH = 0, dir = 1;
    } tr_;
    void endTurn();
    void drawTurn(float k);
    uint32_t shakeUntil_ = 0, rnd_ = 1;
    std::atomic<uint32_t> holdTok_{0}, holdUntil_{0};
    uint32_t holdSeq_ = 0;
    int heapLow_ = -1;   // the lowest free heap since boot last told (watchHeap)
    void watchHeap();
    void transitionFrom(Page *const *old, int oldDepth);
    void syncNodes();
    void drawStack(Page *const *stack, int depth, bool current, bool paint = true);
    void render();
    void push(Page *p);
    void drop(int newDepth, const Page *keep = nullptr);   // pages above newDepth leave (keep stays: it is pushed again)
    static void onEvent(const Event &e, void *ctx);
};

App &app();

}  // namespace fy
