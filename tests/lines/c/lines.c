// Two threads that write numbered lines in the log at the same time, for tests/lines.
#include <nds.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

void nds_log(const u8 *text, u32 len);
u32 nds_frame(void);
bool card_ready(void);

#define LINES 250
static volatile bool over;
static u32 longest[2], total[2];

// "a 17 xxxx.": the length says whether it is whole, and changes, so that lines begin anywhere in a sector
static int write_one(char *line, char who, int n) {
    int len = snprintf(line, 120, "%c %d ", who, n), most = len + (n * 37 + who) % 80;
    while (len < most) line[len++] = who;
    line[len++] = '.';
    line[len] = 0;
    return len;
}
static void one(char who, int n) {
    char line[120];
    int len = write_one(line, who, n);
    u32 start = cpuGetTiming();
    nds_log((const u8 *)line, len);
    u32 took = cpuGetTiming() - start;
    total[who - 'a'] += took / 64;
    if (took > longest[who - 'a']) longest[who - 'a'] = took;
}
static void tick(void) {}
// Woken by an interrupt before each line, wherever the first thread is then: also between its opening the file and writing
static int other(void *arg) {
    (void)arg;
    for (int n = 0; n < LINES; n++) {
        cothread_yield_irq(IRQ_HBLANK);
        one('b', n);
    }
    over = true;
    return 0;
}
// How many are not in the log, whole and in order
static u32 missing(void) {
    char line[128], want[2][120];
    int next[2] = {0, 0};
    u32 good = 0;
    FILE *f = fopen("sd:/lab/out.log", "r");
    while (f && fgets(line, sizeof(line), f)) {
        int who = line[0] == 'b', n;
        if ((line[0] != 'a' && !who) || line[1] != ' ' || sscanf(line + 2, "%d", &n) != 1 || n < next[who] || n >= LINES) continue;
        line[strcspn(line, "\n")] = 0;
        write_one(want[who], line[0], n);
        if (!strcmp(line, want[who])) { good++; next[who] = n + 1; }
    }
    if (f) fclose(f);
    return 2 * LINES - good;
}
u32 lines_run(void) {
    char how[100];
    if (!card_ready()) return 2 * LINES;
    mkdir("sd:/lab", 0777);
    remove("sd:/lab/out.log");
    cpuStartTiming(0);
    irqSet(IRQ_HBLANK, tick);
    irqEnable(IRQ_HBLANK);
    over = false;
    cothread_create(other, NULL, 16 * 1024, COTHREAD_DETACHED);
    for (int n = 0; n < LINES; n++) {
        one('a', n);
        if (n % 5 == 0) nds_frame();
    }
    while (!over) nds_frame();
    for (int i = 0; i < 30; i++) nds_frame();
    snprintf(how, sizeof(how), "us of a line: a %lu at most %lu, b %lu at most %lu", (u32)timerTicks2usec(total[0]) * 64 / LINES, (u32)timerTicks2usec(longest[0]),
             (u32)timerTicks2usec(total[1]) * 64 / LINES, (u32)timerTicks2usec(longest[1]));
    nds_log((const u8 *)how, strlen(how));
    u32 lost = missing();
    snprintf(how, sizeof(how), "lines that are not in the log: %lu of %d", lost, 2 * LINES);
    nds_log((const u8 *)how, strlen(how));
    return lost;
}
