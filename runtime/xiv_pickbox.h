/* A screen box for monsters whose model has no box data (server #817).
 *
 * Tab (0x534BD0, through 0x586640) offers only actors whose screen box is on screen. The box comes
 * from 0x666AF0 (CharaActor; posted to the actor as event 0x4E, kept at actor +0x224): it takes the
 * actor's bounding box (+0x13C min, +0x148 max), places it with bone +0x138 (0x6693C0) and projects
 * it. 0x65B440 fills both from the model: it zeroes the box, then if the model has an `sbic`
 * resource (model vfunc +0x188) loads the box from it and sets +0x138 to bone `n_hara`. A model
 * without `sbic` keeps +0x138 = -1 (set by the constructor at 0x65F203) and the zero box, and
 * 0x666AF0 gives up at its first test (0x666B35: cmp [ebx + 0x138], 0; jl to the empty box): such an
 * actor has no screen box at all and Tab never offers it. The giant juggernaut of Gcu103 (class
 * 2202401) is one: a click took only on its body, through the click's own test.
 *
 * xiv_pickbox_fill runs at 0x666B35 (both clients). For an actor in exactly that state (bone -1, box
 * all zero, so 0x65B440 ran and found no `sbic`) it sets the bone to PICKBOX_NO_BONE, which 0x6693C0
 * takes as out of range and answers with the model's own world matrix, and gives it PICKBOX_BOX, a
 * box at the model's feet. +0x138 is read nowhere else (0x666B35, 0x666B80). A model whose box data
 * hasn't loaded yet passes through the same state; when it loads, 0x65B440 puts the real box and bone
 * in. Everything with box data is left as it is; whether an actor may be targeted is still up to the
 * game's flags and the scripts' _onCheckTargetable. */
#pragma once

#include <string.h>

#define PICKBOX_BONE 0x138
#define PICKBOX_MIN 0x13C
#define PICKBOX_MAX 0x148
#define PICKBOX_NO_BONE 0x00FFFFFFu /* no bone (0x6693C0: past the bone count), not the 0x1000000 flag */

/* model space, yalms: a box 2 wide and 3 high standing on the model's origin */
static const float PICKBOX_BOX[6] = { -1.0f, 0.0f, -1.0f, 1.0f, 3.0f, 1.0f };

/* chara: the CharaActor's first 0x154 bytes, read and written by the caller. 1 when changed. */
static inline int xiv_pickbox_fill(unsigned char* chara)
{
    int32_t bone;
    memcpy(&bone, chara + PICKBOX_BONE, 4);
    if (bone != -1)
        return 0;
    static const unsigned char zero[24];
    if (memcmp(chara + PICKBOX_MIN, zero, sizeof zero) != 0)
        return 0; /* not loaded yet (0x65B440 zeroes the box first), or box data without n_hara */
    uint32_t nb = PICKBOX_NO_BONE;
    memcpy(chara + PICKBOX_BONE, &nb, 4);
    memcpy(chara + PICKBOX_MIN, PICKBOX_BOX, sizeof PICKBOX_BOX);
    return 1;
}
