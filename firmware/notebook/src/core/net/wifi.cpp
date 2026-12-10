#include "wifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../app/app.h"
#include "../fs/card.h"
#include "../fs/fs.h"
#include "../fs/log.h"
#include "../hal/hal.h"
#include "../task/tasks.h"
#include "net.h"

namespace fy::wifi {

namespace {

constexpr uint32_t SLOT_MS = 12000;   // a network by name (a scan, then joining)

std::atomic<uint8_t> st{(uint8_t)State::Off};
char current[SSID_LEN] = "";
bool queued = false;
std::atomic<bool> pausedNow{false};   // a game has the Wi-Fi's memory (D98)

void names(int slot, char *ssidKey, char *passKey, int cap) {
    if (!slot) snprintf(ssidKey, cap, "wifi.ssid"), snprintf(passKey, cap, "wifi.password");
    else snprintf(ssidKey, cap, "wifi%d.ssid", slot), snprintf(passKey, cap, "wifi%d.password", slot);
}

bool load(int slot, char *ssid, char *pass) {
    char k1[24], k2[24];
    names(slot, k1, k2, sizeof k1);
    if (fs::secret(k1, ssid, SSID_LEN) <= 0) return false;
    if (fs::secret(k2, pass, PASS_LEN) < 0) pass[0] = 0;
    return true;
}

// the slot of the network last joined (secret wifi.fast), tried first. Joining its access point
// directly (BSSID and channel, no scan) was measured slower on the device (11-21: 5.7 s against
// 4.0 s by name), so only the order is kept.
int lastSlot() {
    char v[8];
    if (fs::secret("wifi.fast", v, sizeof v) <= 0) return -1;
    int slot = atoi(v);
    return slot >= 0 && slot < SLOTS ? slot : -1;
}

void remember(int slot) {
    if (lastSlot() == slot) return;
    char v[8];
    snprintf(v, sizeof v, "%d", slot);
    fs::setSecret("wifi.fast", v, strlen(v));
}

uint32_t tStart = 0, tTry = 0;   // the join's start, the last try's start (hal::ms)
const char *how = "";

std::atomic<int> failRun{0};
std::atomic<bool> heldNow{false};   // the phone setup has the radio (D57)

bool up(int slot, const char *ssid) {
    snprintf(current, sizeof current, "%s", ssid);
    st = (uint8_t)State::Up;
    failRun = 0;
    remember(slot);
    logs::put(logs::OUT, "wifi: up on %s (%s) in %u ms, %u ms the last try", ssid, how, (unsigned)(hal::ms() - tStart),
              (unsigned)(hal::ms() - tTry));
    return true;
}

void job(const char *) {
    queued = false;
    char why[112];
    if (!connect(why, sizeof why)) logs::put(logs::OUT, "wifi: %s", why);
    app().invalidate();
}

void onEvent(const Event &e, void *) {
    if (e.type == Ev::CardState && card::state() == card::State::Mounted && state() != State::Up && !pausedNow) connectLater();
}

}  // namespace

const char *stateName(State s) {
    static const char *const N[] = {"off", "not-set", "connecting", "up", "failed"};
    return N[(int)s];
}

void begin() {
    app().bus.subscribe(evBit(Ev::CardState), onEvent, nullptr);
    if (card::state() == card::State::Mounted) connectLater();
}

State state() {
    State s = (State)st.load();
    if (s == State::Up && !hal::wifiConnected()) return State::Connecting;   // the driver mends a drop
    return s;
}

const char *ssid() { return current; }

bool pause() {
    if (pausedNow) return true;
    if (queued || st == (uint8_t)State::Connecting) return false;   // a join under way on the feiyu task
    pausedNow = true;
    hal::radio(false);
    st = (uint8_t)State::Off;
    logs::put(logs::OUT, "wifi: off while a game uses its memory");
    return true;
}

void resume() {
    if (!pausedNow) return;
    pausedNow = false;
    hal::radio(true);
    connectLater();
}

bool paused() { return pausedNow; }

void hold(bool on) {
    heldNow = on;
    hal::wifiHold(on);
}

bool connect(char *why, int cap) {
    if (heldNow) {
        snprintf(why, cap, "Wi-Fi waits for the phone setup");
        return false;
    }
    if (pausedNow) {
        snprintf(why, cap, "a game is using the Wi-Fi's memory: it comes back when the game stops");
        return false;
    }
    if (!net::enabled()) {
        st = (uint8_t)State::Off;
        snprintf(why, cap, "the network is switched off (net on)");
        return false;
    }
    if (hal::wifiConnected()) {
        if (st != (uint8_t)State::Up) st = (uint8_t)State::Up;
        return true;
    }
    char ssid[SSID_LEN], pass[PASS_LEN];
    bool any = false;
    tStart = hal::ms();
    st = (uint8_t)State::Connecting;
    app().invalidate();
    int last = lastSlot();
    // every saved network by name, the one last joined first
    for (int i = 0; i < SLOTS; ++i) {
        int slot = last >= 0 ? (last + i) % SLOTS : i;
        if (!load(slot, ssid, pass)) continue;
        any = true;
        snprintf(current, sizeof current, "%s", ssid);
        tTry = hal::ms(), how = i ? "another saved network" : "the last network";
        bool ok = hal::wifiConnect(ssid, pass, SLOT_MS, why, cap);
        memset(pass, 0, sizeof pass);
        if (ok) return up(slot, ssid);
        if (heldNow) {   // the phone setup came: not a failure of these networks
            memset(pass, 0, sizeof pass);
            st = (uint8_t)State::Off;
            return false;
        }
    }
    memset(pass, 0, sizeof pass);
    if (!any) {
        st = (uint8_t)State::NotSet;
        current[0] = 0;
        snprintf(why, cap, "no Wi-Fi saved: Settings > phone setup (scan the code), or secret set wifi.ssid");
        return false;
    }
    st = (uint8_t)State::Failed;
    failRun++;
    return false;
}

int failures() { return failRun; }

void connectLater() {
    if (queued) return;
    queued = true;
    if (!tasks::feiyu(job, "")) queued = false;
}

int saved(char out[][SSID_LEN], int cap) {
    int k = 0;
    char pass[PASS_LEN];
    for (int i = 0; i < SLOTS && k < cap; ++i)
        if (load(i, out[k], pass)) k++;
    memset(pass, 0, sizeof pass);
    return k;
}

bool save(const char *ssid, const char *pass, char *why, int cap) {
    size_t sl = strlen(ssid), pl = strlen(pass);
    if (!sl || sl >= SSID_LEN) return snprintf(why, cap, "a network's name is 1-32 bytes"), false;
    if (pl && (pl < 8 || pl >= PASS_LEN)) return snprintf(why, cap, "a Wi-Fi password is 8-64 characters (or none)"), false;
    char s[SSID_LEN], p[PASS_LEN];
    int slot = -1, freeSlot = -1;
    for (int i = 0; i < SLOTS; ++i) {
        if (!load(i, s, p)) {
            if (freeSlot < 0) freeSlot = i;
        } else if (!strcmp(s, ssid)) slot = i;
    }
    memset(p, 0, sizeof p);
    if (slot < 0) slot = freeSlot;
    if (slot < 0) return snprintf(why, cap, "%d networks are saved already: forget one first", SLOTS), false;
    char k1[24], k2[24];
    names(slot, k1, k2, sizeof k1);
    fs::Result r = fs::setSecret(k1, ssid, sl);
    if (r.ok()) r = fs::setSecret(k2, pass, pl);   // "" removes it: an open network
    if (!r.ok()) return snprintf(why, cap, "%s", r.why), false;
    return true;
}

bool forget(const char *ssid) {
    char s[SSID_LEN], p[PASS_LEN];
    for (int i = 0; i < SLOTS; ++i) {
        if (!load(i, s, p) || strcmp(s, ssid)) continue;
        char k1[24], k2[24];
        names(i, k1, k2, sizeof k1);
        fs::setSecret(k1, "", 0);
        fs::setSecret(k2, "", 0);
        if (lastSlot() == i) fs::setSecret("wifi.fast", "", 0);
        memset(p, 0, sizeof p);
        return true;
    }
    memset(p, 0, sizeof p);
    return false;
}

}  // namespace fy::wifi
