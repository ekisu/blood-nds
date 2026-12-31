// Files on the card, the clock, the console itself and its cameras.
#include <dirent.h>
#include <fat.h>
#include <fcntl.h>
#include <filesystem.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "runtime.h"
#include "counter.h"

// ---- files ----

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
static bool rom_open(void) {
#ifdef NDS_LAB
    return nitroFSInit("sd:/lab/run.nds"); // Unlaunch gives no argv
#else
    return nitroFSInit(NULL);
#endif
}
#define PATH 512
u32 nds_file_about(const char *path, u32 len, u32 *out, u32 room);

// The files a game keeps in assets/files, read from its own ROM.
bool rom_ready(void) {
    static int state; // 0 unknown, 1 ready, 2 missing
    if (state) return state == 1;
    char here[256];
    bool back = card_ready() && getcwd(here, sizeof(here));
    bool ok = rom_open();
    if (back) chdir(here); // it moved to nitro:/, and paths on the card and the save start from here
    if (rom_cut_short) {
        rom_no_table = true;
        ok = nitroFSExit() && rom_open(); // closing the file is what takes its table away
        rom_no_table = false;
        if (back) chdir(here);
    }
    state = ok ? 1 : 2;
    return ok;
}
static const char *path_in(char room[static PATH], const char *path, u32 len) {
    if (len >= PATH) return NULL;
    memcpy(room, path, len);
    room[len] = 0;
    return (strncmp(room, "nitro:", 6) ? card_ready() : rom_ready()) ? room : NULL;
}
static const char *path_of(const char *path, u32 len) {
    static char room[PATH];
    return path_in(room, path, len);
}
int file_open(const char *path, u32 len, int how) {
    const char *p = path_of(path, len);
    return p ? open(p, how, 0666) : -1;
}
// off_t has 32 bits, so from 2 GB on sizes and places come out negative. As a u32 they are right.
u32 file_seek(int fd, u32 at, int how) { return (u32)lseek(fd, (off_t)at, how); }
u32 nds_file_read(const char *path, u32 len, u32 from, u8 *out, u32 room) {
    int fd = file_open(path, len, O_RDONLY);
    if (fd < 0) return 0;
    u32 n = 0;
    // Asked to go past the end, libnds stays there, and nothing is read
    if (!from || file_seek(fd, from, SEEK_SET) == from)
        for (int k; n < room && (k = read(fd, out + n, room - n)) > 0;) n += k;
    close(fd);
    return n;
}
u32 nds_file_write(const char *path, u32 len, const u8 *data, u32 size, u32 append) {
    const char *p = path_of(path, len);
    FILE *f = p ? fopen(p, append ? "ab" : "wb") : NULL;
    if (!f) return 0;
    bool ok = fwrite(data, 1, size, f) == size;
    return fclose(f) == 0 && ok;
}

// Files that stay open. Without a table of where its parts are, going back in a file on the card
// means following them all from the first one.
#define PARTS_ROOM 4096
static int open_files[8]; // descriptors plus one, or 0
static u32 open_sizes[8];
u32 nds_file_open(const char *path, u32 len) {
    u32 at = 0;
    while (at < 8 && open_files[at]) at++;
    const char *p = at < 8 ? path_of(path, len) : NULL;
    int f = p ? open(p, O_RDONLY) : -1;
    if (f < 0) return 0;
    // Without memory for the table there is none, and reads are only slower. But a table too small for
    // a file in many parts stays on the descriptor, cut short, and reads past its end fail or worse. Only
    // closing takes it away. rom_ready does the same for the ROM.
    if (strncmp(p, "nitro:", 6)) {
        int problem = __real_fatInitLookupCache(f, PARTS_ROOM);
        if (problem && problem != FAT_INIT_LOOKUP_CACHE_OUT_OF_MEMORY) {
            close(f);
            if ((f = open(p, O_RDONLY)) < 0) return 0;
        }
    }
    off_t size = lseek(f, 0, SEEK_END);
    open_files[at] = f + 1;
    open_sizes[at] = size < 0 ? 0 : size;
    return at + 1;
}
u32 nds_file_at(u32 file, u32 from, u8 *out, u32 room) {
    int f = file && file <= 8 ? open_files[file - 1] - 1 : -1;
    if (f < 0 || from > 0x7FFFFFFF || lseek(f, from, SEEK_SET) != (off_t)from) return 0;
    u32 n = 0;
    while (n < room) {
        ssize_t got = read(f, out + n, room - n);
        if (got <= 0) break;
        n += got;
    }
    return n;
}
// Whole pixels only: half of one at the end of the file must not reach the list.
u32 nds_file_pixels(u32 file, u32 from, u16 *out, u32 room) {
    u32 size = file && file <= 8 ? open_sizes[file - 1] : 0, left = from < size ? (size - from) / 2 : 0;
    return nds_file_at(file, from, (u8 *)out, (room < left ? room : left) * 2) / 2;
}
void nds_file_close(u32 file) {
    if (!file || file > 8 || !open_files[file - 1]) return;
    close(open_files[file - 1] - 1);
    open_files[file - 1] = 0;
}

