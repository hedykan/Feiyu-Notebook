#include "app.h"

#include "../text/text.h"

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../agent/agent.h"
#include "../agent/transcript.h"
#include "../console/console.h"
#include "../fs/card.h"
#include "../fs/config.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../hal/os.h"
#include "../mem/mem.h"
#include "../net/wifi.h"
#include "../task/front.h"
#include "../task/tasks.h"
#include "../ui/kit.h"
#include "../ui/node.h"
#include "../version.h"

namespace fy {

void registerSysFiles();   // sysfiles.cpp

namespace {
struct Route {
    const char *name;
    PageFactory f;
};
Route routes[16];
int nroutes = 0;
}  // namespace

bool registerPage(const char *name, PageFactory f) {
    for (int i = 0; i < nroutes; ++i)
        if (!strcmp(routes[i].name, name)) {
            routes[i].f = f;
            return true;
        }
    if (nroutes == (int)(sizeof routes / sizeof routes[0])) return false;
    routes[nroutes++] = {name, f};
    return true;
}

Page *pageFor(const char *r) {
    if (!r) return nullptr;
    for (int i = 0; i < nroutes; ++i) {
        size_t n = strlen(routes[i].name);
        if (!strncmp(r, routes[i].name, n) && (r[n] == 0 || r[n] == '/')) return routes[i].f(r[n] ? r + n + 1 : "");
    }
    return nullptr;
}

bool routeExists(const char *r) {
    if (!r) return false;
    for (int i = 0; i < nroutes; ++i) {
        size_t n = strlen(routes[i].name);
        if (!strncmp(r, routes[i].name, n) && (r[n] == 0 || r[n] == '/')) return true;
    }
    return false;
}

const char *routeName(int i) { return i >= 0 && i < nroutes ? routes[i].name : nullptr; }

static Screen S;   // the one frame buffer: a block taken at boot, never freed (D144)
static Gfx G(S);

App &app() {
    static App a;
    return a;
}

bool Page::key(App &app, const KeyEvent &k) {
    NodeList &n = app.nodes();
    int count = n.focusables();
    if (!count) return false;
    if (k.code == K_UP || k.code == K_LEFT) {
        focus = (focus - 1 + count) % count;
        return true;
    }
    if (k.code == K_DOWN || k.code == K_RIGHT) {
        focus = (focus + 1) % count;
        return true;
    }
    if (k.code == K_OK) {
        Node *f = n.focusable(focus);
        return f && activate(app, f->key);
    }
    return false;
}

// The storage task's first job: the card, the settings, this boot's record. The front task draws
// meanwhile (in the language of the defaults until the settings arrive).
static void storageBoot(const char *) {
    card::boot();
    config::load();
    logs::bootRecord(FY_VERSION, hal::resetReason(), card::stateName(card::state()));
    app().bus.post(Ev::CardState, card::stateName(card::state()));
    app().bus.post(Ev::ConfigLoaded);
    transcript::begin();   // her transcript's window: the end of /agent/chat.log (D101)
}

static void fileChanged(const char *path, int line) { app().bus.post(Ev::FileChanged, path, line); }

void App::begin(const char *firstRoute) {
    hal::begin();
    hal::netBegin();   // the network's sockets (core/net)
    agent::begin();    // questions on the bus go to the feiyu task
    os::markFront("front", hal::frontStack());
    mem::noteBoot(mem::BOOT_HAL);
    // the frame buffer before the regions are carved (D144): its layout is the setting kept in NVS
    // (the card is read later, on the storage task)
    if (!S.begin(hal::keepGet(SCREEN_KEY, 1) != 0)) {
        hal::writeLine("ERR no memory for the frame buffer");
        abort();
    }
    mem::begin();      // before anything that fragments the heap (tasks, radio)
    mem::noteBoot(mem::BOOT_REGIONS);
    tasks::begin();
    mem::noteBoot(mem::BOOT_TASKS);
    wifi::begin();     // joins a saved network in the background once the card is up (D92)
    status = hal::status();
    fs::setPower(status.battery, status.charging);
    registerSysFiles();
    fs::onChange(fileChanged);
    tasks::storage(storageBoot, "");
    bus.subscribe(evBit(Ev::Key) | evBit(Ev::Navigate) | evBit(Ev::Back) | evBit(Ev::Focus) | evBit(Ev::Activate) |
                      evBit(Ev::AgentSay) | evBit(Ev::AgentAsk) | evBit(Ev::Redraw) | evBit(Ev::CardState) |
                      evBit(Ev::ConfigLoaded),
                  onEvent, this);
    consoleBegin(*this);
    navigate(firstRoute);
}

const char *App::route() const { return top() ? top()->route() : ""; }

const char *App::baseRoute() const {
    for (int i = depth_ - 1; i >= 0; --i)
        if (!stack_[i]->overlay()) return stack_[i]->route();
    return "";
}

void App::push(Page *p) {
    stack_[depth_++] = p;
    p->enter(*this);
    dirty_ = true;
    bus.publish(Ev::PageShown, p->route());
}

bool App::has(const Page *p) const {
    for (int i = 0; i < depth_; ++i)
        if (stack_[i] == p) return true;
    return false;
}

void App::drop(int newDepth, const Page *keep) {
    for (int i = depth_ - 1; i >= newDepth; --i)
        if (stack_[i] != keep) stack_[i]->leave(*this);
    depth_ = newDepth;
}

static int baseOf(Page *const *s, int depth) {
    int i = depth - 1;
    while (i > 0 && s[i]->overlay()) i--;
    return i;
}

void App::transitionFrom(Page *const *old, int oldDepth) {
    endTurn();   // a page change ends a turn that is still moving
    // overlays open and close in place; only a change of the full-screen page animates
    if (!oldDepth || old[baseOf(old, oldDepth)] == stack_[baseOf(stack_, depth_)]) return;
    tr_.kind = old[oldDepth - 1]->splash() ? TR_FADE : TR_WIPE;
    tr_.dur = tr_.kind == TR_FADE ? FADE_MS : WIPE_MS;
    tr_.fwd = depth_ >= oldDepth;
    tr_.t0 = now;
    memcpy(tr_.from, old, sizeof tr_.from);
    tr_.fromDepth = oldDepth;
}

bool App::navigate(const char *r) {
    Page *p = pageFor(r);
    if (!p) return false;
    setFullscreen(false, now);   // it belongs to the page left
    Page *old[6];
    memcpy(old, stack_, sizeof old);
    int oldDepth = depth_;
    // going to a page already on the stack pops back to it; a non-overlay page at the root replaces
    for (int i = 0; i < depth_; ++i)
        if (stack_[i] == p) {
            drop(i, p);
            push(p);
            transitionFrom(old, oldDepth);
            return true;
        }
    // nothing goes over the boot screen: an overlay there was left alone on the stack with nothing to
    // go back to (Tab at boot locked the console in the ask sheet, 11-22)
    if (depth_ && top()->splash() && p->overlay()) return false;
    if (depth_ == (int)(sizeof stack_ / sizeof stack_[0])) drop(depth_ - 1);
    if (depth_ && top()->splash()) drop(depth_ - 1);   // the boot screen is replaced, not stacked
    push(p);
    transitionFrom(old, oldDepth);
    return true;
}

bool App::replace(const char *r) {
    Page *p = pageFor(r);
    if (!p) return false;
    if (depth_) drop(depth_ - 1, p);
    push(p);
    return true;
}

Page *App::beneath(const Page *p) const {
    for (int i = 1; i < depth_; ++i)
        if (stack_[i] == p) return stack_[i - 1];
    return nullptr;
}

void App::back() {
    if (depth_ <= 1) return;
    Page *old[6];
    memcpy(old, stack_, sizeof old);
    drop(depth_ - 1);
    transitionFrom(old, depth_ + 1);
    dirty_ = true;
    bus.publish(Ev::PageShown, route());
}

uint32_t App::hold(uint32_t ms, bool drawFirst) {
    if (drawFirst && !held()) fresh();   // what is true now is what is held
    if (++holdSeq_ == 0) holdSeq_ = 1;
    holdUntil_ = hal::ms() + ms;
    holdTok_ = holdSeq_;
    return holdSeq_;
}
void App::release(uint32_t token) {
    if (holdTok_ == token) holdUntil_ = hal::ms();   // the front task's loop ends it and repaints
}
bool App::held() const { return holdTok_ && (int32_t)(hal::ms() - holdUntil_.load()) < 0; }
bool App::holding(uint32_t token) const { return token && holdTok_ == token && held(); }

void App::fresh() {
    if (!dirty_) return;
    dirty_ = false;
    render();
}

Screen &App::screen() { return S; }
Gfx &App::gfx() { return G; }

bool App::exclusive() const { return depth_ && stack_[baseOf(stack_, depth_)]->exclusive(); }

void App::writePage(fs::TextOut &o) {
    fresh();
    int b = depth_ ? baseOf(stack_, depth_) : 0;
    o.str("{\"route\":");
    o.json(route());
    o.str(",\"base\":");
    o.json(baseRoute());
    o.fmt(",\"lang\":\"%s\",\"state\":\"%s\",\"layers\":%d}\n", langCode(), exclusive() ? "exclusive" : "system", depth_ - b);
    for (int i = b; i < depth_; ++i) {
        Page *p = stack_[i];
        bool isTop = i == depth_ - 1;
        o.fmt("{\"layer\":%d,\"route\":", i - b);
        o.json(p->route());
        o.fmt(",\"overlay\":%s,\"top\":%s}\n", p->overlay() ? "true" : "false", isTop ? "true" : "false");
        // the drawing lists keep their slots: streaming builds into nothing
        nodes_.beginStream(&o, isTop ? p->focus : -1);
        p->build(*this, nodes_);
        nodes_.endStream();
    }
    if (reply[0] && now - replyAt < TOAST_MS && top() && !top()->showsReply()) {
        o.str("{\"toast\":");
        o.json(reply);
        o.str("}\n");
    }
}

// The node lists are rebuilt when a frame is drawn. A page navigated to since the last frame has
// none yet, so its keys would not be found: rebuild the lists without drawing (a drawn frame would
// advance animations that count frames).
void App::syncNodes() {
    if (dirty_) drawStack(stack_, depth_, true, false);
}

bool App::focusKey(const char *key) {
    syncNodes();
    int o = nodes_.ordinalOf(key);
    if (o < 0 || !top()) return false;
    top()->focus = o;
    dirty_ = true;
    syncNodes();   // the page sees its new focus now (home selects the cartridge focused), not at the next frame
    return true;
}

bool App::activateKey(const char *key) {
    syncNodes();
    if (!top() || !nodes_.find(key)) return false;
    focusKey(key);
    bool ok = top()->activate(*this, key);
    dirty_ = true;
    return ok;
}

void App::wake() {
    lastInput = now;
    if (!dark) return;
    dark = false;
    config::apply();   // the backlight as set
    dirty_ = true;
}

void App::say(const char *text, bool failed) {
    wake();
    replyFailed = failed;
    thought[0] = 0;
    progress[0] = 0;
    size_t n = strlen(text);
    if (n > sizeof reply - 1) {   // cut at a whole UTF-8 character
        n = sizeof reply - 1;
        while (n && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    }
    memcpy(reply, text, n);
    reply[n] = 0;
    replyAt = now;
    replyTop = 0;
    waiting = false;
    dirty_ = true;
}

bool App::ask(const char *text) {
    if (!text::copy(lastAsk, sizeof lastAsk, text)) {   // D125: whole, or not asked (it was cut and sent)
        char m[96];
        snprintf(m, sizeof m, "这句话有 %u 字节，最多 %u，没有发出", (unsigned)strlen(text), (unsigned)sizeof lastAsk - 1);
        say(m, true);
        return false;
    }
    waiting = true;
    progress[0] = 0;
    thought[0] = 0;
    bus.publish(Ev::AgentAsk, text);
    dirty_ = true;
    return true;
}

// a system key's action (SYSTEM_KEYS)
void App::system(SysAction act, const KeyEvent &k) {
    Page *p = top();
    switch (act) {
    case SK_ASK:   // ask her; on the sheet itself it decides (a short press closes it, holding talks)
        if (!strcmp(p->route(), ROUTE_ASK)) {
            if (!p->key(*this, k)) back();
        } else if (!p->talk(*this))
            navigate(ROUTE_ASK);
        break;
    case SK_BACK:   // back one level, a mode of the page's first
        if (!p->onBack(*this)) back();
        break;
    case SK_FULL:   // full screen: no title bar, no hint bar; leaving the page ends it (D129)
        if (!p->fullView(*this)) setFullscreen(!fullscreen(), now);
        break;
    case SK_SEARCH:
        if (!p->search(*this)) shake();   // nothing to find on this page
        break;
    case SK_FOCUS:
        if (!p->focusSwitch(*this)) shake();
        break;
    case SK_HOME:   // home, from anywhere (D129: was Fn+H)
        if (!p->exclusive() || !p->onBack(*this)) navigate(ROUTE_HOME);
        break;
    case SK_HELP:   // this page's keys (D129: was Fn+K)
        if (strcmp(p->route(), ROUTE_KEYS)) navigate(ROUTE_KEYS);
        else back();
        break;
    default:   // the game's (SK_PAUSE): with nothing to do, the key does nothing
        if (act < SK_COUNT && sysHandlers_[act]) sysHandlers_[act](*this, k);
        break;
    }
}

void App::onEvent(const Event &e, void *ctx) {
    App &a = *static_cast<App *>(ctx);
    switch (e.type) {
    case Ev::Key: {
        a.wake();   // keys from the console (key) count as activity and still go through
        Page *p = a.top();
        if (!p) break;
        a.dirty_ = true;
        // 1. the system keys (keys.h SYSTEM_KEYS, D104): the same on every page, before the page
        const KeyEvent k = turned(e.key, p->textMode());   // the arrows follow the screen, ' and Del stand in (portrait, D24b, D29)
        const KeyBind *s = keyFind(SYSTEM_KEYS, k);
        if (s && p->textMode() && k.code == K_CHAR && !k.fn) s = nullptr;   // a plain letter (H, D36) is typed on a typing page
        if (s) {
            a.system((SysAction)s->action, k);
            break;
        }
        // 2. the page's table, 3. what it does with the rest (typing, focus moves); Del only deletes
        if (const KeyBind *b = keyFind(p->keys(a), k))
            if (b->action && p->act(a, b->action, k)) break;
        // a key the page took without its table listing it (DESIGN-pages §4): the help would not show
        // it. Letters, Del and Fn chords (arrows and Enter are the default focus moves); typing pages
        // take every character. The desktop tests fail on the line.
        if (p->key(a, k) && !p->textMode() && (k.code == K_CHAR || k.code == K_DEL || k.fn) && !keyFind(p->keys(a), k)) {
            char l[96];
            snprintf(l, sizeof l, "UNLISTED key code=%d ch=%c fn=%d on %s", k.code, k.ch > ' ' ? k.ch : '-', k.fn, p->route());
            logs::put(logs::ERR, "%s", l);
            consoleWrite(l);
        }
        break;
    }
    case Ev::Navigate: a.navigate(e.s); break;
    case Ev::Back: a.back(); break;
    case Ev::Focus: a.focusKey(e.s); break;
    case Ev::Activate: a.activateKey(e.s); break;
    case Ev::AgentSay: a.say(e.s); break;
    case Ev::ConfigLoaded:
        config::apply();
        a.dirty_ = true;
        break;
    default: a.dirty_ = true; break;
    }
}

void App::drawStack(Page *const *stack, int depth, bool current, bool paint) {
    if (paint) framesDrawn++;   // /sys/status: frames painted (the tab slide is checked by it)
    // the base page, then each overlay over a dimmed copy of what is below it.
    // Lists: the current stack's base page goes to base_ and its top page to nodes_; every other
    // page (overlays in between, the old stack of a transition) builds into nodes_ as scratch.
    // render() draws the current stack last, so nodes_ always ends up holding its top page.
    int baseIdx = baseOf(stack, depth);
    for (int i = baseIdx; i < depth; ++i) {
        Page *p = stack[i];
        bool isTop = i == depth - 1;
        NodeList &list = current && i == baseIdx && !isTop ? base_ : nodes_;
        list.clear();
        p->build(*this, list);
        for (int k = 0; k < list.count(); ++k) trimUtf8(list.at(k).value);   // pages fill value with snprintf
        int count = list.focusables();
        if (count) {
            if (p->focus >= count) p->focus = count - 1;
            if (p->focus < 0) p->focus = 0;
            if (isTop) list.focusable(p->focus)->flags |= NF_FOCUSED;
        }
        if (!paint) continue;
        if (i > baseIdx) backdrop(G);
        G.noClip();
        p->draw(*this, G, list);
    }
    if (current && baseIdx == depth - 1) base_ = nodes_;   // no overlay: the base is the top page
}

static float easeInOut(float k) { return k < 0.5f ? 2 * k * k : 1 - 2 * (1 - k) * (1 - k); }

// ---- portrait (D24)
constexpr uint32_t TURN_MS = 320;
constexpr int PIC = 3;   // the old screen's picture: a pixel of it for 3x3 of the screen

void App::endTurn() {
    if (tr_.kind == TR_TURN) tr_.kind = TR_NONE;
    free(tr_.pic);
    tr_.pic = nullptr;
}

// the turn's picture in 8-bit colour (D56): 3.6 KB instead of 7.2, so it fits the heap's largest
// piece after the phone setup (5 KB); it moves and fades for a third of a second
static uint8_t to332(uint16_t c) {   // rgb() order in, RGB332 out
    uint16_t x = swap16(c);
    return (uint8_t)((x >> 13) << 5 | ((x >> 8) & 7) << 2 | ((x >> 3) & 3));
}
static uint16_t from332(uint8_t b) {
    int r = (b >> 5) * 31 / 7, g = ((b >> 2) & 7) * 63 / 7, bl = (b & 3) * 31 / 3;
    return swap16((uint16_t)(r << 11 | g << 5 | bl));
}

void App::setPortrait(bool on) {
    if (on == portrait()) return;
    endTurn();
    tr_.picW = W / PIC, tr_.picH = H / PIC;
    tr_.pic = static_cast<uint8_t *>(malloc((size_t)tr_.picW * tr_.picH));
    if (tr_.pic)
        for (int y = 0; y < tr_.picH; ++y)
            for (int x = 0; x < tr_.picW; ++x) tr_.pic[y * tr_.picW + x] = to332(S.get(x * PIC + 1, y * PIC + 1));
    int w = W;
    W = H, H = w;
    hal::setPortrait(on);
    setFullscreen(false, now);
    if (tr_.pic) {   // no memory for the picture: it just turns
        tr_.kind = TR_TURN, tr_.t0 = now, tr_.dur = TURN_MS;
        tr_.dir = on ? -1 : 1;   // the device went a quarter counter-clockwise into portrait
    }
    dirty_ = true;
    bus.publish(Ev::PageShown, route());
}

static uint16_t blend(uint16_t a, uint16_t b, int k) {   // a toward b by k/16 (rgb() order both)
    uint16_t x = swap16(a), y = swap16(b);
    int r = ((x >> 11) * (16 - k) + (y >> 11) * k) >> 4, g = (((x >> 5) & 63) * (16 - k) + ((y >> 5) & 63) * k) >> 4,
        bl = ((x & 31) * (16 - k) + (y & 31) * k) >> 4;
    return swap16((uint16_t)(r << 11 | g << 5 | bl));
}

// the old screen over the new one: at first turned a quarter (as it was on the device), then
// turning upright and shrinking to the new width, fading into the new screen in the second half
void App::drawTurn(float k) {
    if (!tr_.pic) return;
    float a = tr_.dir * (1 - k) * 1.5707963f, c = cosf(a), sn = sinf(a);
    float s = 1 + (SHORT / (float)LONG - 1) * k;   // the old long side: the new long side, then the short one
    int fade = k < 0.5f ? 16 : (int)((1 - k) * 32);   // the picture's weight in 16ths
    float ow = tr_.picW * PIC, oh = tr_.picH * PIC;
    for (int y = 0; y < H; ++y) {
        float dy = y - H / 2.0f + 0.5f, dx = -W / 2.0f + 0.5f;
        float u = (c * dx + sn * dy) / s + ow / 2, v = (-sn * dx + c * dy) / s + oh / 2;
        float du = c / s, dv = -sn / s;
        for (int x = 0; x < W; ++x, u += du, v += dv) {
            if (u < 0 || v < 0 || u >= ow || v >= oh) continue;
            uint16_t old = from332(tr_.pic[(int)(v / PIC) * tr_.picW + (int)(u / PIC)]);
            int i = y * W + x;
            S.put(i, S.ink(fade >= 16 ? old : blend(S.get(i), old, fade)));
        }
    }
}

void App::render() {
    if (held()) {   // the frame is being read (D145): drawn once the hold ends
        dirty_ = true;
        return;
    }
    uint32_t t0 = hal::us();
    if (now < shakeUntil_) {
        rnd_ = rnd_ * 1103515245u + 12345u;
        G.ox = (int)((rnd_ >> 16) % 3) - 1;
        G.oy = (int)((rnd_ >> 20) % 3) - 1;
    } else G.ox = G.oy = 0;
    float k = tr_.kind ? (now - tr_.t0) / (float)tr_.dur : 1;
    if (k >= 1) endTurn(), tr_.kind = TR_NONE;
    // more than the top page alone on the frame (layered): a transition, an overlay, the toast (below)
    bool layeredFrame = tr_.kind != TR_NONE || (depth_ && baseOf(stack_, depth_) != depth_ - 1) ||
                        (reply[0] && now - replyAt < TOAST_MS && top() && !top()->showsReply());
    k = easeInOut(k);
    if (tr_.kind == TR_FADE) {
        // the old screen, then the new one dissolving in through the Bayer matrix
        drawStack(tr_.from, tr_.fromDepth, false);
        G.mask = (uint8_t)(k * 17);
        drawStack(stack_, depth_, true, G.mask != 0);   // fully masked: build the lists only
        G.mask = 16;
    } else if (tr_.kind == TR_WIPE) {
        // forward: the new page slides in from the right edge; back: from the left.
        // The two halves do not overlap, so the old stack goes first either way.
        int edge = (int)((tr_.fwd ? W * (1 - k) : W * k) + 0.5f);
        if (tr_.fwd) G.region(0, edge);
        else G.region(edge, W);
        drawStack(tr_.from, tr_.fromDepth, false);
        if (tr_.fwd) G.region(edge, W);
        else G.region(0, edge);
        drawStack(stack_, depth_, true);
        G.region(0, W);
        G.ox = G.oy = 0;
        G.vline(edge, 0, H, T.accL);
        G.vline(tr_.fwd ? edge - 1 : edge + 1, 0, H, T.acc);
        for (int y = 0; y < H; y += 2) G.px(tr_.fwd ? edge + 1 : edge - 1, y, T.accD);
    } else if (tr_.kind == TR_TURN) {
        drawStack(stack_, depth_, true);
        drawTurn(k);
    } else
        drawStack(stack_, depth_, true);
    G.region(0, W);
    G.ox = G.oy = 0;
    // the mascot's reply as a toast, unless the page shows it itself
    if (reply[0] && now - replyAt < TOAST_MS && top() && !top()->showsReply()) {
        // up from below, a little past and back; down again at its end (D96)
        float out = now - replyAt > TOAST_MS - MOTION_MS ? easeIn(phase(replyAt + TOAST_MS - MOTION_MS, now)) : 0;
        G.oy = mix(26, 0, ease(phase(replyAt, now))) + mix(0, 26, out);
        panel(G, 6, FOOT_Y - 26, W - 12, 22);
        mascotHead(G, mascotMood(*this), 8, FOOT_Y - 25);   // 20x20
        G.text(FONT12, reply, 32, FOOT_Y - 21, T.text, AL_L, W - 46);
        G.oy = 0;
    }
    bool badge = fullscreenBadge(G, now);   // a second of "全屏" after Fn+F (D129)
    if (layeredFrame || badge) layered++;
    uint32_t t1 = hal::us();
    if (!dark) hal::present(S);
    S.frameDone();
    uint32_t t2 = hal::us();
    perf.frames++;
    perf.drawUs += t1 - t0;
    perf.presentUs += t2 - t1;
    if (t2 - t0 > perf.maxUs) perf.maxUs = t2 - t0;
}

int App::perfReport(char *out, int cap) {
    uint32_t span = now - perf.since, f = perf.frames ? perf.frames : 1;
    int n = snprintf(out, cap, "PERF route=%s fps=%.1f draw=%.2fms present=%.2fms max=%.2fms frames=%u span=%ums cap=%ums heap=%d",
                     route(), span ? perf.frames * 1000.0f / span : 0.0f, perf.drawUs / 1000.0f / f, perf.presentUs / 1000.0f / f,
                     perf.maxUs / 1000.0f, (unsigned)perf.frames, (unsigned)span, (unsigned)frameMs, hal::freeHeap());
    perf = Perf{};
    perf.since = now;
    return n;
}

// Each new low of the free heap since boot (2 KB below the last one told, or any under 8 KB) is told
// on the console with what was going on: the page, the mascot's state, the storage queue, TLS
// allocations that went to the heap. The heap's worst moment happens in another task between two frames; what runs then is
// still running a frame later (the 11-21 hunt: a first request took it from 31 KB to 0.5 KB).
void App::watchHeap() {
    int m = hal::heapMinFree();
    if (m < 0) return;
    if (heapLow_ < 0) {
        heapLow_ = m;
        return;
    }
    if (m >= heapLow_ || (m > heapLow_ - 2048 && m >= 8192)) return;
    heapLow_ = m;
    char ag[160], l[300];
    agent::statusLine(ag, sizeof ag);
    uint32_t conns, fallbacks;
    hal::tlsStats(conns, fallbacks);
    snprintf(l, sizeof l, "MEMLOW min=%d free=%d largest=%d t=%u route=%s %.48s storage=%d tls_fallbacks=%u", m,
             hal::freeHeap(), hal::heapLargest(), (unsigned)now, route(), ag + 6, tasks::queued(1), (unsigned)fallbacks);
    consoleWrite(l);
}

void App::loop() {
    now = hal::ms();
    KeyEvent k;
    Page *p = top();
    while (hal::pollKey(k, p && p->textMode())) {
        if (hal::keyLog) logs::put(logs::OUT, "KEYPAGE %s depth=%d", p ? p->route() : "-", depth_);   // the page the key went to
        lastInput = now;
        if (dark) {   // the key that wakes the screen is not a key press
            wake();
            continue;
        }
        Event e;
        e.type = Ev::Key;
        e.key = k;
        bus.publish(e);
    }
    consolePoll(*this);
    front::drain();   // calls queued by other tasks (they wait; the front task does not)
    watchHeap();
    if (now - lastStatus_ > 2000) {
        status = hal::status();
        fs::setPower(status.battery, status.charging);
        lastStatus_ = now;
        dirty_ = true;
    }
    config::poll(now);   // settings and logs reach the card in a few small writes
    logs::poll(now);
    if (!lastInput) lastInput = now;
    uint32_t idle = config::sleepMs();
    if (idle && !dark && now - lastInput >= idle) {
        dark = true;
        hal::setBrightness(0);
    }
    if (holdTok_ && !held()) {   // a hold ended (released or run out): what changed meanwhile is drawn
        holdTok_ = 0;
        dirty_ = true;
    }
    bus.publish(Ev::Tick, nullptr, (int32_t)now);
    bus.drain();
    p = top();
    // only what is on screen counts: the base page and the overlays above it
    bool anim = false;
    for (int i = depth_ - 1; i >= 0 && !anim; --i) {
        anim = stack_[i]->animated();
        if (!stack_[i]->overlay()) break;
    }
    bool toast = reply[0] && now - replyAt < TOAST_MS + 200;
    anim = anim || tr_.kind || now < shakeUntil_ + 40;
    if ((dirty_ || anim || toast || waiting) && now - lastFrame_ >= frameMs) {
        lastFrame_ = now;
        dirty_ = false;
        render();
    }
}

}  // namespace fy
