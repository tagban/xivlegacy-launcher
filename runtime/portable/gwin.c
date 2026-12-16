/* The guest window: pages and heap. See gwin.h. */
#include <stdlib.h>
#include <string.h>

#include "gwin.h"
#include "plat.h"
#include "runtime.h"

unsigned char* rt_guest_base;

#define GRANULE 0x10000u
#define GRANULES 0x10000u /* 4 GB / 64 KB */
#define PAGE 0x1000u
#define LOW_RESERVED 0x00100000u   /* never handed out: null pointer region */
#define HIGH_RESERVED 0xFFF00000u  /* never handed out: the thunk range and the top */

static uint32_t g_res[GRANULES];   /* granules in the reservation starting here, else 0 */
static uint8_t g_used[GRANULES];   /* granule belongs to a reservation */
static uint8_t g_committed[GRANULES * (GRANULE / PAGE) / 8];
static volatile uint32_t g_lock;
static uint32_t g_hint = LOW_RESERVED / GRANULE;

static void lock(void)
{
    while (plat_atomic_cas32(&g_lock, 0, 1) != 0)
        plat_yield();
}

static void unlock(void)
{
    plat_atomic_cas32(&g_lock, 1, 0);
}

int gwin_init(void)
{
    /* 4 GB plus a guard page: an unaligned access at 0xFFFFFFFF reaches past the window. */
#if defined(RT_GUEST_FIXED_BASE)
    /* the translation was built for the window at this address (guest.h) */
    rt_guest_base = (unsigned char*)plat_reserve_at((void*)(uintptr_t)(RT_GUEST_FIXED_BASE), 0x100000000ull + PAGE);
    if (!rt_guest_base)
    {
        rt_log("[recomp] the guest window's address (%#llx) is taken in this process\n", (unsigned long long)(RT_GUEST_FIXED_BASE));
        return 0;
    }
#else
    rt_guest_base = (unsigned char*)plat_reserve(0x100000000ull + PAGE);
    if (!rt_guest_base)
        return 0;
#endif
    for (uint32_t g = 0; g < LOW_RESERVED / GRANULE; ++g)
        g_used[g] = 1;
    for (uint32_t g = HIGH_RESERVED / GRANULE; g < GRANULES; ++g)
        g_used[g] = 1;
    return 1;
}

static uint32_t granules_for(uint32_t size)
{
    return (uint32_t)(((uint64_t)size + GRANULE - 1) / GRANULE);
}

uint32_t gwin_reserve(uint32_t addr, uint32_t size)
{
    uint32_t n = granules_for(size);
    if (!n)
        return 0;
    lock();
    uint32_t start = 0;
    if (addr)
    {
        start = addr / GRANULE;
        for (uint32_t g = start; g < start + n; ++g)
            if (g >= GRANULES || g_used[g])
            {
                unlock();
                return 0;
            }
    }
    else
    {
        /* first fit from the hint, then from the bottom */
        for (int pass = 0; pass < 2 && !start; ++pass)
        {
            uint32_t run = 0;
            for (uint32_t g = pass ? LOW_RESERVED / GRANULE : g_hint; g < GRANULES; ++g)
            {
                run = g_used[g] ? 0 : run + 1;
                if (run == n)
                {
                    start = g + 1 - n;
                    break;
                }
            }
        }
        if (!start)
        {
            unlock();
            static int warned;
            if (warned++ < 8)
            {
                uint32_t res, com, run;
                gwin_stats(&res, &com, &run);
                rt_log("[gwin] out of guest address space: %u KB wanted; %u MB reserved, %u MB committed, largest free %u KB\n",
                    n * (GRANULE / 1024), res / 16, com / 256, run * (GRANULE / 1024));
            }
            return 0;
        }
        g_hint = start + n;
    }
    for (uint32_t g = start; g < start + n; ++g)
        g_used[g] = 1;
    g_res[start] = n;
    unlock();
    return start * GRANULE;
}

int gwin_commit(uint32_t addr, uint32_t size)
{
    uint32_t lo = addr & ~(PAGE - 1), hi = (uint32_t)(((uint64_t)addr + size + PAGE - 1) & ~(uint64_t)(PAGE - 1));
    if (!plat_commit(rt_guest_base + lo, (size_t)hi - lo))
        return 0;
    lock();
    for (uint32_t p = lo / PAGE; p < hi / PAGE; ++p)
        g_committed[p >> 3] |= (uint8_t)(1u << (p & 7));
    unlock();
    return 1;
}

void gwin_decommit(uint32_t addr, uint32_t size)
{
    uint32_t lo = addr & ~(PAGE - 1), hi = (uint32_t)(((uint64_t)addr + size + PAGE - 1) & ~(uint64_t)(PAGE - 1));
    /* the pages stop counting as committed before they are unmapped: a reader that checks
     * gwin_is_committed (the crash log's scans) from another thread never sees one that faults (#84) */
    lock();
    for (uint32_t p = lo / PAGE; p < hi / PAGE; ++p)
        g_committed[p >> 3] &= (uint8_t)~(1u << (p & 7));
    unlock();
    plat_decommit(rt_guest_base + lo, (size_t)hi - lo);
}

