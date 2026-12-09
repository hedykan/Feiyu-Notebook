// TLSF, the Two-Level Segregated Fit allocator (Matthew Conte, BSD-3-Clause), as ESP-IDF 5.4 ships it
// (components/heap/tlsf). Compiled here inside namespace fy::tlsfimpl: the device's libheap has
// the same symbols (IDF's own heap), and the desktop has none. Used by Arena (arena.cpp, D97).
#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define tlsf_assert(x) ((void)0)

namespace fy::tlsfimpl {
#include "tlsf/tlsf_impl.h"   // the implementation (.h: the Arduino build copies only known extensions)
// IDF's poisoning check (a weak hook in its copy): nothing to check here
bool tlsf_check_hook(void *, size_t, bool) { return true; }
void block_absorb_post_hook(void *, size_t, bool) {}   // IDF's poisoning of a freed block: none
// feiyu: is the block at ptr allocated (Arena::free ignores a block freed twice)
bool tlsf_ptr_used(void *ptr) { return !block_is_free(block_from_ptr(ptr)); }
}  // namespace fy::tlsfimpl
