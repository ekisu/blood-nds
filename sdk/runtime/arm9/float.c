// Comparing two f32, which `ui` does all the time. libgcc's versions go through a general routine that
// takes about 30 instructions; these take about 10 and stay in fast memory. A NaN compares false.
#include <nds.h>

typedef unsigned F; // the bits of an f32: with soft floats it comes in an ordinary register
#define NUMBERS(a, b) ((a) << 1 <= 0xFF000000u && (b) << 1 <= 0xFF000000u)
static inline __attribute__((always_inline)) int less(F a, F b) {
    if ((int)(a & b) < 0) return a > b; // both negative: the larger bits are further down
    return (int)a < (int)b && (a | b) << 1; // -0 is not less than 0
}
ITCM_CODE int __aeabi_fcmpeq(F a, F b) { return NUMBERS(a, b) && (a == b || !((a | b) << 1)); }
ITCM_CODE int __aeabi_fcmplt(F a, F b) { return NUMBERS(a, b) && less(a, b); }
ITCM_CODE int __aeabi_fcmpgt(F a, F b) { return NUMBERS(a, b) && less(b, a); }
ITCM_CODE int __aeabi_fcmple(F a, F b) { return NUMBERS(a, b) && !less(b, a); }
ITCM_CODE int __aeabi_fcmpge(F a, F b) { return NUMBERS(a, b) && !less(a, b); }
ITCM_CODE int __aeabi_fcmpun(F a, F b) { return !NUMBERS(a, b); }