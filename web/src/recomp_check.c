/* The recompilation contract, checked inside WebAssembly.
 *
 * This is tests/test_recomp_helpers.py's check program made runnable in a wasm32 engine with no
 * game data and no host toolchain: the same helper definitions, the same independent oracles
 * (Arm's frsqrte loop, the CRC-32 / CRC-32C check values, the NaN tables), plus the 128-bit
 * memory helpers and the address model the port turns on. `web/build.sh --run` builds it with
 * emcc and runs it under Node; web/index.html runs the same module in a browser.
 *
 * Four things it is here to prove, in the order the plan cares about them (§3.2, §3.4, §4, §10):
 *   1. the contract compiles and runs a wasm32 engine at all (M0);
 *   2. its float, CRC, 128-bit and vector semantics are bit-exact there, not merely close;
 *   3. the guest's own addresses translate into windows in the one linear memory, and the
 *      translation is an exact inverse - no truncation anywhere (M1, runtime/web_layout.h);
 *   4. an address outside every window traps instead of landing at a plausible offset (M1).
 *
 * Exit status 0 when every check holds, 1 when one does not (the lines say which).
 */
#define RT_EXACT_NAN 1
#include "recomp.h"

#include <setjmp.h>
#include <stdio.h>

static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); bad++; } } while (0)

/* ---- the guard ------------------------------------------------------------------------- */
/* runtime/web_layout.h traps an address outside every window by calling rt_wasm_fault, which the
 * embedder defines. The port makes it rt_trap, the same place a bad guest access ends up today;
 * this check longjmps back so it can prove the guard fires and then keep running. */
static jmp_buf fault_jb;
static u64 last_fault;
_Noreturn void rt_wasm_fault(u64 a) { last_fault = a; longjmp(fault_jb, 1); }

/* The address the guard reported for an access to `a`, or 0 if it did not fire. */
static u64 access(u64 a) {
    last_fault = 0;
    if (!setjmp(fault_jb)) {
        volatile u64 *p = (volatile u64 *)RT_HOST(a);   /* (translated by recomp.h's RT_HOST) */
        (void)*p;
        return 0;
    }
    return last_fault;
}

/* ---- the contract and the address model ------------------------------------------------ */
/* Guest addresses are host addresses plus RT_MEMBASE. On Windows and Linux builds RT_MEMBASE is
 * 0 and the guest lives at its own (48-bit-ish) addresses; wasm32 has 32-bit pointers, so on it
 * RT_HOST translates into the windows runtime/web_layout.h lays out (docs/WEB_PORT_PLAN.md §3.2,
 * §4 A, §10) and traps outside them. This section says which of those worlds it is in, and the
 * two below prove the translation. */
static void contract(void) {
    u64 module = RT_WEB_MODULES_GUEST;
    printf("[wasm] sizeof(Cpu)=%d sizeof(void*)=%d RT_MEMBASE=0x%llx\n",
           (int)sizeof(Cpu), (int)sizeof(void *), (unsigned long long)RT_MEMBASE);
    /* (plan §9: the lifted code addresses registers by offset, so a silent change in this struct
     * is a silent change in every recompiled function. wasm32 matching x86-64 is padding luck;
     * the check is what turns that into a failure.) */
    CHECK(sizeof(Cpu) == 800 && sizeof(void *) == 4);
    printf("[wasm] guest 0x%llx -> host 0x%llx\n", (unsigned long long)module,
           (unsigned long long)(uintptr_t)RT_HOST(module));
    /* The alias is deliberately not a window: 64 GiB cannot be one, so its addresses are looked up
     * in a page table instead (alias() below, and §4 A of the plan). */
    printf("[wasm] guest 0x%llx -> alias page table, %llu blocks of %u MiB, %d page(s) named before the game maps anything\n",
           (unsigned long long)RT_ALIAS_GUEST, (unsigned long long)RT_ALIAS_BLOCKS,
           (unsigned)((1u << RT_ALIAS_BLOCK_BITS) >> 20), rt_alias_mapped(RT_ALIAS_GUEST));
#if defined(__wasm32__)
    /* M1's numbers: the module's own base is a real wasm offset - not the 0x7100000000-and-
     * 0x6000000000 both truncating to 0 that the Phase 1 probe saw. */
    CHECK((uintptr_t)RT_HOST(module) == RT_WEB_MODULES_OFF);
    CHECK(!rt_alias_mapped(RT_ALIAS_GUEST));
    printf("[wasm] wasm32: 4 windows below 4 GiB, the alias as a page table (M1 + §4 A; no truncation)\n");
#endif
}

/* Each window, end to end: first byte, last byte, the exact inverse, and that one address past
 * the end is refused rather than rounded into the next window or into itself. */
static void window(const char *name, u64 guest, u64 size, u64 off) {
    u64 end = guest + size, last = end - 1;
    printf("[wasm] %-9s guest %010llx..%010llx -> wasm %08llx..%08llx (%llu MiB)\n", name,
           (unsigned long long)guest, (unsigned long long)last, (unsigned long long)off,
           (unsigned long long)(off + size - 1), (unsigned long long)(size >> 20));
    CHECK((uintptr_t)RT_HOST(guest) == off);
    CHECK((uintptr_t)RT_HOST(last) == off + size - 1);
    CHECK(rt_wasm_untranslate(off) == guest);
    CHECK(rt_wasm_untranslate(off + size - 1) == last);
    CHECK(rt_wasm_in_window(guest) && rt_wasm_in_window(last) && !rt_wasm_in_window(end));
    CHECK(access(end) == end);   /* (one past the end: the guard, not a wrapped offset) */
}