u32 nds_file_remove(const char *path, u32 len) { const char *p = path_of(path, len); return p && remove(p) == 0; }
u32 nds_file_folder(const char *path, u32 len) { const char *p = path_of(path, len); return p && mkdir(p, 0777) == 0; }

// FatFs would put a folder inside itself, where nobody can reach it any more. Each folder on the way
// is compared by where it begins on the card, because the same one has many names there.
static bool into_itself(const char *from, char *to) {
    struct stat it, way;
    if (stat(from, &it) != 0 || !S_ISDIR(it.st_mode)) return false;
    for (char *s = to + 1; (s = strpbrk(s, "/\\")); s++) {
        char was = *s;
        *s = 0;
        bool same = stat(to, &way) == 0 && S_ISDIR(way.st_mode) && way.st_ino == it.st_ino;
        *s = was;
        if (same) return true;
    }
    return false;
}
u32 nds_file_rename(const char *from, u32 from_len, const char *to, u32 to_len) {
    char here[PATH], there[PATH];
    const char *f = path_in(here, from, from_len), *t = path_in(there, to, to_len);
    return f && t && !into_itself(f, there) && rename(f, t) == 0;
}

// ---- a copy that goes by itself ----

#define COPY (64 * 1024)
static struct { volatile u32 state, moved; volatile bool stop; int from, to; u8 *room; } copy;

#define COPY_STACK (8 * 1024)
static int copy_on(void *of) {
    (void)of;
    static u32 most;
    u32 *low = thread_paint(COPY_STACK);
    u32 end = MOVES;
    while (end == MOVES) {
        int n = copy.stop ? -1 : read(copy.from, copy.room, COPY);
        if (n <= 0) end = n == 0 ? MOVED : MOVE_BROKE;
        else if (write(copy.to, copy.room, n) != n) end = MOVE_FULL;
        else copy.moved += n;
        cothread_yield();
    }
    close(copy.from);
    if (close(copy.to) != 0 && end == MOVED) end = MOVE_FULL;
    free(copy.room);
    thread_check("a copy", low, COPY_STACK, &most);
    copy.state = end;
    return 0;
}
u32 nds_file_copy(const char *from, u32 from_len, const char *to, u32 to_len) {
    u32 there[2];
    if (copy.state == MOVES || nds_file_about(to, to_len, there, 2)) return 0;
    copy.from = file_open(from, from_len, O_RDONLY);
    if (copy.from < 0) return 0;
    copy.to = file_open(to, to_len, O_WRONLY | O_CREAT);
    copy.room = memalign(32, COPY);
    copy.moved = 0;
    copy.stop = false;
    copy.state = MOVES;
    if (copy.to >= 0 && copy.room && cothread_create(copy_on, NULL, COPY_STACK, COTHREAD_DETACHED) >= 0) return 1;
    copy.state = 0;
    free(copy.room);
    close(copy.from);
    if (copy.to >= 0) { close(copy.to); nds_file_remove(to, to_len); }
    return 0;
}
u32 nds_file_copied(u32 *out, u32 room) {
    if (room < 1) return 0;
    out[0] = copy.moved;
    return copy.state;
}
void nds_file_copy_stop(void) {
    copy.stop = true;
    while (copy.state == MOVES) cothread_yield();
}

// ---- free space ----

// A card that does not know its free space has to be counted once, which takes seconds, so a thread
// does it. After that the answer is ready.
static volatile enum { NOT_COUNTED, COUNTING, COUNTED } room;
static u64 free_room(void) {
    struct statvfs v;
    return statvfs("/", &v) == 0 ? (u64)v.f_bavail * v.f_frsize : 0;
}
#define ROOM_STACK (8 * 1024)
static int count_room(void *of) {
    (void)of;
    static u32 most;
    u32 *low = thread_paint(ROOM_STACK);
    free_room();
    thread_check("counting the free space", low, ROOM_STACK, &most);
    room = COUNTED;
    return 0;
}
// The bytes, or all ones while they are not known.
u64 nds_file_room(void) {
    if (room == COUNTED) return free_room();
    if (!card_ready()) return 0;
    if (room == NOT_COUNTED) {
        room = COUNTING;
        if (cothread_create(count_room, NULL, ROOM_STACK, COTHREAD_DETACHED) < 0) room = NOT_COUNTED;
    }
    return ~0ull;
}

