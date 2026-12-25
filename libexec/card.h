// The core asks the frontend for a libretro filesystem. Only the card image is special:
// all opens see the same private mapping in this process, each at its own file position.
// The rest (the card index, files imported/exported by the core, firmware, ...) lives
// in the usual temporary folder. Neither the cache nor the caller's card is writable.
#include <libretro.h>
#include <sys/mman.h>

static char image_path[PATH_MAX];
static unsigned char *image;
static int64_t capacity;
static bool opened_image;

typedef struct retro_vfs_file_handle {
    int fd;  // -1 for the image
    int64_t pos;
    char name[];
} File;

static const char *file_path(File *f) { return f->name; }

static File *file_open(const char *path, unsigned mode, unsigned hints) {
    (void)hints;
    File *f = malloc(sizeof *f + strlen(path) + 1);
    if (!f) return NULL;
    strcpy(f->name, path);
    if (!strcmp(path, image_path)) {
        f->fd = -1;
        f->pos = 0;
        opened_image = true;
    } else {
        int flags = (mode & RETRO_VFS_FILE_ACCESS_WRITE) ? O_RDWR | O_CREAT : O_RDONLY;
        if (flags & O_CREAT && !(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)) flags |= O_TRUNC;
        f->fd = open(path, flags | O_CLOEXEC, 0600);
        if (f->fd < 0) { free(f); return NULL; }
    }
    return f;
}
static int file_close(File *f) {
    int status = f->fd < 0 ? 0 : close(f->fd);
    free(f);
    return status;
}
static int64_t file_size(File *f) {
    struct stat s;
    return f->fd < 0 ? capacity : fstat(f->fd, &s) == 0 ? s.st_size : -1;
}
static int64_t file_tell(File *f) { return f->fd < 0 ? f->pos : lseek(f->fd, 0, SEEK_CUR); }
static int64_t file_seek(File *f, int64_t by, int origin) {
    if (f->fd >= 0) return lseek(f->fd, by, origin) < 0 ? -1 : 0;
    int64_t from;
    switch (origin) {
    case RETRO_VFS_SEEK_POSITION_START: from = 0; break;
    case RETRO_VFS_SEEK_POSITION_CURRENT: from = f->pos; break;
    case RETRO_VFS_SEEK_POSITION_END: from = capacity; break;
    default: return -1;
    }
    if (by < -from || by > capacity - from) return -1;
    f->pos = from + by;
    return 0;
}
static int64_t file_read(File *f, void *to, uint64_t n) {
    if (f->fd >= 0) return read(f->fd, to, n);
    if (n > (uint64_t)(capacity - f->pos)) n = capacity - f->pos;
    memcpy(to, image + f->pos, n);
    f->pos += n;
    return n;
}
static int64_t file_write(File *f, const void *from, uint64_t n) {
    if (f->fd >= 0) return write(f->fd, from, n);
    if (n > (uint64_t)(capacity - f->pos)) return -1;
    memcpy(image + f->pos, from, n);
    f->pos += n;
    return n;
}
static int file_flush(File *f) { (void)f; return 0; } // no buffering
static int64_t file_truncate(File *f, int64_t n) { return f->fd < 0 ? -1 : ftruncate(f->fd, n); }
static int file_stat(const char *path, int32_t *size) {
    struct stat s;
    if (stat(path, &s)) return 0;
    if (size) *size = s.st_size;
    return RETRO_VFS_STAT_IS_VALID | (S_ISDIR(s.st_mode) ? RETRO_VFS_STAT_IS_DIRECTORY : 0);
}
static int file_mkdir(const char *path) {
    return !mkdir(path, 0700) ? 0 : errno == EEXIST ? -2 : -1;
}

static bool card_vfs(void *data) {
    // The core uses libretro-common's own directory routines for unset callbacks.
    static struct retro_vfs_interface vfs = {
        .get_path = file_path, .open = file_open, .close = file_close, .size = file_size,
        .tell = file_tell, .seek = file_seek, .read = file_read, .write = file_write, .flush = file_flush,
        .remove = remove, .rename = rename, .truncate = file_truncate, .stat = file_stat, .mkdir = file_mkdir,
    };
    struct retro_vfs_interface_info *info = data;
    if (info->required_interface_version > 3) return false;
    info->required_interface_version = 3;
    info->iface = &vfs;
    return true;
}


// A template is a FAT image and the index that melonDS wrote with it. Compute the key
// from the paths and bytes (also the ROM on a DS: direct boot puts it on the DLDI card).
// The core compares sizes and dates with its index. Give the copied files a fixed date
// and recreate just that metadata on every boot, in sparse files. All actual reads on
// the DS come from the FAT image. A fresh file, such as a login, goes in EXTRA only.
#include <dirent.h>
#include <fts.h>
#include <openssl/evp.h>
#include <sys/file.h>

static bool path_name(char *to, const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(to, PATH_MAX, format, ap);
    va_end(ap);
    return n >= 0 && n < PATH_MAX;
}

