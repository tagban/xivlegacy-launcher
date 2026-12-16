/* gwin.c's gheap_block_of (launcher #76): the block holding an address, live or freed.
 *   clang -O1 -DRT_GUEST_WINDOW -Iruntime -Iruntime/portable runtime/tests/gheap_test.c runtime/portable/gwin.c \
 *     runtime/portable/plat_posix.c -o /tmp/ght && /tmp/ght */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>

#include "gwin.h"

void rt_log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

int main(void)
{
    assert(gwin_init());
    uint32_t p, size;

    /* a small block (the 3072 class): any address in it, its header included, names it */
    uint32_t a = gheap_alloc(2500, 1), b = gheap_alloc(2500, 1);
    assert(gheap_block_of(a, &p, &size) == 1 && p == a && size == 2500);
    assert(gheap_block_of(a + 1234, &p, &size) == 1 && p == a && size == 2500);
    assert(gheap_block_of(a - 8, &p, &size) == 1 && p == a);
    assert(gheap_block_of(b + 2499, &p, &size) == 1 && p == b);
    /* freed: the header keeps the size */
    gheap_free(a);
    assert(gheap_block_of(a + 100, &p, &size) == 0 && p == a && size == 2500);
    /* handed out again (the class's free list is LIFO) */
    uint32_t c = gheap_alloc(3000, 0);
    assert(c == a && gheap_block_of(a + 100, &p, &size) == 1 && size == 3000);
    /* past the run's last block handed out: none */
    assert(gheap_block_of(b + 3072 * 4, &p, &size) == -1);

    /* a large block owns its reservation */
    uint32_t l = gheap_alloc(200000, 0);
    assert(gheap_block_of(l + 150000, &p, &size) == 1 && p == l && size == 200000);
    assert(gheap_block_of(l + 200000, &p, &size) == -1);
    gheap_free(l);
    assert(gheap_block_of(l + 10, &p, &size) == -1); /* released */

    assert(gheap_block_of(0x1000, &p, &size) == -1);
    puts("gheap_test: ok");
    return 0;
}
