// What a loader leaves for the game it starts from a card: the path of its ROM.
#include <nds.h>
#include <string.h>

void parts_start_from(const char *path, u32 len) {
    static char room[64];
    static char *list[2] = {room};
    if (len >= sizeof(room)) return;
    memcpy(room, path, len);
    __system_argv->argvMagic = ARGV_MAGIC;
    __system_argv->argc = 1;
    __system_argv->argv = list;
}
