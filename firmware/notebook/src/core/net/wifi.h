// Wi-Fi (D92): the saved networks, joined in the background at boot and whenever the mascot, a
// recogniser or pix needs the network. Up to SLOTS networks are kept as secrets (slot 0 is the old
// wifi.ssid / wifi.password; then wifi1. wifi2. wifi3.); the one last joined (secret wifi.fast) is
// tried first. Joining takes ~4 s on the device (a scan, association, DHCP), in the background.
#pragma once
#include <stdint.h>

namespace fy::wifi {

constexpr int SLOTS = 4;
constexpr int SSID_LEN = 33, PASS_LEN = 65;
enum class State : uint8_t { Off, NotSet, Connecting, Up, Failed };
const char *stateName(State s);   // off not-set connecting up failed

void begin();      // front task, at boot: joins in the background once the card is up
State state();     // any task (Up while the driver mends a drop is Connecting)
int failures();    // any task: tries in a row that found no saved network to join (0 once up)
const char *ssid();   // the network joined or being tried ("" when none)

// Any task but the front one: joins a saved network (the last one first, at its access point
// first), or says why not. Already up: true at once.
bool connect(char *why, int cap);
// on: joins stop at once and none starts until off (the phone setup, D57); not counted as failures
void hold(bool on);
void connectLater();   // front task: the same on the feiyu task, in the background

// While a cartridge is played with the Wi-Fi's memory (D98): the radio is off and nothing joins
// (connect says why); resume turns it on and joins in the background.
bool pause();    // front task: false when it cannot now (joining)
void resume();   // front task
bool paused();   // any task

// the saved networks (any task but the front one)
int saved(char out[][SSID_LEN], int cap);
bool save(const char *ssid, const char *pass, char *why, int cap);   // that name's slot, or a free one
bool forget(const char *ssid);

}  // namespace fy::wifi
