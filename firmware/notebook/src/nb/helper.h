// ② The assistant layer: a recording piece to words (qwen3-asr-flash), words to items (DeepSeek, the core's "deepseek" service).
// It writes nothing to the notebook: what the model returns is checked here, by code (design §3.3:
// constraints by mechanism, not by asking), and handed on as Items.
#pragma once
#include "items.h"

namespace fy::nb::helper {

struct Work {        // the caller's buffers: a request is built in a, the reply lands in b
    char *a;
    int aCap;
    char *b;
    int bCap;
};

enum Got : int { FAILED = 0, OK = 1, SILENT = -1 };   // SILENT: nothing was said (no use trying again)

// one recording piece (16 kHz mono 16-bit PCM on the card): its words in out (they point into w.b)
Got transcribe(const char *pcm, Work &w, const char *&out, int &outLen, char *why, int cap);
// the words into items; today: "2026-12-08（周二）"
Got organize(const char *words, const char *today, const Cats &cats, const Recent *rec, int nrec, Work &w, Items &out, char *why, int cap);

// a web search (DeepSeek's search API): one line per result "N. 标题｜网址｜摘要"; the results, -1 on failure
int web(const char *query, char *out, int cap, char *why, int wcap);

// the clock from a small request's Date header (the console has no clock of its own until a reply)
bool syncClock(char *why, int cap);

// tests (nb fake): replies taken from here instead of the network, in the order queued
bool fakeAsr(const char *text);       // what the recogniser hears
bool fakeLlm(const char *cardPath);   // a file with what the model answers (the JSON of the items)
void fakeClear();
int fakes();
bool scripted();                      // a queued reply answers the next request: no network needed

}  // namespace fy::nb::helper
