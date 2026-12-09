#include "orient.h"

#include "../core/ui/i18n.h"

#include <math.h>

#include "../core/app/app.h"
#include "../core/hal/hal.h"

namespace fy::nb::orient {

namespace {

constexpr const char *KEY = "nb.orient";   // NVS: the mode
constexpr uint32_t READ_MS = 100, HOLD_MS = 500;
constexpr float LEAN = 0.55f, CLEAR = 1.3f;   // g along an edge, and over the other edge's by this much

// the IMU's axes to the screen's (landscape): which raw axis points to the right edge and which to
// the top edge, and their signs. An accelerometer at rest reads "up" (+1 g away from the ground).
constexpr int RIGHT_AXIS = 0, TOP_AXIS = 1;
constexpr float RIGHT_SIGN = 1, TOP_SIGN = 1;

Mode mode_ = AUTO;
bool faking = false;
float fakeRight = 0, fakeTop = 0;
uint32_t lastRead = 0, since = 0;
int want = -1;   // the pose seen: 1 portrait, 0 landscape, -1 none (flat, or between)

}  // namespace

bool reading(float &right, float &top) {
    if (faking) return right = fakeRight, top = fakeTop, true;
    float a[3];
    if (!hal::accel(a[0], a[1], a[2])) return false;
    right = RIGHT_SIGN * a[RIGHT_AXIS], top = TOP_SIGN * a[TOP_AXIS];
    return true;
}

bool hasImu() {
    float r, t;
    return reading(r, t);
}

Mode mode() { return mode_; }

void fake(bool on, float right, float top) { faking = on, fakeRight = right, fakeTop = top; }

void begin() {
    mode_ = (Mode)hal::keepGet(KEY, AUTO);
    if (mode_ < AUTO || mode_ > PORTRAIT) mode_ = AUTO;
    if (mode_ == PORTRAIT) app().setPortrait(true);
}

void set(Mode m, bool tell) {
    mode_ = m;
    hal::keepSet(KEY, mode_);
    want = -1;
    if (mode_ != AUTO) app().setPortrait(mode_ == PORTRAIT);
    else {   // back to following gravity: lying flat (no pose) is landscape, the default
        float r = 0, t = 0;
        reading(r, t);
        app().setPortrait(r > LEAN && r > CLEAR * fabsf(t));
    }
    if (tell) app().say(name(mode_, true));
}

void next() {
    if (!hasImu()) set(portrait() ? LANDSCAPE : PORTRAIT, true);   // nothing to sense: a plain switch
    else set(mode_ == AUTO ? LANDSCAPE : mode_ == LANDSCAPE ? PORTRAIT : AUTO, true);
}

const char *name(Mode m, bool said) {
    if (m == AUTO) return said ? tr("屏幕方向：跟着重力转", "Screen: turns with gravity") : tr("跟着重力", "Auto");
    if (m == PORTRAIT) return said ? tr("屏幕方向：锁定竖屏（Fn+R 换）", "Screen: portrait, locked (Fn+R)") : tr("锁竖屏", "Portrait");
    return said ? tr("屏幕方向：锁定横屏（Fn+R 换）", "Screen: landscape, locked (Fn+R)") : tr("锁横屏", "Landscape");
}

void tick(uint32_t now) {
    if (mode_ != AUTO || now - lastRead < READ_MS) return;
    lastRead = now;
    float r, t;
    if (!reading(r, t)) return;
    int pose = r > LEAN && r > CLEAR * fabsf(t) ? 1 : t > LEAN && t > CLEAR * fabsf(r) ? 0 : -1;
    if (pose != want) want = pose, since = now;
    if (want >= 0 && now - since >= HOLD_MS && (want == 1) != portrait()) app().setPortrait(want == 1);
}

}  // namespace fy::nb::orient
