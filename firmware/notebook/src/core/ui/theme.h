// Colour tokens. Pages and widgets only use these, so a theme swap recolours everything.
// The first theme copied the token values of launcher_orbit's NOVA theme; now OCEAN (kit.cpp)
// (github.com/BenjaminAddison/launcher_orbit, MIT): coral on deep indigo.
#pragma once
#include <stdint.h>

namespace fy {

struct Theme {
    const char *name;
    uint16_t bg, bg2, bg3;          // three surface levels
    uint16_t line, line2;           // dividers
    uint16_t dim, text, hi;         // three text levels
    uint16_t acc, accD, accL, onAcc;  // accent ramp and the text colour on top of it
    uint16_t sec, secD;             // secondary accent
    uint16_t ok, warn, err;
    uint16_t sky0, sky1, sky2;      // backdrop for scenic pages
    uint16_t star;
    uint16_t bar = 0, barKey = 0, onBar = 0;   // the hint bar, its key caps, its words; bar 0: the page's own colours
};

extern Theme T;   // the active theme

}  // namespace fy
