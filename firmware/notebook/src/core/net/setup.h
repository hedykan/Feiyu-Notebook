// Phone setup (D92): the console opens a WPA2 hotspot (FEIYU-XXXX, a fresh 8-digit password) and
// a web page on it (a captive portal: phones open it themselves), shown as QR codes on its
// screen, one at a time (join the hotspot, then open the page: D56). The page sets the Wi-Fi networks (the ones around
// listed) and the keys (DeepSeek, Qwen, PixelLab; written, never read back: only their last four
// characters show). The hotspot closes on 完成 (the page or the console) or after IDLE_MS without a
// request; then the console joins Wi-Fi with what was set. It all runs on the feiyu task (the card
// is reached there; the mascot's questions wait).
#pragma once
#include <stdint.h>

#include "../hal/hal.h"

namespace fy::setup {

constexpr uint32_t IDLE_MS = 10 * 60 * 1000;
enum class State : uint8_t { Off, Starting, On, Joining, Restarting, Failed };
const char *stateName(State s);   // off starting on joining restarting failed

void start();   // front task: opens the hotspot (on the feiyu task)
void stop();    // front task: closes it; Wi-Fi is joined after
State state();

// what the console shows (front task reads; the setup writes)
struct Shown {
    char ssid[16];       // FEIYU-XXXX
    char pass[12];       // 8 digits, while it is on
    char ip[16];         // 192.168.4.1
    int clients;         // phones on the hotspot
    char last[64];       // the last change made from the phone ("Wi-Fi home-wifi 已保存")
    uint32_t lastAt;     // App::now-ish (hal::ms) of it
};
const Shown &shown();
// the Wi-Fi join code (WIFI:T:WPA;S:..;P:..;;) and the page's address
void joinCode(char *out, int cap);
void pageUrl(char *out, int cap);

// one request to the page (the web server's, and the console's phone req): any task but the front one
void handle(const hal::WebReq &rq, hal::WebRes &res, void *ctx);

}  // namespace fy::setup
