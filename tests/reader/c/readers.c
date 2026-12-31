// Stress the same descriptor from two ARM9 cothreads. The game checks
// its sequential cursor after both have finished.
#include <nds.h>
#include <stdint.h>

extern int32_t nds_fs_read(int32_t, int32_t, uint8_t *, uint32_t);

extern int32_t nds_fs_open(const uint8_t *, uint32_t);
extern int32_t nds_fs_close(int32_t);

// One slot already belongs to the game. Refuse the ninth, then release
// every test slot so the next medium starts with an empty table.
static int slots(void) {
    static const uint8_t path[] = "nitro:/sample.txt";
    int32_t id[8];
    int n = 0;
    while (n < 8) {
        id[n] = nds_fs_open(path, sizeof(path) - 1);
        if (id[n] < 0) break;
        n++;
    }
    int failed = n != 7 || id[7] != -4;
    while (n) failed |= nds_fs_close(id[--n]) != 0;
    return failed;
}

struct Reader { int32_t id, at; };

static int read_many(void *arg) {
    const struct Reader *r = arg;
    for (int i = 0; i < 128; i++) {
        uint8_t byte;
        if (nds_fs_read(r->id, r->at, &byte, 1) != 1 || byte != 'A' + r->at)
            return 1;
        cothread_yield();
    }
    return 0;
}

int32_t reader_check(int32_t id, int32_t expired) {
    uint8_t byte;
    if (nds_fs_read(expired, 0, &byte, 1) != -2 || nds_fs_close(expired) != -2 || slots()) return 1;
    struct Reader a = { id, 0 }, b = { id, 4 };
    int other = cothread_create(read_many, &b, 16 * 1024, 0);
    if (other < 0) return -1;
    int result = read_many(&a);
    while (!cothread_has_joined(other)) cothread_yield();
    int second = cothread_get_exit_code(other);
    cothread_delete(other);
    return result || second;
}
