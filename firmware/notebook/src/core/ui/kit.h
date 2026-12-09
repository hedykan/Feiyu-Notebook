// Widgets drawn from theme tokens (rules follow launcher_orbit's UI kit: flat fills, 1 px lines,
// full-row accent selection, key-cap hints, dithering instead of alpha).
#pragma once
#include "../app/keys.h"
#include "../gfx/gfx.h"
#include "../hal/hal.h"
#include "i18n.h"
#include "icons.h"
#include "theme.h"

namespace fy {

// ---- UI spec: every size and timing that shapes the look lives here, so it is tuned in one place

// layout (px)
constexpr int HDR_H = 12;           // header bar
struct FootY {                        // hint bar top; the bar runs to the bottom edge (10 px): H - 10
    constexpr FootY() {}
    operator int() const { return H - 10; }   // landscape 125, portrait 230 (D24)
};
inline constexpr FootY FOOT_Y;
constexpr int TAB_H = 13;           // workbench tab strip
constexpr int ROW_H = 13;           // list row (settings)
constexpr int SECTION_H = 11;       // section label in a list
constexpr int MENU_ROW_H = 14;      // menu row inside a panel (pause)
constexpr int MENU_GAP = 1;         // space between menu rows
constexpr int PANEL_TITLE_H = 11;   // panel title strip, rule included
constexpr int PAD = 4;              // text inset from a box edge

// shape (px)
constexpr int RADIUS = 5;           // corners of panels, inputs and buttons
constexpr int BUTTON_H = 13;
constexpr int INPUT_H = 13;
constexpr int KEYCAP_H = 8;         // key caps in the hint bar
constexpr int KEYCAP_R = 1;         // their corners (8 px tall: more would make pills)
constexpr int TOGGLE_W = 15, TOGGLE_H = 8;

// motion (ms)
constexpr uint32_t FRAME_MS = 33;   // frame interval cap (~30 fps)
constexpr uint32_t TOAST_MS = 5000; // the mascot's reply toast
constexpr uint32_t WIPE_MS = 240;   // page change: wipe
constexpr uint32_t FADE_MS = 450;   // boot -> home: Bayer dissolve
constexpr uint32_t SHAKE_MS = 160;  // error shake
constexpr uint32_t BUMP_MS = 120;   // bumped the end of a list

int statusCluster(Gfx &g, int xr, int y, const hal::Status &st);   // returns its left edge
// title bar: icon + title + optional crumb, accent underline under the title, status on the right
// full screen (D129 Fn+F): header() and hints() draw nothing; a page's body keeps its place
void setFullscreen(bool on, uint32_t now);
bool fullscreen();
bool fullscreenBadge(Gfx &g, uint32_t now);     // "全屏" at the top right for a second after it was turned on
void header(Gfx &g, uint8_t ic, const char *title, const char *crumb, const hal::Status &st, bool bg = true);
int keycap(Gfx &g, const char *k, int x, int y, bool hot = false);
// items: "KEY|LABEL|KEY|LABEL..."; over = drawn over art (no bar, outlined labels)
// the bar; right: pixels kept free at its right end (an editor's save state); items that do not fit
// whole are left out (the first ones are the keys of every page, D110)
void hints(Gfx &g, const char *items, bool over = false, int right = 0);
void hints(Gfx &g, const KeyTable &t, bool over = false, int right = 0);   // the bar from a page's key table (D104)
void section(Gfx &g, int x, int y, const char *label);
// ctrlW: room kept at the right end for a control drawn over the row (a toggle); right goes left of it
void row(Gfx &g, int x, int y, int w, int h, const char *label, const char *right, uint8_t ic, bool sel, bool danger = false, int ctrlW = 0);
void toggle(Gfx &g, int x, int y, bool on, bool sel);
void miniBar(Gfx &g, int x, int y, int w, float frac, bool sel);
void segBar(Gfx &g, int x, int y, int w, int h, float frac, uint16_t c);
void panel(Gfx &g, int x, int y, int w, int h, const char *title = nullptr);   // RADIUS corners, like every box
void corners(Gfx &g, int x, int y, int w, int h, uint16_t c, int len = 3);
void spinner(Gfx &g, int x, int y, uint16_t c, uint32_t t);
void backdrop(Gfx &g);   // dim whatever is behind an overlay (a blend toward the deep navy)
void seabed(Gfx &g, uint32_t now);   // the home background: daytime seabed, its shafts and seaweed moving (art.h)
void glass(Gfx &g, int y, int h);   // a bar over the seabed: the sea shows through, darker
// text with a 1 px hard shadow below (STYLE.md 4: on a bright or busy ground)
int shadowText(Gfx &g, const Font &f, const char *s, int x, int y, uint16_t c, Align a = AL_L, int maxw = 0);
// 大肥鱼 (docs/MASCOT.md): a 32x32 pose at (x, y), animated by now; a 10x10 status head
// what she does (art.h MASCOT, in this order): her state's first (Listen: talking with the person, Work:
// typing on her laptop while a tool runs, Error: worried), then reading, a test, glad after an answer,
// asleep when nothing has happened for a while, and what she does idle: rice now and then, walking
// (on a page that moves her), sitting, waving, floating, hopping
enum class Pose : uint8_t { Idle, Listen, Think, Work, Error, Read, Test, Happy, Sleep, Rice, Walk, Sit, Wave, Float, Hop };
enum class Mood : uint8_t { Neutral, Think, Happy, Worried };
void mascot(Gfx &g, Pose p, int x, int y, uint32_t now, bool flip = false);
void mascotHead(Gfx &g, Mood m, int x, int y, bool small = false);   // 20x20, or 10x10 (the title bar)
// Motion (D96): one feel everywhere, the shelf's: things come in a little past their place and
// settle back (ease), and leave speeding up (easeIn). phase() is how far a motion that began at
// `since` is at `now` (0..1). Sizes and places alike: mix(from, to, ease(phase(...))).
constexpr uint32_t MOTION_MS = 220;
float phase(uint32_t since, uint32_t now, uint32_t ms = MOTION_MS);
float ease(float t);     // ease-out-back: 0 .. ~1.1 .. 1
// sinf of an angle wrapped to [-pi, pi] first (D121): the animations' angles grow with the time since
// boot, and past ~200 newlib's sinf takes its slow path (29 us a call measured): the home page's light
// shafts, a sinf a pixel, went from 17 to 43 ms a frame a few minutes after boot
float wave(float x);
float easeIn(float t);   // ease-in (cubic): leaving
int mix(int from, int to, float t);

// a QR code of text (the smallest version that holds it, error correction low) on a white square of
// side x side at (x, y), modules as big as fit, a quiet zone around; false when it does not fit
bool qr(Gfx &g, const char *text, int x, int y, int side, float sx = 1.0f);   // sx: its width squeezed (a flip)
// What she does now, everywhere she is drawn: listening (voice), a tool running ("第 N 步 · read …"),
// thinking (waiting for the model), ERROR_MS after an answer she could not give the error pose,
// else idle. Her head the same way: thinking while she works, worried after a failure, HAPPY_MS of
// happy after an answer, else neutral.
class App;
constexpr uint32_t ERROR_MS = 4000, HAPPY_MS = 3000;
// her pose now; walk: the page moves her, so idle she may walk (Pose::Walk, idleWalk says where)
Pose mascotPose(const App &a, bool walk = false);
float idleWalk(const App &a);   // in a walk: how far along it is (0..1)
const char *poseName(Pose p);   // idle listen think work error
Mood mascotMood(const App &a);
// the end of her reasoning (App::thought, D93) in two lines of small dim text at (x, y), w wide;
// nothing when she does not think. Returns the height drawn.
int drawThought(Gfx &g, const App &a, int x, int y, int w);
// wrap UTF-8 text into lines of width w; returns the number of lines drawn
// wrapped text: lines skip.. skip+maxLines-1 drawn (a scrolled view); returns the lines drawn
int paragraph(Gfx &g, const Font &f, const char *s, int x, int y, int w, int maxLines, uint16_t c, int lineH, int skip = 0, int len = -1);   // len: the text's length when not terminated
int paragraphLinked(Gfx &g, const Font &f, const char *s, int x, int y, int w, int maxLines, uint16_t c, uint16_t linkC, int lineH, int skip = 0, int len = -1, int pick = -1, uint16_t pickC = 0);   // pick: that link (0-based) in pickC   // [[links]] coloured, underlined
int paragraphLines(const Font &f, const char *s, int w, int len = -1);   // lines the text wraps to
// small up / down marks at the right edge of a scrolled text (x: the marks' column)
void scrollMarks(Gfx &g, int x, int top, int bottom, bool up, bool down);

}  // namespace fy
