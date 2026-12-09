// VS Code's default dark theme (the user, 2026-12-08): Dark Modern's surfaces and blue
// (microsoft/vscode extensions/theme-defaults/themes/dark_modern.json) and Dark+'s syntax colours
// (dark_plus.json, dark_vs.json). The panel is RGB565: a grey whose green does not land on twice its
// red and blue turns green (#1F1F1F showed as #181C18), so each grey is the nearest one that stays grey.
#include "theme.h"
#include "../core/gfx/screen.h"
#include "../core/ui/theme.h"

namespace fy::nb {

const uint16_t SYN_BLUE = rgb(0x569cd6);     // keywords, headings, YAML keys
const uint16_t SYN_ORANGE = rgb(0xce9178);   // strings
const uint16_t SYN_PURPLE = rgb(0xc586c0);   // control keywords
const uint16_t SYN_TEAL = rgb(0x4ec9b0);     // types
const uint16_t SYN_GREEN = rgb(0x6a9955);    // comments
const uint16_t SYN_GREY = rgb(0x6e7681);     // line numbers

void useTheme() {
    T = Theme{
        "DARK MODERN",
        rgb(0x202020), rgb(0x181818), rgb(0x313131),   // editor #1F1F1F, bars #181818, inputs #313131
        rgb(0x2b2b2b), rgb(0x434343),                  // borders #2B2B2B, separators #454545
        rgb(0x9b9b9b), rgb(0xcbcbcb), rgb(0xffffff),   // description #9D9D9D, text #CCCCCC
        rgb(0x0078d4), rgb(0x04395e), rgb(0x4daafc), rgb(0xffffff),   // the blue, list selection, link
        rgb(0xc586c0), rgb(0x68217a),                  // the purple (keywords; the old no-folder bar)
        rgb(0x89d185), rgb(0xcca700), rgb(0xf85149),   // passed, warning, error
        rgb(0x181818), rgb(0x202020), rgb(0x2b2b2b),
        rgb(0xdcdcaa),
        rgb(0x68217a), rgb(0x8a3a9e), rgb(0xffffff),   // the hint bar: VS Code's purple status bar (no folder open), white words (D33)
    };
}

}  // namespace fy::nb
