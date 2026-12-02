/* The alias area, as a page table instead of 64 GiB of address space (docs/WEB_PORT_PLAN.md §4 A).
 *
 * On the console the game reserves 62 GiB of alias address space (`0x6000000000` upward) and maps
 * physical pages into it: `svcMapMemory(src, dst, size)` gives one range of bytes a second name,
 * which is how the GPU sees heap memory. The native build gets away with it because a 64 GiB
 * reservation costs nothing on a 64-bit host with lazy commit. wasm32 cannot reserve it at all.
 *
 * So the alias keeps its addresses and loses its address space: a guest address in the alias is
 * still `0x6000000000 + offset`, and every access resolves through a page table to the *host offset
 * of the page it aliases* - the same bytes as its heap address, which is the whole point (a write
 * through either name is one write). Unmapped pages trap.
 *
 * The table is sparse, in blocks of 16 MiB (`RT_ALIAS_BLOCK_BITS`), because the game scatters
 * buffers across its 62 GiB and a dense 4 KiB table would be 64 MiB. A block's page table is
 * 4096 u32s (16 KiB) and is allocated the first time a page in it is mapped, from a fixed arena:
 * `RT_ALIAS_MAX_BLOCKS` blocks cover 8 GiB of live alias span in 8 MiB of tables. A game that maps
 * more than that fails loudly at the map, not by corrupting another buffer - raising the cap is
 * one number.
 *
 * An entry of 0 means "not mapped": host offset 0 is Emscripten's own first page, so it can never
 * be a valid guest page.
 */
#pragma once
#include <stdint.h>

#define RT_ALIAS_GUEST      0x6000000000ull   /* runtime/host.h's ALIAS_BASE; tests hold them equal */
#define RT_ALIAS_SIZE       0x1000000000ull   /* 64 GiB, of which the game reserves 62 */
#define RT_ALIAS_PAGE       0x1000ull         /* svcMapMemory's granularity, as kernel.c checks it */
#define RT_ALIAS_BLOCK_BITS 24u               /* a table block covers 16 MiB */
#define RT_ALIAS_BLOCKS     (uint32_t)(RT_ALIAS_SIZE >> RT_ALIAS_BLOCK_BITS)               /* 4096 */
#define RT_ALIAS_PAGES_PER_BLOCK (1u << (RT_ALIAS_BLOCK_BITS - 12))                        /* 4096 */
#define RT_ALIAS_MAX_BLOCKS 512u              /* 8 GiB of live alias span, 8 MiB of tables */

/* block -> its page table's arena index + 1, or 0; a page's entry is its host offset, or 0 */
extern uint16_t rt_alias_block[RT_ALIAS_BLOCKS];
extern uint32_t rt_alias_page[RT_ALIAS_MAX_BLOCKS * RT_ALIAS_PAGES_PER_BLOCK];

/* The fault an access to an unmapped alias page raises: the embedder defines it, as for any
 * address outside the wasm windows (runtime/web_layout.h). */
_Noreturn void rt_wasm_fault(uint64_t a);

/* Give [at, at+size) in the alias the bytes at `host` (a wasm offset, page aligned). Both ranges
 * must be page multiples and the source is what the game already has mapped: this adds a name,
 * it does not copy. Returns 0 for a misaligned or out-of-range request, or when the block arena
 * is full - and installs nothing in that case, so a refused map never leaves a half-mapped range. */
int rt_alias_map(uint64_t at, uint64_t size, uintptr_t host);

/* Take the names away. Returns 0 if some page in the range was not mapped, after unmapping the
 * ones that were (the kernel's UnmapMemory has the same looseness: it is not a transaction). */
int rt_alias_unmap(uint64_t at, uint64_t size);

/* Whether the 4 KiB page holding `at` has a name. 0 for an address outside the alias. */
int rt_alias_mapped(uint64_t at);

void rt_alias_reset(void);                                  /* (boot: every page unmapped) */
void rt_alias_stats(uint32_t *blocks, uint64_t *pages);      /* (blocks in use, pages named) */

/* A guest alias address -> the host offset of that byte. Two loads and an add on the hot path;
 * an unmapped page traps with the guest address, which is what a null alias buffer should do. */
static inline uintptr_t rt_alias_translate(uint64_t a) {
    uint64_t d = a - RT_ALIAS_GUEST;
    uint16_t b = rt_alias_block[(uint32_t)(d >> RT_ALIAS_BLOCK_BITS)];
    if (!b) rt_wasm_fault(a);
    uint32_t p = rt_alias_page[(uint32_t)(b - 1) * RT_ALIAS_PAGES_PER_BLOCK +
                               ((uint32_t)(d >> 12) & (RT_ALIAS_PAGES_PER_BLOCK - 1))];
    if (!p) rt_wasm_fault(a);
    return (uintptr_t)p + (uintptr_t)(d & (RT_ALIAS_PAGE - 1));
}

#if defined(__wasm32__)
_Static_assert(RT_ALIAS_GUEST + RT_ALIAS_SIZE <= 0x1000000000000ull, "the alias must stay below 2^48");
_Static_assert((RT_ALIAS_SIZE >> RT_ALIAS_BLOCK_BITS) == RT_ALIAS_BLOCKS, "the block count must cover the alias");
_Static_assert(RT_ALIAS_MAX_BLOCKS * RT_ALIAS_PAGES_PER_BLOCK <= 0x400000u, "the arena must stay proportionate");
#endif
