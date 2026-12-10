// Desktop HAL for the test harness: simulated clock, the last frame kept in memory, console on stdout.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "../../firmware/notebook/src/core/net/json.h"
#include "pngdec.h"
#include "../../firmware/notebook/src/core/net/net.h"
#include "../../firmware/notebook/src/core/gfx/gfx.h"
#include "../../firmware/notebook/src/core/hal/hal.h"
#include "../../firmware/notebook/src/core/hal/os.h"

namespace fy::hal {
bool keyLog = false;

uint32_t simNow = 0;
uint16_t lastFrame[PIXELS];
int frames = 0;
static bool radioOn_ = false;
static os::Mutex consoleM;

void begin() {}
uint32_t frontStack() { return 0; }
uint32_t ms() { return simNow; }
uint32_t us() { return simNow * 1000; }
void present(Screen &s) {   // the frame as the panel would show it: RGB565 rows
    for (int y = 0; y < H; ++y) {
        const uint16_t *r = s.row(y, lastFrame + y * W);
        if (r != lastFrame + y * W) memcpy(lastFrame + y * W, r, W * sizeof(uint16_t));
    }
    frames++;
}
bool pollKey(KeyEvent &, bool) { return false; }   // keys arrive as console "key" commands
bool keyHeld(uint8_t, char) { return false; }     // an injected key counts as held for one update (core/run)
bool readLine(char *, int) { return false; }
void writeLine(const char *s) {
    os::Lock g(consoleM);
    printf("%s\n", s);
    fflush(stdout);
}
int freeHeap() { return -1; }
int heapLargest() { return -1; }
int heapMinFree() { return -1; }
void *allocRegion(size_t bytes) { return aligned_alloc(8, (bytes + 7) & ~(size_t)7); }
void freeRegion(void *p) { free(p); }
void restart() { writeLine("RESTART"); }   // the device starts again; here the run goes on
bool radio(bool on) {
    radioOn_ = on;
    return true;
}
bool radioOn() { return radioOn_; }
uint32_t radioHeap() { return 0; }

// no real network on the desktop: tests that script one switch this on (net::setConnFactory)
bool desktopWifi = false;
bool wifiConnected() { return desktopWifi; }
void wifiHold(bool) {}
// a 440 Hz tone at a third of full scale: the recording path has something to carry
static uint32_t micAt = 0;
bool micBegin(uint32_t) {
    micAt = 0;
    return true;
}
bool micQueue(int16_t *buf, size_t n) {
    for (size_t i = 0; i < n; ++i, ++micAt) buf[i] = (int16_t)(10000 * sin(2 * 3.14159265 * 440 * micAt / 16000.0));
    return true;
}
int micBusy() { return 0; }
void micEnd() {}
void tlsRegion(bool) {}
void tlsStats(uint32_t &connections, uint32_t &heapFallbacks) { connections = heapFallbacks = 0; }
bool wifiConnect(const char *, const char *, uint32_t, char *why, int cap, int, const uint8_t *) {
    if (!desktopWifi) snprintf(why, cap, "no Wi-Fi on the desktop harness");
    return desktopWifi;
}
void wifiDisconnect() {}
bool wifiLink(uint8_t bssid[6], int &channel) {
    if (!desktopWifi) return false;
    for (int i = 0; i < 6; ++i) bssid[i] = (uint8_t)(0x10 + i);
    channel = 6;
    return true;
}
// two made-up networks around (the phone setup's list)
int wifiScan(ScanEntry *out, int cap) {
    const ScanEntry n[] = {{"home-wifi", -48, false}, {"cafe", -71, true}};
    int k = 0;
    for (; k < 2 && k < cap; ++k) out[k] = n[k];
    return k;
}
// the hotspot and the web server: nothing on the air; the setup page is driven by the console
static bool apUp = false;
bool apStart(const char *, const char *, char *ip, int ipCap) {
    apUp = true;
    snprintf(ip, ipCap, "192.168.4.1");
    return true;
}
void apStop() { apUp = false; }
int apClients() { return 0; }
uint32_t random32() { return 12345678u; }   // fixed: the tests read the hotspot's password
uint16_t chipTail() { return 0xA1B2; }
bool webStart(WebFn, void *) { return true; }
void webPoll() {}
void webStop() {}
// FY_NET=<dir>: a scripted network (M6 acceptance 6.1). Connection n (from 1) replies with the
// bytes of <dir>/<n>.http (a whole HTTP reply), handed over in pieces of 37 bytes; past the last
// file a connection cannot open. A first line "DELAY <ms>" holds the reply back that long on the
// simulated clock (the model thinking: what the screen does meanwhile can be looked at). A line
// "@@PAUSE <ms>" anywhere in the reply holds the rest back that long (a stream arriving in parts:
// what a cartridge sees in between, D141). Each request is checked as it ends and summarized on stdout:
// NETREQ <n> <request line> length=ok|bad json=ok|bad
namespace {
class ScriptConn : public net::Conn {
public:
    explicit ScriptConn(int n) : n_(n) {}
    bool open(const char *, uint16_t, bool, uint32_t, char *why, int cap) override {
        char path[256];
        snprintf(path, sizeof path, "%s/%d.http", getenv("FY_NET"), n_);
        FILE *f = fopen(path, "rb");
        if (!f) {
            snprintf(why, cap, "scripted network: no reply %d", n_);
            return false;
        }
        char b[4096];
        size_t k;
        while ((k = fread(b, 1, sizeof b, f)) > 0) reply_.append(b, k);
        fclose(f);
        if (!reply_.compare(0, 6, "DELAY ")) {
            int ms = atoi(reply_.c_str() + 6);
            reply_.erase(0, reply_.find('\n') + 1);
            wait((uint32_t)ms);
        }
        return true;
    }
    // on the simulated clock (the script's `wait` moves it), at most 20 s of real time
    static void wait(uint32_t ms) {
        uint32_t until = simNow + ms;
        auto cap = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (simNow < until && std::chrono::steady_clock::now() < cap) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool write(const char *p, size_t n) override {
        req_.append(p, n);
        return true;
    }
    int read(char *p, size_t cap, uint32_t) override {
        if (!checked_) check();
        if (!reply_.compare(at_, 8, "@@PAUSE ")) {
            int ms = atoi(reply_.c_str() + at_ + 8);
            size_t nl = reply_.find('\n', at_);
            at_ = nl == std::string::npos ? reply_.size() : nl + 1;
            wait((uint32_t)ms);
        }
        if (at_ >= reply_.size()) return 0;
        size_t k = reply_.size() - at_ < 37 ? reply_.size() - at_ : 37;
        size_t mark = reply_.find("@@PAUSE ", at_);
        if (mark != std::string::npos && mark - at_ < k) k = mark - at_;
        if (k > cap) k = cap;
        memcpy(p, reply_.data() + at_, k);
        at_ += k;
        return (int)k;
    }
    void close() override {}

private:
    int n_;
    std::string reply_, req_;
    size_t at_ = 0;
    bool checked_ = false;
    // a picture in the request (look, D145): it decodes (every CRC, the zlib stream), and which capture
    // on the card it is, pixel for pixel at its scale: NETIMG <n> <w>x<h> palette=<colours>|rgb png=<bytes> same=<screen|test|none>
    void lookImage(const std::string &body) {
        const std::string tag = "data:image/png;base64,";
        size_t at = body.find(tag);
        if (at == std::string::npos) return;
        at += tag.size();
        size_t end = body.find('"', at);
        std::vector<uint8_t> png;
        uint32_t v = 0;
        int bits = 0;
        for (size_t i = at; i < end; ++i) {
            const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const char *q = strchr(T, body[i]);
            if (body[i] == '=' || !q) break;
            v = v << 6 | (uint32_t)(q - T), bits += 6;
            if (bits >= 8) bits -= 8, png.push_back((uint8_t)(v >> bits));
        }
        pngdec::Image im;
        if (!pngdec::decode(png.data(), png.size(), im)) {
            printf("NETIMG %d bad %s\n", n_, im.err.c_str());
            return;
        }
        const char *card = getenv("FY_CARD") && *getenv("FY_CARD") ? getenv("FY_CARD") : "build/card";
        const char *same = "none";
        for (const char *name : {"screen", "test"}) {
            std::string path = std::string(card) + "/feiyu-notebook/tmp/look/" + name + ".png";
            std::vector<uint8_t> f;
            if (FILE *fp = fopen(path.c_str(), "rb")) {
                uint8_t b[4096];
                size_t k;
                while ((k = fread(b, 1, sizeof b, fp)) > 0) f.insert(f.end(), b, b + k);
                fclose(fp);
            }
            pngdec::Image src;
            if (f.empty() || !pngdec::decode(f.data(), f.size(), src) || !src.w || im.w % src.w || im.h * src.w != src.h * im.w) continue;
            int sc = im.w / src.w;
            bool eq = true;
            for (int y = 0; y < im.h && eq; ++y)
                for (int x = 0; x < im.w && eq; ++x) eq = im.px[(size_t)y * im.w + x] == src.px[(size_t)(y / sc) * src.w + x / sc];
            if (eq) {
                same = name;
                break;
            }
        }
        char kind[24];
        if (im.palette) snprintf(kind, sizeof kind, "palette=%d", im.colours);
        else snprintf(kind, sizeof kind, "rgb");
        printf("NETIMG %d %dx%d %s png=%u same=%s\n", n_, im.w, im.h, kind, (unsigned)png.size(), same);
    }
    void check() {
        checked_ = true;
        size_t h = req_.find("\r\n\r\n");
        std::string line = req_.substr(0, req_.find("\r\n"));
        std::string body = h == std::string::npos ? "" : req_.substr(h + 4);
        long cl = -1;
        size_t c = req_.find("Content-Length: ");
        if (c != std::string::npos) cl = atol(req_.c_str() + c + 16);
        std::vector<char> buf(body.begin(), body.end());
        bool json = !buf.empty() && json::walk(buf.data(), buf.size(), [](void *, const char *, char, const char *, size_t) {}, nullptr);
        printf("NETREQ %d %s length=%s json=%s\n", n_, line.c_str(), cl == (long)body.size() ? "ok" : "bad", json ? "ok" : "bad");
        {   // the request's shape (D107): its top-level keys, style images and palette colours sent
            struct Shape {
                std::string keys;
                int styles = 0, colours = 0;
            } sh;
            if (json) json::walk(buf.data(), buf.size(), [](void *ctx, const char *path, char, const char *, size_t) {
                Shape &s = *static_cast<Shape *>(ctx);
                std::string p = path, top = p.substr(0, p.find('.'));
                if (s.keys.find(" " + top + " ") == std::string::npos && (" " + s.keys + " ").find(" " + top + " ") == std::string::npos)
                    s.keys += (s.keys.empty() ? "" : " ") + top;
                if (!p.compare(0, 13, "style_images.") && p.find(".width") != std::string::npos) s.styles++;
                if (!p.compare(0, 22, "target_palette.colors.")) s.colours++;
            }, &sh);
            printf("NETSHAPE %d keys=%s styles=%d colours=%d\n", n_, sh.keys.c_str(), sh.styles, sh.colours);
        }
        printf("NETTOOLS %d %s\n", n_, body.find("\"tools\":") != std::string::npos ? "yes" : "no");   // did the model get its tools
        lookImage(body);
        {   // thinking (D93): what the request asked for
            size_t t = body.find("\"thinking\":{\"type\":\""), e = body.find("\"reasoning_effort\":\"");
            std::string type = t == std::string::npos ? "-" : body.substr(t + 20, body.find('"', t + 20) - t - 20);
            std::string eff = e == std::string::npos ? "-" : body.substr(e + 20, body.find('"', e + 20) - e - 20);
            printf("NETTHINK %d %s %s\n", n_, type.c_str(), eff.c_str());
        }
        fflush(stdout);
    }
};
int connections = 0;
}  // namespace

void netBegin() {
    if (!getenv("FY_NET")) return;
    desktopWifi = true;
    net::setConnFactory([]() -> net::Conn * { return new ScriptConn(++connections); });
}
const char *resetReason() { return "poweron"; }
void setBrightness(int) {}
void setPortrait(bool) {}   // the desktop's frame is read as W x H, whichever way
bool accel(float &, float &, float &) { return false; }   // no IMU: nb tilt plays one
bool setLcdClock(int mhz) { return mhz >= 10 && mhz <= 80; }
void setVolume(int) {}

// The card is a directory: $FY_CARD, default build/card; FY_CARD=none plays a missing card.
static char cardDir[256] = "";

bool cardMount(int) {
    const char *d = getenv("FY_CARD");
    if (!d || !*d) d = "build/card";
    if (!strcmp(d, "none")) return false;
    snprintf(cardDir, sizeof cardDir, "%s", d);
    char p[256];
    snprintf(p, sizeof p, "%s", cardDir);
    for (char *c = p + 1; *c; ++c)   // mkdir -p
        if (*c == '/') {
            *c = 0;
            mkdir(p, 0755);
            *c = '/';
        }
    mkdir(p, 0755);
    struct stat st;
    return stat(cardDir, &st) == 0 && S_ISDIR(st.st_mode);
}
void cardUnmount() {}
const char *cardRoot() { return cardDir; }
uint64_t cardBytes() { return 8ull << 30; }   // a fixed size keeps screenshots stable

// NVS: process memory, carried over a `reboot` of the harness (main.cpp) in FY_KEPT ("key=v,key=v")
static struct {
    char key[16];
    int v;
} kept[8];
static os::Mutex keepM;
static bool keptLoaded = false;

static void loadKept() {
    if (keptLoaded) return;
    keptLoaded = true;
    const char *e = getenv("FY_KEPT");
    int n = 0;
    for (const char *p = e; p && *p && n < 8;) {
        int len = 0, v = 0;
        if (sscanf(p, "%15[^=]=%d%n", kept[n].key, &v, &len) != 2) break;
        kept[n++].v = v;
        p += len;
        if (*p == ',') ++p;
    }
}

std::string keptText() {
    os::Lock g(keepM);
    loadKept();
    std::string t;
    for (auto &k : kept)
        if (k.key[0]) t += (t.empty() ? "" : ",") + std::string(k.key) + "=" + std::to_string(k.v);
    return t;
}

int keepGet(const char *key, int def) {
    os::Lock g(keepM);
    loadKept();
    for (auto &k : kept)
        if (!strcmp(k.key, key)) return k.v;
    return def;
}
bool keepSet(const char *key, int value) {
    os::Lock g(keepM);
    loadKept();
    for (auto &k : kept)
        if (!strcmp(k.key, key) || !k.key[0]) {
            snprintf(k.key, sizeof k.key, "%s", key);
            k.v = value;
            return true;
        }
    return false;
}

Status status() {
    Status s;
    s.battery = 76;
    s.charging = false;
    s.wifi = true;
    return s;
}

}  // namespace fy::hal
