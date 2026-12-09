// Semantic node tree: what every page shows, as data. The screen is drawn from it and the
// mascot reads the same nodes (/sys/page), so she sees what the user sees.
//
// Two ways to build: into the list (fixed slots with short copies of the text: what drawing and
// focus need), or streamed (D11): every node goes to a text stream as one JSON line the moment it
// is built, with its full text, and nothing is kept, so a page may have any number of nodes and
// labels of any length. Pages build the same way for both; long text goes through add() (label)
// and value(), which keep the whole of it for the stream.
#pragma once
#include <stdint.h>

#include "../fs/stream.h"

namespace fy {

enum class Role : uint8_t { Page, Header, Tab, List, Section, Item, Button, Toggle, Slider, Text, Cart, Input, Message, Status };
const char *roleName(Role r);
void trimUtf8(char *s);   // drop a multi-byte character cut off at the end

enum NodeFlag : uint8_t { NF_FOCUSABLE = 1, NF_FOCUSED = 2, NF_SELECTED = 4, NF_DISABLED = 8, NF_ON = 16 };

struct Node {
    char key[28];     // stable id, e.g. "cart.tidal", "tab.code", "setting.brightness"
    Role role;
    char label[48];
    char value[28];
    int16_t x, y, w, h;
    uint8_t flags;
    bool is(uint8_t f) const { return flags & f; }
};

class NodeList {
public:
    // nodes a page draws from (more are streamed to /sys/page, not kept): the most any page builds
    // is ~23 (the home shelf full); 32 x 2 lists instead of 56 gave the heap 5.6 KB back (11-21)
    static constexpr int MAX = 34;   // the settings page: 33 with Steps a round (D102)
    void clear() { count_ = 0; }
    Node &add(const char *key, Role role, const char *label, int x = 0, int y = 0, int w = 0, int h = 0, uint8_t flags = 0);
    Node *find(const char *key);
    int count() const { return count_; }
    Node &at(int i) { return n_[i]; }
    const Node &at(int i) const { return n_[i]; }
    int focusables() const;
    Node *focusable(int ordinal);         // the n-th focusable node
    int ordinalOf(const char *key) const;  // its index among focusable nodes, -1 if none

    // A node's value with its full text (n.value keeps a short copy for drawing).
    void value(Node &n, const char *s);
    // Where large content comes from (D9): the reader decides whether and how much to read.
    // A node showing lines of a file names the file, the first line, how many lines and the
    // file's size, and may leave the content itself out of its label.
    void source(Node &n, const char *path, int line, int lines, uint32_t bytes);

    // Streaming: build the page while this is on; each node becomes one line on out:
    // {"key":..,"role":..,"label":..[,"value":..][,"src":{..}][,"focused":true]...}
    // focus: the ordinal of the focused node among the focusable ones (-1: none). The list's
    // slots are left as they were.
    void beginStream(fs::TextOut *out, int focus);
    void endStream();
    bool streaming() const { return out_ != nullptr; }

private:
    Node n_[MAX];
    Node spare_;
    int count_ = 0;
    fs::TextOut *out_ = nullptr;
    int focus_ = -1, ordinal_ = 0;
    bool open_ = false, valueOut_ = false;
    void close();
};

}  // namespace fy
