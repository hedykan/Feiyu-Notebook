// Portrait and landscape (D24): the device's gravity turns the screen (portrait with the left edge
// down, landscape with the top up; lying flat it stays), or Fn+R locks it one way. Front task.
#pragma once
#include <stdint.h>

namespace fy::nb::orient {

enum Mode : int { AUTO = 0, LANDSCAPE = 1, PORTRAIT = 2 };

void begin();             // the mode kept from before (NVS); a locked portrait turns at once
void tick(uint32_t now);  // every frame: gravity read every 100 ms, a pose held 0.5 s turns
void next();              // Fn+R: auto -> landscape -> portrait -> auto (no IMU: landscape <-> portrait)
Mode mode();
void set(Mode m, bool tell);   // the settings page and Fn+R: kept in NVS; tell: say it on the hint line
const char *name(Mode m, bool said);   // in the language: short (the settings page) or as said
bool hasImu();
// tests (nb tilt): gravity as the screen's right and top would feel it, in g; off: the real IMU
void fake(bool on, float right = 0, float top = 0);
bool reading(float &right, float &top);   // what tick() would see now (false: no IMU, no fake)

}  // namespace fy::nb::orient