void gwin_release(uint32_t addr)
{
    uint32_t start = addr / GRANULE, n = g_res[start];
    if (!n)
        return;
    gwin_decommit(start * GRANULE, n * GRANULE);
    lock();
    for (uint32_t g = start; g < start + n; ++g)
        g_used[g] = 0;
    g_res[start] = 0;
    if (start < g_hint)
        g_hint = start;
    unlock();
}

uint32_t gwin_alloc(uint32_t size)
{
    uint32_t a = gwin_reserve(0, size);
    if (a && !gwin_commit(a, size))
    {
        gwin_release(a);
        return 0;
    }
    return a;
}

void gwin_stats(uint32_t* reserved, uint32_t* committed, uint32_t* largest_free)
{
    uint32_t res = 0, com = 0, best = 0, run = 0;
    lock();
    for (uint32_t g = LOW_RESERVED / GRANULE; g < HIGH_RESERVED / GRANULE; ++g)
    {
        res += g_used[g];
        run = g_used[g] ? 0 : run + 1;
        if (run > best)
            best = run;
    }
    for (uint32_t i = 0; i < sizeof g_committed; ++i)
        com += (uint32_t)__builtin_popcount(g_committed[i]);
    unlock();
    *reserved = res, *committed = com, *largest_free = best;
}

void gwin_log_reservations(void)
{
    /* the ten sizes holding the most address space */
    static uint32_t size[4096], count[4096];
    uint32_t n = 0;
    lock();
    for (uint32_t g = LOW_RESERVED / GRANULE; g < HIGH_RESERVED / GRANULE; ++g)
        if (g_res[g])
        {
            uint32_t i = 0;
            while (i < n && size[i] != g_res[g])
                ++i;
            if (i == n && n < 4096)
                size[n] = g_res[g], count[n++] = 0;
            if (i < n)
                ++count[i];
        }
    unlock();
    for (int k = 0; k < 10; ++k)
    {
        uint32_t best = n;
        for (uint32_t i = 0; i < n; ++i)
            if (count[i] && (best == n || (uint64_t)size[i] * count[i] > (uint64_t)size[best] * count[best]))
                best = i;
        if (best == n)
            break;
        rt_log("  reservations of %6u KB: %5u (%u MB)\n", size[best] * (GRANULE / 1024), count[best],
            (uint32_t)((uint64_t)size[best] * count[best] * GRANULE >> 20));
        count[best] = 0;
    }
}

int gwin_is_committed(uint32_t addr)
{
    uint32_t p = addr / PAGE;
    return (g_committed[p >> 3] >> (p & 7)) & 1;
}

/* --- heap -------------------------------------------------------------------------------------
 *
 * Each block has an 8-byte header just below it: the requested size, and a tag with the size
 * class (CLASS_LARGE for blocks that own their own reservation). Small blocks are carved from
 * 256 KB runs per class and recycled through a per-class free list threaded through the blocks.
 * Blocks are 8-byte aligned, as the Win32 heap guarantees on x86. */
#define TAG 0x48500000u
#define CLASS_LARGE 0xFFFFu
#define RUN 0x40000u

static const uint32_t CLASS_SIZE[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 256,
    384, 512, 768, 1024, 1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768,
};
#define CLASSES (sizeof CLASS_SIZE / sizeof CLASS_SIZE[0])

static uint32_t g_free[CLASSES], g_bump[CLASSES], g_bump_end[CLASSES];
static uint8_t g_run_class[GRANULES]; /* class + 1 for the granules of a small-block run, else 0 */
static uint64_t g_large_bytes, g_run_bytes; /* the heap's own reservations, for gheap_stats */

static unsigned class_for(uint32_t total)
{
    for (unsigned c = 0; c < CLASSES; ++c)
        if (total <= CLASS_SIZE[c])
            return c;
    return CLASS_LARGE;
}

static uint32_t heap_alloc(uint32_t size, int zero)
{
    uint64_t total = (uint64_t)size + 8;
    if (total > 0xFFF00000u)
        return 0;
    unsigned c = class_for((uint32_t)total);
    uint32_t h;
    if (c == CLASS_LARGE)
    {
        h = gwin_alloc((uint32_t)total);
        if (!h)
            return 0;
        g_large_bytes += (total + GRANULE - 1) & ~(uint64_t)(GRANULE - 1);
    }
    else if (g_free[c])
    {
        h = g_free[c];
        g_free[c] = rd32(h + 8);
    }
    else
    {
        if (g_bump[c] + CLASS_SIZE[c] > g_bump_end[c])
        {
            uint32_t run = gwin_alloc(RUN);
            if (!run)
                return 0;
            g_bump[c] = run;
            g_bump_end[c] = run + RUN;
            for (uint32_t g = run / GRANULE; g < (run + RUN) / GRANULE; ++g)
                g_run_class[g] = (uint8_t)(c + 1);
            g_run_bytes += RUN;
        }
        h = g_bump[c];
        g_bump[c] += CLASS_SIZE[c];
    }
    wr32(h, size);
    wr32(h + 4, TAG | c);
    if (zero)
        memset(GUEST_PTR(h + 8), 0, size);
    return h + 8;
}

