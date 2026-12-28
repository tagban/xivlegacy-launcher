/* A screen box for monsters whose model has no box data (xiv_pickbox.c). */
#pragma once

#include "runtime.h"

/* The recompiler's hook at 0x666B35, the first test of 0x666AF0, an actor's screen box (--hooks pick_box=0x666b35). */
void xiv_pickbox(Guest* g);
