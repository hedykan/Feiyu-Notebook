// Text that must arrive whole, and text shown to a person (D125: fail loudly, don't degrade quietly).
//
// What is stored, sent, run or used to name something (a path, a cartridge's name, a command's
// argument, a model's tool call) is copied whole or not at all: copy() and format() return false
// when it does not fit, and the caller reports the limit. Only what a person reads (a label, a log
// line, a status line) may be shortened, by shown(): cut on a whole UTF-8 character, ending in "…",
// so a cut is never silent and never splits a character.
#pragma once
#include <stdarg.h>
#include <stddef.h>

namespace fy::text {

// s (its first n bytes) into out[cap] whole; false when it does not fit (out holds "" then)
bool copy(char *out, size_t cap, const char *s);
bool copyN(char *out, size_t cap, const char *s, size_t n);
// printf into out[cap]; false when the result does not fit (out holds "" then)
bool format(char *out, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool vformat(char *out, size_t cap, const char *fmt, va_list ap);

// the longest prefix of s[0..n) that ends on a whole UTF-8 character
size_t whole(const char *s, size_t n);
// s for a person to read in out[cap]: whole, or cut on a whole character and ended with "…"
// (MARK, 3 bytes); true when it was cut
bool shown(char *out, size_t cap, const char *s);
constexpr const char *MARK = "\xE2\x80\xA6";   // …

// a line for a person (an output line, a log line): printf into out[cap]; when longer, cut on a
// whole character and ended with "…(+N)", N the bytes left out (D125 R6). Returns the full length.
size_t line(char *out, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
size_t vline(char *out, size_t cap, const char *fmt, va_list ap);
// out[cap] holds the start of a text of full bytes (full >= cap: it was cut): mark the cut as line() does
void markCut(char *out, size_t cap, size_t full);

}  // namespace fy::text
