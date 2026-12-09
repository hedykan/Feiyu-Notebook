#include "bus.h"
#include "text/text.h"
#include "fs/log.h"

#include <string.h>

namespace fy {

void Bus::publish(const Event &e) {
    int next = (tail_ + 1) % QUEUE;
    if (next == head_) {   // full (it is drained every frame): dropped, and said (D125 A25)
        logs::put(logs::ERR, "bus: queue full (%d), event %d dropped", QUEUE, (int)e.type);
        return;
    }
    queue_[tail_] = e;
    tail_ = next;
}

static Event make(Ev type, const char *s, int32_t i) {
    Event e;
    e.type = type;
    e.i = i;
    if (s) {   // a text longer than an event carries: cut on a whole character, marked, said (D125 A25)
        size_t n = strlen(s);
        memcpy(e.s, s, n < sizeof e.s ? n + 1 : sizeof e.s - 1);
        e.s[sizeof e.s - 1] = 0;
        if (n >= sizeof e.s) {
            text::markCut(e.s, sizeof e.s, n);
            logs::put(logs::ERR, "bus: event %d carries %u bytes, %u kept", (int)type, (unsigned)n, (unsigned)sizeof e.s - 1);
        }
    }
    return e;
}

void Bus::publish(Ev type, const char *s, int32_t i) { publish(make(type, s, i)); }

bool Bus::post(const Event &e) { return posted_.push(e); }
bool Bus::post(Ev type, const char *s, int32_t i) { return post(make(type, s, i)); }

bool Bus::pending() { return head_ != tail_ || posted_.size() > 0; }

void Bus::subscribe(uint32_t mask, Handler h, void *ctx) {
    if (nsubs_ < SUBS) subs_[nsubs_++] = {mask, h, ctx};
}

void Bus::drain() {
    // posted by other tasks: delivered like any other event, as many as the ring has room for
    int room = (head_ - tail_ - 1 + QUEUE) % QUEUE;
    Event p;
    while (room-- > 0 && posted_.tryPop(p)) publish(p);
    int end = tail_;
    while (head_ != end) {
        Event e = queue_[head_];
        head_ = (head_ + 1) % QUEUE;
        for (int i = 0; i < nsubs_; ++i)
            if (subs_[i].mask & evBit(e.type)) subs_[i].h(e, subs_[i].ctx);
    }
}

}  // namespace fy
