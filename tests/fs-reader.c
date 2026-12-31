// Run the ARM9 FileShim against short reads, failed I/O and fragmented files.
// Every simulated device operation checks that the same mutex is held.
#define _DEFAULT_SOURCE
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

typedef int comutex_t;
static comutex_t *held;
static int lock_count, seek_lock;
static void comutex_acquire(comutex_t *m) { assert(!held); held = m; lock_count++; }
static void comutex_release(comutex_t *m) { assert(held == m); held = NULL; }

enum { FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY = -2, ROM = 99 };
static int cards, roms, exits, restores, tables, opens, stats, closes, seeks, reads;
static int table, open_error, stat_error, seek_error, close_error, fail_read, early_end;
static bool live[8], on_rom, cwd_error;
static int32_t pos[8];
static int64_t length = 8;
static int kind = S_IFREG;
static int error(int e) { errno = e; return -1; }

static bool fatInitDefault(void) { assert(held && !cards); cards++; return true; }
static char *where(char *out, size_t size) {
    assert(held && cards && !on_rom && size >= 10);
    return cwd_error ? NULL : strcpy(out, "sd:/games");
}
static int restore(const char *path) {
    assert(held && on_rom && !strcmp(path, "sd:/games"));
    on_rom = false;
    restores++;
    return 0;
}
int __wrap_fatInitLookupCache(int fd, uint32_t room);
static bool nitroFSInit(const char *base) {
    assert(held && cards && !on_rom && !base);
    int result = __wrap_fatInitLookupCache(ROM, 2048);
    assert(result == (roms ? FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY : 1026));
    on_rom = true;
    roms++;
    return true;
}
static bool nitroFSExit(void) { assert(held && !on_rom); exits++; return true; }
int __real_fatInitLookupCache(int fd, uint32_t room) {
    assert(held);
    if (fd == ROM) { assert(room == 2048 && !roms); return 1026; }
    assert(live[fd] && room == 4096);
    tables++;
    return table;
}

static int begin(const char *path, int flags) {
    assert(held && !on_rom && cards && flags == O_RDONLY);
    if (!strncmp(path, "nitro:", 6)) assert(roms == 2);
    if (open_error) return error(open_error);
    if (!strcmp(path, "missing") || !strcmp(path, "dir") || !strcmp(path, "file/child")) return error(ENOENT);
    int fd = 0;
    while (fd < 8 && live[fd]) fd++;
    assert(fd < 8);
    live[fd] = true;
    opens++;
    return fd;
}
static int by_name(const char *path, struct stat *st) {
    assert(held);
    if (!strcmp(path, "dir") || !strcmp(path, "nitro:/dir")) st->st_mode = S_IFDIR;
    else if (!strcmp(path, "file") || !strcmp(path, "nitro:/file")) st->st_mode = S_IFREG;
    else return error(ENOENT);
    return 0;
}
static int by_fd(int fd, struct stat *st) {
    assert(held && live[fd]);
    stats++;
    if (stat_error) return error(stat_error);
    st->st_size = length;
    st->st_mode = kind;
    return 0;
}
static off_t seek_to(int fd, off_t at, int origin) {
    assert(held && live[fd] && origin == SEEK_SET && at >= 0 && at < length);
    seek_lock = lock_count;
    seeks++;
    if (seek_error) return error(seek_error);
    return pos[fd] = at;
}
static ssize_t take(int fd, uint8_t *out, size_t count) {
    assert(held && live[fd] && count > 0 && count <= (size_t)(length - pos[fd]));
    assert(seek_lock == lock_count);
    reads++;
    if (reads == fail_read) return error(EIO);
    if (reads == early_end) return 0;
    if (count > 2) count = 2;
    for (size_t i = 0; i < count; i++) out[i] = 'A' + pos[fd]++ % 8;
    return count;
}
static int finish(int fd) {
    assert(held && live[fd]);
    live[fd] = false;
    closes++;
    return close_error ? error(close_error) : 0;
}

#define getcwd where
#define chdir restore
#define open begin
#define stat(path, st) by_name(path, st)
#define fstat by_fd
#define lseek seek_to
#define read take
#define close finish
#include "../sdk/runtime/arm9/fs_reader.h"

static int32_t start(const char *name) { return nds_fs_open((const uint8_t *)name, strlen(name)); }

static void paths(void) {
    uint8_t name[512];
    memset(name, 'x', sizeof name);
    assert(nds_fs_open(name, 512) == -3 && nds_fs_open(NULL, 1) == -3 && start("") == -3);
    assert(nds_fs_open((const uint8_t *)"a\0b", 3) == -3);
    assert(start("nand:/file") == -3 && start("sd:file") == -3 && start("sd:/x:/file") == -3);
    assert(start("/") == -6 && start("sd:/") == -6 && start("fat:/") == -6 && start("nitro:/") == -6);
    assert(!cards && !roms && !opens);
    cwd_error = true;
    assert(start("nitro:/file") == -5 && cards == 1 && !roms && !on_rom);
    cwd_error = false;
    int32_t id = start("nitro:/dir/file");
    assert(id > 0 && card_ready() && rom_ready() && cards == 1 && roms == 2 && exits == 1 && restores == 2);
    assert(opens == 1 && stats == 1 && !tables && nds_fs_close(id) == 0);
    assert(start("nitro:/file/child") == -9 && start("file/child") == -9);
    assert(start("dir") == -6 && start("missing") == -1);
    assert(start("dir/") == -6 && start("file/") == -9 && start("nitro:/file/") == -9);
    id = nds_fs_open(name, 511);
    assert(id > 0 && nds_fs_close(id) == 0);
}

