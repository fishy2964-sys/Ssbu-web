/* The guest's address space, relocated into the low 4 GiB for wasm32.
 *
 * (docs/WEB_PORT_PLAN.md §3.2, §4 A, §10, §11.) A guest address stays the console's address -
 * modules at 0x7100000000, the alias at 0x6000000000, and so on - because the recompiled code and
 * the game's own pointers carry those numbers everywhere. wasm32 has 32-bit pointers, so
 * `(void *)(uintptr_t)0x7100000000` is address 0: what a naive port does, silently, and what the
 * Phase 1 probe measured. Instead of truncating, RT_HOST() translates: each guest region has a
 * window in one linear memory, and an address outside every window traps rather than landing
 * somewhere plausible.
 *
 * The alias is the exception, and it is why this file is small: 64 GiB cannot be a window, so its
 * addresses resolve through a page table instead (runtime/alias.h). That also freed the 992 MiB
 * the alias used to take here, which went to the modules - the one budget that had to grow, since
 * every NRO has a fixed address in the 8 GiB the guest reserves for them.
 *
 * The guest constants mirror runtime/host.h and runtime/kernel.c. They cannot be included here
 * (host.h includes <windows.h>); tests/test_web_port.py reads those files and fails if the two
 * ever disagree.
 *
 *   region         guest base      guest size   wasm offset   wasm size
 *   modules        0x7100000000      8 GiB*      0x10000000   1280 MiB
 *   heap           0x7400000000        8 GiB     0x60000000   1024 MiB
 *   stacks         0x7700000000        2 GiB     0xA0000000    768 MiB
 *   thread-local   0x7780000000       16 MiB     0xD0000000     16 MiB
 *   alias          0x6000000000       64 GiB     - (page table, runtime/alias.h)
 *
 * [0, 0x10000000) belongs to Emscripten (its static data and the alias tables, then its heap), and
 * the 32 MiB above the windows (0xDE000000..0xE0000000) is its stack, which sits at the top of the
 * memory. The module is built with -sINITIAL_MEMORY=3584MB and no growth, so that memory never
 * grows into a window (web/build.sh).
 *
 * The host's share grew from 128 MiB to 256 MiB for M2 (§13): Emscripten allocates every pthread's
 * stack from its heap, so a pool of eight 8 MiB threads needs 64 MiB of it before the program has
 * allocated anything.
 *
 * The sizes are budgets, not measurements: the guest's 8 GiB heap does not fit either. Until the
 * heap is sized from what the game asks svcSetHeapSize for, a guest access past a window traps,
 * which is the guard doing its job - the check in web/src/recomp_check.c proves it does.
 *
 * (*) The module reservation runs from 0x7100000000 to NATIVE_BASE, 0x7300000000 - 8 GiB, because
 * every NRO (fighters included) has a fixed address in it from the dump's module table. A window
 * cannot be that large here, so 1536 MiB is the budget: the base game's modules are tens of MB,
 * but fighter NROs land at addresses only the dump can say. Phase 3 must confirm the window covers
 * every NRO's [base, base + image_size): a module outside it traps with its address rather than
 * being truncated. Growing it further means taking from the heap's 1024 MiB.
 */
#pragma once
#include <stdint.h>

#include "alias.h"

#define RT_WEB_MEMORY_BYTES 0xE0000000ull   /* 3584 MiB: what build.sh gives the module */
#define RT_WEB_HOST_LIMIT   0x10000000ull   /* Emscripten's own: static data, then its heap (256 MiB) */
#define RT_WEB_HOST_TOP     0x02000000ull   /* and its stack, at the top of the memory */

#define RT_WEB_MODULES_GUEST 0x7100000000ull
#define RT_WEB_MODULES_OFF   0x10000000ull
#define RT_WEB_MODULES_SIZE  0x50000000ull   /* 1280 MiB of the guest's 8 GiB reservation (see (*)) */

#define RT_WEB_HEAP_GUEST   0x7400000000ull
#define RT_WEB_HEAP_OFF     0x60000000ull
#define RT_WEB_HEAP_SIZE    0x40000000ull    /* 1 GiB, of the guest's 8 GiB */

#define RT_WEB_STACK_GUEST  0x7700000000ull
#define RT_WEB_STACK_OFF    0xA0000000ull
#define RT_WEB_STACK_SIZE   0x30000000ull    /* 768 MiB, of the guest's 2 GiB */

#define RT_WEB_TLS_GUEST    0x7780000000ull
#define RT_WEB_TLS_OFF      0xD0000000ull
#define RT_WEB_TLS_SIZE     0x01000000ull    /* 16 MiB, the guest's whole thread-local area */

