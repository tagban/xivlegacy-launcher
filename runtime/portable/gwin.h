/* The guest window (R3): all guest memory - the game image, heaps, stacks, TEBs, strings the
 * runtime hands the guest - lives in one reserved 4 GB range of host address space at
 * rt_guest_base, addressed by 32-bit guest addresses (guest.h, RT_GUEST_WINDOW).
 *
 * Pages: 64 KB allocation granules (as Win32's VirtualAlloc), committed 4 KB at a time.
 * Heap: a size-class allocator on top, for HeapAlloc and for the runtime's own guest objects.
 * The first 1 MB (null pointer faults) and the thunk range (thunk.h) are never handed out. */
#pragma once

#include <stdint.h>

int gwin_init(void);

/* Pages. `addr` 0 = anywhere. Reserving marks granules used without committing them. */
uint32_t gwin_reserve(uint32_t addr, uint32_t size);
int gwin_commit(uint32_t addr, uint32_t size);
void gwin_decommit(uint32_t addr, uint32_t size);
void gwin_release(uint32_t addr); /* a whole reservation, by its start */
uint32_t gwin_alloc(uint32_t size); /* reserve + commit anywhere */
int gwin_is_committed(uint32_t addr);
/* Granules reserved and pages committed (64 KB / 4 KB units), and the largest run of free granules. */
void gwin_stats(uint32_t* reserved, uint32_t* committed, uint32_t* largest_free);
void gwin_log_reservations(void); /* logs the reservation sizes holding the most address space */

/* Heap. Every heap handle shares one allocator; the handles only keep identities apart.
 * Callers hold the guest lock (the runtime's own startup code runs before any other thread). */
uint32_t gheap_alloc(uint32_t size, int zero);
void gheap_free(uint32_t p);
uint32_t gheap_realloc(uint32_t p, uint32_t size, int zero, int in_place_only);
uint32_t gheap_size(uint32_t p);
int gheap_block_of(uint32_t a, uint32_t* p, uint32_t* size); /* the block holding a: 1 live, 0 freed, -1 none */
void gheap_stats(uint64_t* large, uint64_t* runs); /* bytes reserved for large blocks and small-block runs */ /* ~0u if p is not a live block */
uint32_t gheap_strdup(const char* s);
