// Host regression for the patched libnds. No emulator, SD image or ROM.
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "ff.h"
#include "diskio.h"

#if FF_FS_LOCK < 16
#error The two Blood providers can each open eight files
#endif
int nds_fat_replace(const char *, const char *);

/* The ARM port aliases ff_memalloc(UINT) to malloc(size_t). On a 64-bit
   host those declarations conflict, so use the FatFs allocator hooks. */
void *ff_memalloc(UINT size) { return malloc(size); }
void ff_memfree(void *p) { free(p); }

// Substitute only the ARM9 pointer packing. Exercise the real libnds adapters.
static FIL *descriptor;
static int FD_FAT_PACK(FIL *fp) { descriptor = fp; return 1; }
static FIL *FD_FAT_UNPACK(int fd) { assert(fd == 1); return descriptor; }
#include "adapters.h"

enum { sectors = 256, bytes = 512 };
static BYTE disk[sectors][bytes];
static FATFS volume;
static int locks[FF_VOLUMES + 1], ops, fail, late, writes;
PARTITION VolToPart[FF_VOLUMES] = {{0, 0}, {1, 0}};

int ff_mutex_create(int n) { assert(!locks[n]); return 1; }
void ff_mutex_delete(int n) { assert(!locks[n]); }
int ff_mutex_take(int n) { assert(!locks[n]); locks[n] = 1; return 1; }
void ff_mutex_give(int n) { assert(locks[n]); locks[n] = 0; }
DWORD get_fattime(void) { return 0x5a210000; }
DSTATUS disk_initialize(BYTE drive) { assert(!drive); return 0; }
DSTATUS disk_status(BYTE drive) { assert(!drive); return 0; }

DRESULT disk_read(BYTE drive, BYTE *buf, LBA_t sector, UINT count)
{
    assert(locks[0] && !(drive & 0x7f) && sector + count <= sectors);
    if (++ops == fail) return RES_ERROR;
    memcpy(buf, disk[sector], bytes * count);
    return RES_OK;
}

DRESULT disk_write(BYTE drive, const BYTE *buf, LBA_t sector, UINT count)
{
    assert(locks[0] && !drive && sector + count <= sectors);
    writes++;
    int error = ++ops == fail;
    if (!error || late) memcpy(disk[sector], buf, bytes * count);
    return error ? RES_ERROR : RES_OK;
}

DRESULT disk_ioctl(BYTE drive, BYTE cmd, void *buf)
{
    assert(locks[0] && !drive && cmd == CTRL_SYNC && !buf);
    return ++ops == fail ? RES_ERROR : RES_OK;
}

static void mount_disk(void)
{
    assert(f_mount(&volume, "fat:", 1) == FR_OK);
    assert(!locks[0] && !locks[FF_VOLUMES]);
}

static void format(void)
{
    // FAT12 superfloppy, two mirrored FATs, four sectors of root entries.
    memset(disk, 0, sizeof disk);
    BYTE *boot = disk[0];
    boot[0] = 0xeb;
    boot[12] = 2; boot[13] = 1; boot[14] = 1;
    boot[16] = 2; boot[17] = 64; boot[20] = 1;
    boot[21] = 0xf8; boot[22] = 1;
    boot[510] = 0x55; boot[511] = 0xaa;
    for (int i = 1; i <= 2; i++) {
        disk[i][0] = 0xf8;
        disk[i][1] = disk[i][2] = 0xff;
    }
    mount_disk();
    assert(f_chdrive("fat:") == FR_OK);
}

static void put(const char *name, const char *value)
{
    FIL file;
    UINT n;
    assert(f_open(&file, name, FA_WRITE | FA_CREATE_NEW) == FR_OK);
    assert(f_write(&file, value, strlen(value), &n) == FR_OK && n == strlen(value));
    assert(f_close(&file) == FR_OK);
}

static void expect(const char *name, const char *value)
{
    FIL file;
    char buf[32];
    UINT n;
    assert(f_open(&file, name, FA_READ) == FR_OK);
    assert(f_read(&file, buf, sizeof buf, &n) == FR_OK && n == strlen(value));
    assert(!memcmp(buf, value, n));
    assert(f_close(&file) == FR_OK);
}

static const char temp[] = "work/temporary-file.tmp";
static const char dest[] = "Final Save.dat";

static unsigned cluster(unsigned cl)
{
    unsigned i = cl + cl / 2;
    unsigned pair = disk[1][i] | (disk[1][i + 1] << 8);
    return (cl & 1) ? pair >> 4 : pair & 0xfff;
}