/* The layout as arithmetic, then as memory: every window is really mapped, because the module is
 * built with -sINITIAL_MEMORY=3584MB (web/build.sh), so a translated address can be dereferenced
 * and holds what was written. The last check is the one that matters for M1's premise - the
 * guest's own bases are not host addresses, and nothing silently truncates. */
static void layout(void) {
    extern unsigned char __heap_base;   /* (Emscripten's: where its heap starts) */
    window("modules", RT_WEB_MODULES_GUEST, RT_WEB_MODULES_SIZE, RT_WEB_MODULES_OFF);
    window("heap", RT_WEB_HEAP_GUEST, RT_WEB_HEAP_SIZE, RT_WEB_HEAP_OFF);
    window("stacks", RT_WEB_STACK_GUEST, RT_WEB_STACK_SIZE, RT_WEB_STACK_OFF);
    window("threadlocal", RT_WEB_TLS_GUEST, RT_WEB_TLS_SIZE, RT_WEB_TLS_OFF);

    u64 end = RT_WEB_WINDOW_END;
    printf("[wasm] window: %llu MiB of %llu MiB, host %llu MiB below and %llu MiB above\n",
           (unsigned long long)((end - RT_WEB_MODULES_OFF) >> 20), (unsigned long long)(RT_WEB_MEMORY_BYTES >> 20),
           (unsigned long long)(RT_WEB_MODULES_OFF >> 20), (unsigned long long)(RT_WEB_HOST_TOP >> 20));
    CHECK(end <= RT_WEB_MEMORY_BYTES - RT_WEB_HOST_TOP);
    CHECK((uintptr_t)&__heap_base < RT_WEB_MODULES_OFF);   /* (Emscripten's heap has not reached us) */

    /* The alias is the fifth guest region and the one without a window: 64 GiB of it, resolved by
     * a page table (alias()). */
    u32 blocks = 0;
    u64 pages = 0;
    rt_alias_stats(&blocks, &pages);
    printf("[wasm] alias: %llu MiB of guest span in a page table of %llu blocks of %u MiB, %u block(s) in use\n",
           (unsigned long long)(RT_ALIAS_SIZE >> 20), (unsigned long long)RT_ALIAS_BLOCKS,
           (unsigned)((1u << RT_ALIAS_BLOCK_BITS) >> 20), blocks);
    CHECK(pages == 0);

    /* A translated address is memory, in every window: write through it and read it back. */
    static const u64 probe[] = {RT_WEB_MODULES_GUEST, RT_WEB_HEAP_GUEST, RT_WEB_STACK_GUEST,
                                RT_WEB_TLS_GUEST};
    for (unsigned i = 0; i < sizeof probe / sizeof *probe; i++) {
        u64 a = probe[i] + 0x500;   /* (inside the first page, clear of any header) */
        st64(a, 0xA5A5000000000000ull | i);
        CHECK(ld64(a) == (0xA5A5000000000000ull | i));
        st64(a, 0);
    }
    printf("[wasm] layout: 4 windows mapped and writable, one past each end traps\n");
}

/* Addresses outside every window: the ones the engine would otherwise hit by accident. */
static void guard(void) {
    static const struct { u64 a; const char *what; } out[] = {
        {0, "the null page"},
        {RT_WEB_MODULES_GUEST - 0x1000, "below the modules window"},
        {RT_WEB_MODULES_GUEST + RT_WEB_MODULES_SIZE, "the module reservation's end (NATIVE_BASE)"},
        {0x7790000000ull, "between the thread-local area and the alias"},
        {RT_ALIAS_GUEST, "an alias page the game has not mapped"},
        {~0ull, "all ones"},
    };
    int trapped = 0;
    for (unsigned i = 0; i < sizeof out / sizeof *out; i++) {
        u64 got = access(out[i].a);
        if (got == out[i].a) trapped++;
        else printf("[wasm] guard: %s (%#llx) gave %#llx, not a trap\n", out[i].what,
                    (unsigned long long)out[i].a, (unsigned long long)got);
    }
    printf("[wasm] guard: %d of %d out-of-window addresses trapped\n", trapped, (int)(sizeof out / sizeof *out));
    CHECK(trapped == (int)(sizeof out / sizeof *out));
    CHECK(access(RT_WEB_MODULES_GUEST + 0x2000) == 0);   /* (and an inside address does not) */
}

/* ---- integer helpers ------------------------------------------------------------------- */
/* rt_rsqrt_est as it was: the manual's loop, which the helper replaced for speed. 4096 inputs
 * cover every distinct table index (frsqrte gives 128 .. 511). */
static u32 rsqrt_est_loop(u32 a) {
    a = a < 256 ? a * 2 + 1 : ((a & ~1u) + 1) * 2;
    u32 b = 512;
    while ((u64)a * (b + 1) * (b + 1) < (1ull << 28)) b++;
    return (b + 1) / 2;
}

static u64 next(u64 *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }   /* xorshift64 */

