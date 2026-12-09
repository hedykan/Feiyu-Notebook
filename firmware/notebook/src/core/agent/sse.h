// The model's streamed reply (D47): an OpenAI-style chat completion with stream=true arrives as
// server-sent events, one JSON per "data:" line. Reply is the net::Sink that takes the bytes in
// whatever pieces the network hands them over and reads each event's JSON as it comes
// (json::Stream, D139: no event is too long, whatever it carries) keeping only what the agent
// needs: the text, up to MAX_CALLS tool calls (id, name, the arguments) and why it finished.
// Nothing else of the reply stays in memory (reasoning, ids of chunks, usage, search sources). A
// reply that is not a stream (an error status) is kept whole, up to the line buffer, for its error
// message.
//
// A tool call's arguments are read as JSON too, as their pieces come, and kept re-written as one
// compact JSON object per call. With Buffers::spool set, a "content" value of any length goes
// straight to the file <spool><call> on the card instead (D139: a write is not limited by memory);
// the arguments then say how many bytes it held, which is also what the conversation keeps.
//
// The buffers are the caller's (the agent block, AGENT.md 4). The two JSON readers are static: one
// reply is read at a time (D40: one connection).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "../net/net.h"

namespace fy::agent {

constexpr int MAX_CALLS = 4;

struct ToolCall {
    char id[64];
    char name[16];
    uint32_t off, len;   // the arguments: args() + off, len bytes, NUL after them
    bool spooled;        // its "content" is in the file <spool><index> (D139)
    uint32_t content;    // ... that many bytes
};

struct Buffers {
    char *line;   // an error body (2 KB); while a stream comes, what is on its way to a spool file
    size_t lineCap;
    char *args;   // all tool calls' arguments, re-written (5 KB; a spooled content is not in it)
    size_t argsCap;
    char *text;   // the reply's text (1 KB)
    size_t textCap;
    const char *spool = nullptr;   // "/tmp/fy-call": contents go to /tmp/fy-call0 ...; nullptr: kept in args
};

class Reply : public net::Sink {
public:
    explicit Reply(const Buffers &b);
    void begin(int status) override;
    bool data(const char *p, size_t n) override;
    void reset() override;
    void finish();   // after fetch(): the last line without its newline, the error body

    int status = 0;
    bool done = false;        // "data: [DONE]" arrived
    char finishReason[16] = "";
    char error[112] = "";     // the service's error message (non-2xx body, or an "error" event)
    ToolCall calls[MAX_CALLS];
    int ncalls = 0;
    size_t textLen = 0;
    bool textCut = false;     // the text was longer than its buffer (the rest dropped)
    bool argsCut = false;     // the arguments did not arrive whole or did not fit (the calls cannot run)
    bool lineCut = false;     // never set since D139 (events of any length are read)
    static constexpr size_t CUT_ROOM = 64;   // kept free at the text's end for the "cut" note
    // what did not arrive whole and why, the first such thing (D125); "" when whole
    char lost[112] = "";
    void lose(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
    uint32_t events = 0;
    // thinking (D93): the model's reasoning_content is not kept, only its last THOUGHT bytes (whole
    // UTF-8 characters, escapes made plain) for the screen, and how much there was
    static constexpr size_t THOUGHT = 200;
    char thought[THOUGHT + 1] = "";
    size_t thoughtLen = 0;
    uint32_t thoughtTotal = 0;
    void (*onThought)(const char *tail, void *ctx) = nullptr;   // called as reasoning comes in
    // optional: the reasoning's start, as it came (the transcript, D101); keepCap 0: not kept
    char *keep = nullptr;
    size_t keepCap = 0, keepLen = 0;
    void *thoughtCtx = nullptr;

    const char *text() const { return b_.text; }
    char *args(int i) const { return b_.args + calls[i].off; }
    // the file a call's spooled content is in
    void spoolPath(int i, char *out, int cap) const;

private:
    enum Line : uint8_t { L_START, L_SKIP, L_DATA_WS, L_DATA, L_DONE };
    Buffers b_;
    size_t lineLen_ = 0;      // an error body's length
    Line ln_ = L_START;
    char pre_[8];
    uint8_t preLen_ = 0;
    uint32_t argsLen_ = 0;
    int cur_ = -1;            // the tool call the last pieces belong to
    bool stream_ = true;      // a 2xx reply: events; otherwise the whole body is kept
    // the call's arguments being re-written
    bool fieldOpen_ = false;  // a string value is open in args
    bool inContent_ = false;  // ... and it is the spooled content
    size_t spoolLen_ = 0;     // bytes in line waiting for the spool file
    bool spoolBad_ = false;

    void endLine();
    void call(int index);
    void endCall();
    static void piece(void *ctx, const char *path, char kind, const char *v, size_t n, bool more);
    static void argPiece(void *ctx, const char *path, char kind, const char *v, size_t n, bool more);
    bool put(const char *s, size_t n);          // into args, false (cut, said) when it does not fit
    bool putEsc(const char *s, size_t n);       // ... as the inside of a JSON string
    void spoolPut(const char *v, size_t n, bool last);
    void think(const char *v, size_t n);
};

}  // namespace fy::agent