// Replay every disk operation as a failure. An SD write may report failure
// before or after storing the sector. Simulate Blood's automatic temp cleanup.
static int exercise(int existing, int fault, int completed)
{
    FIL other;
    FILINFO src, dst, after;
    format();
    assert(f_mkdir("work") == FR_OK);
    put(temp, "fresh data");
    if (existing) {
        put(dest, "old");
        assert(f_stat(dest, &dst) == FR_OK);
    }
    assert(f_stat(temp, &src) == FR_OK);
    assert(f_open(&other, "other", FA_WRITE | FA_CREATE_NEW) == FR_OK);
    assert(f_sync(&other) == FR_OK);
    ops = writes = 0;
    fail = fault;
    late = completed;
    int result = nds_fat_replace(temp, existing ? dst.altname : dest);
    int count = ops;
    fail = 0;
    assert(!locks[0] && !locks[FF_VOLUMES]);
    if (!fault) {
        assert(result == 0);
        assert(f_stat(temp, &after) == FR_NO_FILE);
        assert(f_stat(dest, &after) == FR_OK && after.fclust == src.fclust);
        assert(!strcmp(after.fname, dest));
        if (existing) {
            assert(!strcmp(after.altname, dst.altname));
            assert(cluster(dst.fclust) == 0);
        }
        assert(!memcmp(disk[1], disk[2], bytes));
    } else {
        assert(result == -1 && errno == EIO);
        if (writes) assert(volume.blocked);
        if (volume.blocked) {
            UINT n;
            FATFS *fs = &volume;
            DWORD free_count;
            assert(f_unlink(temp) == FR_DISK_ERR);
            FIL fresh;
            assert(f_open(&fresh, dest, FA_WRITE | FA_CREATE_ALWAYS) == FR_DISK_ERR);
            assert(f_getfree(NULL, &free_count, &fs) == FR_DISK_ERR);
            assert(ops == count);
            // The handle opened before replacement must also be unable to flush.
            assert(f_write(&other, "x", 1, &n) == FR_DISK_ERR);
            assert(f_sync(&other) == FR_DISK_ERR && ops == count);
        } else {
            assert(f_unlink(temp) == FR_OK);
        }
    }
    if (!volume.blocked) assert(f_close(&other) == FR_OK);
    mount_disk();
    FRESULT found = f_stat(dest, &after);
    if (found == FR_OK) {
        assert(cluster(after.fclust) >= 0xff8);
        if (after.fclust == src.fclust) expect(dest, "fresh data");
        else {
            assert(existing && fault && after.fclust == dst.fclust);
            expect(dest, "old");
        }
    } else {
        assert(!existing && fault && found == FR_NO_FILE);
    }
    return count;
}

static void semantics(void)
{
    FIL first, second;
    FILINFO info;
    format();
    assert(f_mkdir("work") == FR_OK);
    put(temp, "new");
    put(dest, "old");
    assert(f_stat(dest, &info) == FR_OK && info.altname[0]);
    assert(nds_fat_replace(dest, info.altname) == 0);
    assert(nds_fat_replace(dest, "fat:/FINAL SAVE.DAT") == 0);
    assert(f_rename(temp, dest) == FR_EXIST);
    assert(nds_fat_replace(temp, "sd:/target") == -1 && errno == EXDEV);
    assert(f_chdrive("sd:") == FR_OK);
    assert(nds_fat_replace("fat:/a", "b") == -1 && errno == EXDEV);
    assert(nds_fat_replace("a", "0:/b") == -1 && errno == EXDEV);
    assert(f_chdrive("fat:") == FR_OK);
    assert(nds_fat_replace("work", dest) == -1 && errno == EISDIR);
    assert(nds_fat_replace(temp, "work") == -1 && errno == EISDIR);
    assert(nds_fat_replace(temp, "missing/a") == -1 && errno == ENOENT);
    assert(nds_fat_replace(temp, "Final Save.dat/child") == -1 && errno == ENOTDIR);
    assert(f_open(&first, dest, FA_READ) == FR_OK);
    assert(f_open(&second, info.altname, FA_READ) == FR_OK);
    assert(f_close(&first) == FR_OK);
    assert(nds_fat_replace(temp, dest) == -1 && errno == EBUSY);
    assert(fat_open(dest, O_RDWR | O_CREAT | O_EXCL, 0) == -1 && errno == EEXIST);
    assert(fat_open(dest, O_WRONLY | O_CREAT | O_TRUNC, 0) == -1 && errno == EBUSY);
    assert(f_close(&second) == FR_OK);
    assert(f_open(&first, temp, FA_WRITE) == FR_OK);
    assert(nds_fat_replace(temp, dest) == -1 && errno == EBUSY);
    assert(f_unlink(temp) == FR_LOCKED);
    assert(f_close(&first) == FR_OK);
    assert(fat_open(dest, O_WRONLY | O_CREAT | O_EXCL, 0) == -1 && errno == EEXIST);
    expect(dest, "old");
    assert(fat_open("empty", O_RDWR | O_CREAT | O_EXCL, 0) == 1);
    assert(fat_close(1) == 0);
    assert(nds_fat_replace("empty", dest) == 0);
    expect(dest, "");
    assert(nds_fat_replace(temp, dest) == 0);
    expect(dest, "new");
}

