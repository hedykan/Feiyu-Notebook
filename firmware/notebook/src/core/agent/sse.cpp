#include <stdarg.h>
#include "../text/text.h"
#include "sse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../fs/fs.h"
#include "../net/json.h"

namespace fy::agent {

namespace {

json::Stream evJson;    // the event being read (one at a time: D40)
json::Stream argJson;   // the tool call's arguments being read

fs::Id sysId() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

void errVisit(void *ctx, const char *path, char kind, const char *v, size_t n) {
    Reply &r = *static_cast<Reply *>(ctx);
    if (kind != 's' || r.error[0] || (strcmp(path, "error.message") && strcmp(path, "message"))) return;
    size_t k = n < sizeof r.error - 1 ? n : sizeof r.error - 1;
    memcpy(r.error, v, k);
    r.error[k] = 0;
}

// a string's piece onto a fixed field, cut on a whole character; false when it did not fit
bool append(char *dst, size_t cap, const char *v, size_t n) {
    size_t have = strlen(dst);
    if (have + n + 1 > cap) {
        size_t k = text::whole(v, cap - 1 - have);
        memcpy(dst + have, v, k);
        dst[have + k] = 0;
        return false;
    }
    memcpy(dst + have, v, n);
    dst[have + n] = 0;
    return true;
}

}  // namespace

Reply::Reply(const Buffers &b) : b_(b) { reset(); }

void Reply::reset() {
    status = 0;
    done = false;
    finishReason[0] = error[0] = 0;
    ncalls = 0;
    memset(calls, 0, sizeof calls);
    textLen = 0;
    textCut = argsCut = lineCut = false;
    lost[0] = 0;
    events = 0;
    thought[0] = 0, thoughtLen = 0, thoughtTotal = 0;
    keepLen = 0;
    lineLen_ = 0;
    ln_ = L_START, preLen_ = 0;
    argsLen_ = 0;
    cur_ = -1;
    stream_ = true;
    fieldOpen_ = inContent_ = spoolBad_ = false;
    spoolLen_ = 0;
    b_.text[0] = 0;
}

void Reply::lose(const char *fmt, ...) {
    if (lost[0]) return;   // the first thing lost is the one to tell
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(lost, sizeof lost, fmt, ap);
    va_end(ap);
}

void Reply::begin(int s) {
    status = s;
    stream_ = s >= 200 && s < 300;
}

void Reply::spoolPath(int i, char *out, int cap) const { snprintf(out, (size_t)cap, "%s%d", b_.spool ? b_.spool : "", i); }

// ---------------------------------------------------------------- lines and events

bool Reply::data(const char *p, size_t n) {
    if (!stream_) {   // an error body: kept whole, up to the line buffer
        for (size_t i = 0; i < n; ++i)
            if (lineLen_ + 1 < b_.lineCap) b_.line[lineLen_++] = p[i];
        return true;
    }
    size_t i = 0;
    while (i < n) {
        char c = p[i];
        if (c == '\n') {
            endLine();
            i++;
            continue;
        }
        switch (ln_) {
        case L_START:   // the line's start: is it "data:"?
            pre_[preLen_++] = c;
            if (preLen_ == 5) ln_ = memcmp(pre_, "data:", 5) ? L_SKIP : L_DATA_WS;
            i++;
            break;
        case L_SKIP:    // comments (": keep-alive"), "event:" lines
            i++;
            break;
        case L_DATA_WS:
            if (c == ' ') {
                i++;
                break;
            }
            if (c == '[') {   // "[DONE]" (an event is an object)
                ln_ = L_DONE, preLen_ = 0;
                break;
            }
            events++;
            evJson.begin(piece, this);
            ln_ = L_DATA;
            break;
        case L_DATA: {   // the event's JSON, up to the line's end, in one go
            const char *nl = static_cast<const char *>(memchr(p + i, '\n', n - i));
            size_t k = nl ? (size_t)(nl - (p + i)) : n - i;
            evJson.feed(p + i, k);
            i += k;
            break;
        }
        case L_DONE:
            if (preLen_ < sizeof pre_ - 1) pre_[preLen_++] = c;
            i++;
            break;
        }
    }
    return true;
}

void Reply::endLine() {
    if (ln_ == L_DATA && !evJson.whole()) {   // an event cut short or malformed: it may have held a piece of a call
        argsCut = true;
        lose("an event from the service was %s", evJson.bad() ? "not valid JSON" : "cut short");
    }
    if (ln_ == L_DONE) {
        while (preLen_ && (pre_[preLen_ - 1] == '\r' || pre_[preLen_ - 1] == ' ')) preLen_--;
        if (preLen_ == 6 && !memcmp(pre_, "[DONE]", 6)) done = true;
    }
    ln_ = L_START, preLen_ = 0;
}

void Reply::finish() {
    if (stream_) {
        if (ln_ != L_START) endLine();
        if (cur_ >= 0) endCall();
        cur_ = -1;
        return;
    }
    // an error body: {"error":{"message":"..."}} or anything else (its start is the message)
    b_.line[lineLen_] = 0;
    size_t n = lineLen_;
    if (!json::walk(b_.line, n, errVisit, this) || !error[0]) {
        size_t k = n < sizeof error - 1 ? n : sizeof error - 1;
        for (size_t i = 0; i < k; ++i) error[i] = b_.line[i] >= 32 ? b_.line[i] : ' ';
        error[k] = 0;
    }
}

// ---------------------------------------------------------------- tool calls

void Reply::call(int index) {
    if (index == cur_) return;
    if (index < cur_ || index >= MAX_CALLS) {   // out of order or too many: the calls cannot be trusted
        argsCut = true;
        if (index >= MAX_CALLS) lose("more than %d tool calls in one reply (at most %d)", MAX_CALLS, MAX_CALLS);
        else lose("the tool calls came out of order");
        return;
    }
    if (cur_ >= 0) endCall();   // the call before is complete
    cur_ = index;
    ncalls = index + 1;
    calls[index].off = argsLen_;
    calls[index].len = 0;
    calls[index].spooled = false, calls[index].content = 0;
    fieldOpen_ = inContent_ = false;
    argJson.begin(argPiece, this);
    if (argsLen_ < b_.argsCap) b_.args[argsLen_] = 0;
}

void Reply::endCall() {
    ToolCall &c = calls[cur_];
    if (!argsCut) {
        if (argJson.started() && !argJson.whole()) {
            argsCut = true;
            if (!strcmp(finishReason, "length"))   // the model stopped at its length (max_tokens), not the device
                lose("the reply reached the model's length limit inside %s: write the file in two parts (write the first, then append the rest)",
                     c.name[0] ? c.name : "a tool call");
            else
                lose("the arguments of %s did not arrive whole (not valid JSON)", c.name[0] ? c.name : "a tool call");
        } else if (argsLen_ == c.off) put("{}", 2);   // no arguments
        else put("}", 1);
    }
    c.len = argsLen_ - c.off;
    if (argsLen_ < b_.argsCap) b_.args[argsLen_++] = 0;   // the NUL after them (room kept by put)
}

bool Reply::put(const char *s, size_t n) {
    if (argsCut) return false;
    if (argsLen_ + n + 1 > b_.argsCap) {   // one byte stays for the NUL
        argsCut = true;
        lose("the tool calls' arguments are over %u bytes (write a big file with write: its content may be any length)",
             (unsigned)b_.argsCap);
        return false;
    }
    memcpy(b_.args + argsLen_, s, n);
    argsLen_ += (uint32_t)n;
    b_.args[argsLen_] = 0;
    return true;
}

bool Reply::putEsc(const char *s, size_t n) {
    char e[8];
    size_t from = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        const char *rep = nullptr;
        if (c == '"') rep = "\\\"";
        else if (c == '\\') rep = "\\\\";
        else if (c == '\n') rep = "\\n";
        else if (c == '\r') rep = "\\r";
        else if (c == '\t') rep = "\\t";
        else if (c < 0x20) snprintf(e, sizeof e, "\\u%04x", c), rep = e;
        if (!rep) continue;
        if (!put(s + from, i - from) || !put(rep, strlen(rep))) return false;
        from = i + 1;
    }
    return put(s + from, n - from);
}