static void failures(void) {
    const int errors[] = {ENOENT, EBADF, EINVAL, EMFILE, EIO, EISDIR, EACCES, EFBIG, ENOTDIR, ENOMEM, ENOTSUP};
    for (int i = 0; i < 11; i++) {
        open_error = errors[i];
        assert(start("/file") == -1 - i);
    }
    open_error = EFAULT;
    assert(start("/file") == -5);
    open_error = 0;
    stat_error = ENOMEM;
    close_error = EIO;
    assert(start("file") == -10);
    stat_error = close_error = 0;
    kind = S_IFDIR;
    assert(start("file") == -6);
    kind = S_IFCHR;
    assert(start("file") == -11);
    kind = S_IFREG;
    length = INT32_MIN;
    assert(start("file") == -8);
    length = (int64_t)INT32_MAX + 1;
    assert(start("file") == -8);
    length = INT32_MAX;
    int32_t id = start("file");
    uint8_t b;
    assert(nds_fs_size(id) == INT32_MAX && nds_fs_read(id, INT32_MAX - 1, &b, 2) == 1);
    assert(nds_fs_close(id) == 0);
    length = 0;
    id = start("file");
    assert(nds_fs_size(id) == 0 && nds_fs_read(id, -1, &b, 1) == 0 && nds_fs_close(id) == 0);
    length = 8;
    assert(opens == closes);
}

static void fragmented(void) {
    int before = opens, checked = stats, cached = tables;
    table = 1042; // 520 fragments exceed a 4 KiB table
    int32_t id = start("fat:/file");
    assert(id > 0 && opens == before + 2 && stats == checked + 2 && tables == cached + 1);
    assert(nds_fs_close(id) == 0);
    close_error = EIO;
    assert(start("file") == -5 && opens == before + 3);
    close_error = 0;
    table = FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY;
    id = start("file");
    assert(id > 0 && opens == before + 4 && nds_fs_close(id) == 0);
    table = 0;
}

static void cursor(void) {
    uint8_t b[8];
    int32_t id = start("sd:/file");
    assert(nds_fs_read(id, -2, b, 1) == -3 && nds_fs_read(id, 0, NULL, 1) == -3);
    assert(nds_fs_read(id, -1, NULL, 0) == 0);
    assert(nds_fs_read(id, -1, b, 2) == 2 && !memcmp(b, "AB", 2));
    assert(nds_fs_read(id, 5, b, UINT32_MAX) == 3 && !memcmp(b, "FGH", 3));
    seek_error = EIO;
    assert(nds_fs_read(id, -1, b, 3) == -5);
    seek_error = 0;
    fail_read = reads + 2;
    assert(nds_fs_read(id, -1, b, 4) == -5);
    early_end = reads + 2;
    assert(nds_fs_read(id, -1, b, 4) == -5);
    assert(nds_fs_read(id, -1, b, 4) == 4 && !memcmp(b, "CDEF", 4));
    assert(nds_fs_read(id, -1, b, 4) == 2 && !memcmp(b, "GH", 2));
    int before = seeks;
    assert(nds_fs_read(id, -1, b, 1) == 0 && nds_fs_read(id, INT32_MAX, b, 1) == 0 && seeks == before);
    assert(nds_fs_close(id) == 0);
}

static void slots(void) {
    int32_t ids[8];
    for (int i = 0; i < 8; i++) {
        ids[i] = start(i & 1 ? "nitro:/file" : "./file");
        assert(ids[i] > 32 && (!i || ids[i] > ids[i - 1]));
    }
    assert(start("file") == -4);
    int32_t old = ids[3];
    close_error = EIO;
    assert(nds_fs_close(old) == -5);
    close_error = 0;
    ids[3] = start("file");
    assert(ids[3] > ids[7]);
    assert(nds_fs_size(old) == -2 && nds_fs_read(old, 0, NULL, 0) == -2 && nds_fs_close(old) == -2);
    for (int i = -1; i <= 32; i++) assert(nds_fs_close(i) == -2);
    for (int i = 0; i < 8; i++) assert(nds_fs_size(ids[i]) == 8 && nds_fs_close(ids[i]) == 0);
    fs_last = FS_LAST - 1;
    assert(start("file") == FS_LAST && nds_fs_close(FS_LAST) == 0 && start("file") == -4);
}

int main(void) {
    paths();
    failures();
    fragmented();
    cursor();
    slots();
    assert(!held && opens == closes && cards == 1 && roms == 2);
    puts("ARM9 file reader: ok");
}
