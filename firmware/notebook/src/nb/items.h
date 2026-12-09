// What the three parts hand each other (data only, no behaviour): the category table and the latest
// notes the notebook reads out, and the items the assistant layer returns after checking them.
// Strings of an item point into the assistant's reply buffer (they live until the next request).
#pragma once
#include <stdint.h>

namespace fy::nb {

constexpr int MAX_CATS = 16, CAT_BYTES = 16;   // a category: up to 5 Chinese characters
constexpr int TITLE_BYTES = 54;                // a title: 18 Chinese characters (the file tree's paths are 95 bytes)
constexpr int HEAD_BYTES = 24;                 // the opening of a note, for the model to recognise it
constexpr int MAX_RECENT = 50;                 // notes that can be "the same thing" (design §3.3)
constexpr int MAX_ITEMS = 8, MAX_TAGS = 5, MAX_TODOS = 6, MAX_RELATED = 3;
constexpr const char *UNSORTED = "未分类";

struct Cats {
    int n = 0;
    char name[MAX_CATS][CAT_BYTES] = {};
    bool has(const char *s, int len) const;
};

struct Recent {
    char title[TITLE_BYTES + 1];   // the file's name without .md
    char cat[CAT_BYTES];
    char head[HEAD_BYTES];
};

struct Str {
    const char *p = "";
    int n = 0;
};

struct Todo {
    Str text;
    char date[11] = "";   // YYYY-MM-DD or ""
};

struct Item {
    int target = -1;   // index into the latest notes given: added to that note; -1: a new note
    Str title;         // a new note's (made a file name)
    char cat[CAT_BYTES] = "";
    Str tags[MAX_TAGS];
    int ntags = 0;
    Str body;
    Todo todos[MAX_TODOS];
    int ntodos = 0;
    int related[MAX_RELATED];   // indexes into the latest notes
    int nrelated = 0;
};

struct Items {
    int n = 0;
    Item it[MAX_ITEMS];
};

}  // namespace fy::nb
