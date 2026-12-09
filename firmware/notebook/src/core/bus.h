// Event bus: every input and action becomes an event; subscribers get them by type.
// Keys from the keyboard and commands from the agent travel the same way.
// publish / subscribe / drain belong to the front task. Other tasks use post(), a thread-safe
// queue that drain() empties into the bus, so every handler still runs on the front task.
#pragma once
#include <stdint.h>

#include "task/xqueue.h"

namespace fy {

enum KeyCode : uint8_t { K_NONE, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_TAB, K_DEL, K_CHAR, K_IME };   // K_IME: Ctrl, 中/EN

struct KeyEvent {
    uint8_t code = K_NONE;
    char ch = 0;      // K_CHAR: the character; also set for the navigation keys (';' '.' ',' '/')
    bool fn = false;
};

enum class Ev : uint8_t {
    Key,        // key: a key press
    Tick,       // i: milliseconds since boot (once per frame)
    Navigate,   // s: route to open
    Back,       // close the top page
    PageShown,  // s: route now on top
    Focus,      // s: node key to focus
    Activate,   // s: node key to activate (Enter on it)
    AgentAsk,   // s: what the user asked the mascot; i: unused
    AgentSay,   // s: the mascot's reply
    Redraw,     // something outside the page changed
    FileChanged,   // s: file tree path written or edited; i: line of the change (D38, FOUNDATION 3)
    CardState,     // s: the card's new state (core/fs/card.h)
    ConfigLoaded,  // the settings were read at boot
    Count
};

constexpr uint32_t evBit(Ev e) { return 1u << static_cast<uint8_t>(e); }

struct Event {
    Ev type = Ev::Redraw;
    KeyEvent key;
    int32_t i = 0;
    char s[112] = {0};
};

class Bus {
public:
    using Handler = void (*)(const Event &, void *ctx);
    void publish(const Event &e);
    bool pending();   // events not yet delivered (front task)
    void publish(Ev type, const char *s = nullptr, int32_t i = 0);
    bool post(const Event &e);   // any task; false when the cross-task queue is full
    bool post(Ev type, const char *s = nullptr, int32_t i = 0);
    void subscribe(uint32_t mask, Handler h, void *ctx);
    void drain();   // deliver everything queued (events published while draining wait for the next drain)

private:
    static constexpr int QUEUE = 24, SUBS = 12, POSTED = 8;
    XQueue<Event, POSTED> posted_;
    Event queue_[QUEUE];
    int head_ = 0, tail_ = 0;
    struct Sub {
        uint32_t mask;
        Handler h;
        void *ctx;
    } subs_[SUBS];
    int nsubs_ = 0;
};

}  // namespace fy