static void integers(void) {
    int mismatches = 0;
    for (u32 a = 0; a < 4096; a++)
        if (rt_rsqrt_est(a) != rsqrt_est_loop(a)) mismatches++;
    printf("[wasm] rsqrt: 4096 inputs, %d mismatches\n", mismatches);
    CHECK(mismatches == 0);

    /* (AArch64's own results, recomputed here rather than taken from a host run) */
    CHECK(clz64(0) == 64 && clz64(1) == 63 && clz64(0x8000000000000000ull) == 0);
    CHECK(cls32(0) == 31 && cls32(0xFFFFFFFFu) == 31 && cls32(1) == 30);
    CHECK(ror32(0x12345678u, 8) == 0x78123456u && ror32(0x12345678u, 0) == 0x12345678u);
    CHECK(rev32_64(0x1122334455667788ull) == 0x4433221188776655ull);
    /* umulh: (2^63 + 1)^2 >> 64 */
    CHECK(umulh64(0x8000000000000001ull, 0x8000000000000001ull) == 0x4000000000000001ull);
    CHECK(smulh64(~0ull, ~0ull) == 0 && smulh64(~0ull, 1) == ~0ull);
    u64 st = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 100000; i++) {
        u64 a = next(&st), b = next(&st);
        /* the definition of the high half, from the full 128-bit product */
        CHECK(umulh64(a, b) == (u64)((u128)a * b >> 64));
        CHECK(smulh64(a, b) == (u64)(((__int128)(i64)a * (i64)b) >> 64));
    }
}

/* ---- 128-bit accesses (ldxp / stxp / casp) --------------------------------------------- */
/* recomp.h's 16-byte helpers are __atomic_* on unsigned __int128. On wasm32 that is not lock-free
 * (clang warns -Watomic-alignment and lowers to libatomic), which is exactly why they are run
 * here: if the 16-byte atomics were going to break anywhere, it would be in this engine. */
static void wide_memory(void) {
    /* A guest address in the modules window: RT_HOST translates it, and the memory behind it is
     * really there (layout() proved that), so these are the accesses the lifted code will make. */
    u64 a = RT_WEB_MODULES_GUEST + 0x1000;   /* (16-byte aligned) */

    st64(a, 0x1122334455667788ull);
    CHECK(ld64(a) == 0x1122334455667788ull);
    sta64(a, 0x99AABBCCDDEEFF00ull);
    CHECK(lda64(a) == 0x99AABBCCDDEEFF00ull);
    CHECK(cas64(a, 0x99AABBCCDDEEFF00ull, 0x0123456789ABCDEFull) == 1);
    CHECK(cas64(a, 0x99AABBCCDDEEFF00ull, 0) == 0);

    u128 v = ((u128)0xDEADBEEFCAFEBABEull << 64) | 0x0123456789ABCDEFull;
    __atomic_store_n((u128 *)RT_HOST(a), v, __ATOMIC_SEQ_CST);
    u128 back = ld128(a);
    CHECK((u64)back == 0x0123456789ABCDEFull);
    CHECK((u64)(back >> 64) == 0xDEADBEEFCAFEBABEull);

    /* casp: a 16-byte CAS against both halves, then a load-acquire of the pair */
    u128 want = ((u128)0x1111111111111111ull << 64) | 0x2222222222222222ull;
    CHECK(cas128(a, 0x0123456789ABCDEFull, 0xDEADBEEFCAFEBABEull,
                 (u64)want, (u64)(want >> 64)) == 1);
    u128 seen = lda128(a);
    CHECK((u64)seen == 0x2222222222222222ull && (u64)(seen >> 64) == 0x1111111111111111ull);
    CHECK(cas128(a, 0, 0, 0, 0) == 0);   /* (a failed swap leaves the pair alone) */
    printf("[wasm] 128-bit: ld/st/cas/lda/cas128 ok\n");
}

/* ---- CRC-32 and CRC-32C ---------------------------------------------------------------- */
/* The check values for "123456789" from every entry point (byte, half, word and doubleword
 * forms all continue the same running CRC), then 200000 random operands against the bitwise
 * definition - which is the definition, not a second implementation of the table. */
