/* The stand-in module's table, as tools/recomp.py writes a module's (tools/mac/boottest/main/
 * g_module.c is the same shape). The port's rt_lookup reads it, so this is what makes the fixture
 * reachable by guest address instead of by name. */
#include "module.h"

GuestFn f_7100000100;
GuestFn f_7100000200;
GuestFn f_7100001500;
GuestFn f_7100007f00;

static const RtFunc funcs[] = {
    {0x7100000100ull, f_7100000100},
    {0x7100000200ull, f_7100000200},
    {0x7100001500ull, f_7100001500},
    {0x7100007F00ull, f_7100007f00},
};

const RtModule rt_module_main = {
    "fixture", 0x7100000000ull, 0x20000ull, 0x8000ull, 0x7100000100ull,
    funcs, 4, NULL, 0, NULL, NULL, 0, NULL, 0, "",
};
