// Files on the card, the clock, the console itself and its cameras.
#include <dirent.h>
#include <fat.h>
#include <fcntl.h>
#include <filesystem.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "runtime.h"

// ---- files ----

// nitroFSInit gives the ROM's file a table of where its parts are, with room for 255, and does not look at
// whether it fit. One cut short stays on the file, and reads past its end fail or worse. So link.sh has its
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
static const char *path_of(const char *path, u32 len) {
    static char room[256];
    if (len >= sizeof(room)) return NULL;
    memcpy(room, path, len);
    room[len] = 0;
    return (strncmp(room, "nitro:", 6) ? card_ready() : rom_ready()) ? room : NULL;
}
// The size in bytes, -1 when there is no such file, -2 for a folder.
s32 nds_file_size(const char *path, u32 len) {
    struct stat st;
    const char *p = path_of(path, len);
    if (!p || stat(p, &st) != 0) return -1;
    return S_ISDIR(st.st_mode) ? -2 : (s32)st.st_size;
}
u32 nds_file_read(const char *path, u32 len, u32 from, u8 *out, u32 room) {
    const char *p = path_of(path, len);
    FILE *f = p ? fopen(p, "rb") : NULL;
    if (!f) return 0;
    u32 n = fseek(f, from, SEEK_SET) == 0 ? fread(out, 1, room, f) : 0;
    fclose(f);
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

static DIR *listing;
u32 nds_list(const char *path, u32 len) {
    if (listing) closedir(listing);
    const char *p = path_of(path, len);
    listing = p ? opendir(p) : NULL;
    return listing != NULL;
}
// The next name's length, plus 65536 for a folder; 0 at the end.
u32 nds_list_next(char *out, u32 room) {
    struct dirent *e;
    while (listing && (e = readdir(listing))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        u32 n = strlen(e->d_name);
        if (n > room) n = room;
        memcpy(out, e->d_name, n);
        return n | (e->d_type == DT_DIR ? 65536 : 0);
    }
    if (listing) closedir(listing);
    listing = NULL;
    return 0;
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
u64 nds_micros(void) { return systemCounterGetTicks() * 64000000 / BUS_CLOCK; }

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