static void crc(void) {
    const char *s = "123456789";
    u32 b = ~0u, cb = ~0u, bits = ~0u, cbits = ~0u, h = ~0u, ch = ~0u, w = ~0u, cw = ~0u, x = ~0u, cx = ~0u;
    u64 lo = 0;
    for (int i = 0; i < 8; i++) lo |= (u64)(u8)s[i] << (8 * i);
    for (int i = 0; i < 9; i++) {
        b = rt_crc32b(b, (u8)s[i]); cb = rt_crc32cb(cb, (u8)s[i]);
        bits = rt_crc32_bits(bits, (u8)s[i], 8, RT_CRC32_POLY);
        cbits = rt_crc32_bits(cbits, (u8)s[i], 8, RT_CRC32C_POLY);
    }
    for (int i = 0; i < 4; i++) { h = rt_crc32h(h, (u16)(lo >> (16 * i))); ch = rt_crc32ch(ch, (u16)(lo >> (16 * i))); }
    for (int i = 0; i < 2; i++) { w = rt_crc32w(w, (u32)(lo >> (32 * i))); cw = rt_crc32cw(cw, (u32)(lo >> (32 * i))); }
    x = rt_crc32x(x, lo); cx = rt_crc32cx(cx, lo);
    h = rt_crc32b(h, '9'); ch = rt_crc32cb(ch, '9');
    w = rt_crc32b(w, '9'); cw = rt_crc32cb(cw, '9');
    x = rt_crc32b(x, '9'); cx = rt_crc32cb(cx, '9');
    CHECK(~b == 0xCBF43926u && ~bits == 0xCBF43926u && ~h == 0xCBF43926u && ~w == 0xCBF43926u && ~x == 0xCBF43926u);
    CHECK(~cb == 0xE3069283u && ~cbits == 0xE3069283u && ~ch == 0xE3069283u && ~cw == 0xE3069283u && ~cx == 0xE3069283u);

    int bad_before = bad;
    u64 st = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 200000; i++) {
        u32 acc = (u32)next(&st);
        u64 v = next(&st);
        if (i < 64) { acc = i & 1 ? ~0u : 0; v = i & 2 ? ~0ull : i & 4 ? 1ull << (i >> 3) : 0; }
        CHECK(rt_crc32b(acc, (u8)v) == rt_crc32_bits(acc, (u8)v, 8, RT_CRC32_POLY));
        CHECK(rt_crc32h(acc, (u16)v) == rt_crc32_bits(acc, (u16)v, 16, RT_CRC32_POLY));
        CHECK(rt_crc32w(acc, (u32)v) == rt_crc32_bits(acc, (u32)v, 32, RT_CRC32_POLY));
        CHECK(rt_crc32x(acc, v) == rt_crc32_bits(acc, v, 64, RT_CRC32_POLY));
        CHECK(rt_crc32cb(acc, (u8)v) == rt_crc32_bits(acc, (u8)v, 8, RT_CRC32C_POLY));
        CHECK(rt_crc32ch(acc, (u16)v) == rt_crc32_bits(acc, (u16)v, 16, RT_CRC32C_POLY));
        CHECK(rt_crc32cw(acc, (u32)v) == rt_crc32_bits(acc, (u32)v, 32, RT_CRC32C_POLY));
        CHECK(rt_crc32cx(acc, v) == rt_crc32_bits(acc, v, 64, RT_CRC32C_POLY));
        if (bad - bad_before > 20) break;
    }
#if defined(__ARM_FEATURE_CRC32)
    printf("[wasm] crc32: arm; crc32c: arm\n");
#elif defined(__SSE4_2__)
    printf("[wasm] crc32: tables; crc32c: sse4.2\n");
#else
    CHECK(rt_crc32_tables() != 0);
    printf("[wasm] crc32: tables; crc32c: bitwise\n");
#endif
}

/* ---- float to integer, saturating as AArch64 does -------------------------------------- */
static void conversions(void) {
    CHECK(f2i32(0.0 / 0.0) == 0);
    CHECK(f2i32(1e30) == INT32_MAX && f2i32(-1e30) == INT32_MIN);
    CHECK(f2i32(-2147483649.0) == INT32_MIN && f2i32(2147483647.0) == 2147483647);
    CHECK(f2u64(0.0 / 0.0) == 0 && f2u64(1e30) == UINT64_MAX && f2u64(-1.5) == 0);
    CHECK(f2i64(1e30) == INT64_MAX && f2i64(-1e30) == INT64_MIN);
    printf("[wasm] float->int: saturating conversions ok\n");
}

/* ---- NaN results ----------------------------------------------------------------------- */
/* The tables are tests/test_recomp_helpers.py's: Arm's NaN rules for the forms the lifter emits
 * (a quiet NaN operand comes out, the first signalling one quieted, the default NaN +0x7FC00000
 * for an invalid operation on numbers), where x86 and C leave the compiler free to differ. The
 * engine's own arithmetic is only the fast path here - fnan* replaces a NaN result from the
 * operands, so these hold whatever the engine's NaN propagation does. */
enum { F_ADD, F_SUB, F_MUL, F_DIV, F_NMUL, F_SQRT, F_MADD, F_MSUB, F_NMADD, F_NMSUB, F_MAX, F_MIN, F_MAXNM, F_MINNM,
       F_MULX, F_RECPS, F_RSQRTS };
/* The value the lifter's C computes for one instruction, as a value. It does not *return* it:
 * lifted32/64 below turn it into bits first, for the reason they explain. */
#define LIFTED(P, T, W, FMA, SQRT) \
static T lifted_value##W(int op, T a, T b, T c) { \
    switch (op) { \
    case F_ADD: return fnan2##P(a + b, a, b); \
    case F_SUB: return fnan2##P(a - b, a, b); \
    case F_MUL: return fnan2##P(a * b, a, b); \
    case F_DIV: return fnan2##P(a / b, a, b); \
    case F_NMUL: return rt_fneg##P(fnan2##P(a * b, a, b)); \
    case F_SQRT: return fnan1##P(SQRT(a), a); \
    case F_MADD: return fnan3##P(FMA(a, b, c), c, a, b); \
    case F_MSUB: return fnan3##P(FMA(rt_fneg##P(a), b, c), c, rt_fneg##P(a), b); \
    case F_NMADD: return fnan3##P(FMA(rt_fneg##P(a), b, rt_fneg##P(c)), rt_fneg##P(c), rt_fneg##P(a), b); \
    case F_NMSUB: return fnan3##P(FMA(a, b, rt_fneg##P(c)), rt_fneg##P(c), a, b); \
    case F_MAX: return fmax##P(a, b); \
    case F_MIN: return fmin##P(a, b); \
    case F_MAXNM: return fmaxnm##P(a, b); \
    case F_MINNM: return fminnm##P(a, b); \
    case F_MULX: return rt_fmulx##W(a, b); \
    case F_RECPS: return rt_frecps##W(a, b); \
    default: return rt_frsqrts##W(a, b); \
    } \
}
LIFTED(S, f32, 32, fmaf, sqrtf)
LIFTED(D, f64, 64, fma, sqrt)

