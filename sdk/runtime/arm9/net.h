// tls.c implements these services. net.c supplies the stubs for games without Mbed TLS.
#pragma once
#include "runtime.h"

u32 nds_random_bytes(u8 *out, u32 room);
int32_t nds_root_der(u32 index, u8 *out, u32 room);
