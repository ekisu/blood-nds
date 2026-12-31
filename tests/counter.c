// With the DS bus frequency, check the 16- and 32-bit boundaries, the old
// intermediate overflow and the last representable microsecond count.
#include <assert.h>
#define BUS_CLOCK 33513982
#include "../sdk/runtime/arm9/counter.h"

int main(void) {
    assert(counter_micros(0) == 0);
    assert(counter_micros(65535) == 125148);
    assert(counter_micros(65536) == 125150);
    assert(counter_micros(4294967295) == 8201887405);
    assert(counter_micros(4294967296) == 8201887407);
    assert(counter_micros(288230376151) == 550419346577);
    assert(counter_micros(288230376152) == 550419346579);
    assert(counter_micros(9659747638201696657ull) == UINT64_MAX - 1);
    assert(counter_micros(9659747638201696658ull) == UINT64_MAX);
    assert(counter_micros(UINT64_MAX) == UINT64_MAX);
}
