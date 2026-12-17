/* xivlegacy-stock.dll (runtime/stock): what its parts share. */
#pragma once
#include <stdint.h>
#include <stddef.h>

/* the registers at a detour, as the stub's pushfd + pushad leave them */
typedef struct
{
    uint32_t edi, esi, ebp, esp_, ebx, edx, ecx, eax, eflags;
} Regs;
/* the game's esp at the hook point: pushad saved it after pushfd's 4 bytes */
static inline uint32_t game_esp(const Regs* r) { return r->esp_ + 4; }
typedef void (*Guard)(Regs*);

void stock_say(const char* fmt, ...);
void stock_tune_device_window(void* w);
/* game.log, with the game's own memory (stock_fixes.c) */
int stock_readable(uint32_t a);
/* a detour at `at` (stock_fixes.c): see its comment */
int stock_detour_ex(const char* name, uint32_t at, const uint8_t* expect, size_t n, uint32_t back, Guard guard, uint32_t call_to);
/* the game's import dll!name (by name) or dll!#ordinal (name NULL) points at fn (stock_perf.c) */
int stock_hook_import(const char* dll, const char* name, void* fn, void** orig);
int stock_hook_ordinal(const char* dll, unsigned ordinal, void* fn, void** orig);
