// Text streams for the file tree (D11): whatever a read produces (a card file, an embedded doc,
// a virtual /sys file generated on the fly) flows as bytes through a LineWindow, which keeps the
// lines the reader asked for and hands them to a Sink. Nothing is collected in a buffer, so
// there is no limit on the size of what is read; lines of any length pass through in parts.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy::fs {

// Receives a read, line by line. A long line may arrive in several parts: eol is false until its
// last part. Lines come without their '\n'.
class Sink {
public:
    virtual ~Sink() {}
    virtual void put(const char *s, size_t n, bool eol) = 0;
};

// Bytes for a write, produced piece by piece (fs::writeFrom).
class Source {
public:
    virtual ~Source() {}
    virtual int next(char *buf, int cap) = 0;   // bytes, 0 at the end, < 0 on error
    // why next() gave < 0 (D125: a source that lost anything says so, and nothing is written)
    virtual const char *error() const { return nullptr; }
};

// A byte stream (generators write into it).
class TextOut {
public:
    virtual ~TextOut() {}
    virtual void write(const char *s, size_t n) = 0;
    void str(const char *s);
    void fmt(const char *f, ...) __attribute__((format(printf, 2, 3)));   // short pieces (cut at 160 bytes)
    void json(const char *s);   // a JSON string, quoted and escaped; any length
};

// Lines [start, start + count) of a stream go to the sink; the rest is only counted.
class LineWindow : public TextOut {
public:
    LineWindow(Sink &sink, int start, int count);
    void write(const char *s, size_t n) override;
    void finish();                            // the stream ended (a last line without '\n' counts)
    bool full() const { return delivered_ >= count_ && !partial_; }
    int start() const { return start_; }
    int delivered() const { return delivered_; }   // whole lines given to the sink
    int lines() const { return line_ - 1 + (midLine_ ? 1 : 0); }   // lines seen so far
    uint32_t after() const { return after_; }      // bytes seen after the window

private:
    Sink &sink_;
    int start_, count_;
    int line_ = 1;            // line number of the next byte
    int delivered_ = 0;
    bool midLine_ = false;    // inside a line (some of it seen)
    bool partial_ = false;    // part of a window line went to the sink, its end not yet
    uint32_t after_ = 0;
};

}  // namespace fy::fs
