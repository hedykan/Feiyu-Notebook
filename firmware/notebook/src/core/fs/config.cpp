#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <atomic>

#include "../hal/hal.h"
#include "../hal/os.h"
#include "../task/tasks.h"
#include "../ui/i18n.h"
#include "card.h"
#include "fs.h"
#include "log.h"

namespace fy::config {

namespace {

struct Entry {
    char key[KEY];
    char value[VALUE];
};
// the defaults, in file order
const Entry DEFAULTS[] = {
    {"language", "zh"}, {"brightness", "7"}, {"volume", "5"}, {"clicks", "on"}, {"autosave", "on"}, {"sleep", "2m"},
    {"voicesend", "off"},   // what was said goes to the mascot at once (on), or waits for Enter (off)
    {"thinking", "off"}, {"thinkdepth", "low"},
    {"steps", "30"},   // her steps a round before she stops to report and ask (D102): 10 20 30 50 off   // DeepSeek thinks first (D93), and how hard: low high max
};

Entry table[ENTRIES];
int n = 0;
os::Mutex m;
std::atomic<State> st{State::Loading};
bool changed = false;          // front task
std::atomic<bool> queued{false};   // a write-back is with the storage task
uint32_t changedAt = 0;
// what the file held that this version did not take in (a key too long, a value too long, past
// ENTRIES, a line it does not understand): written back as it was (D125 A4: it was dropped, and the
// next save wrote the file without it). frozen: not even that fitted, or the file was not read;
// nothing is saved until the file is fixed, said in the log.
char kept[KEPT];
int keptLen = 0;
bool frozen = false;
int keptLines = 0;          // how many, and the first's reason, said once (the boot log holds few lines)
char keptFirst[96] = "";

Entry *find(const char *key) {
    for (int i = 0; i < n; ++i)
        if (!strcmp(table[i].key, key)) return &table[i];
    return nullptr;
}

// why key = value cannot go into the table (false: it can)
bool refuse(const char *key, const char *value, char *why, int cap) {
    if (!*key || strpbrk(key, " =#\n\r")) snprintf(why, cap, "a key is a word without spaces, = or #");
    else if (strlen(key) >= KEY) snprintf(why, cap, "a key is up to %d bytes", KEY - 1);
    else if (strlen(value) >= VALUE) snprintf(why, cap, "a value is up to %d bytes", VALUE - 1);
    else if (strpbrk(value, "\n\r")) snprintf(why, cap, "a value is one line");
    else if (!find(key) && n == ENTRIES) snprintf(why, cap, "the settings are full (%d)", ENTRIES);
    else return false;
    return true;
}

bool put(const char *key, const char *value) {
    if (!*key || strlen(key) >= KEY || strlen(value) >= VALUE || strpbrk(key, " =#\n\r") || strpbrk(value, "\n\r")) return false;
    Entry *e = find(key);
    if (!e) {
        if (n == ENTRIES) return false;
        e = &table[n++];
        snprintf(e->key, KEY, "%s", key);
    }
    snprintf(e->value, VALUE, "%s", value);
    return true;
}

void defaults() {
    n = 0;
    for (const Entry &d : DEFAULTS) put(d.key, d.value);
}

struct Init {
    Init() { defaults(); }
} init;

void saveJob(const char *) { save(); }

char *trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
    return s;
}

}  // namespace

State state() { return st; }

bool get(const char *key, char *out, int cap) {
    os::Lock g(m);
    Entry *e = find(key);
    snprintf(out, cap, "%s", e ? e->value : "");
    return e != nullptr;
}

int getInt(const char *key, int def) {
    char v[VALUE];
    if (!get(key, v, sizeof v) || !*v) return def;
    char *end;
    long x = strtol(v, &end, 10);
    return *end ? def : (int)x;
}

bool on(const char *key, bool def) {
    char v[VALUE];
    if (!get(key, v, sizeof v)) return def;
    return !strcmp(v, "on") ? true : !strcmp(v, "off") ? false : def;
}

bool set(const char *key, const char *value, char *why, int cap) {
    {
        os::Lock g(m);
        Entry *e = find(key);
        if (e && !strcmp(e->value, value)) return true;
        char w[80];
        if (refuse(key, value, w, sizeof w)) {   // D125 A29: the reason, not always "15 characters"
            if (why) snprintf(why, cap, "%s", w);
            else logs::put(logs::ERR, "config: %s not set: %s", key, w);
            return false;
        }
        put(key, value);
    }
    changed = true;
    changedAt = hal::ms();
    apply();
    return true;
}

void setInt(const char *key, int v) {
    char b[16];
    snprintf(b, sizeof b, "%d", v);
    set(key, b);
}