/* quiet NaNs 7fc12345 and ffd55555, signalling 7f800001 and ffa00000 (quieted: 7fc00001, ffe00000); 3f800000 is 1 */
static const struct { int op; u32 a, b, c, want; } NAN32[] = {
    {F_ADD, 0x3F800000, 0x3F800000, 0, 0x40000000},
    {F_ADD, 0x7F800000, 0xFF800000, 0, 0x7FC00000},
    {F_DIV, 0, 0x80000000, 0, 0x7FC00000},
    {F_MUL, 0x80000000, 0x7F800000, 0, 0x7FC00000},
    {F_SQRT, 0xBF800000, 0, 0, 0x7FC00000},
    {F_ADD, 0x7FC12345, 0x7F800001, 0, 0x7FC00001},
    {F_SUB, 0xFFD55555, 0x3F800000, 0, 0xFFD55555},
    {F_ADD, 0x3F800000, 0xFFD55555, 0, 0xFFD55555},
    {F_MUL, 0x7FC12345, 0xFFD55555, 0, 0x7FC12345},
    {F_ADD, 0xFFD55555, 0x7FC12345, 0, 0xFFD55555},
    {F_DIV, 0xFFA00000, 0x7FC12345, 0, 0xFFE00000},
    {F_SQRT, 0x7FBFFFFF, 0, 0, 0x7FFFFFFF},
    {F_NMUL, 0x7F800000, 0, 0, 0xFFC00000},
    {F_NMUL, 0x7FC12345, 0x3F800000, 0, 0xFFC12345},
    {F_MADD, 0x7F800000, 0, 0x7FC12345, 0x7FC00000},
    {F_MADD, 0, 0xFF800000, 0xFFD55555, 0x7FC00000},
    {F_MADD, 0x7F800000, 0, 0x7FA00000, 0x7FE00000},
    {F_MADD, 0x7FC12345, 0x3F800000, 0xFFD55555, 0xFFD55555},
    {F_MADD, 0x7FC12345, 0x7F800001, 0xFFD55555, 0x7FC00001},
    {F_MSUB, 0x7FC12345, 0x3F800000, 0x3F800000, 0xFFC12345},
    {F_NMADD, 0x3F800000, 0x3F800000, 0x7FC12345, 0xFFC12345},
    {F_NMADD, 0xFFD55555, 0x3F800000, 0x3F800000, 0x7FD55555},
    {F_NMSUB, 0x7F800000, 0, 0xFFD55555, 0x7FC00000},
    {F_NMSUB, 0x7FC12345, 0x3F800000, 0x3F800000, 0x7FC12345},
    {F_MAX, 0, 0x80000000, 0, 0},
    {F_MAX, 0x3F800000, 0x7FC12345, 0, 0x7FC12345},
    {F_MIN, 0xFFD55555, 0x7F800001, 0, 0x7FC00001},
    {F_MAXNM, 0x7FC12345, 0x3F800000, 0, 0x3F800000},
    {F_MINNM, 0xFF800000, 0xFFD55555, 0, 0xFF800000},
    {F_MAXNM, 0x7FC12345, 0x7F800001, 0, 0x7FC00001},
    {F_MINNM, 0xFFA00000, 0x3F800000, 0, 0xFFE00000},
    {F_MAXNM, 0xFFD55555, 0x7FC12345, 0, 0xFFD55555},
    {F_MULX, 0xFF800000, 0, 0, 0xC0000000},
    {F_MULX, 0x3F800000, 0xFFA00000, 0, 0xFFE00000},
    {F_RECPS, 0x7F800000, 0x80000000, 0, 0x40000000},
    {F_RECPS, 0x7FC12345, 0x3F800000, 0, 0xFFC12345},
    {F_RECPS, 0x3F800000, 0x7FC12345, 0, 0x7FC12345},
    {F_RSQRTS, 0, 0x7F800000, 0, 0x3FC00000},
    {F_RSQRTS, 0xFFA00000, 0x3F800000, 0, 0x7FE00000},
};
/* quiet 7ff8000000012345 and fffaaaaaaaaaaaaa, signalling 7ff0000000000001 and fff4000000000000 */
static const struct { int op; u64 a, b, c, want; } NAN64[] = {
    {F_SUB, 0x7FF0000000000000ull, 0x7FF0000000000000ull, 0, 0x7FF8000000000000ull},
    {F_SQRT, 0xBFF0000000000000ull, 0, 0, 0x7FF8000000000000ull},
    {F_ADD, 0xFFFAAAAAAAAAAAAAull, 0x7FF0000000000001ull, 0, 0x7FF8000000000001ull},
    {F_DIV, 0x3FF0000000000000ull, 0xFFFAAAAAAAAAAAAAull, 0, 0xFFFAAAAAAAAAAAAAull},
    {F_NMUL, 0, 0xFFF0000000000000ull, 0, 0xFFF8000000000000ull},
    {F_MADD, 0x7FF0000000000000ull, 0, 0x7FF8000000012345ull, 0x7FF8000000000000ull},
    {F_MSUB, 0xFFF4000000000000ull, 0x3FF0000000000000ull, 0x7FF8000000012345ull, 0x7FFC000000000000ull},
    {F_MAXNM, 0x3FF0000000000000ull, 0x7FF8000000012345ull, 0, 0x3FF0000000000000ull},
    {F_MIN, 0x7FF8000000012345ull, 0xFFFAAAAAAAAAAAAAull, 0, 0x7FF8000000012345ull},
    {F_MULX, 0x8000000000000000ull, 0xFFF0000000000000ull, 0, 0x4000000000000000ull},
    {F_RSQRTS, 0x7FF8000000012345ull, 0x3FF0000000000000ull, 0, 0xFFF8000000012345ull},
};

