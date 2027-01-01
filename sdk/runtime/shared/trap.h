#pragma once
#include <nds.h>

// What Blood records before it stops (@__blood_last_trap in its runtime).
typedef struct { u32 kind, expr; const char *fn; u32 len; } Trap;

#ifdef ARM9
// Each ARM9 translation unit includes the generated table for the CPU
// whose traps it decodes. The two programs have independent function IDs.
static const char *const trap_names[] = {
    "stopped", "integer overflow", "division by zero", "shift too large", "index out of bounds",
    "requires not met", "ensures not met", "out of memory", "step budget spent", "assertion failed",
    "text cut inside a letter", "heap budget spent", "callback off thread", "host memory limit",
    "call depth limit", "copy budget spent", "host step limit", "empty read", "use after free",
    "double free", "changed under a view", "deadlock",
};

static const char *function_name(u32 id) {
    for (u32 i = 0; nds_functions[i].id; i++)
        if (nds_functions[i].id == id) return nds_functions[i].name;
    return "?";
}
#endif
