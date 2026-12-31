// Mounted volumes and FileShim, shared by the ARM9 and tests/fs-reader.c.
#pragma once
#include <errno.h>
#include <stdint.h>

#define PATH 512

// nitroFSInit changes the current drive. Serialize both initializations and keep
// the lock through path resolution. Never wait for copy or network workers here.
static comutex_t files_busy;
static int card_state; // 0 unknown, 1 ready, 2 missing
static bool mount_card(void) {
    if (!card_state) card_state = fatInitDefault() ? 1 : 2;
    return card_state == 1;
}
bool card_ready(void) {
    comutex_acquire(&files_busy);
    bool ok = mount_card();
    comutex_release(&files_busy);
    return ok;
}

// nitroFSInit gives the ROM's file a table of where its parts are, with room for 255, and does not look at
// whether it fit. One cut short stays on the file, and reads past its end fail or worse. So link.blood has its
// call come here, to tell and, the second time, to leave the file without a table.
static bool rom_cut_short, rom_no_table;
int __real_fatInitLookupCache(int file, uint32_t room);
int __wrap_fatInitLookupCache(int file, uint32_t room) {
    if (rom_no_table) return FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY;
    int problem = __real_fatInitLookupCache(file, room);
    rom_cut_short = problem && problem != FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY;
    return problem;
}
static bool rom_open(const char *back) {
#ifdef NDS_LAB
    bool ok = nitroFSInit("sd:/lab/run.nds"); // Unlaunch gives no argv
#else
    bool ok = nitroFSInit(NULL);
#endif
    // NitroFS moved to nitro:/. A failed restore must not redirect card paths
    // (including the save) to files in the ROM.
    if (back) card_state = chdir(back) == 0 ? 1 : 2;
    return ok;
}

// The files a game keeps in assets/files, read from its own ROM.
static bool mount_rom(void) {
    static int state; // 0 unknown, 1 ready, 2 missing
    if (state) return state == 1;
    static char here[PATH]; // files_busy protects this scratch space; keep it off the ARM9 stack
    bool back = mount_card();
    if (back && !getcwd(here, sizeof(here))) return false;
    bool ok = rom_open(back ? here : NULL);
    if (rom_cut_short) {
        rom_no_table = true;
        ok = nitroFSExit() && rom_open(back ? here : NULL); // closing takes its table away
        rom_no_table = false;
    }
    state = ok ? 1 : 2;
    return ok;
}
bool rom_ready(void) {
    comutex_acquire(&files_busy);
    bool ok = mount_rom();
    comutex_release(&files_busy);
    return ok;
}

// A missing table only slows down seeks. A partial one stays attached until
// close and makes later seeks unsafe. Both readers reopen once without a table.
static bool file_table_short(int fd, const char *path) {
    if (!strncmp(path, "nitro:", 6)) return false;
    int problem = __real_fatInitLookupCache(fd, 4096);
    return problem && problem != FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY;
}

// FileShim in sdk/nds/hardware.blood. Keep these codes in step with fs.blood:
// libc's errno values differ between the console and the host.
enum {
    FS_MISSING = -1, FS_BAD_FD = -2, FS_INVALID = -3, FS_FULL = -4, FS_IO = -5,
    FS_DIR = -6, FS_DENIED = -7, FS_LARGE = -8, FS_NOT_DIR = -9, FS_MEMORY = -10, FS_UNSUPPORTED = -11,
    FS_EXISTS = -12, FS_NO_SPACE = -13, FS_BUSY = -14, FS_CROSS_DEVICE = -15,
    FS_READ_ONLY = -16, FS_NOT_EMPTY = -17,
    FS_SLOTS = 8, FS_LAST = 0x3fffffff
};
static int32_t fs_error(int e) {
    switch (e) {
        case ENOENT: return FS_MISSING;
        case EBADF: return FS_BAD_FD;
        case EINVAL: case ENAMETOOLONG: return FS_INVALID;
        case EMFILE: case ENFILE: case ENOSR: return FS_FULL;
        case EISDIR: return FS_DIR;
        case EACCES: case EPERM: return FS_DENIED;
        case EFBIG: case EOVERFLOW: return FS_LARGE;
        case ENOTDIR: return FS_NOT_DIR;
        case ENOMEM: return FS_MEMORY;
        case ENOTSUP: case ENOSYS: return FS_UNSUPPORTED;
        case EEXIST: return FS_EXISTS;
        case ENOSPC: return FS_NO_SPACE;
        case EBUSY: return FS_BUSY;
        case EXDEV: return FS_CROSS_DEVICE;
        case EROFS: return FS_READ_ONLY;
        case ENOTEMPTY: return FS_NOT_EMPTY;
        default: return FS_IO;
    }
}

// Separate from sockets, libnds FAT and NitroFS descriptors and nds.Files' 1..8. Never wrap
// the generation: a stale copy must not close a new file in the same slot.
typedef struct { int fd, flags; int32_t token, size, cursor; } FsFile;
static FsFile fs_files[FS_SLOTS];
static int32_t fs_last = 0x34000000;

