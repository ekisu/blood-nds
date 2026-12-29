// The script that `emu run` and `lab play` follow: keys, the stylus and pictures, by frame. One step per line:
//   limit SECONDS          the whole script takes no longer
//   wait "WORDS" SECONDS   until the program writes this line in its log
//   FRAME KEY FRAMES       KEY is A, B, SELECT, START, RIGHT, LEFT, UP, DOWN, R, L, X or Y
//   FRAME touch X Y FRAMES
//   FRAME shot             a picture of both screens
//   FRAME offline FRAMES   nothing on the network answers, on the emulator only
//   "WORDS" STEP           instead of the frame: each time the program writes this line
//   reset                  the last line: leave when all is done, without asking the program
// FRAME counts from the wait before the step, or from the start. A wait begins when the steps before it are over,
// but also takes a line written since the wait before it was answered.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define PLAY_WAITS 64
#define PLAY_RATE 60 // frames in a second of wait and limit

typedef struct { int from, to, length, x, y, part; uint32_t keys; bool shot, offline, given; char after[64]; } PlayStep;
typedef struct { char line[64]; int seconds; } PlayWait;
typedef struct {
    PlayStep *steps;
    int room, count, waits, limit;
    PlayWait wait[PLAY_WAITS];
    volatile int heard;    // how many waits had their line
    int part, start, late; // the waits that are over, the frame of the last, and since when the next one waits, or 0
    bool reset, done;
} Play;
typedef struct { uint32_t keys; int x, y; bool shot, offline; } PlayNow; // x is -1 without the stylus
enum { PLAY_ON, PLAY_LATE, PLAY_LIMIT, PLAY_RESET };

static const char *const play_keys[12] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};

// Read `KEY FRAMES`, `touch X Y FRAMES`, `offline FRAMES` or `shot`.
static bool play_read_step(const char *line, PlayStep *s) {
    char what[16];
    int at = 0;
    s->length = 0;
    bool good = sscanf(line, "%15s %n", what, &at) == 1;
    if (good && !strcasecmp(what, "shot")) s->shot = true;
    else if (good && !strcasecmp(what, "touch"))
        good = sscanf(line + at, "%d %d %d", &s->x, &s->y, &s->length) == 3 && s->x >= 0 && s->x < 256 && s->y >= 0 && s->y < 192;
    else if (good) {
        good = sscanf(line + at, "%d", &s->length) == 1;
        for (int i = 0; i < 12; i++) if (!strcasecmp(what, play_keys[i])) s->keys = 1u << i;
        s->offline = !strcasecmp(what, "offline");
        good = good && (s->keys || s->offline);
    }
    s->to = s->from + s->length;
    return good;
}

// Add a line of a script, which this changes. Returns what is wrong with it, or NULL.
static const char *play_read(Play *p, char *line) {
    line[strcspn(line, "#\r\n")] = 0;
    line += strspn(line, " \t");
    if (!*line) return NULL;
    if (p->reset) return "reset is the last line";
    int at = 0, seconds;
    char word[8] = "";
    sscanf(line, "%7s", word);
    if (!strcmp(word, "reset") && !line[5 + strspn(line + 5, " \t")]) { p->reset = true; return NULL; }
    if (!strcmp(word, "limit")) {
        if (sscanf(line, "limit %d", &seconds) != 1 || seconds < 1 || seconds > 36000) return "want limit SECONDS";
        p->limit = seconds;
        return NULL;
    }
    if (!strcmp(word, "wait")) {
        if (p->waits == PLAY_WAITS) return "too many waits";
        PlayWait *w = &p->wait[p->waits];
        if (sscanf(line, "wait \"%63[^\"]\" %d", w->line, &w->seconds) != 2 || w->seconds < 1 || w->seconds > 36000) return "want wait \"WORDS\" SECONDS";
        p->waits++;
        return NULL;
    }
    if (p->count == p->room) return "too many steps";
    PlayStep s = {.x = -1, .part = p->waits};
    if (sscanf(line, "\"%63[^\"]\" %n", s.after, &at) == 1 && at) s.from = -1;
    else if (sscanf(line, "%d %n", &s.from, &at) != 1 || !at || s.from < 0) at = -1;
    if (at < 0 || !play_read_step(line + at, &s)) return "want FRAME or \"WORDS\", and KEY FRAMES, touch X Y FRAMES, offline FRAMES or shot";
    if (s.after[0]) s.to = s.from; // it has not begun
    p->steps[p->count++] = s;
    return NULL;
}

// The program wrote this line in its log, in this frame.
__attribute__((unused)) static void play_said(Play *p, const char *line, int frame) {
    for (int i = 0; i < p->count; i++) {
        PlayStep *s = &p->steps[i];
        if (s->after[0] && !strcmp(s->after, line)) { s->to = (s->from = frame + 1) + s->length; s->given = false; }
    }
    if (p->heard < p->waits && !strcmp(p->wait[p->heard].line, line)) p->heard++;
}

static int play_from(const Play *p, const PlayStep *s) { return s->after[0] ? s->from : p->start + s->from; }
// A program that misses frames still gets each step once.
static bool play_over(const Play *p, const PlayStep *s, int frame) {
    if (s->shot) return s->given; // the same frame can come twice after a long write to the card
    return frame >= play_from(p, s) + s->length && (s->given || s->length < 1);
}
static bool play_part_over(const Play *p, int frame) {
    for (int i = 0; i < p->count; i++)
        if (p->steps[i].part == p->part && !p->steps[i].after[0] && !play_over(p, &p->steps[i], frame)) return false;
    return true;
}
// Whether a program that ends now had all of it. The last key can be what ends it, so that one need not be over.
__attribute__((unused)) static bool play_all_given(const Play *p) {
    if (p->part < p->waits) return false;
    for (int i = 0; i < p->count; i++)
        if (p->steps[i].part == p->part && !p->steps[i].after[0] && !p->steps[i].given && (p->steps[i].shot || p->steps[i].length > 0)) return false;
    return true;
}

// What to hold in this frame.
static int play_now(Play *p, int frame, PlayNow *now) {
    *now = (PlayNow){.x = -1};
    if (p->limit && frame >= p->limit * PLAY_RATE) return PLAY_LIMIT;
    while (play_part_over(p, frame)) {
        if (p->part == p->waits) {
            p->done = true;
            if (p->reset) return PLAY_RESET;
            break;
        }
        if (p->heard <= p->part) {
            if (!p->late) p->late = frame + p->wait[p->part].seconds * PLAY_RATE + 1;
            if (frame >= p->late) return PLAY_LATE;
            break;
        }
        p->part++;
        p->start = frame;
        p->late = 0;
    }
    for (int i = 0; i < p->count; i++) {
        PlayStep *s = &p->steps[i];
        if (s->after[0] ? s->from < 0 : s->part != p->part) continue;
        if (frame < play_from(p, s) || play_over(p, s, frame) || (!s->shot && s->length < 1)) continue;
        s->given = true;
        now->keys |= s->keys;
        now->offline |= s->offline;
        now->shot |= s->shot;
        if (s->x >= 0) { now->x = s->x; now->y = s->y; }
    }
    return PLAY_ON;
}