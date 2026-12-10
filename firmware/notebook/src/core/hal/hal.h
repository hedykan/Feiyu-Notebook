// Hardware layer: the only code that knows about the Cardputer (hal_cardputer.cpp) or the
// desktop test harness (tools/desktop/hal_desktop.cpp). Threads and locks are in os.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "../bus.h"

namespace fy {
class Screen;
}

namespace fy::hal {

struct Status {
    int battery = 100;   // percent, -1 when unknown
    bool charging = false;
    bool wifi = false;
};

void begin();
uint32_t frontStack();                             // stack bytes of the task that runs setup/loop
uint32_t ms();
uint32_t us();                                     // for profiling
void present(Screen &s);                           // the 240x135 frame (screen.h: RGB565 or indexed); the device sends the rows that changed
bool pollKey(KeyEvent &out, bool textMode);        // one key press, if any
extern bool keyLog;                                // each press printed raw (KEYRAW, `keylog on`): finding a key's real value
bool keyHeld(uint8_t code, char ch);               // the key is down now (K_LEFT.. K_OK; K_CHAR: ch); false where unknown
constexpr int CONSOLE_IN = 512;                    // the longest console line taken, with its NUL (D120)
bool readLine(char *buf, int cap);                 // one line from the console (serial), if complete; a longer one is refused, not cut
void writeLine(const char *s);                     // one line to the console (any task)
Status status();
int freeHeap();                                    // bytes, -1 when unknown
int heapLargest();                                 // largest free block, bytes, -1 when unknown
int heapMinFree();                                 // lowest free heap since boot, -1 when unknown
void *allocRegion(size_t bytes);                   // 8-byte aligned internal RAM for a memory region
void freeRegion(void *p);                          // a region's memory back to the heap (lent, D56)
void restart();                                    // reboot the device
bool radio(bool on);                               // Wi-Fi radio on (station mode, not connected) or off
bool radioOn();
uint32_t radioHeap();   // what the radio took from the heap when it started (0: off; the net reserve, D36)
// Wi-Fi station (core/net/wifi): connect with a network's name and password (up to timeoutMs);
// with channel and bssid it joins that access point at once instead of scanning for the name
bool wifiConnect(const char *ssid, const char *pass, uint32_t timeoutMs, char *why, int cap, int channel = 0, const uint8_t *bssid = nullptr);
bool wifiConnected();
// on: a join under way gives up at once and none starts (the phone setup needs the radio, D57)
void wifiHold(bool on);
bool wifiLink(uint8_t bssid[6], int &channel);    // the access point joined; false when not connected
struct ScanEntry {
    char ssid[33];
    int8_t rssi;
    bool open;
};
int wifiScan(ScanEntry *out, int cap);            // networks around, strongest first, each name once (a few seconds)
// The phone setup (D92): a WPA2 hotspot, a web server on port 80 and a DNS answering every name with
// the hotspot's address (phones then open the page as a captive portal). The web server and DNS are
// polled by the task that started them.
uint32_t random32();                              // a hardware random number (the hotspot's password)
uint16_t chipTail();                              // the chip's MAC, last two bytes (the hotspot's name)
bool apStart(const char *ssid, const char *pass, char *ip, int ipCap);
void apStop();
int apClients();
struct WebReq {
    const char *method, *path, *body;   // body: a POST's raw body ("" when none)
};
struct WebRes {
    int code = 200;                     // 302: body is the Location
    const char *type = "text/html; charset=utf-8";
    const char *body = "";
    size_t len = 0;                     // 0: strlen(body)
};
using WebFn = void (*)(const WebReq &rq, WebRes &res, void *ctx);
bool webStart(WebFn fn, void *ctx);
void webPoll();
void webStop();
// TLS allocations go to the TLS region (on) or to the heap (off: the region is lent, D56). Off only
// with no TLS connection open
void tlsRegion(bool on);
void tlsStats(uint32_t &connections, uint32_t &heapFallbacks);   // TLS connections opened, and their allocations that went to the heap (the TLS region full)
void wifiDisconnect();
void netBegin();                                   // the hal's sockets become the network's (net::setConnFactory)
const char *resetReason();                         // why this boot happened: poweron, sw, panic, task_wdt, brownout, usb ...
void setBrightness(int level);                     // backlight 0..255
void setPortrait(bool on);                         // the panel turned: portrait with the left edge down, or landscape (D24; W and H are the caller's)
bool accel(float &x, float &y, float &z);          // gravity on the device's axes, in g; false: no IMU (the first Cardputer, the desktop)
bool setLcdClock(int mhz);                         // the panel's SPI write clock (a test: 40 or 80, D122)
void setVolume(int level);                         // speaker volume 0..255 (nothing plays yet)
// the microphone (M8, docs/11): 16-bit mono samples at rate. micQueue hands it a buffer to fill after
// the ones already queued and returns at once (false when MIC_QUEUE are queued); micBusy says how
// many queued buffers are not full yet, so a ring of them is filled while the full ones are written.
constexpr int MIC_QUEUE = 8;
bool micBegin(uint32_t rate);
bool micQueue(int16_t *buf, size_t n);
int micBusy();
void micEnd();

// TF card: called by the storage task only (D35). Once mounted, the card's FAT file system is
// reached with the POSIX calls (open, read, rename, opendir ...) on paths under cardRoot().
bool cardMount(int files);                         // files: how many may be open at once; false: no card
void cardUnmount();
const char *cardRoot();                            // "/sd" on the device; a directory on the desktop
uint64_t cardBytes();                              // capacity of the mounted card, 0 when unknown

// A few small integers that must survive a reboot without the card (it may be missing):
// the chip's NVS on the device, process memory on the desktop.
int keepGet(const char *key, int def);
bool keepSet(const char *key, int value);

}  // namespace fy::hal
