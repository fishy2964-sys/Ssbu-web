/* What lifted code links against in the wasm port, and an entry that runs some of it.
 *
 * This is not host.c. host.c is the Windows runtime -- the loader, the kernel, fibers, D3D11 --
 * and porting it is Phase 3's larger half. What is here is the smallest set the *generated* code
 * needs so that a module can be compiled and executed at all (docs/WEB_PORT_PLAN.md §12):
 *
 *   rt_lookup / rt_lookup_cached   the module table, and the cache a branch site keeps
 *   rt_hook_add                    the hook slots' start-up registration
 *   rt_trap / rt_fatal             what a guest trap and a host failure end in
 *   rt_wasm_fault                  the guard's trap (runtime/web_layout.h)
 *   rt_call                        call a guest function by address
 *
 * It then runs the fixture module (web/src/fixture) the way the loader would: set up guest
 * memory, give a heap page a name in the alias, call functions by address, check what they did.
 * With a real module the same file grows the loader, not a new ABI.
 */
#define RT_EXACT_NAN 1
#include "recomp.h"
#include "hookable.h"
#include "module.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* The generated module tables (each g_module.c defines one). Weak, so this links against a tree
 * that has only some of them - the fixture has just main, a real build has main, subsdk0 and sdk,
 * and the NROs arrive as rt_nro_modules once the loader is ported. */
extern const RtModule rt_module_main __attribute__((weak));
extern const RtModule rt_module_subsdk0 __attribute__((weak));
extern const RtModule rt_module_sdk __attribute__((weak));

typedef struct { const char *name; const RtModule *mod; } ModuleSlot;
static const ModuleSlot modules[] = {{"main", &rt_module_main},
                                    {"subsdk0", &rt_module_subsdk0},
                                    {"sdk", &rt_module_sdk}};

int rt_trace;   /* (host.h's; lifted code does not read it, the port's diagnostics will) */

/* ---- the contract's requirements -------------------------------------------------------- */
_Noreturn void rt_wasm_fault(u64 a) {
    printf("[port] guest access to %#llx: no window, or an alias page nothing mapped\n", (unsigned long long)a);
    exit(3);
}

_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list ap;
    fflush(stdout);
    fputs("[port] fatal: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(2);
}

_Noreturn void rt_trap(Cpu *c, u64 pc, const char *why) {
    (void)c;
    rt_fatal("guest trap at %#llx: %s", (unsigned long long)pc, why);
}

/* A call to an address no module defines: host.c answers with a stub that reports the symbol, so
 * a bad indirect call costs a message rather than a jump to NULL (which wasm would trap on with
 * no explanation). */
static void unresolved(Cpu *c) {
    rt_trap(c, c ? c->x[30] : 0, "call to an address the loaded modules do not define");
}

GuestFn *rt_lookup(u64 addr) {
    for (unsigned m = 0; m < sizeof modules / sizeof *modules; m++)
        if (modules[m].mod)   /* (a weak reference the program does not define is 0) */
            for (u32 i = 0; i < modules[m].mod->func_count; i++)
                if (modules[m].mod->funcs[i].addr == addr) return modules[m].mod->funcs[i].fn;
    return addr ? unresolved : NULL;
}

GuestFn *rt_lookup_cached(u64 addr, RtCache *cache) {
    GuestFn *fn = rt_lookup(addr);
    if (fn) {
        cache->fn = fn;
        cache->key = addr ^ RT_CACHE_MIX(fn);
    }
    return fn;
}

/* Every hookable function's slot registers itself from a start-up constructor (RT_HOOK_ADD), so
 * this runs before the entry point, as it does natively. Nothing installs a hook yet. */
static RtHook *hooks;
static int hook_count;
void rt_hook_add(RtHook *h) {
    RtHook *top = __atomic_load_n(&hooks, __ATOMIC_ACQUIRE);
    do h->next = top;
    while (!__atomic_compare_exchange_n(&hooks, &top, h, 1, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE));
    hook_count++;
}

void rt_call(Cpu *c, u64 guest_addr) {
    GuestFn *fn = rt_lookup(guest_addr);
    if (!fn || fn == unresolved) rt_fatal("no function at %#llx", (unsigned long long)guest_addr);
    fn(c);
}

/* ---- the run ---------------------------------------------------------------------------- */
static int failures;
#define CHECK(x) do { if (!(x)) { printf("[port] FAILED: %s (line %d)\n", #x, __LINE__); failures++; } } while (0)

/* The fixture's memory: heap + 0x1000 holds the value f_7100000100 adds to; the alias page names
 * heap + 0x4000, and f_7100000200 writes 0xC0FFEE at +0x40 through it. */
static void memory_setup(void) {
    *(volatile u64 *)RT_HOST(0x7400001000ull) = 0x1000;
    if (!rt_alias_map(0x6000001000ull, 0x1000, (uintptr_t)RT_HOST(0x7400004000ull)))
        rt_fatal("the alias page could not be named (rt_alias_map refused it)");
}

int main(void) {
    Cpu *c = calloc(1, sizeof *c);
    if (!c) rt_fatal("no memory for a Cpu");
    u32 loaded = 0, functions = 0;
    for (unsigned m = 0; m < sizeof modules / sizeof *modules; m++)
        if (modules[m].mod) { loaded++; functions += modules[m].mod->func_count; }
    printf("[port] module tables: %u loaded, %u functions\n", loaded, functions);
    memory_setup();

    /* an indirect branch site: rt_target -> rt_lookup_cached -> f_7100000100 */
    rt_call(c, 0x7100007f00ull);
    printf("[port] f_7100000100 through a tail call: x0 = %#llx, heap+0x1008 = %#llx\n",
           (unsigned long long)c->x[0], (unsigned long long)*(volatile u64 *)RT_HOST(0x7400001008ull));
    CHECK(c->x[0] == 0x2234ull);
    CHECK(*(volatile u64 *)RT_HOST(0x7400001008ull) == 0x2234ull);

    /* the same cache, a second time: only now does it hit */
    c->x[0] = 0;
    rt_call(c, 0x7100007f00ull);
    CHECK(c->x[0] == 0x2234ull);

    /* a write through the alias is the heap page's write */
    c->x[0] = 0x6000001000ull;
    rt_call(c, 0x7100000200ull);
    printf("[port] alias write: heap+0x4040 = %#x\n", *(volatile u32 *)RT_HOST(0x7400004040ull));
    CHECK(*(volatile u32 *)RT_HOST(0x7400004040ull) == 0xC0FFEEu);

    /* a hookable function, called through its slot by its own f_<address>; the slot registered
     * itself from a start-up constructor, which is the part wasm has to get right */
    rt_call(c, 0x7100001500ull);
    printf("[port] hookable function via its slot: heap+0x1080 = %#x, %d slot(s) registered at start-up\n",
           *(volatile u32 *)RT_HOST(0x7400001080ull), hook_count);
    CHECK(*(volatile u32 *)RT_HOST(0x7400001080ull) == 0x5EEDu);
    CHECK(hook_count == 1);

    if (failures) {
        printf("[port] FAILED: %d check(s)\n", failures);
        return 1;
    }
    printf("[port] guest ok: 4 functions ran on wasm32, memory through the windows and the alias table\n");
    return 0;
}