void Reply::spoolPut(const char *v, size_t n, bool last) {
    ToolCall &c = calls[cur_];
    char path[48];
    spoolPath(cur_, path, sizeof path);
    if (!c.spooled) {   // the first piece: the file starts empty
        c.spooled = true;
        fs::Result r = fs::write(sysId(), path, "", 0);
        if (!r.ok()) spoolBad_ = true;
    }
    while (n && !spoolBad_) {
        size_t k = b_.lineCap - spoolLen_ < n ? b_.lineCap - spoolLen_ : n;
        memcpy(b_.line + spoolLen_, v, k);
        spoolLen_ += k, v += k, n -= k;
        c.content += (uint32_t)k;
        if (spoolLen_ == b_.lineCap) {
            if (!fs::append(sysId(), path, b_.line, spoolLen_).ok()) spoolBad_ = true;
            spoolLen_ = 0;
        }
    }
    if (last && spoolLen_ && !spoolBad_) {
        if (!fs::append(sysId(), path, b_.line, spoolLen_).ok()) spoolBad_ = true;
        spoolLen_ = 0;
    }
    if (spoolBad_ && !argsCut) {
        argsCut = true;
        lose("the content of %s could not be written to the card (%s)", c.name[0] ? c.name : "a tool call", path);
    }
}