/* The end of the last window: what is above it is Emscripten's stack, and what is below the first
 * is Emscripten's heap. */
#define RT_WEB_WINDOW_END   (RT_WEB_TLS_OFF + RT_WEB_TLS_SIZE)

/* The fault an address outside every window raises. The embedder defines it: the port calls
 * rt_trap (recomp.h), and a check can longjmp back to keep going. (alias.h declares it too.) */
_Noreturn void rt_wasm_fault(u64 a);

/* Guest address -> wasm offset. Four windows, hottest first: lifted code touches modules and the
 * heap far more than anything else. Each test is a subtract and an unsigned compare; an alias
 * address is the table lookup in alias.h, and the trap is out of line. */
static inline uintptr_t rt_wasm_translate(u64 a) {
    u64 d;
    if ((d = a - RT_WEB_MODULES_GUEST) < RT_WEB_MODULES_SIZE) return (uintptr_t)(RT_WEB_MODULES_OFF + d);
    if ((d = a - RT_WEB_HEAP_GUEST) < RT_WEB_HEAP_SIZE) return (uintptr_t)(RT_WEB_HEAP_OFF + d);
    if ((d = a - RT_WEB_STACK_GUEST) < RT_WEB_STACK_SIZE) return (uintptr_t)(RT_WEB_STACK_OFF + d);
    if ((d = a - RT_WEB_TLS_GUEST) < RT_WEB_TLS_SIZE) return (uintptr_t)(RT_WEB_TLS_OFF + d);
    if (a - RT_ALIAS_GUEST < RT_ALIAS_SIZE) return rt_alias_translate(a);
    rt_wasm_fault(a);
}

/* Whether a guest address is addressable, without trapping: for checks and diagnostics. */
static inline int rt_wasm_in_window(u64 a) {
    u64 d;
    if ((d = a - RT_WEB_MODULES_GUEST) < RT_WEB_MODULES_SIZE) return 1;
    if ((d = a - RT_WEB_HEAP_GUEST) < RT_WEB_HEAP_SIZE) return 1;
    if ((d = a - RT_WEB_STACK_GUEST) < RT_WEB_STACK_SIZE) return 1;
    if ((d = a - RT_WEB_TLS_GUEST) < RT_WEB_TLS_SIZE) return 1;
    if (a - RT_ALIAS_GUEST < RT_ALIAS_SIZE) return rt_alias_mapped(a);
    return 0;
}

/* wasm offset -> guest address, for the host handing a pointer back (host.h's H2G). An alias page
 * has two guest names and the host offset does not say which was meant, so this answers with the
 * window it lies in - the heap - which is the same bytes under a name that is always valid. */
static inline u64 rt_wasm_untranslate(uintptr_t off) {
    u64 o = (u64)off, d;
    if ((d = o - RT_WEB_MODULES_OFF) < RT_WEB_MODULES_SIZE) return RT_WEB_MODULES_GUEST + d;
    if ((d = o - RT_WEB_HEAP_OFF) < RT_WEB_HEAP_SIZE) return RT_WEB_HEAP_GUEST + d;
    if ((d = o - RT_WEB_STACK_OFF) < RT_WEB_STACK_SIZE) return RT_WEB_STACK_GUEST + d;
    if ((d = o - RT_WEB_TLS_OFF) < RT_WEB_TLS_SIZE) return RT_WEB_TLS_GUEST + d;
    rt_wasm_fault(o);
}

#if defined(__wasm32__)
/* The windows are laid out back to back from Emscripten's limit to the memory's top, and the
 * whole thing fits in wasm32's 4 GiB with the host's share at both ends. These are the properties
 * the translation above depends on: break one and the build stops, rather than a guest address
 * mapping somewhere wrong. */
_Static_assert(RT_WEB_MODULES_OFF >= RT_WEB_HOST_LIMIT, "the first window must be above Emscripten's heap");
_Static_assert(RT_WEB_MODULES_OFF + RT_WEB_MODULES_SIZE == RT_WEB_HEAP_OFF, "windows must not overlap");
_Static_assert(RT_WEB_HEAP_OFF + RT_WEB_HEAP_SIZE == RT_WEB_STACK_OFF, "windows must not overlap");
_Static_assert(RT_WEB_STACK_OFF + RT_WEB_STACK_SIZE == RT_WEB_TLS_OFF, "windows must not overlap");
_Static_assert(RT_WEB_WINDOW_END <= RT_WEB_MEMORY_BYTES - RT_WEB_HOST_TOP, "the windows must leave Emscripten its stack");
_Static_assert(RT_WEB_MEMORY_BYTES <= 0x100000000ull, "wasm32 memory cannot exceed 4 GiB");
#endif
