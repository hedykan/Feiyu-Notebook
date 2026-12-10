#ifdef ARDUINO
#include <M5Cardputer.h>
#include <Preferences.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_wifi.h>

#include "../gfx/gfx.h"
#include "../version.h"
#include "hal.h"
#include "../fs/log.h"
#include "../app/keys.h"
#include "os.h"

namespace fy::hal {

// the frame's byte order is the one LGFX sprites use (gfx.h rgb()); checked against M5GFX itself
static_assert(lgfx::swap565(0x12, 0x34, 0x56) == rgb(0x123456), "frame byte order differs from LGFX_Sprite");
static_assert(lgfx::swap565(0xff, 0x6b, 0x7d) == rgb(0xff6b7d), "frame byte order differs from LGFX_Sprite");

static os::Mutex consoleM;   // lines from different tasks never interleave
static bool radioOn_ = false;
static void micPrime();   // below, with the microphone

void begin() {
    Serial.begin(115200);
    char line[64];
    snprintf(line, sizeof line, "BOOT feiyu %s reset=%d", FY_VERSION, (int)esp_reset_reason());
    writeLine(line);
    enableLoopWDT();   // the front task's watchdog (D39): a front loop stuck for 5 s reboots, reset=task_wdt
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);
    micPrime();
    M5Cardputer.Display.setRotation(1);
    // the panel's SPI at 80 MHz (D122): a full frame 13.3 -> 6.8 ms, so a scrolling game's
    // frame is torn half as long (the panel's tearing signal is not wired). The clock is 80 MHz / n:
    // nothing between 40 and 80. Past the ST7789's rated 62.5 MHz: lcdclock 40 goes back.
    M5Cardputer.Display.getPanel()->getBus()->setClock(80000000);
    // keep one SPI transaction open for the whole run (measured: 34 -> 44 FPS for full frames)
    M5Cardputer.Display.startWrite();
}

uint32_t frontStack() { return (uint32_t)getArduinoLoopTaskStackSize(); }
uint32_t ms() { return millis(); }
uint32_t us() { return micros(); }

// The frame is in the panel's byte order (the same as a 16-bit LGFX_Sprite), so an RGB565 frame
// goes out unconverted. Without conversion M5GFX's plain pushImage feeds SPI 64 bytes at a time from
// the CPU (measured 14.4 ms); the DMA path sends the buffer as it is (in internal RAM). Waiting
// keeps the buffer untouched until the transfer is done. An indexed frame (D144) goes a row at a
// time: converted through its table into the screen's row buffer, sent, waited for.
//
// Only the rows that changed go out (D113). A whole frame takes 13 ms on the SPI, and the panel has
// no tearing signal wired: it shows its memory while the write sweeps through it, so anything that
// moved was cut in two in most frames, and a running game flickered (11-23, mistisle; the same
// frames on the desktop were clean). A hash per row of what the panel holds tells the rows that
// differ; nothing else writes to the panel, and a dark screen sends nothing and keeps the hashes, so
// the rows changed meanwhile go out when it lights again. An indexed row is hashed as the colours it
// shows, not its indices: an index freed and taken again for another colour changes the row.
static uint32_t rowHash_[LONG];   // a row's hash (portrait has 240 rows)
static bool rowsKnown_ = false;

static uint32_t hashRow(const uint16_t *row) {
    const uint32_t *w = reinterpret_cast<const uint32_t *>(row);
    uint32_t h = 2166136261u;
    for (int i = 0; i < W / 2; ++i) h = (h ^ w[i]) * 16777619u;
    return h;
}