static bool hash_file(EVP_MD_CTX *hash, const char *path, off_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    unsigned char block[65536];
    bool good = EVP_DigestUpdate(hash, &size, sizeof size);
    ssize_t n = -1;
    while (good && !stopped && (n = read(fd, block, sizeof block)) > 0) {
        good = EVP_DigestUpdate(hash, block, n);
        size -= n;
    }
    close(fd);
    return good && !stopped && !n && !size;
}

static int by_name(const FTSENT **a, const FTSENT **b) { return strcmp((*a)->fts_name, (*b)->fts_name); }

static bool card_key(const char *rom_path, const char *base, const char *sparse, char key[65]) {
    EVP_MD_CTX *hash = EVP_MD_CTX_new();
    if (!hash) return false;
    bool ok = EVP_DigestInit_ex(hash, EVP_sha256(), NULL) &&
        EVP_DigestUpdate(hash, NDS_EMU_CORE, sizeof NDS_EMU_CORE) &&
        EVP_DigestUpdate(hash, &dsi, sizeof dsi);
    if (ok && !dsi) {
        struct stat s;
        const char *name = strrchr(rom_path, '/');
        name = name ? name + 1 : rom_path;
        ok = !stat(rom_path, &s) && EVP_DigestUpdate(hash, name, strlen(name) + 1) &&
            hash_file(hash, rom_path, s.st_size);
    }
    char *roots[] = {(char *)base, NULL};
    FTS *tree = fts_open(roots, FTS_LOGICAL | FTS_NOCHDIR, by_name);
    if (!tree) ok = false;
    size_t prefix = strlen(base);
    while (ok && !stopped) {
        errno = 0;
        FTSENT *e = fts_read(tree);
        if (!e) { ok = !errno; break; }
        if (e->fts_info == FTS_DP) continue;
        const char *name = e->fts_path + prefix;
        bool dir = e->fts_info == FTS_D;
        if ((!dir && (e->fts_info != FTS_F || !e->fts_level)) || strpbrk(name, "\\\r\n\t")) { ok = false; break; }
        char path[PATH_MAX];
        ok = EVP_DigestUpdate(hash, &dir, sizeof dir) && EVP_DigestUpdate(hash, name, strlen(name) + 1)
            && path_name(path, "%s%s", sparse ? sparse : base, name);
        if (!ok) break;
        if (dir) {
            if (sparse) ok = !mkdir(path, 0700);
            continue;
        }
        off_t size = e->fts_statp->st_size;
        ok = size <= UINT32_MAX && hash_file(hash, e->fts_path, size);
        if (ok && sparse) {
            int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0600);
            ok = fd >= 0 && !ftruncate(fd, size);
            if (fd >= 0) close(fd);
        }
        // Without sparse this is the second hash, on our own copy, never the source.
        const struct timespec times[2] = {{946684800, 0}, {946684800, 0}};
        if (ok) ok = !utimensat(AT_FDCWD, path, times, 0);
    }
    if (tree) fts_close(tree);
    unsigned char bytes[32];
    ok = ok && !stopped && EVP_DigestFinal_ex(hash, bytes, NULL);
    EVP_MD_CTX_free(hash);
    if (ok) for (int i = 0; i < 32; i++) sprintf(key + 2 * i, "%02x", bytes[i]);
    return ok;
}

static bool image_size(const char *index) {
    FILE *f = fopen(index, "r");
    if (!f) return false;
    long long size;
    bool ok = fscanf(f, "SIZE %lld", &size) == 1 && size > 0 && !(size % 512);
    fclose(f);
    if (ok) capacity = size;
    return ok;
}

// Publish the pair together after importing the base, without running a single frame.
static bool build_image(const char *rom_path, const char *base, const char *key, const char *cache, const char *dest) {
    char stage[PATH_MAX], slot[PATH_MAX], file[PATH_MAX], index[PATH_MAX], check[65];
    if (!path_name(stage, "%s/new-XXXXXX", cache) || !mkdtemp(stage)) return false;
    const char *save = folder;
    folder = stage;
    bool ok = card_path(slot, stage) && copy_tree(base, slot)
        && card_key(rom_path, slot, NULL, check) && !strcmp(key, check);
    if (ok) {
        const char *error = console_on(NDS_EMU_CORE, rom_path);
        if (error) { fprintf(stderr, "nds-emu: %s\n", error); ok = false; }
        else console_off();
    }
    folder = save;
    struct stat s;
    if (ok) {
        remove_folder(slot);
        ok = path_name(file, "%s.bin", slot) && path_name(index, "%s.idx", file)
            && image_size(index) && !stat(file, &s) && s.st_size > 0 && s.st_size <= capacity
            && !truncate(file, capacity) && !stopped && !rename(stage, dest);
    }
    if (!ok) remove_folder(stage);
    return ok;
}

static const char cache[] = "build/emu-cards";

