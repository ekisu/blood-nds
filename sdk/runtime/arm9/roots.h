// Read the packed, 4-byte aligned records made by nix/roots.pl.
// Probe with room == 0, then ask for exactly that many bytes. No pointer
// into ROM escapes to the game. The end marker has only a size field.
#pragma once
#include <stdint.h>
#include <string.h>

static int32_t root_der(const uint8_t *at, size_t left, uint32_t index, uint8_t *out, size_t room) {
    while (left >= 4) {
        uint32_t size;
        memcpy(&size, at, 4);
        if (!size) return 0;
        if (size > 65535 || left < 8) return -1;
        size_t record = 8 + ((size + 3) & ~3u);
        if (left < record) return -1;
        uint16_t subject, length;
        memcpy(&subject, at + 4, 2);
        memcpy(&length, at + 6, 2);
        if (!length || (uint32_t)subject + length > size) return -1;
        if (!index) {
            if (room && room != size) return -1;
            if (room) memcpy(out, at + 8, size);
            return size;
        }
        index--;
        left -= record;
        at += record;
    }
    return -1;
}
