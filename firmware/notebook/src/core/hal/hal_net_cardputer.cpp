// The device's network (net.h): Wi-Fi in station mode and sockets, plain or TLS, from the
// board package's NetworkClient / NetworkClientSecure. TLS checks the server's certificate against
// ESP-IDF's bundle of root certificates (D43).
#ifdef ARDUINO
#include <NetworkClientSecure.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <mbedtls/platform.h>
#include <sdkconfig.h>
#include <string.h>

#include "../mem/arena.h"
#include "../mem/mem.h"
#include "../net/net.h"
#include "hal.h"

// ESP-IDF's certificate bundle, linked in by the mbedTLS component (CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
extern const uint8_t x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t x509_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace fy {

namespace {

// mbedTLS's memory while a TLS connection is open comes from a block of the game region lent for
// it (D79, mem::borrow): the handshake and the record buffers peak at ~40 KB, and the heap Wi-Fi
// leaves (~44 KB) ends up in pieces too small for them (M7 device runs: "alloc(16749) failed",
// RSA verify failing with 43 KB free in 7 KB pieces). Only the task that opened the connection
// allocates there (Wi-Fi's WPA code also goes through mbedTLS, on its own task, and keeps what it
// takes); everything else, and everything when no block could be lent (a cartridge runs), is heap.
// the two record buffers (16.7 + 4.4 KB) and what the handshake leaves (~5 KB): the 16.7 KB
// receive buffer is taken again for every big record, and with 22 KB it no longer fitted beside
// those leftovers (D107: a 64-picture reply failed 3 times, heap_fallbacks=3, the heap's largest
// piece 15 KB). 26 KB still fits beside the cartridge store (81.9 KB game block, store 54.1 KB, D85)
constexpr uint32_t TLS_LEND_BYTES = mem::TLS_LEND_BYTES;   // core/mem/mem.h
Arena lentArena;
void *lentBlock = nullptr;
TaskHandle_t borrower = nullptr;
portMUX_TYPE lentLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t lends = 0, heapFallbacks = 0, peakUsed = 0;

void *tlsCalloc(size_t n, size_t size) {
    if (size && n > SIZE_MAX / size) return nullptr;
    size_t bytes = n * size;
    void *p = nullptr;
    if (lentBlock && borrower == xTaskGetCurrentTaskHandle() && bytes < TLS_LEND_BYTES) {
        portENTER_CRITICAL(&lentLock);
        p = lentArena.alloc((uint32_t)bytes);
        if (lentArena.used() > peakUsed) peakUsed = lentArena.used();
        if (!p) heapFallbacks++;
        portEXIT_CRITICAL(&lentLock);
        if (p) return memset(p, 0, bytes);
    }
    return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void tlsFree(void *p) {
    if (!p) return;
    bool mine = false;
    portENTER_CRITICAL(&lentLock);
    if (lentBlock && lentArena.owns(p)) lentArena.free(p), mine = true;
    portEXIT_CRITICAL(&lentLock);
    if (!mine) heap_caps_free(p);
}

void beginLent() {   // before a TLS connection, on the task that will use it
    static bool installed = false;
    if (!installed) {
        mbedtls_platform_set_calloc_free(tlsCalloc, tlsFree);
        installed = true;
    }
    if (!lentBlock) {
        void *b = mem::borrow(TLS_LEND_BYTES);
        if (!b) return;   // the heap, as before
        portENTER_CRITICAL(&lentLock);
        lentArena.init(b, TLS_LEND_BYTES);
        lentBlock = b;
        portEXIT_CRITICAL(&lentLock);
        lends++;
    }
    borrower = xTaskGetCurrentTaskHandle();
}

void endLent() {   // the connection is closed: everything of it is freed, the block goes back
    borrower = nullptr;
    if (!lentBlock) return;
    portENTER_CRITICAL(&lentLock);
    bool empty = lentArena.used() == 0;
    void *b = empty ? lentBlock : nullptr;
    if (empty) lentBlock = nullptr;
    portEXIT_CRITICAL(&lentLock);
    if (b) mem::giveBack(b);   // otherwise kept (something of the session is still in it) for the next one
}

class DeviceConn : public net::Conn {
public:
    ~DeviceConn() override { close(); }
    bool open(const char *host, uint16_t port, bool tls, uint32_t timeoutMs, char *why, int cap) override {
        if (WiFi.status() != WL_CONNECTED) {
            snprintf(why, cap, "Wi-Fi is not connected");
            return false;
        }
        if (tls) {
            beginLent();
            tlsOpen_ = true;
            auto *s = new NetworkClientSecure();
            s->setCACertBundle(x509_crt_bundle_start, (size_t)(x509_crt_bundle_end - x509_crt_bundle_start));
            s->setHandshakeTimeout((timeoutMs + 999) / 1000);
            c_ = s;
        } else c_ = new NetworkClient();
        c_->setTimeout(timeoutMs);
        if (!c_->connect(host, port, (int32_t)timeoutMs)) {
            snprintf(why, cap, "%s %s:%u failed", tls ? "tls connect to" : "connect to", host, (unsigned)port);
            close();
            return false;
        }
        return true;
    }
    bool write(const char *p, size_t n) override {
        while (n) {
            size_t k = c_->write((const uint8_t *)p, n);
            if (!k) return false;
            p += k, n -= k;
        }
        return true;
    }
    int read(char *p, size_t cap, uint32_t timeoutMs) override {
        uint32_t t0 = millis();
        for (;;) {
            int a = c_->available();
            if (a > 0) return c_->read((uint8_t *)p, (size_t)a < cap ? (size_t)a : cap);
            if (!c_->connected()) return 0;
            if (millis() - t0 > timeoutMs) return -2;
            delay(2);
        }
    }
    bool alive() override { return c_ && c_->connected(); }
    void close() override {
        if (c_) {
            c_->stop();
            delete c_;
            c_ = nullptr;
        }
        if (tlsOpen_) {
            tlsOpen_ = false;
            endLent();
        }
    }

private:
    NetworkClient *c_ = nullptr;
    bool tlsOpen_ = false;
};

net::Conn *make() { return new DeviceConn(); }

}  // namespace

namespace hal {

void netBegin() { net::setConnFactory(make); }

bool wifiConnected() { return WiFi.status() == WL_CONNECTED; }

void tlsLent(uint32_t &times, uint32_t &peak, uint32_t &heapFallback) { times = lends, peak = peakUsed, heapFallback = heapFallbacks; }

bool wifiConnect(const char *ssid, const char *pass, uint32_t timeoutMs, char *why, int cap, int channel, const uint8_t *bssid) {
    if (!radio(true)) {
        snprintf(why, cap, "the Wi-Fi radio did not start");
        return false;
    }
    WiFi.setAutoReconnect(false);   // while trying: a driver still retrying makes the next try (or a scan) fail
    if (WiFi.status() == WL_CONNECTED) WiFi.disconnect();
    WiFi.begin(ssid, pass, channel, bssid);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - t0 > timeoutMs) {
            snprintf(why, cap, "Wi-Fi did not connect to %s within %u s (status %d)", ssid, (unsigned)(timeoutMs / 1000), (int)WiFi.status());
            WiFi.disconnect();
            return false;
        }
        delay(50);
    }
    WiFi.setAutoReconnect(true);   // up: a drop is mended by the driver
    WiFi.setSleep(false);
    return true;
}

bool wifiLink(uint8_t bssid[6], int &channel) {
    if (WiFi.status() != WL_CONNECTED) return false;
    const uint8_t *b = WiFi.BSSID();
    if (!b) return false;
    memcpy(bssid, b, 6);
    channel = WiFi.channel();
    return true;
}

int wifiScan(ScanEntry *out, int cap) {
    if (!radio(true)) return 0;
    if (WiFi.getMode() == WIFI_AP) WiFi.mode(WIFI_AP_STA);   // the hotspot stays up while scanning
    int n = WiFi.scanNetworks(false, false);
    int k = 0;
    for (int i = 0; i < n; ++i) {   // strongest first, each name once
        String name = WiFi.SSID(i);
        if (!name.length()) continue;
        int8_t r = (int8_t)WiFi.RSSI(i);
        int at = -1;
        for (int j = 0; j < k; ++j)
            if (!strcmp(out[j].ssid, name.c_str())) at = j;
        if (at >= 0) {
            if (r > out[at].rssi) out[at].rssi = r;
            continue;
        }
        if (k == cap) {   // full: replace the weakest if this one is stronger
            int w = 0;
            for (int j = 1; j < k; ++j)
                if (out[j].rssi < out[w].rssi) w = j;
            if (r <= out[w].rssi) continue;
            at = w;
        } else at = k++;
        snprintf(out[at].ssid, sizeof out[at].ssid, "%s", name.c_str());
        out[at].rssi = r;
        out[at].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    }
    WiFi.scanDelete();
    for (int i = 1; i < k; ++i)   // a few entries: insertion sort by signal
        for (int j = i; j > 0 && out[j].rssi > out[j - 1].rssi; --j) {
            ScanEntry t = out[j];
            out[j] = out[j - 1], out[j - 1] = t;
        }
    return k;
}

// ---- the phone setup (D92): hotspot, web server, captive DNS

namespace {
WebServer *web = nullptr;
DNSServer *dns = nullptr;
WebFn webFn = nullptr;
void *webCtx = nullptr;

void serve() {
    WebReq rq;
    String path = web->uri(), body = web->hasArg("plain") ? web->arg("plain") : String();
    rq.method = web->method() == HTTP_POST ? "POST" : "GET";
    rq.path = path.c_str();
    rq.body = body.c_str();
    WebRes res;
    webFn(rq, res, webCtx);
    size_t len = res.len ? res.len : strlen(res.body);
    if (res.code == 302) {
        web->sendHeader("Location", res.body);
        web->send(302, "text/plain", "");
        return;
    }
    web->sendHeader("Cache-Control", "no-store");
    web->send_P(res.code, res.type, res.body, len);   // any bytes, with their length
}
}  // namespace

bool apStart(const char *ssid, const char *pass, char *ip, int ipCap) {
    if (!radio(true)) return false;
    WiFi.setAutoReconnect(false);
    WiFi.disconnect();
    if (!WiFi.mode(WIFI_AP_STA)) return false;   // STA too: the page lists the networks around
    if (!WiFi.softAP(ssid, pass, 6, 0, 2)) return false;
    snprintf(ip, ipCap, "%s", WiFi.softAPIP().toString().c_str());
    return true;
}

void apStop() {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
}

int apClients() { return WiFi.softAPgetStationNum(); }
uint32_t random32() { return esp_random(); }
uint16_t chipTail() {
    uint64_t mac = ESP.getEfuseMac();   // the bytes in order, least significant first
    return (uint16_t)(((mac >> 32) & 0xFF) << 8 | ((mac >> 40) & 0xFF));
}

bool webStart(WebFn fn, void *ctx) {
    webStop();
    webFn = fn, webCtx = ctx;
    dns = new DNSServer();
    dns->setErrorReplyCode(DNSReplyCode::NoError);
    dns->start(53, "*", WiFi.softAPIP());
    web = new WebServer(80);
    web->onNotFound(serve);   // every path: the setup decides
    web->begin();
    return true;
}

void webPoll() {
    if (dns) dns->processNextRequest();
    if (web) web->handleClient();
}

void webStop() {
    if (web) web->stop(), delete web, web = nullptr;
    if (dns) dns->stop(), delete dns, dns = nullptr;
}

void wifiDisconnect() { WiFi.disconnect(); }

}  // namespace hal
}  // namespace fy
#endif