// a scalar of the arguments (or a piece of one): re-written into args, a "content" to the spool file
void Reply::argPiece(void *ctx, const char *path, char kind, const char *v, size_t n, bool more) {
    Reply &r = *static_cast<Reply *>(ctx);
    if (r.argsCut || r.cur_ < 0) return;
    ToolCall &c = r.calls[r.cur_];
    if (!r.fieldOpen_) {   // a new field: ,"key":
        if (!r.put(r.argsLen_ == c.off ? "{\"" : ",\"", 2) || !r.putEsc(path, strlen(path)) || !r.put("\":", 2)) return;
        if (kind == 's') {
            r.inContent_ = r.b_.spool && !strcmp(path, "content");
            if (!r.put("\"", 1)) return;
            r.fieldOpen_ = true;
        }
    }
    if (kind != 's') {
        r.put(v, n);
        return;
    }
    if (r.inContent_) r.spoolPut(v, n, !more);
    else r.putEsc(v, n);
    if (more) return;
    if (r.inContent_) {   // what the arguments (and the conversation) keep instead of the content
        char note[96];
        snprintf(note, sizeof note, "(%u bytes, written straight to the file; not repeated here)", (unsigned)c.content);
        r.put(note, strlen(note));
    }
    r.put("\"", 1);
    r.fieldOpen_ = r.inContent_ = false;
}

// ---------------------------------------------------------------- the reasoning

// a piece of the reasoning: kept as the last THOUGHT bytes, line breaks and other control characters
// made spaces (one line on the screen and the console)
void Reply::think(const char *v, size_t n) {
    if (keep && keepLen < keepCap) {   // the start, whole characters
        size_t k = n < keepCap - keepLen ? n : keepCap - keepLen;
        while (k && k < n && ((unsigned char)v[k] & 0xC0) == 0x80) k--;
        memcpy(keep + keepLen, v, k);
        keepLen += k;
    }
    for (size_t i = 0; i < n; ++i) {
        char c = (unsigned char)v[i] < 0x20 ? ' ' : v[i];
        if (c == ' ' && thoughtLen && thought[thoughtLen - 1] == ' ') continue;
        if (thoughtLen == THOUGHT) {   // full: drop the oldest whole character
            size_t k = 1;
            while (k < thoughtLen && ((unsigned char)thought[k] & 0xC0) == 0x80) k++;
            memmove(thought, thought + k, thoughtLen - k);
            thoughtLen -= k;
        }
        thought[thoughtLen++] = c;
        thoughtTotal++;
    }
    thought[thoughtLen] = 0;
    if (onThought) {
        size_t k = 0;   // from a whole character
        while (k < thoughtLen && ((unsigned char)thought[k] & 0xC0) == 0x80) k++;
        onThought(thought + k, thoughtCtx);
    }
}

