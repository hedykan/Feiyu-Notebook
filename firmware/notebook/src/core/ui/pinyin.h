// Pinyin input (M8, D31): the letters typed so far -> what they can become, best first. Words whose
// full pinyin is the start of the letters (feiyu -> 肥鱼), then, while a syllable is still being
// typed, words that begin with them (feiy -> 肥鱼), then the characters of the first syllable by how
// often they are read that way (fei -> 非 飞 费 ...). Picking one types it and takes the letters it
// covers; the rest stay to go on with. 'ü' is typed 'v'. The tables are in flash (pinyin_data.cpp,
// tools/gen_pinyin.py), nothing is allocated.
#pragma once
#include <stdint.h>

namespace fy::pinyin {

struct Cand {
    char text[16];         // UTF-8
    uint8_t letters = 0;   // how many of the typed letters it takes
};

// candidates from:`from` (paging) of the lowercase letters, at most cap; how many were written
int candidates(const char *letters, Cand *out, int cap, int from = 0);

// the letters typed so far could still become something (a key that leads nowhere is refused)
bool possible(const char *letters);

namespace data {
extern const int SYLLABLES;
extern const char SYL[];
extern const uint16_t SYL_OFF[];
extern const uint16_t CHAR_AT[];   // SYLLABLES + 1 entries: syllable i's characters are CHARS[CHAR_AT[i] .. CHAR_AT[i+1])
extern const uint16_t CHARS[];
extern const uint8_t SYL_RANK[];   // 0: the syllable read most (shi before sha)
extern const int PHRASES;
extern const char PHR[];           // "key\0word\0" ..., sorted by key, then rank
extern const uint32_t PHR_OFF[];
extern const uint16_t PHR_RANK[];   // 0 best: the machine's own words, then by use
}  // namespace data

}  // namespace fy::pinyin
