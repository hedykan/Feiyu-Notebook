// A page: builds its semantic nodes, draws itself from them, handles keys and activations.
#pragma once
#include "../bus.h"
#include "../gfx/gfx.h"
#include "../ui/node.h"
#include "keys.h"

namespace fy {

class App;

class Page {
public:
    virtual ~Page() {}
    virtual const char *route() const = 0;
    virtual bool overlay() const { return false; }    // drawn over the page below it
    virtual bool textMode() const { return false; }   // keys are typed text (navigation keys are characters)
    virtual bool animated() const { return false; }   // redraw every frame
    virtual bool splash() const { return false; }     // replaced rather than stacked; leaves with a dissolve
    virtual bool showsReply() const { return false; } // shows the mascot's reply itself (no toast over it)
    virtual bool exclusive() const { return false; }  // hosts a running cartridge: the exclusive run state (D14)
    virtual void enter(App &) {}                       // became the top page
    // taken off the stack (not called when it just gets covered). The wipe out still draws the page
    // for a moment after this: draw must cope with what leave freed
    virtual void leave(App &) {}
    virtual void build(App &app, NodeList &nodes) = 0;
    virtual void draw(App &app, Gfx &g, const NodeList &nodes) = 0;
    // its keys now (keys.h, D104): App runs the matching one's action, and the bottom bar and the
    // Fn+H help are drawn from it
    virtual KeyTable keys(App &) const { return {}; }
    virtual bool act(App &, int action, const KeyEvent &k) { return false; }
    // ` : true when the page left a mode of its own (an editor, typed pinyin, a running game's pause);
    // false: App goes back one level
    virtual bool onBack(App &) { return false; }
    // Tab (a short press): ask her; the chat tab listens itself (D104)
    virtual bool talk(App &) { return false; }
    // Fn+S: find text on the page (DESIGN-pages §6); Fn+J: the input and the list (§8); false: the page has none
    virtual bool search(App &) { return false; }
    virtual bool focusSwitch(App &) { return false; }
    // Fn+F on a page with a fuller view elsewhere (the ask sheet: the whole chat, §5); false: the
    // page itself goes full screen
    virtual bool fullView(App &) { return false; }
    // a key no table matched: typing; default: arrows move the focus over focusable nodes, Enter
    // activates the focused one
    virtual bool key(App &app, const KeyEvent &k);
    virtual bool activate(App &, const char *key) { return false; }
    int focus = 0;
};

}  // namespace fy
