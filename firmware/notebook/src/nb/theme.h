// The notebook's colours: VS Code's default dark theme (Dark Modern, with Dark+'s syntax colours).
#pragma once
#include <stdint.h>

namespace fy::nb {
void useTheme();   // at boot: into the core's active theme fy::T (the core is not edited, D8)
// what the reading page colours Markdown with, as VS Code does
extern const uint16_t SYN_BLUE, SYN_ORANGE, SYN_PURPLE, SYN_TEAL, SYN_GREEN, SYN_GREY;
}  // namespace fy::nb
