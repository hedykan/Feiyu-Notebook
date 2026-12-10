// ① The inbox (D3): a cache outside the notebook. One entry per recording or typed note: its state
// and its pieces, under /agent/nb. Nothing here understands what was said; it only keeps it.
//   000012.txt      the entry (key=value lines)
//   000012-0.pcm    recording pieces, 2 minutes each (16 kHz mono 16-bit)
//   000012-0.txt    what each piece said (written once it is recognised)
//   000012.text     the words: the pieces joined (or what was typed)
//   000012.notes    the notes this entry wrote: "path<TAB>length before" (-1: made new); rollback reads it
//   000012.her      what 肥鱼 did with words said to her (commands, notes changed, her reply; D39)
#pragma once
#include <stdint.h>

#include "../core/fs/fs.h"

namespace fy::nb {

inline fs::Id sysId() {
    fs::Id id;
    id.who = fs::Who::System;
    return id;
}

namespace inbox {

constexpr const char *DIR = "/agent/nb";
constexpr int MAX_SEGS = 5;   // 10 minutes in 2-minute pieces (design §3.1)
enum State : char { REC = 'r', ASR = 'a', GIVE = 'g', ORG = 'o', DONE = 'd', FAIL = 'f' };   // GIVE: recognised, with 肥鱼 (D23)

struct Entry {
    int seq = 0;
    char src = 'v';            // 'v' voice, 'k' keyboard
    char state = REC;          // REC -> ASR (to recognise, then to log) -> ORG -> DONE; or FAIL
    uint32_t at = 0;           // when it was said (UTC seconds); 0 while the clock is unknown
    uint32_t up = 0, boot = 0; // uptime (ms) and boot number when it began: at is worked out later
    int segs = 0;              // recording pieces
    uint32_t ms = 0;           // how long the recording is
    bool logged = false;       // the words are in the day's log
    int tries = 0;             // organising attempts that failed
    char err[96] = "";         // the last problem
    char day[11] = "";         // the log it went to: 2026-12-08
    char block[16] = "";       // its block there: 20261208-183205
    char said[160] = "";       // what she said once it was organised: 新建《A》，补充到《B》
    bool her = false;          // words said to her, not taken down (nb drop): the lists show the words (D39)
};

bool load(int seq, Entry &e);
bool save(const Entry &e);
uint32_t version();                 // moves with every entry saved or removed: the lists read again (D48)
bool remove(int seq);              // the entry and its pieces (a recording too short to keep)
int newSeq();                      // the next number, kept across boots
void floorSeq(int seq);            // numbers go on above seq (NVS lost while the card kept its entries)
uint32_t bootNo();                 // this boot's number
void countBoot();                  // at boot
int list(int *seqs, int cap, bool newestFirst);   // the latest cap entries
void path(int seq, const char *ext, char *out, int cap);          // /agent/nb/000012.<ext>
void segPath(int seq, int k, const char *ext, char *out, int cap);   // /agent/nb/000012-<k>.<ext>
const char *stateName(char s);     // 录音中 待转写 交给肥鱼 待整理 已整理 失败
const char *label(char s, bool her);   // stateName, or 对肥鱼 for words said to her (D39)
bool readAll(const char *path, char *buf, int cap, int &n);   // a whole small file; false when missing or too big

}  // namespace inbox
}  // namespace fy::nb
