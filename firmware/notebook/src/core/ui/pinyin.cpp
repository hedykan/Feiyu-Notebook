#include "pinyin.h"

#include <stdio.h>
#include <string.h>

namespace fy::pinyin {

namespace {

using namespace data;

constexpr int MAXL = 32;   // letters looked at
constexpr int WORDS_MAX = 24;   // words offered before the characters

const char *syl(int i) { return SYL + SYL_OFF[i]; }
const char *phrKey(int i) { return PHR + PHR_OFF[i]; }
const char *phrWord(int i) { return phrKey(i) + strlen(phrKey(i)) + 1; }

// the first syllable not less than s[0..n) (n letters, not 0-terminated)
int sylLower(const char *s, int n) {
    int lo = 0, hi = SYLLABLES;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (strncmp(syl(m), s, n) < 0 || (strncmp(syl(m), s, n) == 0 && (int)strlen(syl(m)) < n)) lo = m + 1;
        else hi = m;
    }
    return lo;
}

int sylFind(const char *s, int n) {   // the syllable that is exactly s[0..n), or -1
    int i = sylLower(s, n);
    return i < SYLLABLES && (int)strlen(syl(i)) == n && !strncmp(syl(i), s, n) ? i : -1;
}

bool sylPrefix(const char *s, int n) {   // some syllable starts with s[0..n)
    int i = sylLower(s, n);
    return i < SYLLABLES && !strncmp(syl(i), s, n);
}

// the first phrase whose key is not less than s[0..n); exact: the key is s[0..n)
int phrLower(const char *s, int n) {
    int lo = 0, hi = PHRASES;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        const char *k = phrKey(m);
        int c = strncmp(k, s, n);
        if (c < 0 || (c == 0 && (int)strlen(k) < n)) lo = m + 1;
        else hi = m;
    }
    return lo;
}

// split[i]: the letters s[i..n) split into whole syllables; first[i]: the longest first syllable of
// such a split (0: none). Longest first, so "xian" is 先, not 西安.
void segment(const char *s, int n, bool *split, int *first) {
    split[n] = true, first[n] = 0;
    for (int i = n - 1; i >= 0; --i) {
        split[i] = false, first[i] = 0;
        for (int l = n - i < 6 ? n - i : 6; l >= 1; --l)
            if (split[i + l] && sylFind(s + i, l) >= 0) {
                split[i] = true, first[i] = l;
                break;
            }
    }
}

int syllables(const int *first, int from, int to) {   // how many syllables s[from..to) splits into
    int k = 0;
    for (int i = from; i < to && first[i]; i += first[i]) k++;
    return k;
}

struct Out {
    Cand *out;
    int cap, skip, n = 0;
    bool full() const { return n >= cap; }
    void put(const char *text, int len, int letters) {
        if (skip > 0) {
            skip--;
            return;
        }
        if (full()) return;
        Cand &c = out[n++];
        snprintf(c.text, sizeof c.text, "%.*s", len, text);
        c.letters = (uint8_t)letters;
    }
};

int utf8(uint16_t cp, char *o) {
    if (cp < 0x80) return o[0] = (char)cp, 1;
    if (cp < 0x800) return o[0] = (char)(0xC0 | cp >> 6), o[1] = (char)(0x80 | (cp & 63)), 2;
    o[0] = (char)(0xE0 | cp >> 12), o[1] = (char)(0x80 | (cp >> 6 & 63)), o[2] = (char)(0x80 | (cp & 63));
    return 3;
}

void chars(Out &o, int s, int letters) {
    for (int i = CHAR_AT[s]; i < CHAR_AT[s + 1] && !o.full(); ++i) {
        char b[4];
        o.put(b, utf8(CHARS[i], b), letters);
    }
}

}  // namespace

int candidates(const char *letters, Cand *out, int cap, int from) {
    int n = (int)strlen(letters);
    if (n > MAXL) n = MAXL;
    if (!n || cap <= 0) return 0;
    Out o{out, cap, from};
    bool split[MAXL + 1];
    int first[MAXL + 1];
    // the longest start of the letters that splits into syllables (all of it when it does)
    int whole = 0;
    {
        bool sp[MAXL + 1];
        int fi[MAXL + 1];
        for (int l = n; l >= 1 && !whole; --l) {
            segment(letters, l, sp, fi);
            if (sp[0]) whole = l;
        }
    }
    segment(letters, n, split, first);
    int words = 0;
    // words whose key is a start of the letters, longest first: two syllables at least
    for (int l = whole; l >= 2 && words < WORDS_MAX && !o.full(); --l) {
        segment(letters, l, split, first);
        if (!split[0] || syllables(first, 0, l) < 2) continue;
        for (int i = phrLower(letters, l); i < PHRASES && words < WORDS_MAX && !o.full(); ++i) {
            const char *k = phrKey(i);
            if ((int)strlen(k) != l || strncmp(k, letters, l)) break;
            o.put(phrWord(i), (int)strlen(phrWord(i)), l), words++;
        }
    }
    // a syllable is still being typed: words that begin with all the letters
    segment(letters, n, split, first);
    if (!split[0] && whole >= 1) {   // the best few by rank, not by key
        int lo = phrLower(letters, n), hi = lo;
        while (hi < PHRASES && hi - lo < 512 && !strncmp(phrKey(hi), letters, n)) hi++;
        int last = -1;
        for (int k = 0; k < 6 && !o.full(); ++k) {
            int best = -1;
            for (int i = lo; i < hi; ++i)
                if (PHR_RANK[i] > last && (best < 0 || PHR_RANK[i] < PHR_RANK[best])) best = i;
            if (best < 0) break;
            last = PHR_RANK[best];
            o.put(phrWord(best), (int)strlen(phrWord(best)), n), words++;
        }
    }
    // the characters of the first syllable
    if (whole) {
        segment(letters, whole, split, first);
        chars(o, sylFind(letters, first[0]), first[0]);
    } else if (sylPrefix(letters, n)) {   // "zh", "sh": the syllables it can start, most used first, a character of each in turn
        int a = sylLower(letters, n), b = a;
        while (b < SYLLABLES && !strncmp(syl(b), letters, n)) b++;
        int ord[64], m = 0;
        for (int s = a; s < b && m < 64; ++s) {
            int j = m++;
            while (j && SYL_RANK[ord[j - 1]] > SYL_RANK[s]) ord[j] = ord[j - 1], j--;
            ord[j] = s;
        }
        auto at = [&](int round, int p) { return CHAR_AT[ord[p]] + round < CHAR_AT[ord[p] + 1] ? CHARS[CHAR_AT[ord[p]] + round] : 0; };
        auto seen = [&](uint16_t cp, int round, int p) {   // offered before (a polyphone: zhe and zhei)
            for (int r = 0; r <= round; ++r)
                for (int q = 0; q < m && (r < round || q < p); ++q)
                    if (at(r, q) == cp) return true;
            return false;
        };
        for (int round = 0; round < 64 && !o.full(); ++round)
            for (int p = 0; p < m && !o.full(); ++p) {
                uint16_t cp = at(round, p);
                if (cp && !seen(cp, round, p)) {
                    char c[4];
                    o.put(c, utf8(cp, c), n);
                }
            }
    }
    return o.n;
}

bool possible(const char *letters) {
    Cand c[1];
    return candidates(letters, c, 1) > 0;
}

}  // namespace fy::pinyin