// Dates are as FAT keeps them: the day in the high half, the time in the low one; 0 is none.
static u32 fat_time(time_t at) {
    struct tm t;
    if (at <= 0 || !gmtime_r(&at, &t) || t.tm_year < 80) return 0;
    return (u32)((t.tm_year - 80) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday) << 16 | (t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2);
}
// 0 when nothing is there, 1 for a file, 2 for a folder. out takes the size and the date.
u32 nds_file_about(const char *path, u32 len, u32 *out, u32 room) {
    struct stat st;
    const char *p = path_of(path, len);
    if (!p || room < 2) return 0;
    out[0] = out[1] = 0;
    if (!strcmp(p, "/")) return 2; // FAT does not describe its root
    if (stat(p, &st) != 0) return 0;
    out[1] = fat_time(st.st_mtime);
    if (S_ISDIR(st.st_mode)) return 2;
    out[0] = st.st_size;
    return 1;
}
u32 nds_file_date(const char *path, u32 len, u32 date) {
    const char *p = path_of(path, len);
    struct tm t = {.tm_year = (date >> 25) + 80, .tm_mon = (int)(date >> 21 & 15) - 1, .tm_mday = date >> 16 & 31,
                   .tm_hour = date >> 11 & 31, .tm_min = date >> 5 & 63, .tm_sec = (date & 31) * 2};
    struct timeval times[2] = {{.tv_sec = mktime(&t)}, {.tv_sec = mktime(&t)}};
    return p && utimes(p, times) == 0;
}

// readdir leaves the date out, and asking for each file's own reads the folder again every time.
// So read it with libnds's FatFs. Its headers are not in the SDK: check this against FILINFO in
// ff.h when BlocksDS changes.
typedef struct {
    u32 size, cluster;
    u16 date, time;
    u16 made_date, made_time;
    u8 attributes, drive;
    char short_name[13], name[256];
} FatInfo;
#define FOLDER 0x10
int libnds_f_readdir(void *dir, FatInfo *info);

// Folders being read, by the number their reader has. The first place is for who reads all at once.
#define LISTS 24
typedef struct { DIR *dir; u32 number; char *rom; } List; // rom: the path of a folder at nitro:/, or NULL
static List lists[LISTS];
static void list_end(List *l) {
    if (l->dir) closedir(l->dir);
    free(l->rom);
    *l = (List){0};
}
static bool list_open(List *l, const char *path, u32 len) {
    list_end(l);
    const char *p = path_of(path, len);
    l->dir = p ? opendir(p) : NULL;
    if (l->dir && !strncmp(p, "nitro:", 6) && !(l->rom = strdup(p))) stop("out of memory", "reading a folder");
    return l->dir != NULL;
}
static bool next_name(List *l, FatInfo *info) {
    if (!l->rom) return libnds_f_readdir(l->dir->dp, info) == 0 && info->name[0];
    struct dirent *e = readdir(l->dir);
    if (!e) return false;
    snprintf(info->name, sizeof(info->name), "%s", e->d_name);
    info->attributes = e->d_type == DT_DIR ? FOLDER : 0;
    // libnds 2.1.0 has a size there too, but another file's in most folders: ask for the file itself
    char path[PATH];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", l->rom, e->d_name);
    info->size = !(info->attributes & FOLDER) && stat(path, &st) == 0 ? st.st_size : 0;
    info->date = info->time = 0;
    return true;
}
// The next name's length, plus 65536 for a folder; 0 at the end. out takes the size and the date, 4
// bytes each, and the name.
static u32 list_next(List *l, u8 *out, u32 room) {
    static FatInfo info;
    while (l->dir && room > 8 && next_name(l, &info)) {
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        u32 n = strlen(info.name), date = (u32)info.date << 16 | info.time;
        if (n > room - 8) n = room - 8;
        memcpy(out, &info.size, 4);
        memcpy(out + 4, &date, 4);
        memcpy(out + 8, info.name, n);
        return n | (info.attributes & FOLDER ? 65536 : 0);
    }
    list_end(l);
    return 0;
}
u32 nds_list(const char *path, u32 len) { return list_open(&lists[0], path, len); }
u32 nds_list_next(u8 *out, u32 room) { return list_next(&lists[0], out, room); }

