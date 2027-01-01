// Shared by the runtime's files. nds_* functions are the C side of nds.Shim in sdk/nds/hardware.blood:
// keep both in step. What a game does not call is dropped at link time.
#pragma once
#include <nds.h>
#include <stdio.h>

#include "config.h" // generated: NDS_HEAP_KB, NDS_SAVE_NAME, NDS_DSI, NDS_LAB

#ifdef NDS_ARM7
#include "ipc.h"
#endif

#define BOTTOM 0 // the main engine, on the touch screen
#define TOP 1

// ---- generated from assets/ by tools/assets/ ----

typedef struct { u16 w, h; s16 palette; const void *pixels; } NdsImage; // palette -1: 16-bit pixels
typedef struct { u16 w, h, tile_count, palette_count; const u32 *tiles; const u16 *palettes, *map; const u8 *pixels; } NdsBackground; // tiles and a map, or pixels when it has too many colors for that
typedef struct { u16 w, h; const u16 *pixels, *colors; u32 count; } NdsTexture; // a palette of 4, 16 or 256, or none and 16-bit pixels
// ASCII 32 to 126; 2 bits a pixel, rows start on a byte. wide moves the pen; cell is how many columns the
// letter has, more when it reaches over the next one.
typedef struct { u32 tall; const u8 *pixels, *wide, *cell; const u32 *at; } NdsFont;
typedef struct { u32 scale; const u32 *list; } NdsModel; // graphics commands, after how many words they take

extern const u32 nds_image_count, nds_sprite_palette_count, nds_background_count, nds_texture_count, nds_font_count, nds_model_count;
extern const NdsImage nds_images[];
extern const u16 nds_sprite_palettes[];
extern const NdsBackground nds_backgrounds[];
extern const NdsTexture nds_textures[];
extern const NdsFont nds_fonts[];
extern const NdsModel nds_models[];
extern const u32 nds_sound_count, nds_music_count;
extern const u16 nds_sounds[], nds_musics[];
extern const u32 nds_sound_ms[];
u64 nds_micros(void);
extern const u32 nds_soundbank[];
extern const bool nds_soundbank_in_rom;
bool rom_ready(void);

// ---- runtime ----

_Noreturn void stop(const char *why, const char *where);
bool card_ready(void);
// A thread calls the first when it begins and the second before it ends; `most` is a static of its own.
u32 *thread_paint(u32 size);
void thread_check(const char *name, const u32 *low, u32 size, u32 *most);
u32 frame_count(void); // screens drawn by the console, not by the program
int file_open(const char *path, u32 len, int how); // as open(), with a path of nds.Files
u32 file_seek(int fd, u32 at, int how); // as lseek(), up to 4 GB
enum { MOVES = 1, MOVED, MOVE_BROKE, MOVE_FULL }; // nds.Travel: how something in the background is doing
#define CARD_FULL "the card is full, or refused the file"
void alive(void); // long waits call this, so the lab does not take them for a hang
void video_init(void);
void video_frame(void);
void text_put(int screen, u32 row, u32 col, const char *text, u32 len);
void crash_screen(void);
void set_main_mode(void);
void ui_console_font(const u8 **gfx, u32 *bpp, u32 *first, u32 *count);
void nds_canvas(u32 screen, u32 on);
void nds_canvas_scroll(u32 screen, s32 x, s32 y);
u16 *canvas_rows(int screen, s32 y, s32 end);
void canvas_frame(void);
void video_vblank(void);
bool layer_2_flat(void);
extern bool space_on, canvas_on[2], mic_on, lines_on;
extern vu32 mic_written; // samples of the game's recording so far
u32 mic_peek(s16 *out, u32 from, u32 room);
void nds_log(const u8 *text, u32 len);
#ifndef NDS_PLAY
#define LAB_LOG "sd:/lab/out.log"
#else // play.c, with a folder of its own: nothing that was on the card is written over
#define LAB_LOG "sd:/lab/play/out.log"
// Where the parts of the engine that cannot capture are, which its registers do not tell back. backdrops says
// that backdrop holds something.
typedef struct {
    s32 affine[2][6]; // of layers 2 and 3
    u16 window[4], backdrops;
    bg_scroll row[192][4];
    u16 backdrop[192];
} SubPlace;
void nds_shot(void);
void video_place(SubPlace *out);
void play_start(void);
u32 play_frame(u32 held, u32 *touch);
void play_heard(const char *line);
void play_end(void);
bool play_too_long(void);
_Noreturn void play_leave(void);
#endif
#define UNTOUCHED 0xB100D5AF // marks what a stack has not used
extern void (*space_frame)(void), (*tone_frame)(void), (*ui_frame)(void), (*net_frame)(void);
