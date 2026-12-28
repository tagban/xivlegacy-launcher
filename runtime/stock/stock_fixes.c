/* xivlegacy-stock.dll, part 2: our fixes for 1.23b's own bugs, in Square Enix's original ffxivgame.exe.
 *
 * Applied from DllMain while the game is still suspended (the launcher loads the helper before the
 * game's first instruction runs), so nothing races them:
 *   - the instruction patches of meta/ffxivgame.2012.09.19.0001.patches.json, the same bytes our own
 *     client's recompiler builds in (tools/build.py makes stock_patches.h from it);
 *   - three crash guards our own client runs at recompiler hook points (runtime/portable/
 *     xiv_crashlog.c: xcl_actor_lookup, xcl_texture_bind, xcl_block_pool), here as detours: a jmp
 *     at the hook point to a stub that saves the registers, calls the guard, puts them back, runs the
 *     instructions the jmp replaced and jumps back.
 * The comments at those functions in xiv_crashlog.c say what each crash was. Also a screen box for
 * monsters whose model has no box data (xiv_pickbox.h, our client's pick_box hook): Tab never offered
 * them (the giant juggernaut of Gcu103). Each site is checked
 * against the 1.23b bytes first; a site that doesn't match is left alone and logged.
 * XIVLEGACY_STOCK_FIXES=0 leaves the game as it shipped (to rule the fixes out). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stock.h"
#include "stock_patches.h" /* STOCK_PATCHES: { va, length, bytes } */
#include "xiv_pickbox.h"

void stock_files_start(void);    /* stock_files.c */
void stock_features_start(void); /* stock_features.c */

/* ---- reading game memory safely ---------------------------------------------------------------- */

static uint32_t g_text_lo, g_text_hi, g_rdata_lo, g_rdata_hi;

/* A page's readability, cached for half a second: the texture guard runs for every sampler of every
 * draw, too often for a VirtualQuery each time. */
#define PAGES 4096u
static struct
{
    uint32_t page;
    uint32_t tick;
    uint8_t ok;
} g_pages[PAGES];

static int page_ok(uint32_t a)
{
    uint32_t page = a >> 12, now = GetTickCount();
    uint32_t i = (page * 2654435761u) >> 20 & (PAGES - 1);
    if (g_pages[i].page == page && now - g_pages[i].tick < 500)
        return g_pages[i].ok;
    MEMORY_BASIC_INFORMATION mi;
    int ok = VirtualQuery((void*)(uintptr_t)a, &mi, sizeof mi) && mi.State == MEM_COMMIT
             && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) && mi.Protect != 0;
    g_pages[i].page = page, g_pages[i].tick = now, g_pages[i].ok = (uint8_t)ok;
    return ok;
}

static int readable(uint32_t a) { return a >= 0x10000u && a < 0xFFFF0000u && page_ok(a) && page_ok(a + 3); }
int stock_readable(uint32_t a) { return readable(a); }
static uint32_t rd32(uint32_t a) { return *(volatile uint32_t*)(uintptr_t)a; }
static int in_text(uint32_t a) { return a >= g_text_lo && a < g_text_hi; }
static int in_rdata(uint32_t a) { return a >= g_rdata_lo && a < g_rdata_hi && g_rdata_hi - a >= 4; }
static int is_object(uint32_t a) { return readable(a) && in_rdata(rd32(a)) && in_text(rd32(rd32(a))); }

#define TD_CHARA 0x012B7810u /* .?AVCharaActor@Chara@Actor@Scene@Application@@ */
#define CHARA_EFFECT 0x12F0u

/* a CharaActor or a class derived from it, by the vtable's RTTI (CompleteObjectLocator at vtable-4) */
static int is_chara(uint32_t a)
{
    if (!is_object(a) || !in_rdata(rd32(a) - 4))
        return 0;
    uint32_t col = rd32(rd32(a) - 4);
    if (!in_rdata(col) || !in_rdata(col + 0x10))
        return 0;
    if (rd32(col + 0xC) == TD_CHARA)
        return 1;
    uint32_t chd = rd32(col + 0x10);
    if (!in_rdata(chd) || !in_rdata(chd + 0xC))
        return 0;
    uint32_t n = rd32(chd + 8), arr = rd32(chd + 0xC);
    for (uint32_t i = 0; i < n && i < 64 && in_rdata(arr + 4 * i); ++i)
    {
        uint32_t bcd = rd32(arr + 4 * i);
        if (in_rdata(bcd) && rd32(bcd) == TD_CHARA)
            return 1;
    }
    return 0;
}

