// Wall-clock time (D101). The console has no clock of its own and no time service: the time comes
// from the Date header of the replies it gets anyway (the model's, the recogniser's), and runs on
// from there with the uptime. Until the first reply it is unknown (0).
#pragma once
#include <stdint.h>

namespace fy::clock {

constexpr int32_t ZONE_SECONDS = 8 * 3600;   // the person's time zone (China); a setting when needed

void fromHttpDate(const char *v);   // any task: "Sat, 22 Nov 2026 06:12:01 GMT"
uint32_t parseHttpDate(const char *v);   // the same date as seconds since 1970 (UTC), 0 when it is not one
uint32_t now();                     // seconds since 1970 (UTC), 0 while unknown
// "今天 14:02", "昨天 21:15", "11-20 09:03"; "" for 0
void label(uint32_t t, char *out, int cap);
// t in the person's time zone: year, month 1-12, day, hour, minute, second, weekday (1 Sunday .. 7)
struct Local {
    int y, mo, d, h, mi, s, wday;
};
Local local(uint32_t t);
// tests: the time from y-m-d h:m:s (UTC)
uint32_t fromParts(int y, int mo, int d, int h, int mi, int s);

}  // namespace fy::clock
