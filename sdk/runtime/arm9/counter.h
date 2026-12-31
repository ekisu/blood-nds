// The libnds system counter advances once every 64 bus cycles. Split long
// uptimes before scaling: ticks * 64000000 overflows after about 6.4 days.
#pragma once
#include <stdint.h>

static inline uint64_t counter_micros(uint64_t ticks) {
    const uint64_t scale = 64000000;
    if (ticks <= UINT64_MAX / scale) return ticks * scale / BUS_CLOCK;
    uint64_t whole = ticks / BUS_CLOCK;
    if (whole > UINT64_MAX / scale) return UINT64_MAX;
    uint64_t base = whole * scale;
    uint64_t part = (ticks % BUS_CLOCK) * scale / BUS_CLOCK;
    return part > UINT64_MAX - base ? UINT64_MAX : base + part;
}
