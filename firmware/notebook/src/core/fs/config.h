// Settings (D38): /config/settings.cfg on the card, plain "key = value" lines. The storage task
// reads it at boot; the front task reads and changes values in RAM, and the file is written back
// (temp file + rename) a moment after the last change, so a slider dragged across ten steps is one
// write. Without a card the values live in RAM only and are not kept.
// Core keys, applied by apply(): language (zh|en), brightness and volume (0..10).
#pragma once
#include <stdint.h>

namespace fy::config {

constexpr const char *PATH = "/config/settings.cfg";   // file tree path
constexpr uint32_t SAVE_DELAY_MS = 1000;
constexpr int KEY = 16, VALUE = 32, ENTRIES = 24;
constexpr int KEPT = 512;   // lines of the file not taken in, written back as they were (D125 A4)

enum class State : uint8_t { Loading, Ready };
State state();

// any task
bool get(const char *key, char *out, int cap);   // false: not set (out gets "")
int getInt(const char *key, int def);
bool on(const char *key, bool def);              // "on" / "off"

// front task
// false: why says it (the table full, a key or value too long or not one); no why: said in the log
bool set(const char *key, const char *value, char *why = nullptr, int cap = 0);
void setInt(const char *key, int v);
void apply();                                    // language, brightness, volume to the system
uint32_t sleepMs();   // the screen turns off after this long without a key ("sleep": off 30s 1m 2m 5m 10m); 0: never
void poll(uint32_t now);                         // writes back once SAVE_DELAY_MS has passed
bool dirty();

// storage task
void load();                                     // the file over the defaults; State::Ready after
void save();                                     // the table to the file now

}  // namespace fy::config