static int sections(void)
{
    uint8_t* base = (uint8_t*)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
    {
        uint32_t lo = (uint32_t)(uintptr_t)base + s[i].VirtualAddress, hi = lo + s[i].Misc.VirtualSize;
        if (memcmp(s[i].Name, ".text", 6) == 0)
            g_text_lo = lo, g_text_hi = hi;
        else if (memcmp(s[i].Name, ".rdata", 7) == 0)
            g_rdata_lo = lo, g_rdata_hi = hi;
    }
    return g_text_hi && g_rdata_hi;
}

/* ---- detours ------------------------------------------------------------------------------------ */


static int write_code(uint32_t at, const void* bytes, size_t n)
{
    DWORD old;
    if (!VirtualProtect((void*)(uintptr_t)at, n, PAGE_EXECUTE_READWRITE, &old))
        return 0;
    memcpy((void*)(uintptr_t)at, bytes, n);
    VirtualProtect((void*)(uintptr_t)at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)(uintptr_t)at, n);
    return 1;
}

/* Hooks `at`: the n bytes there (whole, position-independent instructions, n >= 5, matching `expect`)
 * move into the stub after the guard's call; `back` (0: none, the moved bytes end in a ret) is where
 * the stub goes on. With `call_to`, the n bytes are instead one `call rel32` to it, made by the stub
 * BEFORE the guard (a guard on what the call returned). No other code may jump into at+1 .. at+n-1:
 * those bytes become int3s (tools: grep the exe's disassembly for branches into the range). */
int stock_detour_ex(const char* name, uint32_t at, const uint8_t* expect, size_t n, uint32_t back, Guard guard, uint32_t call_to)
{
    if (memcmp((void*)(uintptr_t)at, expect, n) != 0)
    {
        stock_say("[stock] %s: not the 1.23b code at %#x, left alone\n", name, at);
        return 0;
    }
    static uint8_t* pool;
    static size_t used;
    if (!pool && !(pool = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)))
        return 0;
    uint8_t* s = pool + used;
    size_t k = 0;
    int32_t rel;
    if (call_to)
    {
        s[k++] = 0xE8;                              /* call the original target */
        rel = (int32_t)(call_to - (uint32_t)(uintptr_t)(s + k + 4));
        memcpy(s + k, &rel, 4), k += 4;
    }
    s[k++] = 0x9C;                                  /* pushfd */
    s[k++] = 0x60;                                  /* pushad */
    s[k++] = 0x54;                                  /* push esp: the Regs */
    s[k++] = 0xE8;                                  /* call guard */
    rel = (int32_t)((uintptr_t)guard - (uintptr_t)(s + k + 4));
    memcpy(s + k, &rel, 4), k += 4;
    s[k++] = 0x83, s[k++] = 0xC4, s[k++] = 0x04;    /* add esp, 4 */
    s[k++] = 0x61;                                  /* popad */
    s[k++] = 0x9D;                                  /* popfd */
    if (!call_to)
        memcpy(s + k, expect, n), k += n;           /* what the jmp replaced */
    if (back)
    {
        s[k++] = 0xE9;                              /* jmp back */
        rel = (int32_t)(back - (uint32_t)(uintptr_t)(s + k + 4));
        memcpy(s + k, &rel, 4), k += 4;
    }
    used += (k + 15) & ~(size_t)15;
    uint8_t jmp[16];
    jmp[0] = 0xE9;
    rel = (int32_t)((uint32_t)(uintptr_t)s - (at + 5));
    memcpy(jmp + 1, &rel, 4);
    for (size_t i = 5; i < n; ++i)
        jmp[i] = 0xCC;
    if (!write_code(at, jmp, n))
        return 0;
    stock_say("[stock] %s on\n", name);
    return 1;
}

