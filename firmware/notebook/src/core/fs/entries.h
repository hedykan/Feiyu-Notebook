// A folder's entries, read from list() (D125 R3). One place parses the "name size" / "name/" lines;
// a name longer than NAME_LEN - 1 or an entry past the caller's room is an error that names the
// limit, never an entry quietly left out (copy, delete, check, the shelf, the cartridge list each
// had their own 24 / 32 / 96 and dropped the rest).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "fs.h"

namespace fy::fs {

constexpr size_t NAME_LEN = 64;   // a name within a folder, with its terminator

// the entries one by one; entry() returns false to stop (after calling fail())
struct Entries : Sink {
    char err[112] = "";
    virtual bool entry(const char *name, bool dir, uint32_t size) = 0;
    // a name longer than NAME_LEN - 1 (head: its whole-character start); by default an error
    virtual bool tooLong(const char *head, bool dir);
    void fail(const char *fmt, ...);
    bool failed() const { return err[0] != 0; }
    void put(const char *s, size_t n, bool eol) override;

private:
    char line_[NAME_LEN + 16];
    size_t len_ = 0;
    bool long_ = false;
};

struct Entry {
    char name[NAME_LEN];
    bool dir;
    uint32_t size;
};

// every entry of a folder into room for cap of them (the caller's array, often on the heap)
struct Folder : Entries {
    Entry *e;
    int cap, n = 0;
    Folder(Entry *e, int cap) : e(e), cap(cap) {}
    bool entry(const char *name, bool dir, uint32_t size) override;
};

// list(id, path) into sink; what the sink refused is the result (Err::IO with its reason, the
// path named), so "ok" means every entry was taken
Result listAll(const Id &id, const char *path, Entries &sink);

// all of a folder's entries on the heap (counted first, so no limit but the memory); nullptr when
// r is not ok (n is 0 for an empty folder, which still returns an allocation). free() the result.
Entry *listHeap(const Id &id, const char *path, int &n, Result &r);

}  // namespace fy::fs