static f32 S(u32 x) { f32 f; memcpy(&f, &x, 4); return f; }
static u32 BS(f32 f) { u32 x; memcpy(&x, &f, 4); return x; }
static f64 D(u64 x) { f64 f; memcpy(&f, &x, 8); return f; }
static u64 BD(f64 f) { u64 x; memcpy(&x, &f, 8); return x; }

/* The value as a bit pattern, returned as an integer.
 *
 * A NaN's sign does not survive a float return on every engine: measured with this check, a
 * function that returns 0xFFC00000 arrives as 0x7FC00000 in Chrome 158 and as 0xFFC00000 in
 * Node 24 (wasm leaves a NaN result's sign non-deterministic, and an engine may normalise it on
 * the way out). The game's recompiled functions never return a float anyway - they write c->v[n]
 * or the register file - so the lifted stand-ins return bits too, which is both faithful to that
 * and immune to the difference. */
static u32 lifted32(int op, f32 a, f32 b, f32 c) { return BS(lifted_value32(op, a, b, c)); }
static u64 lifted64(int op, f64 a, f64 b, f64 c) { return BD(lifted_value64(op, a, b, c)); }

/* The measurement behind that paragraph, kept so the next person can see it rather than trust
 * it: reported, not asserted, because an engine is allowed to normalise a NaN here. */
static __attribute__((noinline)) f32 rt_nan_return(f32 x) { return rt_fnegS(x); }
static void return_boundary(void) {
    printf("[wasm] NaN across a return: %08x (Arm's fnmul of inf*0 is ffc00000)\n",
           BS(rt_nan_return(S(0x7FC00000u))));
}

/* lift_simd.py's vfp: the lanes worked out natively, then rt_vnanS / D for NaN lanes. form 3:
 * fmla (fmls with RT_VNAN_NEG), 2: fmul (fabd with RT_VNAN_ABS) */
static V128 lifted_v32(int form, int index, V128 a, V128 b, V128 d) {
    V128 r;
    memset(&r, 0, 16);
    for (int i = 0; i < 4; i++) {
        f32 x = a.f[i], y = b.f[index < 0 ? i : index];
        r.f[i] = (form & 3) == 3 ? fmaf(form & RT_VNAN_NEG ? rt_fnegS(x) : x, y, d.f[i])
                                 : form & RT_VNAN_ABS ? fabsf(x - y) : x * y;
    }
    if (rt_nan_any32(&r)) r = rt_vnanS(r, a, b, d, form, index);
    return r;
}
static V128 lifted_v64(V128 a, V128 b, V128 d) {   /* fmla .2d */
    V128 r;
    for (int i = 0; i < 2; i++) r.g[i] = fma(a.g[i], b.g[i], d.g[i]);
    if (rt_nan_any64(&r)) r = rt_vnanD(r, a, b, d, 3, -1);
    return r;
}
static V128 v32(u32 x0, u32 x1, u32 x2, u32 x3) { V128 v; v.s[0] = x0; v.s[1] = x1; v.s[2] = x2; v.s[3] = x3; return v; }
static V128 v64(u64 x0, u64 x1) { V128 v; v.d[0] = x0; v.d[1] = x1; return v; }
#define CHECK_V(got, want) do { V128 g_ = (got), w_ = (want); if (memcmp(&g_, &w_, 16)) { \
    printf("line %d: %016llx%016llx, want %016llx%016llx\n", __LINE__, (unsigned long long)g_.d[1], \
           (unsigned long long)g_.d[0], (unsigned long long)w_.d[1], (unsigned long long)w_.d[0]); bad++; } } while (0)

/* What this engine does with unary minus on a NaN. It is reported, not checked: Arm's fnmul
 * negates the default NaN, and an engine whose f32.neg returns it unchanged would make the lifted
 * form wrong. rt_fnegS/D flip the bit and are exact, which is what the check below verifies and
 * what the looser `-x` in generated code must become in the port (runtime/recomp.h says why). */
static void negation(void) {
    f32 nan = S(0x7FC00000u);
    u32 plain = BS(-nan), exact = BS(rt_fnegS(nan));
    printf("[wasm] -NaN: unary minus gives %08x, rt_fnegS gives %08x\n", plain, exact);
    CHECK(exact == 0xFFC00000u);
    CHECK(BS(rt_fnegS(S(0x00000000u))) == 0x80000000u);          /* +0 -> -0 */
    CHECK(BS(rt_fnegS(S(0x3F800000u))) == 0xBF800000u);          /* 1 -> -1 */
    CHECK(BS(rt_fnegS(S(0xBF800000u))) == 0x3F800000u);          /* and back */
    CHECK(BD(rt_fnegD(D(0x7FF8000000000000ull))) == 0xFFF8000000000000ull);
    CHECK(BD(rt_fnegD(D(0x3FF0000000000000ull))) == 0xBFF0000000000000ull);
}

