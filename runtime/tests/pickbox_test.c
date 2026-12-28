/* xiv_pickbox.h, a screen box for models without box data:
 *   clang -O1 -Iruntime runtime/tests/pickbox_test.c -o /tmp/pbt && /tmp/pbt */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "xiv_pickbox.h"

static unsigned char chara[0x200];

static void set(int32_t bone, const float box[6])
{
    memset(chara, 0xAB, sizeof chara);
    memcpy(chara + PICKBOX_BONE, &bone, 4);
    memcpy(chara + PICKBOX_MIN, box, 24);
}

int main(void)
{
    static const float zero[6], loaded[6] = { -0.4f, -0.5f, -0.3f, 0.4f, 0.6f, 0.7f };
    unsigned char before[sizeof chara];
    int32_t bone;

    /* a model with box data (bone n_hara found): untouched */
    set(3, loaded);
    memcpy(before, chara, sizeof chara);
    assert(!xiv_pickbox_fill(chara) && !memcmp(chara, before, sizeof chara));

    /* not loaded yet (the constructor's -1, the box not zeroed by 0x65B440): untouched */
    float junk[6] = { 1e30f, -2.0f, 7.0f, 0.0f, 0.0f, 5.0f };
    set(-1, junk);
    memcpy(before, chara, sizeof chara);
    assert(!xiv_pickbox_fill(chara) && !memcmp(chara, before, sizeof chara));

    /* box data but no n_hara: untouched (as the game had it) */
    set(-1, loaded);
    memcpy(before, chara, sizeof chara);
    assert(!xiv_pickbox_fill(chara) && !memcmp(chara, before, sizeof chara));

    /* no sbic: the out-of-range bone and the default box, nothing else */
    set(-1, zero);
    memcpy(before, chara, sizeof chara);
    assert(xiv_pickbox_fill(chara));
    memcpy(&bone, chara + PICKBOX_BONE, 4);
    assert((uint32_t)bone == PICKBOX_NO_BONE && !(bone & 0x1000000) && bone > 0);
    assert(!memcmp(chara + PICKBOX_MIN, PICKBOX_BOX, 24));
    assert(!memcmp(chara, before, PICKBOX_BONE) && !memcmp(chara + PICKBOX_MIN + 24, before + PICKBOX_MIN + 24, sizeof chara - PICKBOX_MIN - 24));

    /* again on the next frame: now a box, left alone */
    memcpy(before, chara, sizeof chara);
    assert(!xiv_pickbox_fill(chara) && !memcmp(chara, before, sizeof chara));

    printf("pickbox ok\n");
    return 0;
}
