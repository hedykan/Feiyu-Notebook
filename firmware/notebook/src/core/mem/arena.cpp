#include "arena.h"

#include <stdbool.h>
#include <string.h>

namespace fy {

namespace tlsfimpl {   // core/mem/tlsf.cpp
#include "tlsf/tlsf.h"
bool tlsf_ptr_used(void *ptr);
}
namespace T = tlsfimpl;

namespace {
uintptr_t up(uintptr_t v, uintptr_t a) { return (v + a - 1) & ~(a - 1); }
}  // namespace

void Arena::init(void *mem, uint32_t bytes) {
    tlsf_ = nullptr;
    cap_ = used_ = peak_ = nblocks_ = 0;
    npools_ = 0;
    if (!mem || bytes < 1024) return;
    // the table, then the first pool after it, aligned (IDF's tlsf_create_with_pool leaves out the
    // table's alignment padding: on a 64-bit host its pool would start 4 bytes inside the table)
    tlsf_ = T::tlsf_create(mem, bytes);
    if (!tlsf_) return;
    uintptr_t start = up((uintptr_t)mem + T::tlsf_size(tlsf_), 16);
    uintptr_t end = ((uintptr_t)mem + bytes) & ~(uintptr_t)(ALIGN - 1);
    pool_[0] = {(uint8_t *)start, (uint32_t)(end - start), nullptr, bytes};
    npools_ = 1;
    cap_ = bytes;
    if (!addTo(0)) tlsf_ = nullptr, npools_ = 0, cap_ = 0;
}

bool Arena::addTo(int i) {
    pool_[i].pool = T::tlsf_add_pool(tlsf_, pool_[i].mem, pool_[i].bytes);
    return pool_[i].pool != nullptr;
}

void Arena::reset() {
    if (!tlsf_ || !npools_) return;
    void *mem = tlsf_;
    Pool keep[MAX_POOLS];
    int n = npools_;
    memcpy(keep, pool_, sizeof keep);
    uint32_t peak = peak_;
    init(mem, keep[0].given);
    peak_ = peak;
    for (int i = 1; i < n; ++i) {
        pool_[npools_] = keep[i];
        if (addTo(npools_)) cap_ += keep[i].given, npools_++;
    }
}

bool Arena::addPool(void *mem, uint32_t bytes) {
    if (!tlsf_ || npools_ >= MAX_POOLS || !mem) return false;
    uintptr_t start = up((uintptr_t)mem, ALIGN), end = ((uintptr_t)mem + bytes) & ~(uintptr_t)(ALIGN - 1);
    if (end <= start || end - start < 256) return false;
    pool_[npools_] = {(uint8_t *)start, (uint32_t)(end - start), nullptr, bytes};
    if (!addTo(npools_)) return false;
    npools_++;
    cap_ += bytes;
    return true;
}

bool Arena::removePool(void *mem) {
    for (int i = 1; i < npools_; ++i) {
        uint8_t *m = pool_[i].mem;
        if (!(m >= (uint8_t *)mem && m < (uint8_t *)mem + ALIGN)) continue;
        // nothing allocated in it: its blocks are one free block
        bool empty = true;
        T::tlsf_walk_pool(pool_[i].pool, [](void *, size_t, int used, void *e) {
            if (used) *(bool *)e = false;
            return true;
        }, &empty);
        if (!empty) return false;
        T::tlsf_remove_pool(tlsf_, pool_[i].pool);
        cap_ -= pool_[i].given;
        for (int k = i; k + 1 < npools_; ++k) pool_[k] = pool_[k + 1];
        npools_--;
        return true;
    }
    return false;
}

void Arena::account(int32_t delta) {
    used_ += delta;
    if (used_ > peak_) peak_ = used_;
}

void *Arena::alloc(uint32_t n) {
    if (!n || !tlsf_) return nullptr;
    void *p = T::tlsf_malloc(tlsf_, n);
    if (!p) return nullptr;
    account((int32_t)(T::tlsf_block_size(p) + HEADER));
    nblocks_++;
    return p;
}

void Arena::free(void *p) {
    if (!p || !owns(p) || !T::tlsf_ptr_used(p)) return;   // a foreign pointer, or freed twice
    account(-(int32_t)(T::tlsf_block_size(p) + HEADER));
    nblocks_--;
    T::tlsf_free(tlsf_, p);
}

void *Arena::realloc(void *p, uint32_t n) {
    if (!p) return alloc(n);
    if (!n) {
        free(p);
        return nullptr;
    }
    if (!owns(p)) return nullptr;
    int32_t was = (int32_t)T::tlsf_block_size(p);
    void *q = T::tlsf_realloc(tlsf_, p, n);   // in place when it can (the next block free); failure keeps p
    if (!q) return nullptr;
    account((int32_t)T::tlsf_block_size(q) - was);
    return q;
}

uint32_t Arena::largestFree() const {
    size_t best = 0;
    for (int i = 0; i < npools_; ++i)
        T::tlsf_walk_pool(pool_[i].pool, [](void *, size_t size, int used, void *b) {
            if (!used && size > *(size_t *)b) *(size_t *)b = size;
            return true;
        }, &best);
    return (uint32_t)best;   // a request this big finds it (good fit, then its own class: tlsf, D97)
}

bool Arena::owns(const void *p) const {
    const uint8_t *b = static_cast<const uint8_t *>(p);
    for (int i = 0; i < npools_; ++i)
        if (b >= pool_[i].mem && b < pool_[i].mem + pool_[i].bytes) return ((uintptr_t)b % ALIGN) == 0;
    return false;
}

bool Arena::check() const {
    if (!tlsf_) return true;
    if (T::tlsf_check(tlsf_)) return false;
    struct Count {
        uint32_t used = 0, blocks = 0;
    } c;
    for (int i = 0; i < npools_; ++i) {
        if (T::tlsf_check_pool(pool_[i].pool)) return false;
        T::tlsf_walk_pool(pool_[i].pool, [](void *, size_t size, int used, void *k) {
            if (used) static_cast<Count *>(k)->used += (uint32_t)size + HEADER, static_cast<Count *>(k)->blocks++;
            return true;
        }, &c);
    }
    return c.used == used_ && c.blocks == nblocks_;
}

void Arena::walk(void (*fn)(uint32_t off, uint32_t size, bool used, void *ctx), void *ctx) const {
    struct W {
        void (*fn)(uint32_t, uint32_t, bool, void *);
        void *ctx;
        const uint8_t *base;
        uint32_t tag;
    };
    for (int i = 0; i < npools_; ++i) {
        W w{fn, ctx, pool_[i].mem, 0x1000000u * (uint32_t)i};
        T::tlsf_walk_pool(pool_[i].pool, [](void *p, size_t size, int used, void *k) {
            W &w = *static_cast<W *>(k);
            w.fn(w.tag + (uint32_t)((const uint8_t *)p - w.base), (uint32_t)size + HEADER, used, w.ctx);
            return true;
        }, &w);
    }
}

}  // namespace fy
