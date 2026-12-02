/* A stand-in for tools/recomp.py's output, in exactly the shape it emits (see tools/lift.py's
 * entry(): `void f_<address>(Cpu *c)`, the flags and exception locals at the top of each body,
 * X()/SP accessors, ld/st helpers, TAIL() for a tail call, RT_HOOK for a hookable function, and
 * `__attribute__((musttail)) return t_(c)` for an indirect one).
 *
 * It is here because Phase 3's pipeline -- generated C in, wasm out, run -- has to be provable
 * before a game dump exists. Nothing in it is game code; it is four small functions that exercise
 * the parts of the contract the real modules lean on hardest:
 *
 *   f_7100000100  read a heap value, add, store it, return it in x0      (ld/st, X())
 *   f_7100000200  write through an alias address handed in x0            (the alias page table)
 *   f_7100001500  a hookable function, called through its slot           (RT_HOOK, start-up)
 *   f_7100007f00  tail-call f_7100000100 through rt_target               (the lookup cache)
 *
 * The port (web/src/port.c) sets the heap and the alias page up, then calls them. A real module
 * is this, ten thousand times over, with the game's own addresses.
 */
#include "recomp.h"
#include "hookable.h"

GuestFn f_7100000100;
GuestFn f_7100000200;
GuestFn f_7100001500;
GuestFn f_7100007f00;
GuestFn f_7100001500_body;
RtHook rt_hook_7100001500 = {0x7100001500ull, f_7100001500_body, f_7100001500_body};
RT_HOOK_ADD(rt_hook_7100001500)

/* x0 = (heap + 0x1000) + 0x1234, stored at heap + 0x1008 */
void f_7100000100(Cpu *c) {
    u32 nf = 0, zf = 0, cf = 0, vf = 0; u64 ex_a = 0, ex_v = 0;
    X(8) = 0x7400001000ull;
    X(9) = ld64(X(8));
    X(9) = X(9) + 0x1234ull;
    st64(X(8) + 0x8ull, X(9));
    X(0) = X(9);
    return;
}

/* A write through an alias address: the same bytes as the heap page svcMapMemory named. */
void f_7100000200(Cpu *c) {
    u32 nf = 0, zf = 0, cf = 0, vf = 0; u64 ex_a = 0, ex_v = 0;
    X(10) = X(0);
    st32(X(10) + 0x40ull, 0xC0FFEEu);
    return;
}

/* Hookable: calls to this go through rt_hook_7100001500.slot (RT_HOOK), as the lifter emits. */
RT_HOOKABLE void f_7100001500_body(Cpu *c) {
    u32 nf = 0, zf = 0, cf = 0, vf = 0; u64 ex_a = 0, ex_v = 0;
    X(11) = 0x7400001080ull;
    st32(X(11), 0x5EEDu);
    return;
}
void f_7100001500(Cpu *c) { TAIL(RT_HOOK(rt_hook_7100001500)) }

/* An indirect branch, as a jump table's site is lifted: look the target up, then tail-call it. */
void f_7100007f00(Cpu *c) {
    u32 nf = 0, zf = 0, cf = 0, vf = 0; u64 ex_a = 0, ex_v = 0;
    X(16) = 0x7100000100ull;
    { static RtCache k_; GuestFn *t_ = rt_target(X(16), &k_); __attribute__((musttail)) return t_(c); }
}