/* The fnmul case, in stages, with operands the compiler cannot fold: the product's NaN, what
 * fnan2S makes of the operands, and the exact negation. It is printed because which stage an
 * engine changes is the difference between a bug in the helper and a bug in the engine. */
static void fnmul_stages(void) {
    static volatile u32 ops[2] = {0x7F800000u, 0x00000000u};   /* +inf, +0 */
    f32 a = S(ops[0]), b = S(ops[1]);
    f32 product = a * b, reported = fnan2S(product, a, b);
    printf("[wasm] fnmul(+inf, +0): product %08x, fnan2S %08x, negated %08x (runtime operands)\n",
           BS(product), BS(reported), BS(rt_fnegS(reported)));
    printf("[wasm] fnmul(+inf, +0): %08x (the lifted form, as bits)\n",
           lifted32(F_NMUL, S(0x7F800000), S(0), S(0)));
}

/* A NaN whose sign is the only difference, and whose payload is the default one, is this engine
 * normalising the default NaN rather than the helpers being wrong: Chrome 158's f32.neg returns
 * 0x7FC00000 for 0xFFC00000, while flipping 0xFFC12345 correctly (Node 24 flips both). wasm leaves
 * a NaN result's sign non-deterministic, so that is allowed; the exact operation the port uses,
 * rt_fnegS/D, is checked separately in negation(). Counted and printed, not checked. */
static int normalised_sign(u32 got, u32 want) {
    return got == (want ^ 0x80000000u) && (got & 0x7FFFFFFFu) == 0x7FC00000u;
}
static int normalised_sign64(u64 got, u64 want) {
    return got == (want ^ 0x8000000000000000ull) && (got & 0x7FFFFFFFFFFFFFFFull) == 0x7FF8000000000000ull;
}

static void nan_rules(void) {
    int f32_cases = 0, f64_cases = 0, vector_cases = 0, normalised = 0;
    for (unsigned i = 0; i < sizeof NAN32 / sizeof NAN32[0]; i++, f32_cases++) {
        u32 got = lifted32(NAN32[i].op, S(NAN32[i].a), S(NAN32[i].b), S(NAN32[i].c));
        if (normalised_sign(got, NAN32[i].want)) { normalised++; continue; }
        if (got != NAN32[i].want) {
            u32 a = NAN32[i].a, b = NAN32[i].b;
            printf("NAN32[%u]: op %d a %08x b %08x: %08x, want %08x; fnan2S %08x, fneg %08x\n",
                   i, NAN32[i].op, a, b, got, NAN32[i].want,
                   BS(fnan2S(S(a) * S(b), S(a), S(b))), BS(rt_fnegS(fnan2S(S(a) * S(b), S(a), S(b)))));
            bad++;
        }
    }
    for (unsigned i = 0; i < sizeof NAN64 / sizeof NAN64[0]; i++, f64_cases++) {
        u64 got = lifted64(NAN64[i].op, D(NAN64[i].a), D(NAN64[i].b), D(NAN64[i].c));
        if (normalised_sign64(got, NAN64[i].want)) { normalised++; continue; }
        if (got != NAN64[i].want) {
            printf("NAN64[%u]: %016llx, want %016llx\n", i, (unsigned long long)got, (unsigned long long)NAN64[i].want);
            bad++;
        }
    }

    /* fmls: Rn's lane negated first; the addend first; inf * 0 + a quiet NaN; a lane that is not NaN */
    V128 a = v32(0x7FC12345, 0x3F800000, 0x7F800000, 0x3F800000), b = v32(0x3F800000, 0x7F800001, 0, 0x3F800000);
    V128 d = v32(0x3F800000, 0x7FC12345, 0xFFD55555, 0x3F800000);
    V128 fmls = v32(0xFFC12345, 0x7FC00001, 0x7FC00000, 0);
    CHECK_V(lifted_v32(3 | RT_VNAN_NEG, -1, a, b, d), fmls);
    vector_cases++;
    /* fabd: the NaN's sign cleared after */
    V128 a2 = v32(0xFFD55555, 0x3F800000, 0xFFA00000, 0x40000000), b2 = v32(0x3F800000, 0xFFD55555, 0x3F800000, 0x40400000);
    V128 fabd = v32(0x7FD55555, 0x7FD55555, 0x7FE00000, 0x3F800000);
    CHECK_V(lifted_v32(2 | RT_VNAN_ABS, -1, a2, b2, d), fabd);
    vector_cases++;
    /* fmul by element 1 */
    V128 a3 = v32(0x3F800000, 0xFFD55555, 0x7F800001, 0x7F800000), b3 = v32(0x40000000, 0x7FC12345, 0, 0);
    V128 fmul = v32(0x7FC12345, 0xFFD55555, 0x7FC00001, 0x7FC12345);
    CHECK_V(lifted_v32(2, 1, a3, b3, d), fmul);
    vector_cases++;
    /* fmla .2d */
    V128 a4 = v64(0x7FF0000000000000ull, 0x7FF8000000012345ull), b4 = v64(0, 0x3FF0000000000000ull);
    V128 d4 = v64(0xFFFAAAAAAAAAAAAAull, 0x3FF0000000000000ull);
    V128 fmla = v64(0x7FF8000000000000ull, 0x7FF8000000012345ull);
    CHECK_V(lifted_v64(a4, b4, d4), fmla);
    vector_cases++;
    printf("[wasm] nan: %d float, %d double, %d vector cases", f32_cases, f64_cases, vector_cases);
    if (normalised) printf(" (%d default-NaN sign%s normalised by this engine)", normalised, normalised == 1 ? "" : "s");
    printf("\n");
}