// The same a piece at a time. When all places are in use, the oldest reader loses its own.
u32 nds_list_start(const char *path, u32 len) {
    static u32 last;
    List *l = &lists[1];
    for (int i = 2; i < LISTS; i++) if (l->dir && (!lists[i].dir || lists[i].number < l->number)) l = &lists[i];
    if (!list_open(l, path, len)) { list_end(l); return 0; }
    return l->number = ++last;
}
static List *list_of(u32 number) {
    for (int i = 1; number && i < LISTS; i++) if (lists[i].number == number) return &lists[i];
    return NULL;
}
// As nds_list_next, or all ones when the place was lost.
u32 nds_list_on(u32 number, u8 *out, u32 room) {
    List *l = list_of(number);
    return l ? list_next(l, out, room) : ~0u;
}
void nds_list_stop(u32 number) {
    List *l = list_of(number);
    if (l) list_end(l);
}
// The short name of what is at the path, when it also has a long one.
int libnds_f_stat(const char *path, FatInfo *info);
u32 nds_file_short_name(const char *path, u32 len, u8 *out, u32 room) {
    static FatInfo info;
    const char *p = path_of(path, len);
    if (!p || !strncmp(p, "nitro:", 6) || libnds_f_stat(p, &info) != 0) return 0;
    u32 n = strlen(info.short_name);
    if (n > room) n = room;
    memcpy(out, info.short_name, n);
    return n;
}

u32 nds_file_count(const char *path, u32 len) {
    static FatInfo info;
    u32 n = 0;
    if (!nds_list(path, len)) return 0;
    while (next_name(&lists[0], &info)) n += strcmp(info.name, ".") && strcmp(info.name, "..");
    list_end(&lists[0]);
    return n;
}

// ---- clock ----

// year, month, day, hour, minute, second, weekday from Sunday
void nds_time(u32 *out, u32 room) {
    time_t now = time(NULL);
    struct tm t;
    if (room < 7 || !gmtime_r(&now, &t)) return;
    u32 v[7] = {t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, t.tm_wday};
    memcpy(out, v, sizeof(v));
}
u64 nds_micros(void) { return counter_micros(systemCounterGetTicks()); }

// ClockShim shares only read-only clock sources. libnds snapshots its 64-bit
// counter with interrupts masked and usleep waits on the calling cothread.
u64 nds_clock_micros_after(u32 wait_us) {
    if (wait_us) {
        alive();
        usleep(wait_us < 2 ? 2 : wait_us); // one microsecond would truncate to zero ticks
    }
    return nds_micros();
}

u32 nds_clock_seconds(void) {
    time_t now = time(NULL); // the same RTC as nds_time, without a zone conversion
    return (u64)now <= UINT32_MAX ? (u32)now : 0;
}

// ---- the console ----

u32 nds_is_dsi(void) { return isDSiMode(); }
u32 nds_battery(void) { u32 b = getBatteryLevel(); return (b & 15) | (b & BIT(7) ? 256 : 0); }
void nds_fast(u32 on) { if (isDSiMode()) setCpuClock(on); }
u32 nds_user_name(u8 *out, u32 room) {
    u32 n = 0;
    for (int i = 0; i < PersonalData->nameLen && i < 10; i++) {
        u16 c = PersonalData->name[i];
        if (n + 3 > room) break;
        if (c < 0x80) out[n++] = c;
        else if (c < 0x800) { out[n++] = 0xC0 | c >> 6; out[n++] = 0x80 | (c & 63); }
        else { out[n++] = 0xE0 | c >> 12; out[n++] = 0x80 | (c >> 6 & 63); out[n++] = 0x80 | (c & 63); }
    }
    return n;
}
u32 nds_birthday(void) { return PersonalData->birthMonth << 8 | PersonalData->birthDay; }

// ---- cameras, DSi only: pictures go to the canvas ----

#define CAMERA_DMA 1
static int camera = -1;

static void camera_wait(void) {
    for (int i = 0; i < 60 && ndmaBusy(CAMERA_DMA); i++) cothread_yield_irq(IRQ_VBLANK);
    cameraStopTransfer();
}
// which: 0 outside, 1 inside
u32 nds_camera_open(u32 which) {
    if (!isDSiMode() || !canvas_on[BOTTOM]) return 0;
    if (camera >= 0) camera_wait();
    else if (!cameraInit()) return 0;
    camera = cameraSelect(which ? CAMERA_INNER : CAMERA_OUTER) ? (int)which : -1;
    return camera >= 0;
}
void nds_camera_close(void) {
    if (camera < 0) return;
    camera_wait();
    cameraDeinit();
    camera = -1;
}
// Put what the camera sees on the canvas. False while no picture arrives.
u32 nds_camera_shoot(void) {
    if (camera < 0 || !canvas_on[BOTTOM]) return 0;
    u16 *to = canvas_rows(BOTTOM, 0, 0);
    DC_FlushRange(to, 256 * 192 * 2);
    if (!cameraStartTransfer(to, MCUREG_APT_SEQ_CMD_PREVIEW, CAMERA_DMA)) return 0;
    for (int i = 0; i < 60 && ndmaBusy(CAMERA_DMA); i++) cothread_yield_irq(IRQ_VBLANK);
    bool done = !ndmaBusy(CAMERA_DMA);
    cameraStopTransfer();
    DC_InvalidateRange(to, 256 * 192 * 2);
    if (done) canvas_rows(BOTTOM, 0, 192);
    return done;
}