static int detour(const char* name, uint32_t at, const uint8_t* expect, size_t n, uint32_t back, Guard guard)
{
    return stock_detour_ex(name, at, expect, n, back, guard, 0);
}

/* ---- the guards (see xiv_crashlog.c for each crash) --------------------------------------------- */

/* After 0x610D30's call of the id map's find (0x610D50: call 0x7D2A50; our client hooks the test at
 * 0x610D55, but 0x610D3B jumps to 0x610D59, inside it): anything but a whole, live CharaActor is not
 * found (the camera once took a BgObjActor under the "no actor" id 0xC0000000 for one). */
static void guard_actor_lookup(Regs* r)
{
    static LONG logged;
    uint32_t a = r->eax;
    if (!a)
        return;
    if (is_chara(a) && readable(a + 0x1000) && readable(a + CHARA_EFFECT + 0x100))
        return;
    if (InterlockedIncrement(&logged) <= 32)
        stock_say("[actors] id lookup found %08x, which is not a live CharaActor: not found\n", a);
    r->eax = 0;
}

/* 0xC1D4A8, where 0xC1D460 has the texture to bind at esp+0x10: one that isn't a readable object
 * (memory given to something else, a LightEnv once) becomes 0, the default texture. */
static void guard_texture_bind(Regs* r)
{
    static LONG logged;
    uint32_t sp = game_esp(r) + 0x10;
    uint32_t t = rd32(sp);
    if (!t || (is_object(t) && readable(t + 0x34)))
        return;
    *(volatile uint32_t*)(uintptr_t)sp = 0;
    if (InterlockedIncrement(&logged) <= 32)
        stock_say("[textures] texture %08x (%s) of handle %08x, sampler %08x: the default texture instead\n", t,
                  !readable(t) ? "unmapped" : "not an object", r->ecx, r->esi);
}

/* 0x77A880, a fixed pool of four 512-byte blocks that writes to address 0 when a fifth is asked for:
 * give an empty pool one more zeroed block (at most 4096, 2 MB). */
static void guard_block_pool(Regs* r)
{
    static LONG grown;
    uint32_t p = r->ecx;
    if (!readable(p) || !readable(p + 0x80C) || !readable(p + 0x810))
        return;
    uint32_t head = rd32(p + 0x80C), end = rd32(p + 0x810);
    if (head != end || grown >= 4096)
        return;
    uint32_t* b = calloc(1, 0x200);
    if (!b)
        return;
    b[0] = end; /* as 0x77A8B0 frees one: the first word is the next free block */
    *(volatile uint32_t*)(uintptr_t)(p + 0x80C) = (uint32_t)(uintptr_t)b;
    LONG n = InterlockedIncrement(&grown);
    if (n <= 8 || !(n & (n - 1)))
        stock_say("[pools] block pool %08x had none of its 4 blocks left (taken at %08x): one more from the heap (%ld so far)\n", p,
                  rd32(game_esp(r)), (long)n);
}

/* 0x666B35, the first test of 0x666AF0 (an actor's screen box): a model without box data gets one
 * (xiv_pickbox.h). XIVLEGACY_PICKBOX=0 leaves it out. */
static void guard_pick_box(Regs* r)
{
    static LONG said;
    uint32_t c = r->ebx;
    if (readable(c) && readable(c + PICKBOX_MAX + 12) && xiv_pickbox_fill((unsigned char*)(uintptr_t)c) &&
        InterlockedIncrement(&said) <= 64)
        stock_say("[pickbox] actor %08x (chara %08x) has no box data (yet): a box at its feet\n", rd32(c + 0xDC), c);
}

/* ---- the game's language ---------------------------------------------------------------------------
 * With no Language value under HKLM\SOFTWARE\SquareEnix\FINAL FANTASY XIV, ffxivgame.exe (0x404F70) maps
 * GetUserDefaultLangID to its own languages: Japanese, the English variants, German, French and two
 * Chinese ones. Every other Windows language (Spanish, Portuguese, Italian, ...) comes out as 0, Japanese.
 * The game only imports GetUserDefaultLangID for that, so a language it has no text for reads as US
 * English here; one it has is left alone. */