// ---------------------------------------------------------------- an event's scalars

void Reply::piece(void *ctx, const char *path, char kind, const char *v, size_t n, bool more) {
    (void)more;
    Reply &r = *static_cast<Reply *>(ctx);
    if (!strcmp(path, "error.message") || !strcmp(path, "message")) {
        if (kind == 's') append(r.error, sizeof r.error, v, n);
        return;
    }
    if (strncmp(path, "choices.0.", 10)) return;
    const char *p = path + 10;
    if (!strcmp(p, "finish_reason")) {
        if (kind == 's') append(r.finishReason, sizeof r.finishReason, v, n);
        return;
    }
    if (!strcmp(p, "delta.reasoning_content")) {
        if (kind == 's') r.think(v, n);
        return;
    }
    if (!strcmp(p, "delta.content")) {
        if (kind != 's' || r.textCut) return;   // already cut and marked
        size_t room = r.b_.textCap - 1 - r.textLen;
        if (n <= room - (room > CUT_ROOM ? CUT_ROOM : room)) {
            memcpy(r.b_.text + r.textLen, v, n);
            r.textLen += n;
            r.b_.text[r.textLen] = 0;
            return;
        }
        // the text does not fit: keep what does on a whole character, and say so in the text itself,
        // which is what is stored in the conversation and shown (D125: it was cut without a word)
        r.textCut = true;
        size_t keep = room > CUT_ROOM ? text::whole(v, room - CUT_ROOM < n ? room - CUT_ROOM : n) : 0;
        memcpy(r.b_.text + r.textLen, v, keep);
        r.textLen += keep;
        int m = snprintf(r.b_.text + r.textLen, r.b_.textCap - r.textLen, "\n[回复超过 %u 字节，后面的没有收到]", (unsigned)(r.b_.textCap - 1));
        if (m > 0) r.textLen += (size_t)m < r.b_.textCap - r.textLen ? (size_t)m : r.b_.textCap - 1 - r.textLen;
        r.lose("the reply text is over %u bytes; the rest was not kept", (unsigned)(r.b_.textCap - 1));
        return;
    }
    if (strncmp(p, "delta.tool_calls.", 17)) return;
    p += 17;
    // "<k>.index" / "<k>.id" / "<k>.function.name" / "<k>.function.arguments"
    char *after;
    long pos = strtol(p, &after, 10);
    if (*after != '.') return;
    const char *f = after + 1;
    if (!strcmp(f, "index")) {
        if (kind == 'n') r.call((int)atol(v));
        return;
    }
    if (r.cur_ < 0) r.call((int)pos);   // a service without "index": the position in the array
    if (r.argsCut || r.cur_ < 0 || kind != 's') return;
    ToolCall &c = r.calls[r.cur_];
    if (!strcmp(f, "id")) {   // whole or the calls cannot run (D125: a cut id broke the conversation's JSON)
        if (n && !append(c.id, sizeof c.id, v, n)) r.argsCut = true, r.lose("a tool call id over %u bytes", (unsigned)(sizeof c.id - 1));
    } else if (!strcmp(f, "function.name")) {
        if (n && !append(c.name, sizeof c.name, v, n)) r.argsCut = true, r.lose("a tool name over %u bytes", (unsigned)(sizeof c.name - 1));
    } else if (!strcmp(f, "function.arguments")) {
        if (!argJson.feed(v, n) && !r.argsCut) {
            r.argsCut = true;
            r.lose("the arguments of %s are not valid JSON", c.name[0] ? c.name : "a tool call");
        }
    }
}

}  // namespace fy::agent
