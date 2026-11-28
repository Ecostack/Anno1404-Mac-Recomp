// memory.h - guest arena and the guest heap allocator.
#pragma once
#include "guest.h"

#include <string>
#include <vector>

// Maps (or re-maps) the 256 MB guest arena at g_mem, zero filled, and resets
// the heap free list. Safe to call repeatedly; each call discards all guest
// state. Aborts on failure.
void mem_init();
void mem_shutdown();

// First-fit free-list allocator over HEAP_BASE..HEAP_LIMIT, plus any region
// heap_add_region adds after mem_init.
// Returns a guest address, or 0 on failure. Sizes are rounded up to a multiple
// of 16 and every block is at least 16-byte aligned; `align` may request more
// (VirtualAlloc uses 4096). `zero` clears the usable bytes.
uint32_t heap_alloc(uint32_t size, bool zero = false, uint32_t align = 16);
// Grows or shrinks in place when possible, otherwise allocates and copies.
// Returns the new address or 0 (in which case the old block is untouched).
uint32_t heap_realloc(uint32_t addr, uint32_t new_size, bool zero = false);
bool heap_free(uint32_t addr);
// Requested (not rounded) size of a live block, or 0xffffffff if `addr` is not
// the start of a live allocation.
uint32_t heap_size(uint32_t addr);
bool heap_owns(uint32_t addr);

// Adds [base, end) to the heap as one free block. The loader gives it the
// arena above the import shims that no auxiliary module occupies: the low
// arena holds about 200 MB, and a game that loads a world on Windows' 2 GB
// address space outgrows it. Regions never touch, so no block spans two.
// Returns false (adding nothing) for an empty, unaligned or overlapping range.
bool heap_add_region(uint32_t base, uint32_t end);
struct HeapRegion {
    uint32_t base, end;
};
// The arena ranges the heap allocates from, in address order.
std::vector<HeapRegion> heap_regions();

struct HeapStats {
    uint32_t used_blocks;
    uint32_t free_blocks;
    uint64_t used_bytes; // rounded block sizes
    uint64_t req_bytes;  // bytes actually requested by the guest
    uint64_t free_bytes;
    uint32_t largest_free;
    uint64_t total_allocs;
    uint64_t total_frees;
};
HeapStats heap_stats();
// Serves allocations from the highest free addresses, for finding code that
// mishandles pointers above 2 GB. RECOMP_HEAP_TOP_DOWN turns it on.
void heap_set_top_down(bool on);
// Takes every free address below floor, so a game's allocations keep their
// usual order but all land above it. The loader does this for RECOMP_HEAP_FLOOR.
// Returns the blocks it took.
std::vector<uint32_t> heap_reserve_below(uint32_t floor);
// Walks the block list and returns an error string, or "" when consistent.
std::string heap_check();