static FsFile *fs_find(int32_t token) {
    if (token <= 0) return NULL;
    for (int i = 0; i < FS_SLOTS; i++) if (fs_files[i].token == token) return &fs_files[i];
    return NULL;
}

static int32_t fs_regular(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) return fs_error(errno);
    if (S_ISDIR(st.st_mode)) return FS_DIR;
    if (!S_ISREG(st.st_mode)) return FS_UNSUPPORTED;
    // On ARM9 the upper half of FAT's size range appears as negative off_t.
    if ((uint64_t)st.st_size > INT32_MAX) return FS_LARGE;
    return st.st_size;
}

// NitroFS can resolve file/child to file itself. Check the parent for nested
// paths. The size and type of an opened file always come from its descriptor.
static int32_t fs_parent(char *path, char *local) {
    char *slash = strrchr(local, '/');
    if (!slash || slash == local) return 0;
    *slash = 0;
    struct stat st;
    int32_t status = stat(path, &st) < 0 ? fs_error(errno) : S_ISDIR(st.st_mode) ? 0 : FS_NOT_DIR;
    *slash = '/';
    return status;
}

// Keep both names off the ARM9 stack. files_busy covers paths through the last
// device operation, including a reader's fallback reopen.
static char fs_name[PATH];
static int32_t fs_prepare(char *path, const uint8_t *bytes, uint32_t len, bool writing) {
    if (!bytes || !len || len >= PATH || memchr(bytes, 0, len)) return FS_INVALID;
    memcpy(path, bytes, len);
    path[len] = 0;
    bool nitro = !strncmp(path, "nitro:/", 7);
    char *local = path;
    if (nitro) local += 6;
    else if (!strncmp(path, "sd:/", 4)) local += 3;
    else if (!strncmp(path, "fat:/", 5)) local += 4;
    if (strchr(local, ':')) return FS_INVALID;
    if (nitro && writing) return FS_READ_ONLY;
    if (!strcmp(local, "/")) return FS_DIR;
    if (!(nitro ? mount_rom() : mount_card())) return FS_IO;
    bool trailing = local[strlen(local) - 1] == '/';
    if (nitro || trailing) {
        int32_t status = fs_parent(path, local);
        if (status < 0) return status;
        if (trailing) return FS_DIR;
    }
    // FatFs also accepts a backslash as a separator.
    if (writing && path[len - 1] == '\\') return FS_DIR;
    return 0;
}

