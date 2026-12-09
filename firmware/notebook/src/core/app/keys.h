// Keys, one meaning each (D104, docs/DESIGN-ux.md 8.1, docs/PHILOSOPHY.md 2).
//
// Three layers:
//  1. system keys, the same on every page; App handles them before the page and a page cannot take
//     them (SYSTEM_KEYS, D129): ` back one level (Page::onBack may leave a mode first), Fn+` pause / go
//     on her work, Fn+H this page's keys, Fn+M home, Fn+F full screen, Fn+S search the page (Page::
//     search), Fn+J the input and the list (Page::focusSwitch), Tab ask her (Page::talk);
//  2. common verbs (arrows move, Enter confirm, Del delete, [ ] previous / next, p take): every page
//     means the same by them, on its own things;
//  3. a page's own keys.
// A page lists its keys in a table (Page::keys, by its mode); App runs the matching action
// (Page::act) and the bottom bar and the Fn+H help are drawn from the same table, so what is shown
// is what the keys do. A key no table matches goes to Page::key (typing, the default focus moves).
#pragma once
#include <stdint.h>

#include "../bus.h"

namespace fy {

enum FnMatch : uint8_t { FN_NO, FN_YES, FN_ANY };

struct KeyBind {
    uint8_t code;      // K_CHAR (with ch), K_OK, K_DEL, K_UP ...
    char ch;           // K_CHAR: the character (letters match either case); RANGE: the first
    uint8_t fn;        // FnMatch
    uint8_t action;    // the page's action (Page::act); 0: listed only
    const char *cap;   // the key cap shown ("ENT", "F", "Fn+H", ";."); nullptr: not listed
    const char *zh, *en;
    uint8_t flags;
};
// flags
constexpr uint8_t KB_BAR = 1;     // in the bottom bar (all listed ones are in the help)
constexpr uint8_t KB_RANGE = 2;   // K_CHAR from ch to ch2 (the action gets the key)
constexpr uint8_t KB_TOP = 4;     // the bar shows it first

struct KeyTable {
    const KeyBind *b = nullptr;
    int n = 0;
    char ch2 = 0;   // the last character of a KB_RANGE bind (one range a table)
};

// a list of buttons (the default Page::key moves the focus, Enter activates): shown only
extern const KeyTable MENU_V, MENU_H;   // up / down, left / right

bool keyMatches(const KeyBind &b, const KeyEvent &k, char ch2);
const KeyBind *keyFind(const KeyTable &t, const KeyEvent &k);
// the bottom bar's "CAP|label|CAP|label" from the KB_BAR binds (and the system keys a page shows)
int keyBar(const KeyTable &t, char *out, int cap);
// The system keys (layer 1) in one table: App runs their actions, systemKey() checks against it and
// the Fn+H help lists it (D125 S5, B42-B43: they were if-chains in App, a list in the help and a
// third copy in systemKey). SK_PAUSE is the game's (App::onSystem); the rest are App's own.
enum SysAction : uint8_t { SK_BACK = 1, SK_ASK, SK_PAUSE, SK_HOME, SK_HELP, SK_FULL, SK_SEARCH, SK_FOCUS, SK_TURN, SK_SETTINGS, SK_COUNT };   // SK_TURN, SK_SETTINGS: the firmware's (onSystem), D24 / D30
extern const KeyTable SYSTEM_KEYS;
// a system key: true when App takes it before the page (the test checks no table binds one)
bool systemKey(const KeyEvent &k);
// the keys as the screen sees them (D24b, D29): in portrait the device is a quarter turned counter-
// clockwise (left edge down), so ; points left, . right, , down and / up; and the hand reaches only
// the keyboard's right half, so ' is Tab and Del is ` there (not while typing). Landscape: as they are.
KeyEvent turned(const KeyEvent &k, bool textMode);
const char *keyName(const char *cap);   // a key's cap as shown now ("TAB" is "'" in portrait)

// a held arrow or Del repeats (and ; . , / in text pages, where they are characters): after
// REPEAT_DELAY_MS every REPEAT_EVERY_MS, twice as fast once held REPEAT_FAST_AFTER_MS (D112)
constexpr uint32_t REPEAT_DELAY_MS = 350, REPEAT_EVERY_MS = 60, REPEAT_FAST_AFTER_MS = 2000;
// a held key's repeats (the hal's keyboard polls it): true when one is due now
struct KeyRepeat {
    KeyEvent held{};
    bool on = false;
    uint32_t since = 0, last = 0;
    void press(const KeyEvent &k, uint32_t now);   // a key went down
    void release();
    bool due(uint32_t now, KeyEvent &out);          // still held: the key again when it is time
    static bool repeats(const KeyEvent &k);         // arrows (and ; . , / typed), Del
};

}  // namespace fy
