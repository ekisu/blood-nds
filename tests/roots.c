// Verify the layout shared by nix/roots.pl and the std.sys.TlsRoots bridge.
#include <assert.h>
#include <stdio.h>
#include "../sdk/runtime/arm9/roots.h"

int main(void) {
    const uint8_t data[] = {
        3,0,0,0, 1,0,2,0, 0x30,1,2,0,
        4,0,0,0, 0,0,2,0, 0x30,4,5,6,
        0,0,0,0
    };
    uint8_t out[5] = {0};
    assert(root_der(data, sizeof data, 0, NULL, 0) == 3);
    assert(root_der(data, sizeof data, 1, out, 4) == 4);
    assert(memcmp(out, data + 20, 4) == 0 && out[4] == 0);
    assert(root_der(data, sizeof data, 2, NULL, 0) == 0);
    assert(root_der(data, sizeof data, 0, out, 2) < 0);
    assert(root_der(data, sizeof data, 0, out, 4) < 0);
    for (size_t n = 0; n < sizeof data; n++) assert(root_der(data, n, 2, NULL, 0) < 0);
    const uint8_t bad_subject[] = { 1,0,0,0, 1,0,1,0, 0x30,0,0,0 };
    assert(root_der(bad_subject, sizeof bad_subject, 0, NULL, 0) < 0);
    const uint8_t huge[] = { 255,255,255,255, 1,0,1,0 };
    assert(root_der(huge, sizeof huge, 0, NULL, 0) < 0);
    puts("packed roots: ok");
}