static void share_slots(void)
{
    FIL files[FF_FS_LOCK], extra;
    char name[16];
    format();
    for (int i = 0; i < FF_FS_LOCK; i++) {
        snprintf(name, sizeof name, "open%d", i);
        assert(f_open(&files[i], name, FA_WRITE | FA_CREATE_NEW) == FR_OK);
    }
    assert(f_open(&extra, "extra", FA_WRITE | FA_CREATE_NEW) == FR_TOO_MANY_OPEN_FILES);
    for (int i = 0; i < FF_FS_LOCK; i++) assert(f_close(&files[i]) == FR_OK);
    put("extra", "ok");
}

static void close_error(void)
{
    format();
    assert(fat_open("failed", O_CREAT | O_WRONLY, 0) == 1);
    assert(fat_write(1, "x", 1) == 1);
    fail = ops + 1;
    assert(fat_close(1) == -1 && errno == EIO);
    fail = 0;
    assert(f_unlink("failed") == FR_OK); // A failed close cannot leak a share slot.
}

// Start each fault with a fresh file. In particular, a failed directory-sector
// write used to clear FA_MODIFIED: the next sync and close returned success
// without issuing any I/O, even when the directory still recorded zero bytes.
static int sync_fault(int fault, int completed)
{
    format();
    assert(fat_open("flush", O_CREAT | O_EXCL | O_WRONLY, 0) == 1);
    assert(fat_write(1, "abc", 3) == 3);
    int start = ops;
    fail = fault ? start + fault : 0;
    late = completed;
    int result = fat_fsync(1);
    int used = ops - start;
    fail = late = 0;
    if (fault) {
        assert(result == -1 && errno == EIO);
        assert(fat_fsync(1) == -1 && errno == EIO);
        assert(fat_write(1, "x", 1) == -1 && errno == EIO);
        assert(fat_close(1) == -1 && errno == EIO);
        assert(ops == start + used);
    } else {
        assert(result == 0 && used > 0);
        assert(fat_fsync(1) == 0 && fat_close(1) == 0);
        expect("flush", "abc");
    }
    assert(f_unlink("flush") == FR_OK); // Close always releases the share.
    return used;
}

static void sticky_errors(void)
{
    int count = sync_fault(0, 0);
    for (int i = 1; i <= count; i++) {
        sync_fault(i, 0);
        sync_fault(i, 1);
    }

    // An earlier failure in f_write must also reach sync and close.
    format();
    char block[bytes] = {0};
    assert(fat_open("failed", O_CREAT | O_WRONLY, 0) == 1);
    fail = ops + 1;
    assert(fat_write(1, block, sizeof block) == -1 && errno == EIO);
    fail = 0;
    assert(fat_fsync(1) == -1 && errno == EIO);
    assert(fat_close(1) == -1 && errno == EIO);
    assert(f_unlink("failed") == FR_OK);

    // Read failures also set FIL.err. Closing must release the reader even
    // though f_close goes through f_sync on this writable FatFs build.
    format();
    put("read", "abc");
    FIL reader;
    UINT n;
    assert(f_open(&reader, "read", FA_READ) == FR_OK);
    fail = ops + 1;
    assert(f_read(&reader, block, 3, &n) == FR_DISK_ERR);
    fail = 0;
    assert(f_close(&reader) == FR_DISK_ERR);
    assert(f_unlink("read") == FR_OK);
}

static void cross_link(void)
{
    format();
    put("a", "a");
    put("b", "b");
    // Make cluster 3 point to cluster 2, so different heads share a tail.
    assert(cluster(2) == 0xfff && cluster(3) == 0xfff);
    for (int i = 1; i <= 2; i++) {
        disk[i][4] = (disk[i][4] & 15) | 0x20;
        disk[i][5] = 0;
    }
    mount_disk();
    assert(nds_fat_replace("a", "b") == -1 && errno == EIO);
    assert(f_unlink("a") == FR_DISK_ERR);
    assert(cluster(2) == 0xfff && cluster(3) == 2);
}

static void full(void)
{
    format();
    assert(fat_open("large", O_CREAT | O_WRONLY | O_EXCL, 0) == 1);
    static const char data[bytes * sectors];
    ssize_t n = fat_write(1, data, sizeof data);
    assert(n > 0 && (size_t)n < sizeof data);
    assert(fat_write(1, data, 1) == -1 && errno == ENOSPC);
    assert(fat_write(1, data, 0) == 0);
    assert(fat_close(1) == 0);
    assert(f_mkdir("no-room") == FR_NO_SPACE);
    format();
    put("a", "new");
    put("b", "old");
    for (int i = 2; i < 64; i++) {
        char name[12];
        snprintf(name, sizeof name, "file%d", i);
        put(name, "");
    }
    assert(nds_fat_replace("a", "c") == -1 && errno == ENOSPC);
    assert(nds_fat_replace("a", "b") == 0); // Reuse target even in a full root.
    expect("b", "new");
}

int main(void)
{
    semantics();
    full();
    share_slots();
    close_error();
    sticky_errors();
    cross_link();
    for (int exists = 0; exists <= 1; exists++) {
        int count = exercise(exists, 0, 0);
        for (int i = 1; i <= count; i++) {
            exercise(exists, i, 0);
            exercise(exists, i, 1);
        }
    }
    puts("FatFs replacement and fault injection passed");
}
