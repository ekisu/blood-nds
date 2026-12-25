// The files of the lab (lab.c): their pieces' sums, and new ones that take the place of old ones whole or
// not at all.
//
// What comes for PATH waits in PATH.lab-part, which stays after a cut, so the computer can go on from there.
// A file that changed little is made from the old one and a patch: a Patch, its Pieces and then their new
// bytes. All numbers are little-endian.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "md5.h"

#define PIECE (64 * 1024) // what one read or write of the card moves; whole and at round places is its fastest
#define PART ".lab-part"
#define PATCH "sd:/lab/patch.bin"
#define PATH_ROOM 256

#define NAME(out, path, end) snprintf(out, sizeof(out), "%s%s", path, end)

static bool file_there(const char *path, struct stat *st) { return stat(path, st) == 0; }

// A name the card takes, from its root, that goes nowhere else.
static bool good_path(const char *path) {
    size_t n = strlen(path);
    if (path[0] != '/' || n < 2 || n > PATH_ROOM - 24) return false;
    for (const char *c = path; *c; c++) {
        if ((u8)*c < ' ' || *c == 127 || strchr("\\:*?\"<>|", *c)) return false;
        // Names that are empty or end in a dot or a space: "..", and what FAT changes by itself
        if ((c[1] == '/' || !c[1]) && (*c == '/' || *c == '.' || *c == ' ')) return false;
    }
    return true;
}

// ---- the card in a thread of its own, so that it works while the network does ----

#define ROOMS 8
static struct {
    u8 *room[ROOMS];
    u32 size[ROOMS];
    cosema_t full, free; // rooms with data, and without
    int file;
    volatile bool bad, leave, on;
} belt;

static int belt_write(void *unused) {
    (void)unused;
    u32 since = 0;
    for (u32 i = 0;; i = (i + 1) % ROOMS) {
        cosema_wait(&belt.full);
        if (!belt.size[i]) break;
        if (!belt.bad && write(belt.file, belt.room[i], belt.size[i]) != (int)belt.size[i]) belt.bad = true;
        // What was written before the power goes should be there
        if ((since += belt.size[i]) >= 4 * 1024 * 1024) { since = 0; fsync(belt.file); }
        cosema_signal(&belt.free);
    }
    belt.on = false;
    return 0;
}
static int belt_read(void *unused) {
    (void)unused;
    for (u32 i = 0;; i = (i + 1) % ROOMS) {
        cosema_wait(&belt.free);
        int n = belt.leave ? 0 : read(belt.file, belt.room[i], PIECE);
        if (n < 0) belt.bad = true;
        belt.size[i] = n < 0 ? 0 : n;
        cosema_signal(&belt.full);
        if (n <= 0) break;
    }
    belt.on = false;
    return 0;
}
static bool belt_start(int file, cothread_entrypoint_t way) {
    for (int i = 0; i < ROOMS; i++)
        if (!belt.room[i] && !(belt.room[i] = memalign(32, PIECE))) return false;
    cosema_init(&belt.full, 0);
    cosema_init(&belt.free, ROOMS);
    belt.file = file;
    belt.bad = belt.leave = false;
    belt.on = true;
    if (cothread_create(way, NULL, 8 * 1024, COTHREAD_DETACHED) >= 0) return true;
    return belt.on = false;
}
static void belt_end(void) { while (belt.on) cothread_yield(); }

// ---- the new one in the place of the old one ----

// Neither FAT nor the library puts one file over another, so for a moment the old one has another name. Whoever
// looks then finds no file, and never half of one.
static const char *take_place(const char *path, const char *with, bool over) {
    char old[PATH_ROOM];
    struct stat st;
    bool there = file_there(path, &st);
    if (there && S_ISDIR(st.st_mode)) return "there is a folder with that name";
    if (there && !over) return "there is already a file with that name";
    NAME(old, path, ".lab-old");
    if (there) {
        remove(old);
        if (rename(path, old) != 0) return "cannot move the old file";
    }
    if (rename(with, path) != 0) {
        if (there) rename(old, path);
        return "cannot name the new file";
    }
    remove(old);
    return NULL;
}

// ---- patches ----

typedef struct {
    char magic[8];
    u32 in_place;           // 1 writes the pieces over the old file; 0 makes a new one of them all
    u32 old_size, old_time; // what it is for
    u32 size, pieces, data; // of the new file, and where in the patch the new bytes start
    char path[PATH_ROOM];   // from the root of the card
} Patch;
typedef struct { u32 to, len, old, from; u8 sum[16]; } Piece; // old: from is a place in the old file, not in the patch
#define PATCH_MAGIC "LABPAT01"
#define MOST_PIECES 32768

static const char *patch_open(const char *name, Patch *p, Piece **pieces, int *file) {
    *pieces = NULL;
    *file = open(name, O_RDONLY);
    if (*file < 0) return "no patch";
    if (read(*file, p, sizeof(*p)) != sizeof(*p) || memcmp(p->magic, PATCH_MAGIC, 8) || p->pieces > MOST_PIECES ||
        !memchr(p->path, 0, sizeof(p->path)) || !good_path(p->path)) return "that is not a patch";
    u32 bytes = p->pieces * sizeof(Piece);
    *pieces = malloc(bytes + 1);
    if (!*pieces) return "out of memory";
    if (read(*file, *pieces, bytes) != (int)bytes) return "the patch is not whole";
    u32 end = 0;
    for (u32 i = 0; i < p->pieces; i++) {
        const Piece *a = &(*pieces)[i];
        if (a->to < end || a->len > p->size || a->to > p->size - a->len || (p->in_place ? a->old : a->to != end)) return "the patch makes no sense";
        end = a->to + a->len;
    }
    return p->in_place || end == p->size ? NULL : "the patch makes no sense";
}

