// System art (tools/gen_art.py from tools/art/): the home background and the mascot, 大肥鱼
// (docs/MASCOT.md: the blue whale maid of DeepSeek's community art, aligned with the reference sheet).
#pragma once
#include "../gfx/gfx.h"

namespace fy::art {

// the home background in layers the device animates (kit.cpp seabed()): the base (water, sand,
// rocks; its top BG_SURFACE rows are the rippling surface), the light shafts and the seaweed, each
// keyed and placed at its _X/_Y; one palette (index 0 = transparent)
extern const Image8 BG_HOME;
extern const Image8 BG_RAYS, BG_WEED;
extern const int BG_RAYS_X, BG_RAYS_Y, BG_WEED_X, BG_WEED_Y, BG_SURFACE;

// 32x32 frames, 6 a pose, index 0 transparent, in the order of kit.h's Pose (v4, 11-25: drawn after
// the reference sheet, in its colours)
constexpr int MASCOT_POSES = 15;
extern const Image8 MASCOT[MASCOT_POSES][6];
extern const Image8 MASCOT_HEAD[4];         // 20x20 status heads (cut from the poses): neutral think happy worried
extern const Image8 MASCOT_HEAD_SMALL[4];   // the same at 10x10, for the title bar

}  // namespace fy::art