static int32_t fs_start(char *path, int flags) {
    int i = 0;
    while (i < FS_SLOTS && fs_files[i].token) i++;
    if (i == FS_SLOTS || fs_last == FS_LAST) return FS_FULL;
    // FatFs fast seek tables prevent file expansion.
    for (bool cache = flags == O_RDONLY; ; cache = false) {
        int fd = open(path, flags, 0666);
        if (fd < 0) {
            // Both drivers can report a directory as missing; FatFs can also
            // report access denied when creating over a directory.
            int e = errno;
            struct stat st;
            if ((e == ENOENT || e == EACCES) && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return FS_DIR;
            if (e == ENOENT && strncmp(path, "nitro:", 6)) {
                char *colon = strchr(path, ':');
                if (fs_parent(path, colon ? colon + 1 : path) == FS_NOT_DIR) return FS_NOT_DIR;
            }
            return fs_error(e);
        }
        int32_t size = fs_regular(fd);
        if (size < 0) { close(fd); return size; }
        if (!cache || !file_table_short(fd, path)) {
            fs_files[i] = (FsFile){.fd = fd, .flags = flags, .token = ++fs_last, .size = size};
            return fs_last;
        }
        if (close(fd) != 0) return fs_error(errno);
    }
}

static int32_t fs_open(const uint8_t *path, uint32_t len, int flags) {
    comutex_acquire(&files_busy);
    int32_t result = fs_prepare(fs_name, path, len, flags != O_RDONLY);
    if (!result) result = fs_start(fs_name, flags);
    comutex_release(&files_busy);
    return result;
}

int32_t nds_fs_open(const uint8_t *path, uint32_t len) {
    return fs_open(path, len, O_RDONLY);
}

int32_t nds_fs_open_write(const uint8_t *path, uint32_t len, int32_t mode) {
    // In the order of the FileShim modes in fs.blood.
    static const int flags[] = {
        O_WRONLY, O_RDWR, O_RDWR | O_CREAT, O_WRONLY | O_CREAT | O_TRUNC,
        O_WRONLY | O_CREAT | O_APPEND, O_WRONLY | O_CREAT | O_EXCL,
        O_RDWR | O_CREAT | O_EXCL, O_RDWR | O_CREAT | O_TRUNC
    };
    if (mode < 1 || mode > 8) return FS_INVALID;
    return fs_open(path, len, flags[mode - 1]);
}

int32_t nds_fs_size(int32_t token) {
    comutex_acquire(&files_busy);
    FsFile *file = fs_find(token);
    int32_t result = file ? file->size : FS_BAD_FD;
    comutex_release(&files_busy);
    return result;
}

// FatFs locks out other writers until close. Only the recorded end is EOF. Each
// operation seeks afresh, including a retry after a partially completed read.
static int32_t fs_read(FsFile *file, int32_t at, uint8_t *out, uint32_t room) {
    if (!file || (file->flags & O_WRONLY)) return FS_BAD_FD;
    if (at < -1 || (!out && room)) return FS_INVALID;
    int32_t pos = at < 0 ? file->cursor : at;
    if (pos >= file->size || !room) return 0;
    uint32_t left = file->size - pos;
    if (room > left) room = left;
    off_t where = lseek(file->fd, pos, SEEK_SET);
    if (where != pos) return where < 0 ? fs_error(errno) : FS_IO;
    uint32_t done = 0;
    while (done < room) {
        ssize_t n = read(file->fd, out + done, room - done);
        if (n <= 0) return n < 0 ? fs_error(errno) : FS_IO;
        done += n;
    }
    if (at < 0) file->cursor += done;
    return done;
}

int32_t nds_fs_read(int32_t token, int32_t at, uint8_t *out, uint32_t room) {
    comutex_acquire(&files_busy);
    int32_t result = fs_read(fs_find(token), at, out, room);
    comutex_release(&files_busy);
    return result;
}

// FatFs may extend a writable file on seek without clearing the gap, or
// silently stop short on a full card. Seek no further than EOF and write
// zeros ourselves. Keep each successful prefix even if a later write fails.
static int32_t fs_write(FsFile *file, int32_t at, const uint8_t *data, uint32_t len) {
    if (!file || file->flags == O_RDONLY) return FS_BAD_FD;
    bool append = file->flags & O_APPEND;
    if (at < -1 || (append && at >= 0) || (!data && len)) return FS_INVALID;
    if (!len) return 0;
    int32_t pos = at < 0 ? file->cursor : at;
    if (append) pos = file->size;
    if (len > (uint32_t)(INT32_MAX - pos)) return FS_LARGE;
    int32_t end = pos + (int32_t)len;
    int32_t offset = pos > file->size ? file->size : pos;
    off_t where = lseek(file->fd, offset, SEEK_SET);
    if (where != offset) return where < 0 ? fs_error(errno) : FS_IO;

    static const uint8_t zeros[512];
    while (offset < end) {
        bool gap = offset < pos;
        uint32_t count = gap ? pos - offset : end - offset;
        if (gap && count > sizeof zeros) count = sizeof zeros;
        ssize_t n = write(file->fd, gap ? zeros : data + (offset - pos), count);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return fs_error(errno);
        if (!n) return FS_NO_SPACE; // FatFs can report a full card as a successful short write.
        if ((size_t)n > count) return FS_IO;
        offset += n;
        if (offset > file->size) file->size = offset;
        if (at < 0) file->cursor = offset;
    }
    return len;
}

int32_t nds_fs_write(int32_t token, int32_t at, const uint8_t *data, uint32_t len) {
    comutex_acquire(&files_busy);
    int32_t result = fs_write(fs_find(token), at, data, len);
    comutex_release(&files_busy);
    return result;
}

int32_t nds_fs_sync(int32_t token) {
    comutex_acquire(&files_busy);
    FsFile *file = fs_find(token);
    int32_t result = FS_BAD_FD;
    if (file) result = fsync(file->fd) == 0 ? 0 : fs_error(errno);
    comutex_release(&files_busy);
    return result;
}

int32_t nds_fs_remove(const uint8_t *path, uint32_t len) {
    comutex_acquire(&files_busy);
    int32_t result = fs_prepare(fs_name, path, len, true);
    // FatFs unlink can remove empty directories too. Only remove regular files.
    if (!result) {
        struct stat st;
        if (stat(fs_name, &st) < 0) result = fs_error(errno);
        else if (S_ISDIR(st.st_mode)) result = FS_DIR;
        else if (!S_ISREG(st.st_mode)) result = FS_UNSUPPORTED;
        else if (unlink(fs_name) < 0) result = fs_error(errno);
    }
    comutex_release(&files_busy);
    return result;
}

// Patched libnds resolves the drives and performs the replacement in FatFs.
int nds_fat_replace(const char *from, const char *to);
int32_t nds_fs_rename(const uint8_t *from, uint32_t from_len, const uint8_t *to, uint32_t to_len) {
    static char dest[PATH];
    comutex_acquire(&files_busy);
    int32_t result = fs_prepare(fs_name, from, from_len, true);
    if (!result) result = fs_prepare(dest, to, to_len, true);
    if (!result && nds_fat_replace(fs_name, dest) < 0) result = fs_error(errno);
    comutex_release(&files_busy);
    return result;
}

int32_t nds_fs_close(int32_t token) {
    comutex_acquire(&files_busy);
    FsFile *file = fs_find(token);
    int32_t result = FS_BAD_FD;
    if (file) {
        file->token = 0; // close consumes the token even on failure
        result = close(file->fd) == 0 ? 0 : fs_error(errno);
    }
    comutex_release(&files_busy);
    return result;
}
