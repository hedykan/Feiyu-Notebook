// 8x8 two-tone icons defined in code ('#' = main colour, '+' = second colour).
#pragma once
#include <stdint.h>

#include "../gfx/gfx.h"

namespace fy {

enum Icon : uint8_t {
    IC_CHAT, IC_CODE, IC_SPRITE, IC_MAP, IC_SFX, IC_MUSIC, IC_PLAY, IC_EDIT, IC_TRASH, IC_SHARE,
    IC_GEAR, IC_HOME, IC_CART, IC_PLUS, IC_CHECK, IC_STAR, IC_FISH, IC_RESTART, IC_TOOLS, IC_SUN,
    IC_SPEAKER, IC_WIFI, IC_SAVE, IC_INFO, IC_COUNT, IC_NONE = 255
};

void icon(Gfx &g, uint8_t id, int x, int y, uint16_t c1, uint16_t c2);

}  // namespace fy