static int live(uint32_t p)
{
    return p >= 8 && gwin_is_committed(p - 8) && (rd32(p - 4) & 0xFFFF0000u) == TAG;
}

static void heap_free(uint32_t p)
{
    if (!p || !live(p))
        return;
    uint32_t h = p - 8;
    unsigned c = rd32(h + 4) & 0xFFFFu;
    wr32(h + 4, 0); /* no longer live: a double free is ignored */
    if (c == CLASS_LARGE)
    {
        g_large_bytes -= (uint64_t)g_res[h / GRANULE] * GRANULE; /* in-place reallocs change the size, not this */
        gwin_release(h);
    }
    else
    {
        wr32(h + 8, g_free[c]);
        g_free[c] = h;
    }
}

void gheap_stats(uint64_t* large, uint64_t* runs)
{
    *large = g_large_bytes, *runs = g_run_bytes;
}

uint32_t gheap_size(uint32_t p)
{
    return live(p) ? rd32(p - 8) : ~0u;
}

/* The block holding guest address a (its header included), for the crash log: its start, past the
 * header, and the size last asked for. 1 if the block is live, 0 if it was freed (a small block
 * keeps its header's size when freed; a large one's reservation is released), -1 if a isn't in a
 * block. Reads only, without the lock: for diagnostics. */
int gheap_block_of(uint32_t a, uint32_t* p, uint32_t* size)
{
    uint32_t g = a / GRANULE;
    if (a < LOW_RESERVED || a >= HIGH_RESERVED || !g_used[g])
        return -1;
    uint32_t s = g; /* back to the reservation's first granule */
    for (uint32_t k = 0; k < 4096 && s && !g_res[s] && g_used[s - 1]; ++k)
        --s;
    if (!g_res[s])
        return -1;
    uint32_t base = s * GRANULE, h;
    unsigned c = g_run_class[g];
    if (c)
    {
        uint32_t cs = CLASS_SIZE[c - 1];
        h = base + (a - base) / cs * cs;
        if (!gwin_is_committed(h))
            return -1;
        uint32_t tag = rd32(h + 4);
        if ((tag != (TAG | (c - 1)) && (tag || !rd32(h))) || rd32(h) + 8 > cs) /* never handed out, or not a header */
            return -1;
    }
    else
    {
        h = base;
        if (!gwin_is_committed(h) || rd32(h + 4) != (TAG | CLASS_LARGE) || a >= h + 8 + rd32(h))
            return -1;
    }
    *p = h + 8, *size = rd32(h);
    return rd32(h + 4) != 0;
}

static uint32_t heap_realloc(uint32_t p, uint32_t size, int zero, int in_place_only)
{
    if (!p)
        return in_place_only ? 0 : heap_alloc(size, zero);
    if (!live(p))
        return 0;
    uint32_t old = rd32(p - 8);
    unsigned c = rd32(p - 4) & 0xFFFFu;
    uint64_t capacity = c == CLASS_LARGE ? (uint64_t)g_res[(p - 8) / GRANULE] * GRANULE : CLASS_SIZE[c];
    if ((uint64_t)size + 8 <= capacity)
    {
        if (c == CLASS_LARGE && !gwin_commit(p - 8, size + 8)) /* the reservation's tail may not be committed yet */
            return 0;
        if (zero && size > old)
            memset(GUEST_PTR(p + old), 0, size - old);
        wr32(p - 8, size);
        return p;
    }
    if (in_place_only)
        return 0;
    uint32_t q = heap_alloc(size, zero);
    if (!q)
        return 0;
    memcpy(GUEST_PTR(q), GUEST_PTR(p), old < size ? old : size);
    heap_free(p);
    return q;
}

/* The free lists have their own lock: threads that run beside the guest lock (XIVLEGACY_PARALLEL)
 * allocate too, and some shims that allocate run without the runtime lock. */
static volatile uint32_t g_heap_lock;

static void heap_lock(void)
{
    while (plat_atomic_cas32(&g_heap_lock, 0, 1) != 0)
        plat_yield();
}

static void heap_unlock(void)
{
    plat_atomic_cas32(&g_heap_lock, 1, 0);
}

uint32_t gheap_alloc(uint32_t size, int zero)
{
    heap_lock();
    uint32_t p = heap_alloc(size, zero);
    heap_unlock();
    return p;
}

void gheap_free(uint32_t p)
{
    heap_lock();
    heap_free(p);
    heap_unlock();
}

uint32_t gheap_realloc(uint32_t p, uint32_t size, int zero, int in_place_only)
{
    heap_lock();
    uint32_t q = heap_realloc(p, size, zero, in_place_only);
    heap_unlock();
    return q;
}

uint32_t gheap_strdup(const char* s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    uint32_t p = gheap_alloc(n, 0);
    if (p)
        memcpy(GUEST_PTR(p), s, n);
    return p;
}
