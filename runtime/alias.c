/* The alias area's page table (runtime/alias.h). Empty on a native build: the alias there is a
 * real 64 GiB reservation and host.c maps it, so nothing in this file is compiled. */
/* (The include is inside the guard: a native build sees an empty translation unit rather than a
 * header about a layout it does not have.) */
#if defined(__wasm__)
#include "alias.h"
#include <string.h>

uint16_t rt_alias_block[RT_ALIAS_BLOCKS];
uint32_t rt_alias_page[RT_ALIAS_MAX_BLOCKS * RT_ALIAS_PAGES_PER_BLOCK];

static uint32_t used[RT_ALIAS_BLOCKS];                        /* pages named in each block */
static uint16_t spare[RT_ALIAS_MAX_BLOCKS];                   /* free arena indices (LIFO) */
static uint32_t spare_count = RT_ALIAS_MAX_BLOCKS;

void rt_alias_reset(void) {
    memset(rt_alias_block, 0, sizeof rt_alias_block);
    memset(rt_alias_page, 0, sizeof rt_alias_page);
    memset(used, 0, sizeof used);
    for (uint32_t i = 0; i < RT_ALIAS_MAX_BLOCKS; i++) spare[i] = (uint16_t)i;
    spare_count = RT_ALIAS_MAX_BLOCKS;
}

int rt_alias_mapped(uint64_t at) {
    if (at < RT_ALIAS_GUEST || at - RT_ALIAS_GUEST >= RT_ALIAS_SIZE) return 0;
    uint64_t d = at - RT_ALIAS_GUEST;
    uint16_t b = rt_alias_block[(uint32_t)(d >> RT_ALIAS_BLOCK_BITS)];
    if (!b) return 0;
    return rt_alias_page[(uint32_t)(b - 1) * RT_ALIAS_PAGES_PER_BLOCK +
                         ((uint32_t)(d >> 12) & (RT_ALIAS_PAGES_PER_BLOCK - 1))] != 0;
}

void rt_alias_stats(uint32_t *blocks, uint64_t *pages) {
    uint32_t n = 0;
    uint64_t p = 0;
    for (uint32_t i = 0; i < RT_ALIAS_BLOCKS; i++) {
        if (used[i]) { n++; p += used[i]; }
    }
    if (blocks) *blocks = n;
    if (pages) *pages = p;
}

/* The block index for a page, or -1 when this map would need a block the arena has no room for.
 * Checked before anything is installed, so a refusal is not a partial map. */
static int block_for(uint64_t d) {
    uint32_t b = (uint32_t)(d >> RT_ALIAS_BLOCK_BITS);
    if (rt_alias_block[b]) return (int)b;
    return spare_count ? (int)b : -1;
}

int rt_alias_map(uint64_t at, uint64_t size, uintptr_t host) {
    if (!size || (size & (RT_ALIAS_PAGE - 1)) || (at & (RT_ALIAS_PAGE - 1)) || (host & (RT_ALIAS_PAGE - 1))) return 0;
    if (at < RT_ALIAS_GUEST || at - RT_ALIAS_GUEST > RT_ALIAS_SIZE - size) return 0;

    /* A range can span blocks: count the ones that would be new, and refuse before touching
     * anything if the arena cannot hold them. */
    uint32_t fresh = 0;
    for (uint64_t o = 0; o < size; o += 1ull << RT_ALIAS_BLOCK_BITS) {
        uint64_t d = at - RT_ALIAS_GUEST + o;
        if (!rt_alias_block[(uint32_t)(d >> RT_ALIAS_BLOCK_BITS)]) fresh++;
    }
    if (fresh > spare_count) return 0;

    for (uint64_t o = 0; o < size; o += RT_ALIAS_PAGE) {
        uint64_t d = at - RT_ALIAS_GUEST + o;
        uint32_t b = (uint32_t)(d >> RT_ALIAS_BLOCK_BITS), page = (uint32_t)(d >> 12) & (RT_ALIAS_PAGES_PER_BLOCK - 1);
        if (!rt_alias_block[b]) {
            if (block_for(d) < 0) return 0;   /* (unreachable: counted above; keeps the invariant local) */
            rt_alias_block[b] = (uint16_t)(spare[--spare_count] + 1);
            uint32_t *table = &rt_alias_page[(uint32_t)(rt_alias_block[b] - 1) * RT_ALIAS_PAGES_PER_BLOCK];
            memset(table, 0, RT_ALIAS_PAGES_PER_BLOCK * sizeof *table);
        }
        uint32_t *entry = &rt_alias_page[(uint32_t)(rt_alias_block[b] - 1) * RT_ALIAS_PAGES_PER_BLOCK + page];
        if (!*entry) used[b]++;
        *entry = (uint32_t)(host + o);
    }
    return 1;
}

int rt_alias_unmap(uint64_t at, uint64_t size) {
    if (!size || (size & (RT_ALIAS_PAGE - 1)) || (at & (RT_ALIAS_PAGE - 1))) return 0;
    if (at < RT_ALIAS_GUEST || at - RT_ALIAS_GUEST > RT_ALIAS_SIZE - size) return 0;
    int all = 1;
    for (uint64_t o = 0; o < size; o += RT_ALIAS_PAGE) {
        uint64_t d = at - RT_ALIAS_GUEST + o;
        uint32_t b = (uint32_t)(d >> RT_ALIAS_BLOCK_BITS), page = (uint32_t)(d >> 12) & (RT_ALIAS_PAGES_PER_BLOCK - 1);
        uint16_t block = rt_alias_block[b];
        if (!block) { all = 0; continue; }
        uint32_t *entry = &rt_alias_page[(uint32_t)(block - 1) * RT_ALIAS_PAGES_PER_BLOCK + page];
        if (!*entry) { all = 0; continue; }
        *entry = 0;
        if (--used[b] == 0) { rt_alias_block[b] = 0; spare[spare_count++] = (uint16_t)(block - 1); }
    }
    return all;
}
#endif
