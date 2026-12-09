#include "clock.h"

#include <stdio.h>
#include <string.h>

#include <atomic>

#include "../hal/hal.h"

namespace fy::clock {

namespace {
std::atomic<uint32_t> base{0}, baseMs{0};

// days from 1970-01-01 to y-m-d (proleptic Gregorian; Howard Hinnant's days_from_civil)
int32_t days(int y, int m, int d) {
    y -= m <= 2;
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    int32_t yoe = y - era * 400;
    int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int32_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil(int32_t z, int &y, int &m, int &d) {
    z += 719468;
    int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    int32_t doe = z - era * 146097;
    int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int32_t mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp + (mp < 10 ? 3 : -9);
    y = yoe + era * 400 + (m <= 2);
}
}  // namespace

uint32_t fromParts(int y, int mo, int d, int h, int mi, int s) {
    return (uint32_t)(days(y, mo, d) * 86400 + h * 3600 + mi * 60 + s);
}

uint32_t parseHttpDate(const char *v) {
    static const char *const MON = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = "";
    int d, y, h, mi, s;
    const char *comma = strchr(v, ',');
    if (sscanf(comma ? comma + 1 : v, "%d %3s %d %d:%d:%d", &d, mon, &y, &h, &mi, &s) != 6) return 0;
    const char *at = mon[0] ? strstr(MON, mon) : nullptr;
    if (!at || (at - MON) % 3 || y < 2024) return 0;
    return fromParts(y, (int)(at - MON) / 3 + 1, d, h, mi, s);
}

void fromHttpDate(const char *v) {
    uint32_t t = parseHttpDate(v);
    if (!t) return;
    base = t;
    baseMs = hal::ms();
}

Local local(uint32_t t) {
    Local l{};
    int32_t z = (int32_t)(t + ZONE_SECONDS), day = z / 86400, sec = z % 86400;
    civil(day, l.y, l.mo, l.d);
    l.h = (int)(sec / 3600), l.mi = (int)(sec / 60 % 60), l.s = (int)(sec % 60);
    l.wday = (int)((day + 4) % 7) + 1;   // 1970-01-01 was a Thursday; 1 = Sunday (Lua's os.date)
    return l;
}

uint32_t now() {
    uint32_t b = base;
    return b ? b + (hal::ms() - baseMs) / 1000 : 0;
}

void label(uint32_t t, char *out, int cap) {
    if (!t) return (void)(out[0] = 0);
    int32_t local = (int32_t)(t + ZONE_SECONDS), today = now() ? (int32_t)((now() + ZONE_SECONDS) / 86400) : -1;
    int32_t day = local / 86400, sec = local % 86400;
    int y, m, d;
    civil(day, y, m, d);
    if (day == today) snprintf(out, cap, "今天 %02d:%02d", (int)(sec / 3600), (int)(sec / 60 % 60));
    else if (day == today - 1) snprintf(out, cap, "昨天 %02d:%02d", (int)(sec / 3600), (int)(sec / 60 % 60));
    else snprintf(out, cap, "%02d-%02d %02d:%02d", m, d, (int)(sec / 3600), (int)(sec / 60 % 60));
}

}  // namespace fy::clock