void present(Screen &s) {
    constexpr int JOIN = 4;   // changed runs this close go out as one: fewer windows to set
    auto &d = M5Cardputer.Display;
    if (s.indexed()) {
        uint16_t *buf = s.rowBuffer();
        for (int y = 0; y < H; ++y) {
            s.row(y, buf);
            uint32_t h = hashRow(buf);
            if (rowsKnown_ && h == rowHash_[y]) continue;
            rowHash_[y] = h;
            d.pushImageDMA(0, y, W, 1, reinterpret_cast<const lgfx::swap565_t *>(buf));
            d.waitDMA();
        }
        rowsKnown_ = true;
        return;
    }
    const uint16_t *fb = s.rgb565s();
    int from = -1, last = -1;
    for (int y = 0; y <= H; ++y) {
        bool changed = false;
        if (y < H) {
            uint32_t h = hashRow(fb + y * W);
            changed = !rowsKnown_ || h != rowHash_[y];
            rowHash_[y] = h;
        }
        if (changed) {
            if (from < 0) from = y;
            last = y;
        } else if (from >= 0 && (y == H || y - last > JOIN)) {
            d.pushImageDMA(0, from, W, last - from + 1, reinterpret_cast<const lgfx::swap565_t *>(fb + from * W));
            d.waitDMA();
            from = -1;
        }
    }
    rowsKnown_ = true;
}

bool keyLog = false;

// The keyboard (D111, D117). The TCA8418 queues key events (10 at most) and the library takes one
// per update, keeping "the keys down" as the presses and releases it has seen: when the queue
// overflowed a release was lost, Fn stayed down for good, and every key after it was Fn + that key.
// So every poll takes the events until the queue is empty (stopping at one that makes a key). A key
// still stuck heals by tapping it: the library adds a key once and a release takes it out.
// (D111 also took modifiers alone "down" for 3 s as released: it fired while a person held Fn
// between Fn+1 and Fn+2, and the digits picked colours on the sprite page, 11-24.)

// one event of the queue taken: a key it makes into out (true)
static bool translate(KeyEvent &out, bool textMode) {
    auto st = M5Cardputer.Keyboard.keysState();
    out = KeyEvent{};
    out.fn = st.fn;
    if (st.enter) out.code = K_OK;
    else if (st.tab) out.code = K_TAB;
    else if (st.ctrl && st.word.empty()) out.code = K_IME;   // Ctrl alone: pinyin on/off
    else if (st.del) out.code = K_DEL;
    else if (st.space && textMode) {
        out.code = K_CHAR;
        out.ch = ' ';
    } else if (!st.word.empty()) {
        char c = st.word[0];
        out.ch = c;
        out.code = K_CHAR;
        // ` is Esc everywhere (the key's printed function); Fn+` types the character in text
        if (c == '`') {
            if (!(textMode && st.fn)) out.code = K_BACK;
        } else if (!textMode || st.fn) {
            if (c == ';') out.code = K_UP;
            else if (c == '.') out.code = K_DOWN;
            else if (c == ',') out.code = K_LEFT;
            else if (c == '/') out.code = K_RIGHT;
        }
    } else
        return false;
    if (keyLog)   // also into /sys/log/out: pressed whenever, read later
        logs::put(logs::OUT, "KEYRAW word=0x%02x fn=%d shift=%d ctrl=%d alt=%d opt=%d text=%d -> code=%d ch=0x%02x",
                  st.word.empty() ? 0 : (unsigned char)st.word[0], st.fn, st.shift, st.ctrl, st.alt, st.opt, textMode, out.code,
                  (unsigned char)out.ch);
    return true;
}

bool pollKey(KeyEvent &out, bool textMode) {
    // a held arrow or Del repeats (D104: one press a cell made the editors slow): the press itself,
    // then again after REPEAT_DELAY_MS every REPEAT_EVERY_MS until it goes up or another key comes
    static KeyRepeat rep;
    auto &kb = M5Cardputer.Keyboard;
    for (int i = 0; i < 16; ++i) {   // the queue, until it is empty or an event makes a key
        M5Cardputer.update();
        if (!kb.isChange()) break;
        if (!kb.isPressed()) {
            rep.release();
            continue;
        }
        if (translate(out, textMode)) {
            rep.press(out, millis());
            return true;
        }
    }
    if (!kb.isPressed()) {
        rep.release();
        return false;
    }
    return rep.due(millis(), out);
}

