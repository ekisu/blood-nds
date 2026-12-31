// Run the ARM9 FileShim against short transfers, failed I/O and fragmented files.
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
static int access_flags[8], writes, syncs, removes, replaces;
static int interrupt_write, fail_write, full_write, zero_write, sync_error, path_error;
static uint8_t medium[1024] = "ABCDEFGH";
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
    assert(live[fd] && access_flags[fd] == O_RDONLY && room == 4096);
    tables++;
    return table;
}

static int begin(const char *path, int flags, ...) {
    assert(held && !on_rom && cards);
    if (!strncmp(path, "nitro:", 6)) assert(roms == 2);
    if (open_error) return error(open_error);
    if (!strcmp(path, "missing") || !strcmp(path, "dir") || !strcmp(path, "file/child")) return error(ENOENT);
    if ((flags & O_EXCL) && strcmp(path, "new")) return error(EEXIST);
    if ((flags & O_TRUNC) || !strcmp(path, "new")) length = 0;
    int fd = 0;
    while (fd < 8 && live[fd]) fd++;
    assert(fd < 8);
    live[fd] = true;
    access_flags[fd] = flags;
    pos[fd] = 0;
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
    assert(held && live[fd] && origin == SEEK_SET && at >= 0 && at <= length);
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
    for (size_t i = 0; i < count; i++) {
        int32_t p = pos[fd]++;
        out[i] = (size_t)p < sizeof medium ? medium[p] : 'A' + p % 8;
    }
    return count;
}
static ssize_t put(int fd, const uint8_t *data, size_t count) {
    assert(held && live[fd] && seek_lock == lock_count && count && data);
    assert(access_flags[fd] != O_RDONLY && pos[fd] <= length);
    writes++;
    if (writes == interrupt_write) return error(EINTR);
    if (writes == fail_write) return error(EIO);
    if (writes == full_write) return error(ENOSPC);
    if (writes == zero_write) return 0;
    if (count > 2) count = 2;
    assert((size_t)pos[fd] + count <= sizeof medium);
    memcpy(medium + pos[fd], data, count);
    pos[fd] += count;
    if (pos[fd] > length) length = pos[fd];
    return count;
}
static int flush(int fd) {
    assert(held && live[fd]);
    syncs++;
    return sync_error ? error(sync_error) : 0;
}
static int drop(const char *path) {
    assert(held && !on_rom && cards && !strcmp(path, "file"));
    removes++;
    return path_error ? error(path_error) : 0;
}
int nds_fat_replace(const char *from, const char *to) {
    assert(held && !on_rom && cards && !strcmp(from, "sd:/tmp"));
    assert(!strcmp(to, "fat:/dest") || !strcmp(to, "dest"));
    replaces++;
    if (!strcmp(to, "fat:/dest")) return error(EXDEV);
    return path_error ? error(path_error) : 0;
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
#define write put
#define fsync flush
#define unlink drop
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
    const int errors[] = {ENOENT, EBADF, EINVAL, EMFILE, EIO, EISDIR, EACCES, EFBIG, ENOTDIR, ENOMEM, ENOTSUP,
                          EEXIST, ENOSPC, EBUSY, EXDEV, EROFS, ENOTEMPTY};
    for (int i = 0; i < 17; i++) {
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

static int32_t writer(const char *name, int32_t mode) {
    return nds_fs_open_write((const uint8_t *)name, strlen(name), mode);
}

static void modes(void) {
    const int flags[] = {
        O_WRONLY, O_RDWR, O_RDWR | O_CREAT, O_WRONLY | O_CREAT | O_TRUNC,
        O_WRONLY | O_CREAT | O_APPEND, O_WRONLY | O_CREAT | O_EXCL,
        O_RDWR | O_CREAT | O_EXCL, O_RDWR | O_CREAT | O_TRUNC
    };
    int before = opens, cached = tables;
    assert(writer("file", 0) == -3 && writer("file", 9) == -3);
    assert(writer("nitro:/file", 4) == -16 && writer("nand:/file", 1) == -3);
    assert(writer("file/", 4) == -9 && writer("dir", 4) == -6);
    assert(writer("missing", 1) == -1 && writer("missing", 2) == -1);
    assert(writer("file", 6) == -12 && writer("file", 7) == -12 && length == 8);
    assert(opens == before);
    table = 1042;
    uint8_t b;
    for (int i = 0; i < 8; i++) {
        length = 8;
        int32_t id = writer(i == 5 || i == 6 ? "new" : "file", i + 1);
        assert(id > 0 && access_flags[0] == flags[i] && opens == before + i + 1);
        assert(nds_fs_size(id) == ((flags[i] & O_TRUNC) || (flags[i] & O_EXCL) ? 0 : 8));
        assert(nds_fs_read(id, -1, &b, 0) == ((flags[i] & O_WRONLY) ? -2 : 0));
        assert(nds_fs_write(id, -1, NULL, 0) == 0 && nds_fs_close(id) == 0);
    }
    table = 0;
    assert(tables == cached && !writes);
    length = 8;
    int32_t id = start("file");
    assert(nds_fs_write(id, 0, NULL, 0) == -2 && nds_fs_write(id, -1, &b, 1) == -2);
    assert(nds_fs_close(id) == 0);
}

static void writing(void) {
    const uint8_t data[] = "uvwxyz";
    uint8_t b[8];
    int32_t id = writer("sd:/file", 2);
    assert(id > 0 && nds_fs_read(id, -1, b, 2) == 2 && !memcmp(b, "AB", 2));
    assert(nds_fs_write(id, -2, data, 1) == -3 && nds_fs_write(id, 0, NULL, 1) == -3);
    assert(nds_fs_write(id, INT32_MAX, data, 1) == -8 && nds_fs_write(id, 0, data, UINT32_MAX) == -8);
    assert(nds_fs_write(id, INT32_MAX, NULL, 0) == 0 && !writes && length == 8);
    interrupt_write = writes + 2;
    assert(nds_fs_write(id, 5, data, 6) == 6 && nds_fs_size(id) == 11);
    assert(nds_fs_write(id, -1, data, 3) == 3 && nds_fs_size(id) == 11);
    assert(nds_fs_read(id, -1, b, 6) == 6 && !memcmp(b, data, 6));
    assert(nds_fs_read(id, 0, b, 5) == 5 && !memcmp(b, "ABuvw", 5));
    seek_error = EIO;
    assert(nds_fs_write(id, -1, data, 1) == -5 && nds_fs_size(id) == 11);
    seek_error = 0;
    fail_write = writes + 2;
    assert(nds_fs_write(id, -1, data, 6) == -5 && nds_fs_size(id) == 13);
    assert(nds_fs_write(id, -1, data + 2, 4) == 4 && !memcmp(medium + 11, data, 6));
    assert(nds_fs_size(id) == 17);
    memset(medium + 17, 0xed, sizeof medium - 17);
    zero_write = writes + 2;
    assert(nds_fs_write(id, 540, data, 3) == -13 && nds_fs_size(id) == 19);
    assert(nds_fs_write(id, 540, data, 3) == 3 && nds_fs_size(id) == 543);
    for (int i = 17; i < 540; i++) assert(medium[i] == 0);
    assert(!memcmp(medium + 540, "uvw", 3));
    assert(nds_fs_read(id, -1, b, 1) == 1 && !b[0] && pos[0] == 18);
    sync_error = ENOSPC;
    assert(nds_fs_sync(id) == -13);
    sync_error = 0;
    assert(nds_fs_sync(id) == 0 && syncs == 2 && nds_fs_close(id) == 0);
    assert(nds_fs_sync(id) == -2 && nds_fs_write(id, -1, NULL, 0) == -2);

    length = 8;
    id = writer("file", 5);
    assert(nds_fs_write(id, 0, NULL, 0) == -3 && nds_fs_write(id, 0, data, 1) == -3);
    assert(nds_fs_write(id, -1, data, 3) == 3 && nds_fs_size(id) == 11);
    full_write = writes + 2;
    assert(nds_fs_write(id, -1, data + 3, 3) == -13 && nds_fs_size(id) == 13);
    assert(nds_fs_write(id, -1, data + 5, 1) == 1 && !memcmp(medium + 8, data, 6));
    close_error = EIO;
    assert(nds_fs_close(id) == -5 && nds_fs_write(id, -1, data, 1) == -2);
    close_error = 0;
    length = INT32_MAX;
    id = writer("file", 5);
    assert(nds_fs_write(id, -1, data, 1) == -8 && nds_fs_close(id) == 0);
    length = 8;
}

#define NAME(s) (const uint8_t *)(s), (sizeof(s) - 1)
static void changes(void) {
    assert(nds_fs_remove(NAME("nitro:/file")) == -16);
    assert(nds_fs_remove(NAME("sd:/")) == -6 && nds_fs_remove(NAME("dir")) == -6);
    assert(nds_fs_remove(NAME("missing")) == -1 && nds_fs_remove(NAME("f\0ile")) == -3);
    assert(nds_fs_rename(NAME("nitro:/file"), NAME("dest")) == -16);
    assert(nds_fs_rename(NAME("sd:/tmp"), NAME("nitro:/dest")) == -16);
    assert(nds_fs_rename(NAME("sd:/tmp"), NAME("a\0b")) == -3 && !replaces && !removes);
    assert(nds_fs_rename(NAME("sd:/tmp"), NAME("fat:/dest")) == -15);
    path_error = EBUSY;
    assert(nds_fs_remove(NAME("file")) == -14 && nds_fs_rename(NAME("sd:/tmp"), NAME("dest")) == -14);
    path_error = 0;
    assert(nds_fs_remove(NAME("file")) == 0 && nds_fs_rename(NAME("sd:/tmp"), NAME("dest")) == 0);
    assert(removes == 2 && replaces == 3);
}

static void slots(void) {
    int32_t ids[8];
    for (int i = 0; i < 8; i++) {
        ids[i] = start(i & 1 ? "nitro:/file" : "./file");
        assert(ids[i] > 32 && (!i || ids[i] > ids[i - 1]));
    }
    assert(start("file") == -4 && writer("file", 4) == -4 && length == 8);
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
    modes();
    writing();
    changes();
    slots();
    assert(!held && opens == closes && cards == 1 && roms == 2);
    puts("ARM9 FileShim: ok");
}
