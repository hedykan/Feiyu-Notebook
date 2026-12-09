// Reading JSON without allocating: walk() visits every scalar of one JSON value with its path
// ("choices.0.delta.tool_calls.0.function.arguments"), unescaping strings in place in the caller's
// buffer (an unescaped string is never longer than its escaped form). Writing JSON strings is
// fs::TextOut::json(). For a JSON that is whole in memory (a small file, an error body).
//
// Stream reads JSON as it arrives (D139): the model's streamed events, a tool call's arguments, a
// web page's JSON. It holds a few hundred bytes whatever the length of the JSON: a string value is
// handed over in pieces as it is decoded, so nothing has to fit in a buffer.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::json {

// kind: 's' string, 'n' number (v is its text), 'b' boolean ("true"/"false"), 'z' null.
// Containers are not visited, only what is in them.
using Visit = void (*)(void *ctx, const char *path, char kind, const char *v, size_t n);

// false on malformed JSON (what was visited before the problem stays visited)
bool walk(char *buf, size_t n, Visit visit, void *ctx);

class Stream {
public:
    // kind as walk()'s. A string comes in pieces: more is true on every piece but the last one (which
    // may be empty); a piece never splits a UTF-8 character. Numbers, booleans and null come whole
    // (more false). The path is walk()'s ("choices.0.delta.content"), valid during the call; a path
    // too long to keep ends in '~' and matches nothing.
    using Piece = void (*)(void *ctx, const char *path, char kind, const char *v, size_t n, bool more);
    static constexpr int DEPTH = 12, PATH = 128, PIECE = 64, LIT = 40;

    void begin(Piece f, void *ctx);       // a new JSON value
    bool feed(const char *p, size_t n);   // false once it is malformed (the rest is not read)
    bool whole() const { return state_ == END; }   // one whole value was read (what follows is not)
    bool bad() const { return state_ == BAD; }
    bool started() const { return any_; }           // anything but white space came

private:
    enum State : uint8_t { VALUE, KEY_OR_CLOSE, ELEM_OR_CLOSE, KEY, KEY_ESC, KEY_U, COLON, STR, STR_ESC, STR_U, LITERAL, AFTER, END, BAD };
    struct Level {
        bool arr;
        uint8_t base;      // the container's own path length
        uint16_t index;    // an array's element now
    };
    bool step(char c);
    void pathAppend(char c);
    void member();
    void element();
    bool push(bool arr);
    void close();
    void done();
    void flush(bool more);
    void put(char c);
    void putCp(uint32_t cp);
    void literal();

    Piece f_ = nullptr;
    void *ctx_ = nullptr;
    State state_ = VALUE;
    uint8_t depth_ = 0, plen_ = 0;
    uint8_t blen_ = 0, llen_ = 0, un_ = 0;
    uint16_t hi_ = 0;   // a high surrogate waiting for its low half
    uint32_t u_ = 0;
    bool any_ = false;
    Level lv_[DEPTH];
    char path_[PATH];
    char buf_[PIECE];
    char lit_[LIT + 1];
};

}  // namespace fy::json