// held now (btn() of a running cartridge): the state the last pollKey's update read
bool keyHeld(uint8_t code, char ch) {
    auto &kb = M5Cardputer.Keyboard;
    switch (code) {
    case K_OK: return kb.keysState().enter;
    case K_TAB: return kb.keysState().tab;
    case K_UP: return kb.isKeyPressed(';');
    case K_DOWN: return kb.isKeyPressed('.');
    case K_LEFT: return kb.isKeyPressed(',');
    case K_RIGHT: return kb.isKeyPressed('/');
    case K_CHAR: return ch && kb.isKeyPressed(ch);
    default: return false;
    }
}

// A console line, up to CONSOLE_IN - 1 bytes. A longer one is refused whole (D120): it was cut at 159
// bytes and run anyway, so an append lost its closing quote and wrote the quote and the text into
// the file (a Lua "unfinished string" in a cartridge, 11-24).
bool readLine(char *buf, int cap) {
    static char line[CONSOLE_IN];
    static int n = 0;
    static bool over = false;
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c == '\r') continue;
        if (c == '\n') {
            bool was = over;
            line[n] = 0;
            over = false;
            if (was || n > cap - 1) {
                char e[96];
                snprintf(e, sizeof e, "ERR usage: a console line is at most %d bytes; nothing was run", (cap < CONSOLE_IN ? cap : CONSOLE_IN) - 1);
                writeLine(e);
                n = 0;
                continue;
            }
            memcpy(buf, line, n);
            buf[n] = 0;
            n = 0;
            return true;
        }
        if (n < CONSOLE_IN - 1) line[n++] = c;
        else over = true;
    }
    return false;
}

void writeLine(const char *s) {
    os::Lock g(consoleM);
    // The USB serial sends 64-byte packets and ends a transfer with a shorter one; a transfer that
    // fills whole packets sits in the host until more comes (seen: a reply 5 s late, another held
    // 15 minutes until the host wrote). Lines written back to back make one transfer, so what counts
    // is its length so far: from the moment the transmit buffer was last empty. The line ends in
    // "\r\n", or "\n" alone where that would end the transfer on a packet's edge. (Waiting for each
    // line to go out instead slowed the front task to 6 fps during a long read, 11-22.)
    static int cap = 0;       // the transmit buffer's size (free when empty)
    static uint32_t run = 0;  // bytes of the transfer under way
    int room = Serial.availableForWrite();
    if (!cap && room > 0) cap = room;
    if (room >= cap) run = 0;   // all sent: a new transfer
    size_t n = strlen(s);
    Serial.write(reinterpret_cast<const uint8_t *>(s), n);
    run += (uint32_t)n;
    const char *end = (run + 2) % 64 ? "\r\n" : "\n";
    Serial.print(end);
    run += (uint32_t)strlen(end);
}