typedef WORD(WINAPI* LangIdFn)(void);
static LangIdFn real_lang_id;

static int game_has(WORD id)
{
    switch (id & 0x3FF) /* the primary language */
    {
    case 0x04: /* Chinese */
    case 0x07: /* German */
    case 0x09: /* English */
    case 0x0C: /* French */
    case 0x11: /* Japanese */
        return 1;
    }
    return 0;
}

static WORD WINAPI my_lang_id(void)
{
    WORD id = real_lang_id ? real_lang_id() : 0x409;
    static LONG said;
    if (!game_has(id))
    {
        if (InterlockedIncrement(&said) == 1)
            stock_say("[lang] Windows language %04x has no text in the game (it would pick Japanese): English instead\n", id);
        return 0x409;
    }
    return id;
}

/* ---- applying them ------------------------------------------------------------------------------- */

void stock_fixes_apply(void)
{
    stock_hook_import("KERNEL32.dll", "GetUserDefaultLangID", (void*)my_lang_id, (void**)&real_lang_id);
    const char* off = getenv("XIVLEGACY_STOCK_FIXES");
    if (off && strcmp(off, "0") == 0)
    {
        stock_say("[stock] XIVLEGACY_STOCK_FIXES=0: the game as it shipped, none of our fixes\n");
        return;
    }
    if (!sections())
    {
        stock_say("[stock] no .text/.rdata in the game: fixes left out\n");
        return;
    }
    unsigned done = 0;
    for (size_t i = 0; i < sizeof STOCK_PATCHES / sizeof STOCK_PATCHES[0]; ++i)
    {
        const StockPatch* p = &STOCK_PATCHES[i];
        if (!in_text(p->va) || !in_text(p->va + p->len - 1))
        {
            stock_say("[stock] patch at %#x isn't in the game's code: left out\n", p->va);
            continue;
        }
        done += write_code(p->va, p->bytes, p->len);
    }
    stock_say("[stock] %u of %u instruction patches applied\n", done, (unsigned)(sizeof STOCK_PATCHES / sizeof STOCK_PATCHES[0]));

    /* call 0x7D2A50 (the id map's find) */
    static const uint8_t LOOKUP[] = { 0xE8, 0xFB, 0x1C, 0x1C, 0x00 };
    stock_detour_ex("actor id lookup check", 0x610D50, LOOKUP, sizeof LOOKUP, 0x610D55, guard_actor_lookup, 0x7D2A50);
    /* mov al, [esi + 0xa]; cmp al, 0x80 */
    static const uint8_t TEXTURE[] = { 0x8A, 0x46, 0x0A, 0x3C, 0x80 };
    detour("texture bind check", 0xC1D4A8, TEXTURE, sizeof TEXTURE, 0xC1D4AD, guard_texture_bind);
    /* mov eax, [ecx + 0x80c] */
    static const uint8_t POOL[] = { 0x8B, 0x81, 0x0C, 0x08, 0x00, 0x00 };
    detour("block pool growth", 0x77A880, POOL, sizeof POOL, 0x77A886, guard_block_pool);
    /* cmp dword ptr [ebx + 0x138], 0; and what follows: mov [esp + 0xb0], ebx; jl 0x66791E (the empty box) */
    static const uint8_t PICK[] = { 0x83, 0xBB, 0x38, 0x01, 0x00, 0x00, 0x00 };
    static const uint8_t PICK_NEXT[] = { 0x89, 0x9C, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x0F, 0x8C, 0xD5, 0x0D, 0x00, 0x00 };
    const char* pick = getenv("XIVLEGACY_PICKBOX");
    if (pick && strcmp(pick, "0") == 0)
        stock_say("[stock] screen boxes for models without box data: off (XIVLEGACY_PICKBOX=0)\n");
    else if (memcmp((void*)(uintptr_t)0x666B3C, PICK_NEXT, sizeof PICK_NEXT) != 0)
        stock_say("[stock] screen boxes for models without box data: not the 1.23b code at 0x666b3c, left alone\n");
    else
        detour("screen boxes for models without box data", 0x666B35, PICK, sizeof PICK, 0x666B3C, guard_pick_box);
    stock_files_start();
    stock_features_start();
}
