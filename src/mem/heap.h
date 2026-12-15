// Heap: blocks of any size that are resized and given back one at a time, on
// top of an arena. For a dependency that asks for memory the way `realloc`
// gives it and says how large a block was when it returns it (Lua does):
// the heap keeps no header beside a block.
//
// A size is rounded up to one of a fixed set of classes (every 16 bytes up
// to 256, then four to each doubling, so at most a quarter more than asked
// for). A block given back goes on its class's free list and is handed out
// again only for that class; nothing goes back to the arena. Releasing the
// arena releases everything.
//
// `limit` caps what is handed out at one time, counted as the classes'
// sizes. Since a freed block serves its own class only, the arena behind a
// heap wants a reservation larger than the limit: twice is ample for a
// garbage-collected dependency whose large blocks grow by doubling.
//
// Not thread-safe, as the arena is not.
#ifndef CELIX_MEM_HEAP_H
#define CELIX_MEM_HEAP_H

#include "base/base.h"
#include "mem/arena.h"

// Sixteen classes to 256 bytes, then four for each power of two to 2^48.
#define HEAP_CLASS_COUNT 176

typedef struct Heap {
    Arena *arena;
    void *free_lists[HEAP_CLASS_COUNT];
    usize limit; // the most `used` may be
    usize used;  // bytes in the blocks handed out, each as its class's size
    usize peak;  // high-water mark of `used`
} Heap;

void heap_init(Heap *h, Arena *a, usize limit);

// Allocation primitive, shaped like realloc. `block` is NULL (and
// `old_size` is not looked at), or a block of this heap that was last asked
// for with `old_size` bytes. Returns a block of at least `new_size` bytes
// holding what the old one held, up to the smaller of the two sizes; the old
// block must not be used again unless it is what is returned. A `new_size`
// of 0 gives the block back and returns NULL. Returns NULL, leaving `block`
// as it was, when the limit or the arena has no room. Blocks are aligned to
// 16 bytes; new memory is NOT zeroed.
void *heap_resize(Heap *h, void *block, usize old_size, usize new_size);

#endif