/* ---- the alias area, as a page table (plan §4 A) ---------------------------------------- */
/* The game gives a range of heap memory a second name in the alias area; both names address the
 * same bytes, which is what the GPU path needs and why it is called an alias. These tests map,
 * read and write through both names, give one range two names, split a mapping, unmap part of it,
 * and check that an unmapped alias page traps rather than reading something else. */
static void alias_area_checks(void) {
    rt_alias_reset();
    u32 blocks = 0, blocks_end = 0;
    u64 pages = 0, pages_end = 0;
    rt_alias_stats(&blocks, &pages);
    CHECK(blocks == 0 && pages == 0);

    /* two heap pages, named in an arbitrary block of the alias (not block 0: the table is sparse) */
    u64 src = RT_WEB_HEAP_GUEST + 0x20000, dst = RT_ALIAS_GUEST + 0x2100000;
    st64(src, 0x1111222233334444ull);
    st64(src + 0x1000, 0x5555666677778888ull);
    CHECK(rt_alias_map(dst, 0x2000, (uintptr_t)RT_HOST(src)));
    CHECK(rt_alias_mapped(dst) && rt_alias_mapped(dst + 0x1FF0));
    CHECK(ld64(dst) == 0x1111222233334444ull);            /* the same bytes, through the alias */
    CHECK(ld64(dst + 0x1000) == 0x5555666677778888ull);
    st64(dst, 0xAAAABBBBCCCCDDDDull);                      /* a write through the alias ... */
    CHECK(ld64(src) == 0xAAAABBBBCCCCDDDDull);             /* ... is the heap's write */
    st64(src + 8, 0x0123456789ABCDEFull);
    CHECK(ld64(dst + 8) == 0x0123456789ABCDEFull);         /* and the other way round */

    /* the same bytes under a second name: the game maps one buffer where the GPU and the CPU
     * each expect it */
    u64 second = RT_ALIAS_GUEST + 0x4FF000;
    CHECK(rt_alias_map(second, 0x2000, (uintptr_t)RT_HOST(src)));
    CHECK(ld64(second) == 0xAAAABBBBCCCCDDDDull);

    rt_alias_stats(&blocks, &pages);
    printf("[wasm] alias: %llu pages under %u blocks, %llu KiB of live span, %llu KiB of tables\n",
           (unsigned long long)pages, blocks, (unsigned long long)((pages * 4096ull) >> 10),
           (unsigned long long)((blocks * (uint64_t)RT_ALIAS_PAGES_PER_BLOCK * sizeof(uint32_t)) >> 10));
    CHECK(pages == 4 && blocks == 2);

    /* unmap half of the first mapping: the other half still works, the unmapped page traps */
    CHECK(rt_alias_unmap(dst + 0x1000, 0x1000));
    CHECK(!rt_alias_mapped(dst + 0x1000));
    CHECK(ld64(dst) == 0xAAAABBBBCCCCDDDDull);
    CHECK(access(dst + 0x1000) == dst + 0x1000);
    CHECK(access(RT_ALIAS_GUEST + 0x1000) == RT_ALIAS_GUEST + 0x1000);   /* never mapped at all */

    /* misaligned, or running off the end: refused, and nothing installed */
    CHECK(!rt_alias_map(RT_ALIAS_GUEST + 1, 0x1000, (uintptr_t)RT_HOST(src)));
    CHECK(!rt_alias_map(RT_ALIAS_GUEST, 0x1000, (uintptr_t)RT_HOST(src) + 1));
    CHECK(!rt_alias_map(RT_ALIAS_GUEST + RT_ALIAS_SIZE - 0x1000, 0x2000, (uintptr_t)RT_HOST(src)));
    CHECK(!rt_alias_mapped(RT_ALIAS_GUEST));

    /* unmapping frees the blocks again, and reset returns to nothing */
    CHECK(rt_alias_unmap(dst, 0x1000));
    CHECK(rt_alias_unmap(second, 0x2000));
    rt_alias_stats(&blocks_end, &pages_end);
    printf("[wasm] alias: unmap frees blocks, reset leaves %u block(s) and %llu page(s)\n",
           blocks_end, (unsigned long long)pages_end);
    CHECK(blocks_end == 0 && pages_end == 0);
    rt_alias_reset();
}

int main(void) {
    printf("[wasm] recompilation contract check, built %s %s\n", __DATE__, __TIME__);
    contract();
    layout();
    guard();
    alias_area_checks();
    integers();
    wide_memory();
    crc();
    conversions();
    negation();
    return_boundary();
    fnmul_stages();
    nan_rules();
    if (bad) {
        printf("[wasm] FAILED: %d checks\n", bad);
        return 1;
    }
    printf("[wasm] ok\n");
    return 0;
}
