// ③ The notebook: the only code that writes the Obsidian vault (/saves/nb on the card's /feiyu-notebook).
// Only adds (D18): new notes, sections at a note's end, lines at a log's end; nothing written is
// changed or removed, except a failed attempt taken back to where it began. It never calls a model.
//   分类.md                      the category table (D14): "- 想法" a line
//   日志/2026-12/2026-12-08.md   the words said, a block each, in the order they came (D12, D16)
//   笔记/<分类>/<标题>.md         one thing a note: new, or added to at its end (D17, D18)
#pragma once
#include <stdint.h>

#include "inbox.h"
#include "items.h"

namespace fy::nb::book {

constexpr const char *VAULT = "/saves/nb";
constexpr const char *INDEX = "/agent/nb/index.txt";   // every note written, the latest last (rel \t cat \t title \t head)
constexpr int SCRATCH = 8 * 1024;                       // a note is put together in this much

bool ensure();                                  // the vault's category table exists
bool cats(Cats &out);
bool addCat(const char *name, char *why, int cap);
int recents(Recent *out, int cap, char *scratch);   // the latest notes written, newest first (scratch: SCRATCH bytes)
void notePath(const char *cat, const char *title, char *out, int cap);   // /saves/nb/笔记/<cat>/<title>.md

// the words, appended to the log of the day they were said (at), as a block of their own
bool logWords(inbox::Entry &e, const char *words, uint32_t at, char *scratch, char *why, int cap);
// the items into notes: new ones made, others added to; on any failure everything this call wrote is
// taken back. scratch: SCRATCH bytes. e.said gets what she says about it.
bool apply(inbox::Entry &e, const Items &items, const Recent *rec, int nrec, char *scratch, char *why, int cap);
// what a failed or cut attempt of this entry wrote, taken back (its .notes); fine when there is none
bool rollback(int seq);

}  // namespace fy::nb::book