static int level(int v) { return v < 0 ? 0 : v > 10 ? 10 : v; }

void apply() {
    char lang[8];
    get("language", lang, sizeof lang);
    LANG = !strcmp(lang, "en") ? LANG_EN : LANG_ZH;
    // 0..10 to the backlight: never fully dark (level 0 would look like a dead screen)
    hal::setBrightness(16 + level(getInt("brightness", 7)) * 239 / 10);
    hal::setVolume(level(getInt("volume", 5)) * 255 / 10);
}

uint32_t sleepMs() {
    char v[VALUE];
    get("sleep", v, sizeof v);
    if (!strcmp(v, "off") || !v[0]) return 0;
    char *end;
    long n = strtol(v, &end, 10);
    if (n <= 0) return 0;
    return (uint32_t)n * (*end == 's' ? 1000u : 60000u);   // "30s", "2m" (a bare number: minutes)
}

bool dirty() { return changed || queued; }

void poll(uint32_t now) {
    if (!changed || queued || now - changedAt < SAVE_DELAY_MS) return;
    if (card::state() != card::State::Mounted) return;   // kept in RAM; written if a card comes
    changed = false;
    queued = true;
    if (!tasks::storage(saveJob, "")) {
        changed = true;
        queued = false;
    }
}

// line, or key = value when value is given
void keep(int no, const char *line, const char *value, const char *why) {
    int len = (int)strlen(line) + (value ? 3 + (int)strlen(value) : 0);
    if (frozen || keptLen + len + 1 > KEPT) {
        if (!frozen) logs::put(logs::ERR, "config: %s line %d (%s) does not fit what is kept as written (%d bytes); settings are not saved until the file is fixed",
                               PATH, no, why, KEPT);
        frozen = true;
        return;
    }
    keptLen += snprintf(kept + keptLen, (size_t)(KEPT - keptLen), value ? "%s = %s" : "%s", line, value);
    kept[keptLen++] = '\n';
    if (!keptLines++) snprintf(keptFirst, sizeof keptFirst, "line %d: %s", no, why);
}

void load() {
    char buf[ENTRIES * (KEY + VALUE + 4) + KEPT + 64];
    char cp[64];
    snprintf(cp, sizeof cp, "%s%s", card::ROOT, PATH);
    int len = card::readSmall(cp, buf, sizeof buf);
    if (len > 0) {
        os::Lock g(m);
        int no = 0;
        for (char *line = buf; line && *line;) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            no++;
            char *s = trim(line);
            char *eq = strchr(s, '=');
            if (*s == '#' || !*s) {
                // a comment or a blank line: ours is written again; the person's are not settings
            } else if (!eq) {
                keep(no, s, nullptr, "no \"=\"");
            } else {
                *eq = 0;
                const char *key = trim(s), *value = trim(eq + 1);
                char why[80];
                if (refuse(key, value, why, sizeof why)) keep(no, key, value, why);
                else put(key, value);
            }
            line = nl ? nl + 1 : nullptr;
        }
        if (keptLines && !frozen)
            logs::put(logs::ERR, "config: %s: %d line(s) not used, kept in the file as written (first %s)", PATH, keptLines, keptFirst);
    } else if (len < 0 && card::size(cp) >= 0) {
        frozen = true;   // it is there: not written over with the defaults
        logs::put(logs::ERR, "config: %s could not be read (over %u bytes?); defaults used, and it is not saved over until fixed", PATH,
                  (unsigned)sizeof buf - 1);
    }
    st = State::Ready;
}

void save() {
    if (frozen) {
        logs::put(logs::ERR, "config: not saved: %s holds what this version cannot keep (see the earlier line)", PATH);
        queued = false;
        return;
    }
    char buf[ENTRIES * (KEY + VALUE + 4) + KEPT + 128];
    int k = snprintf(buf, sizeof buf, "# Feiyu settings: key = value (written by the device)\n");
    {
        os::Lock g(m);
        for (int i = 0; i < n; ++i) k += snprintf(buf + k, sizeof buf - k, "%s = %s\n", table[i].key, table[i].value);
        if (keptLen) {
            k += snprintf(buf + k, sizeof buf - k, "# not used by this version, kept as written:\n");
            memcpy(buf + k, kept, (size_t)keptLen);
            k += keptLen;
        }
    }
    fs::Id sys{fs::Who::System};
    fs::Result r = fs::write(sys, PATH, buf, (size_t)k);
    if (!r.ok()) logs::put(logs::ERR, "config: not saved: %s", r.why);
    queued = false;
}

}  // namespace fy::config