int freeHeap() { return (int)ESP.getFreeHeap(); }
int heapLargest() { return (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
int heapMinFree() { return (int)ESP.getMinFreeHeap(); }

void *allocRegion(size_t bytes) { return heap_caps_aligned_alloc(8, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
void freeRegion(void *block) { heap_caps_free(block); }

// Wi-Fi with at most RX_BUFS dynamic receive buffers (D90). Arduino starts it with 32, and a reply
// streamed in small pieces (the model's SSE) fills one 1.7 KB buffer for each segment of a hundred
// bytes or so: a heap trace (11-21) found 17 of them, 28.9 KB, alive at the free heap's lowest
// point (736 bytes) while the reader was held up. Initialising it first with our numbers makes
// Arduino's own esp_wifi_init a no-op (it returns at once when Wi-Fi is up).
constexpr int RX_BUFS = 8;
void wifiInit() {
    Network.begin();   // the event loop and netif, as Arduino does before esp_wifi_init
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.static_tx_buf_num = 0;   // the transmit side as Arduino sets it (the trace found nothing there)
    cfg.dynamic_tx_buf_num = 32;
    cfg.tx_buf_type = 1;
    cfg.cache_tx_buf_num = 4;
    cfg.static_rx_buf_num = 4;
    cfg.dynamic_rx_buf_num = RX_BUFS;
    esp_wifi_init(&cfg);
}

uint32_t radioHeap_ = 0;   // what the radio took from the heap when it started (the net reserve's use)
bool radio(bool on) {
    if (on == radioOn_) return true;
    int before = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (on) {
        wifiInit();
        WiFi.persistent(false);   // nothing goes to flash
        WiFi.setAutoReconnect(false);
        if (!WiFi.mode(WIFI_STA)) return false;
        int after = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        radioHeap_ = before > after ? (uint32_t)(before - after) : 0;
    } else {
        if (!WiFi.mode(WIFI_OFF)) return false;
        radioHeap_ = 0;
    }
    radioOn_ = on;
    return true;
}
bool radioOn() { return radioOn_; }
uint32_t radioHeap() { return radioHeap_; }

const char *resetReason() {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_EXT: return "ext";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    case ESP_RST_USB: return "usb";
    case ESP_RST_JTAG: return "jtag";
    case ESP_RST_EFUSE: return "efuse";
    case ESP_RST_PWR_GLITCH: return "pwr_glitch";
    case ESP_RST_CPU_LOCKUP: return "cpu_lockup";
    default: return "unknown";
    }
}

bool setLcdClock(int mhz) {
    if (mhz < 10 || mhz > 80) return false;
    auto &d = M5Cardputer.Display;
    d.endWrite();   // the open transaction takes the new clock when it begins again
    d.getPanel()->getBus()->setClock((uint32_t)mhz * 1000000u);
    d.startWrite();
    return true;
}
// portrait (D24): the device turned a quarter counter-clockwise, its left edge down. The panel is
// 135x240 natively; landscape is rotation 1, this one is a half turn from the native one.
constexpr int PORTRAIT_ROTATION = 2;
void setPortrait(bool on) {
    auto &d = M5Cardputer.Display;
    d.waitDMA();
    d.setRotation(on ? PORTRAIT_ROTATION : 1);
    rowsKnown_ = false;   // every row goes out again, the other way
}
bool accel(float &x, float &y, float &z) {
    if (!M5.Imu.isEnabled()) return false;
    M5.Imu.getAccel(&x, &y, &z);   // false only when nothing new came: the last values stand
    return true;
}
void setBrightness(int level) { M5Cardputer.Display.setBrightness((uint8_t)(level < 0 ? 0 : level > 255 ? 255 : level)); }
void setVolume(int level) { M5Cardputer.Speaker.setVolume((uint8_t)(level < 0 ? 0 : level > 255 ? 255 : level)); }

static uint32_t micRate = 16000;
// M5Unified remembers the rate it last restarted the microphone at (_rec_sample_rate), 0 until it has:
// so the first record() after boot found 0 != the rate and ended and began the microphone again, with
// the heap at 12 KB once Wi-Fi was up; its reading then never started and the recording stood at 0.0 s,
// the first one after each boot (D48, 12-10). Once at boot, the heap whole, it is begun and restarted
// at the rate the notebook records at, and ended: later begins find the rate and restart nothing
static void micPrime() {
    if (M5Cardputer.Speaker.isEnabled()) M5Cardputer.Speaker.end();   // they share the I2S bus
    if (M5Cardputer.Mic.begin()) M5Cardputer.Mic.record((int16_t *)nullptr, 0, micRate);
    M5Cardputer.Mic.end();
}
// M5Unified's Mic.begin() does not look at whether its reading task was made: with no block left for
// the task's stack (~2.7 KB) it says yes, the task never runs, and the second record() waits forever
// for a slot only that task frees (2026-12-10: a recording stuck at 0.0 s, the heap at 12 KB with
// Wi-Fi up). So the task is looked for, and without it the microphone is ended again: a recording
// that fails says so, and the I2S driver's buffers go back to the heap
bool micBegin(uint32_t rate) {
    if (M5Cardputer.Speaker.isEnabled()) M5Cardputer.Speaker.end();   // they share the I2S bus
    micRate = rate;
    // its reading task on core 1 with the front task (priority 1, below it), off core 0's Wi-Fi and the
    // feiyu task (D48); callers begin it from core 1 too: the I2S interrupt is set up there
    auto cfg = M5Cardputer.Mic.config();
    cfg.task_pinned_core = 1;
    M5Cardputer.Mic.config(cfg);
    const int before = (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), largest = heapLargest();
    bool ok = M5Cardputer.Mic.begin() && xTaskGetHandle("mic_task");
    logs::put(logs::OUT, "MIC begin ok=%d took=%d free=%d largest=%d", (int)ok,
              before - (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), before, largest);
    if (!ok) M5Cardputer.Mic.end();
    return ok;
}
bool micQueue(int16_t *buf, size_t n) { return M5Cardputer.Mic.record(buf, n, micRate); }
int micBusy() { return (int)M5Cardputer.Mic.isRecording(); }
void micEnd() { M5Cardputer.Mic.end(); }

// The card sits on SPI2 (the default Arduino SPI object); the display keeps SPI3 with its
// transaction open, and the card on SPI3 hangs in SPIClass::begin (FOUNDATION 10.1).
// The ADV's LoRa cap shares SCK / MOSI / MISO with the card: its chip select (GPIO5) high and
// its reset (GPIO3) low keep it off the lines, and the card's own chip select idles high.
constexpr int SD_SCK = 40, SD_MISO = 39, SD_MOSI = 14, SD_CS = 12, LORA_NSS = 5, LORA_RST = 3;
static bool spiOn = false, mounted = false;

bool cardMount(int files) {
    if (mounted) return true;
    pinMode(SD_CS, OUTPUT);
    digitalWrite(SD_CS, HIGH);
    pinMode(LORA_NSS, OUTPUT);
    digitalWrite(LORA_NSS, HIGH);
    pinMode(LORA_RST, OUTPUT);
    digitalWrite(LORA_RST, LOW);
    if (!spiOn) {
        SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
        spiOn = true;
    }
    for (uint32_t hz : {10000000u, 4000000u}) {   // measured: 10 MHz mounts; 4 MHz is the fallback
        // never formats (last argument): a card that does not mount is reported, not repaired
        if (SD.begin(SD_CS, SPI, hz, "/sd", (uint8_t)files, false) && SD.cardType() != CARD_NONE) return mounted = true;
        SD.end();
        delay(50);
    }
    return false;
}

void cardUnmount() {
    if (mounted) SD.end();
    mounted = false;
}

const char *cardRoot() { return "/sd"; }
uint64_t cardBytes() { return mounted ? SD.cardSize() : 0; }

static os::Mutex keepM;

int keepGet(const char *key, int def) {
    os::Lock g(keepM);
    Preferences p;
    if (!p.begin("feiyu", true)) return def;   // read-only; fails when nothing was ever kept
    int v = p.getInt(key, def);
    p.end();
    return v;
}

bool keepSet(const char *key, int value) {
    os::Lock g(keepM);
    Preferences p;
    if (!p.begin("feiyu", false)) return false;
    bool ok = p.getInt(key, value - 1) == value || p.putInt(key, value) == sizeof(int32_t);   // unchanged: no flash write
    p.end();
    return ok;
}

Status status() {
    Status s;
    s.battery = M5.Power.getBatteryLevel();
    s.charging = M5.Power.isCharging() == m5::Power_Class::is_charging;
    s.wifi = radioOn_ && WiFi.isConnected();
    return s;
}

}  // namespace fy::hal
#endif