// Reads a piece and hands it on in parts that end at round places of the new file. False when it is not what
// it should be; what was written by then is not used.
static bool piece_move(const Piece *a, int from, int into, u8 *room, void (*progress)(u32)) {
    Md5 sum;
    u8 is[16];
    md5_start(&sum);
    if (lseek(from, a->from, SEEK_SET) != (off_t)a->from) return false;
    for (u32 at = 0; at < a->len;) {
        u32 n = PIECE - ((a->to + at) & (PIECE - 1));
        if (n > a->len - at) n = a->len - at;
        if (read(from, room, n) != (int)n) return false;
        md5_add(&sum, room, n);
        if (into >= 0 && write(into, room, n) != (int)n) return false;
        at += n;
        progress(n);
    }
    md5_end(&sum, is);
    return !memcmp(is, a->sum, 16);
}

// The second half of a patch in place. PATH has the name `half` until it is whole again, and it can be done
// again from the start.
static const char *patch_write(const Patch *p, const Piece *pieces, int patch, const char *path, const char *half, u8 *room, void (*progress)(u32)) {
    int file = open(half, O_RDWR);
    bool good = file >= 0;
    for (u32 i = 0; good && i < p->pieces; i++)
        good = lseek(file, pieces[i].to, SEEK_SET) == (off_t)pieces[i].to && piece_move(&pieces[i], patch, file, room, progress);
    good = good && ftruncate(file, p->size) == 0;
    if (file >= 0 && close(file) != 0) good = false;
    return good && rename(half, path) == 0 ? NULL : "the card refused the changes; the lab tries again when it starts";
}

// Does the patch that waits in PATCH.lab-part. NULL when the new file is in its place.
static const char *patch_apply(void (*progress)(u32)) {
    static const char waiting[] = PATCH PART;
    char path[PATH_ROOM + 8], other[PATH_ROOM + 24];
    Patch p;
    Piece *pieces;
    int patch, old = -1, file = -1;
    struct stat st;
    u8 *room = memalign(32, PIECE);
    const char *why = patch_open(waiting, &p, &pieces, &patch);
    if (!room) why = "out of memory";
    if (why) goto end;
    NAME(path, "sd:", p.path);
    why = "the file on the card is another one now";
    if (!file_there(path, &st) || S_ISDIR(st.st_mode) || (u32)st.st_size != p.old_size || (u32)st.st_mtime != p.old_time) goto end;
    if (p.in_place) {
        why = "the patch did not arrive well";
        for (u32 i = 0; i < p.pieces; i++) if (!piece_move(&pieces[i], patch, -1, room, progress)) goto end;
        close(patch);
        NAME(other, path, ".lab-new");
        why = "cannot start to change the file";
        remove(PATCH);
        patch = -1;
        if (rename(waiting, PATCH) != 0 || (patch = open(PATCH, O_RDONLY)) < 0) goto end;
        if (rename(path, other) != 0) { close(patch); patch = -1; remove(PATCH); goto end; }
        why = patch_write(&p, pieces, patch, path, other, room, progress);
        close(patch);
        patch = -1;
        if (!why) remove(PATCH);
        goto end;
    }
    NAME(other, path, PART);
    why = "cannot write to the card";
    old = open(path, O_RDONLY);
    file = open(other, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (old < 0 || file < 0) goto end;
    for (u32 i = 0; i < p.pieces; i++)
        if (!piece_move(&pieces[i], pieces[i].old ? old : patch, file, room, progress)) {
            why = pieces[i].old ? "the old file is not what it was, or the card is full" : "the patch did not arrive well, or the card is full";
            close(file);
            file = -1;
            remove(other);
            goto end;
        }
    int closed = close(file);
    file = -1;
    close(old);
    old = -1;
    if (closed == 0) why = take_place(path, other, true);
end:
    if (old >= 0) close(old);
    if (file >= 0) close(file);
    if (patch >= 0) close(patch);
    remove(waiting);
    free(pieces);
    free(room);
    return why;
}

// What a power cut left of a patch in place: either it had not begun or was over, or it is finished now.
static void no_progress(u32 bytes) { (void)bytes; }
static bool patch_recover(void) {
    char path[PATH_ROOM + 8], half[PATH_ROOM + 24];
    Patch p;
    Piece *pieces;
    int patch;
    struct stat st;
    if (!file_there(PATCH, &st)) return true;
    u8 *room = memalign(32, PIECE);
    const char *why = patch_open(PATCH, &p, &pieces, &patch);
    if (!why) {
        NAME(path, "sd:", p.path);
        NAME(half, path, ".lab-new");
        // A whole one came since, or it is not known which is the file: the one with its name stays
        if (file_there(path, &st)) remove(half);
        else if (file_there(half, &st)) why = room ? patch_write(&p, pieces, patch, path, half, room, no_progress) : "out of memory";
    }
    if (patch >= 0) close(patch);
    free(pieces);
    free(room);
    if (!why) remove(PATCH);
    return !why;
}
