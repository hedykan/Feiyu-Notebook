// The network (D40): one HTTP/1.1 client for everything that talks to the outside: the mascot's
// model requests and speech recognition now, the cartridges' http / websocket packs later. It
// streams both ways: a request body is written by its producer (Body) while it is sent, and a
// response arrives in pieces at a Sink, so neither has to fit in memory.
//
// One connection at a time: TLS needs about 18 KB and the network budget holds one (FOUNDATION
// 12). fetch() takes the network for the whole exchange; a second caller waits its turn.
// Never from the front task (it would block the screen).
//
// Below the HTTP client sits a Conn (a socket, plain or TLS) from the hal: the device opens real
// ones over Wi-Fi; the desktop tests put a scripted one in place (setConnFactory).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::net {

enum class Err : uint8_t { Ok, NoWifi, NoKey, BadUrl, Connect, Tls, Send, Timeout, Http, Protocol, Cancelled, Busy };
const char *errName(Err e);   // ok no-wifi no-key bad-url connect tls send timeout http protocol cancelled busy

// ---- the socket underneath (hal)

class Conn {
public:
    virtual ~Conn() {}
    virtual bool open(const char *host, uint16_t port, bool tls, uint32_t timeoutMs, char *why, int cap) = 0;
    virtual bool write(const char *p, size_t n) = 0;
    virtual int read(char *p, size_t cap, uint32_t timeoutMs) = 0;   // bytes; 0 at the end; -1 error; -2 timeout
    // still open to its server (keep-alive: may it carry another request?); false: never reused
    virtual bool alive() { return false; }
    virtual void close() = 0;
};
using ConnFactory = Conn *(*)();   // a fresh connection (owned by the network layer until closed)
void setConnFactory(ConnFactory f);

// ---- an exchange

// writes the request body; length() is known before (Content-Length), write() may be called again
// on a retry and must produce the same bytes
class Body {
public:
    virtual ~Body() {}
    virtual size_t length() = 0;
    virtual bool write(Conn &c) = 0;
};

// receives the response
class Sink {
public:
    virtual ~Sink() {}
    virtual void begin(int status) {}                                // the status line arrived
    virtual void header(const char *name, const char *value) {}      // each header line
    virtual bool data(const char *p, size_t n) = 0;                  // body bytes (de-chunked); false stops
    virtual void reset() {}                                          // a retry starts over
};

struct Header {
    const char *name, *value;
};

struct Request {
    const char *method = "GET";
    const char *url = "";            // http:// or https://host[:port]/path
    const Header *headers = nullptr;
    int nheaders = 0;
    Body *body = nullptr;
    uint32_t timeoutMs = 60000;      // connecting, and the longest silence while the reply arrives
    int attempts = 2;                // tries on connection errors, 5xx and empty 2xx replies
    bool keep = false;               // leave the connection open for a next request to the same host
                                     // (keep-alive: no new TLS handshake); dropped when idle (dropKept)
    bool restartable = false;        // a reply cut short may be fetched again from the start (an idempotent
                                     // GET whose sink starts over on reset()); otherwise never after bytes arrived
    // this request's own connections instead of the network's (a cartridge's scripted replies in a
    // test run, D141): it does not wait for the network, and cancel() does not stop it
    ConnFactory conn = nullptr;
};

struct Result {
    Err err = Err::Ok;
    int status = 0;
    uint32_t bytes = 0;              // body bytes received
    int attempts = 0;
    int heapMin = -1;                // lowest free heap seen during the exchange (-1 unknown)
    int bootMinOpen = -1;            // the boot-long low-water mark right after connecting (TLS handshake)
    int bootMinSent = -1;            // ... once the request was sent
    int bootMinFirst = -1;           // ... once the reply's status line came
    int bootMinEnd = -1;             // ... and at the end of the exchange
    bool reused = false;             // went on a kept connection (no handshake)
    bool staleKept = false;          // a kept connection had been closed by the server: a new one was opened
    int msOpen = -1;                 // connecting and the TLS handshake (-1: reused)
    int msFirst = -1;                // sending the request to the reply's status line
    int msTotal = -1;                // the whole fetch, attempts included
    char why[112] = "";
    bool ok() const { return err == Err::Ok && status >= 200 && status < 300; }
};

Result fetch(const Request &r, Sink &sink);

// Wi-Fi with the network named in /secrets (wifi.ssid, wifi.password): connected now, or connects
// (up to timeoutMs). Device only; the desktop reports no-wifi unless a scripted factory is set.
bool up(uint32_t timeoutMs, char *why, int cap);
// switched off (a flight mode; the acceptance's "Wi-Fi gone"): disconnected, and up() refuses until on
void setEnabled(bool on);
bool enabled();

struct Url {
    bool tls = false;
    char host[64] = "";
    uint16_t port = 0;
    char path[160] = "/";
};
bool parseUrl(const char *s, Url &u);

void cancel();   // any task: the exchange under way stops at its next read (Err::Cancelled)

// Keep-alive: a connection kept open holds its TLS state in the TLS region (docs/11) until it is
// dropped. Any task (never one an exchange may wait for): closes it unless an exchange is under
// way (false then: try again later).
bool dropKept();
bool kept();
void keepStats(uint32_t &opened, uint32_t &reused);   // connections opened, requests on a kept one
void setKeep(bool on);   // off: no connection is kept (the console's net keep off, to compare)
bool keepEnabled();

}  // namespace fy::net