static bool template_name(const char *name) {
    return strlen(name) == 64 && strspn(name, "0123456789abcdef") == 64;
}
static bool unfinished(const char *name) {
    return !strncmp(name, "new-", 4) && strlen(name) == 10 &&
        strspn(name + 4, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == 6;
}

// A writer may have died during import or just after publishing a third card.
static bool needs_cleanup(DIR *cards) {
    int count = 0;
    struct dirent *e;
    while ((e = readdir(cards)))
        if (unfinished(e->d_name) || (template_name(e->d_name) && ++count > 2)) return true;
    return false;
}

// Even a SIGKILL during removal must not leave a half-deleted image under a usable key.
static bool retire_card(const char *path) {
    char trash[PATH_MAX];
    return path_name(trash, "%s/new-XXXXXX", cache) && mkdtemp(trash) &&
        !rename(path, trash) && remove_folder(trash);
}

// Under the exclusive lock, discard abandoned imports. After publication, keep the
// current card and the most recently used other one. Unlinking leaves mappings alive.
static bool tidy_cards(DIR *cards, const char *current) {
    char keep[PATH_MAX] = "";
    struct timespec used = {0};
    rewinddir(cards);
    while (!stopped) {
        errno = 0;
        struct dirent *e = readdir(cards);
        if (!e) return !errno;
        const char *name = e->d_name;
        if (current ? (!template_name(name) || !strcmp(name, current)) : !unfinished(name)) continue;
        char path[PATH_MAX];
        struct stat s;
        if (!path_name(path, "%s/%s", cache, name) || lstat(path, &s)) return false;
        if (!S_ISDIR(s.st_mode)) continue;
        if (!current) {
            if (!remove_folder(path)) return false;
        } else if (!*keep || s.st_mtim.tv_sec > used.tv_sec ||
                   (s.st_mtim.tv_sec == used.tv_sec && s.st_mtim.tv_nsec > used.tv_nsec)) {
            if (*keep && !retire_card(keep)) return false;
            strcpy(keep, path);
            used = s.st_mtim;
        } else if (!retire_card(path)) return false;
    }
    return false;
}

static bool map_card(const char *dest, const char *slot) {
    struct stat s;
    char file[PATH_MAX], index[PATH_MAX], local[PATH_MAX];
    if (!path_name(file, "%s/melonDS DS/%s_sd_card.bin", dest, dsi ? "dsi" : "dldi")
        || !path_name(index, "%s.idx", file) || !path_name(image_path, "%s.bin", slot)
        || !path_name(local, "%s.idx", image_path) || !image_size(index) || stat(index, &s)
        || !copy_file(index, local, s.st_size)) return false;
    // path_is_valid must see a card before the core decides whether to format one.
    int fd = open(image_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    close(fd);
    fd = open(file, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    bool good = !fstat(fd, &s) && s.st_size == capacity;
    if (good) image = mmap(NULL, capacity, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    if (!good || image == MAP_FAILED) return false;
    provide_vfs = card_vfs;
    return true;
}

static bool replay_card(const char *rom_path, const char *from, const char *extra, const char *slot) {
    if (mkdir("build", 0700) && errno != EEXIST) return false;
    if (mkdir(cache, 0700) && errno != EEXIST) return false;
    struct stat s;
    if (lstat(cache, &s) || !S_ISDIR(s.st_mode) || s.st_uid != geteuid() || (s.st_mode & 077)) return false;
    char base[PATH_MAX], real_cache[PATH_MAX], key[65], dest[PATH_MAX];
    if (!realpath(from, base) || !realpath(cache, real_cache)) return false;
    size_t n = strlen(base);
    if (n == 1 || (!strncmp(real_cache, base, n) && (!real_cache[n] || real_cache[n] == '/'))
        || (!strncmp(slot, base, n) && slot[n] == '/')) return false;
    if (!card_key(rom_path, base, slot, key) || !path_name(dest, "%s/%s", cache, key)
        || (extra && !copy_tree(extra, slot))) return false;

    // A hit takes a shared lock from lookup through the index copy and mmap. Upgrading
    // can drop that lock, so look again before building. No lock lasts into playback.
    DIR *cards = opendir(cache);
    if (!cards) return false;
    waiting_for_card = 1;
    unsigned remaining = alarm(card_queue);
    bool ok = !flock(dirfd(cards), LOCK_SH);
    bool writer = ok && (stat(dest, &s) || needs_cleanup(cards));
    if (writer) ok = !flock(dirfd(cards), LOCK_EX);
    waiting_for_card = 0;
    if (ok && !stopped) {
        alarm(remaining ? remaining : 1);
        if (writer) {
            ok = tidy_cards(cards, NULL) && (!stat(dest, &s) || build_image(rom_path, base, key, real_cache, dest))
                && tidy_cards(cards, key);
        }
        struct timespec times[2] = {{.tv_nsec = UTIME_OMIT}};
        ok = ok && map_card(dest, slot) && !clock_gettime(CLOCK_REALTIME, &times[1])
            && !utimensat(AT_FDCWD, dest, times, AT_SYMLINK_NOFOLLOW);
    }
    closedir(cards);
    return ok && !stopped;
}
