// A heap inside fixed blocks of memory: alloc / realloc / free, on TLSF (the Two-Level Segregated
// Fit allocator ESP-IDF's own heap uses; core/mem/tlsf.cpp, D97): good fit in constant time,
// neighbours merged at once, so the room left stays in few large pieces. The first block (init)
// also holds the allocator's table (about 1 KB for 80 KB); more blocks can be added while it runs
// (addPool: memory lent by another region) and taken back once nothing in them is allocated.
// Blocks are 4-byte aligned on the device, 8 on a 64-bit host. Lua's allocator (M4) runs on top.
// Not thread-safe: an arena belongs to one task.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace fy {

class Arena {
public:
    static constexpr uint32_t ALIGN = sizeof(size_t) == 8 ? 8 : 4;
    static constexpr uint32_t HEADER = sizeof(size_t);   // what each allocated block costs on top
    static constexpr int MAX_POOLS = 4;                  // the first block and up to 3 added

    Arena() = default;
    Arena(void *mem, uint32_t bytes) { init(mem, bytes); }
    void init(void *mem, uint32_t bytes);   // mem ALIGN-aligned; an added block can be as big as this one
    void reset();                           // forget every allocation; added blocks stay (empty)
    bool addPool(void *mem, uint32_t bytes);   // false: no slot, too small or too large
    bool removePool(void *mem);                // false while anything in it is allocated
    int pools() const { return npools_; }

    void *alloc(uint32_t n);                // nullptr when it does not fit (n == 0 too)
    void *realloc(void *p, uint32_t n);     // n == 0 frees and returns nullptr; failure keeps p
    void free(void *p);

    uint32_t capacity() const { return cap_; }   // every block's bytes, the table included
    uint32_t used() const { return used_; }      // bytes in allocated blocks, headers included
    uint32_t peak() const { return peak_; }
    uint32_t largestFree() const;                // the largest alloc that would succeed
    uint32_t blocks() const { return nblocks_; } // allocated blocks
    bool owns(const void *p) const;
    bool check() const;   // the allocator's lists and every block; false on any inconsistency
    // every block (diagnostics: where the free room is); off counts from the start of the block of
    // memory it is in, plus 0x1000000 times that block's index (0: the first)
    void walk(void (*fn)(uint32_t off, uint32_t size, bool used, void *ctx), void *ctx) const;

private:
    struct Pool {
        uint8_t *mem;
        uint32_t bytes;
        void *pool;   // TLSF's handle
        uint32_t given;   // the bytes handed over (init / addPool)
    };
    void *tlsf_ = nullptr;
    uint32_t cap_ = 0, used_ = 0, peak_ = 0, nblocks_ = 0;
    Pool pool_[MAX_POOLS] = {};
    int npools_ = 0;

    bool addTo(int i);   // (re)make pool i's free block
    void account(int32_t delta);
};

}  // namespace fy
