// Tones, sound effects and music. Effects and music play through Maxmod.
#include <maxmod9.h>

#include "runtime.h"

// ---- tones, on the first of the console's square-wave channels ----

static int tone_id = -1;
static u32 tone_left;

static void tone_step(void) {
    if (tone_id < 0 || --tone_left) return;
    soundKill(tone_id);
    tone_id = -1;
}
void nds_tone(u32 hz, u32 ms) {
#ifdef NDS_ARM7
    if (!nds7_has(NDS7_SOUND)) stop("ARM7 sound disabled", "call nds7.Sound.init() before ready");
#endif
    tone_frame = tone_step;
    if (tone_id >= 0) soundKill(tone_id);
    // The hardware counts eight steps a wave, and the step rate has 16 bits.
    tone_id = soundPlayPSG(DutyCycle_50, hz > 8191 ? 65528 : hz * 8, 80, 64);
    tone_left = ms * 60 / 1000 + 1;
}

// ---- effects and music ----

static void open_audio(void) {
#ifdef NDS_ARM7
    if (!nds7_has(NDS7_MUSIC)) stop("ARM7 music disabled", "call nds7.Music.init() before ready");
#endif
    static bool ready;
    if (ready) return;
    if (nds_soundbank_in_rom && !rom_ready()) stop("cannot read the sounds", "from the game's file");
    if (!(nds_soundbank_in_rom ? mmInitDefault("nitro:/blood-nds.sounds") : nds_sound_count + nds_music_count ? mmInitDefaultMem((mm_addr)nds_soundbank) : mmInitNoSoundbank())) stop("cannot start the sound bank", "");
    mmLockChannels(BIT(8)); // left for tones
    ready = true;
}

static u32 loaded[8]; // one bit per sound
static u32 played_at[256], plays;
static u64 quiet_at[256]; // when each is over, in microseconds
static mm_sfxhand playing[256]; // the last time each was played
static u8 kept[256];

// Sounds stay in memory once played. When it is full, the ones that are over make room, the
// oldest first.
static bool drop_sound(void) {
    s32 oldest = -1;
    u64 now = nds_micros();
    for (u32 i = 0; i < nds_sound_count && i < 256; i++)
        if (loaded[i / 32] & BIT(i % 32) && !kept[i] && quiet_at[i] < now && (oldest < 0 || played_at[i] < played_at[oldest])) oldest = i;
    if (oldest < 0) return false;
    if (playing[oldest]) mmEffectCancel(playing[oldest]);
    playing[oldest] = 0;
    mmUnloadEffect(nds_sounds[oldest]);
    loaded[oldest / 32] &= ~BIT(oldest % 32);
    return true;
}
static bool load(u32 sound) {
    if (loaded[sound / 32] & BIT(sound % 32)) return true;
    while (mmLoadEffect(nds_sounds[sound])) if (!drop_sound()) return false;
    loaded[sound / 32] |= BIT(sound % 32);
    return true;
}
u32 nds_keep_sound(u32 sound) {
    if (sound >= nds_sound_count || sound >= 256 || kept[sound] == 255) return 0;
    open_audio();
    if (!load(sound)) return 0;
    kept[sound]++;
    return 1;
}
void nds_leave_sound(u32 sound) { if (sound < 256 && kept[sound]) kept[sound]--; }

// volume 0-255, pan 0 left to 255 right, rate 1024 as recorded. Returns a handle for nds_sound_stop.
u32 nds_sound(u32 sound, u32 volume, u32 pan, u32 rate) {
    if (sound >= nds_sound_count || sound >= 256) return 0;
    open_audio();
    if (!load(sound)) stop("out of memory", "loading a sound");
    played_at[sound] = ++plays;
    u32 ms = nds_sound_ms[sound];
    u64 end = ms ? nds_micros() + (u64)ms * 1024000 / (rate ? rate : 1) + 100000 : ~0ull; // 0 for one that repeats
    if (end > quiet_at[sound]) quiet_at[sound] = end;
    mm_sound_effect effect = {.id = nds_sounds[sound], .rate = rate, .volume = volume > 255 ? 255 : volume, .panning = pan > 255 ? 255 : pan};
    return playing[sound] = mmEffectEx(&effect);
}
void nds_sound_stop(u32 handle) { if (handle) mmEffectCancel(handle); }

static int song = -1;
void nds_music_stop(void) {
    if (song < 0) return;
    mmStop();
    mmUnload(nds_musics[song]);
    song = -1;
}
void nds_music(u32 music, u32 loop) {
    if (music >= nds_music_count) return;
    open_audio();
    nds_music_stop();
    while (mmLoad(nds_musics[music])) if (!drop_sound()) stop("out of memory", "loading music");
    mmStart(nds_musics[music], loop ? MM_PLAY_LOOP : MM_PLAY_ONCE);
    song = music;
}
void nds_music_volume(u32 volume) { open_audio(); mmSetModuleVolume(volume > 255 ? 1024 : volume * 1024 / 255); }
u32 nds_music_playing(void) { return song >= 0 && mmActive(); }

// ---- samples the program makes, through a ring the audio interrupt empties ----

#define STREAM_RING 16384 // samples, a power of two
static s16 stream_ring[STREAM_RING];
static vu32 stream_in, stream_out;
static bool streaming;

static mm_word stream_fill(mm_word length, mm_addr dest, mm_stream_formats format) {
    (void)format;
    s16 *to = dest;
    u32 out = stream_out, end = stream_in;
    for (mm_word i = 0; i < length; i++) to[i] = out != end ? stream_ring[out++ & (STREAM_RING - 1)] : 0;
    stream_out = out;
    return length;
}
void nds_stream_stop(void) {
    if (streaming) mmStreamClose();
    streaming = false;
}
void nds_stream_start(u32 rate) {
    open_audio();
    nds_stream_stop();
    stream_in = stream_out = 0;
    // ARM9 timers 2 and 3 belong to the libnds sleep dispatcher and system counter.
    mm_stream s = {.sampling_rate = rate < 1024 ? 1024 : rate > 32768 ? 32768 : rate, .buffer_length = 2048,
                   .callback = stream_fill, .format = MM_STREAM_16BIT_MONO, .timer = MM_TIMER1, .manual = false};
    mmStreamOpen(&s);
    streaming = true;
}
u32 nds_stream_room(void) { return streaming ? STREAM_RING - (stream_in - stream_out) : 0; }
// Returns how many samples fit.
u32 nds_stream_write(const s16 *samples, u32 count) {
    u32 room = nds_stream_room(), at = stream_in;
    if (count > room) count = room;
    for (u32 i = 0; i < count; i++) stream_ring[at++ & (STREAM_RING - 1)] = samples[i];
    stream_in = at;
    return count;
}

// ---- microphone ----

#define MIC_RING 16384 // samples, a power of two
static s16 mic_ring[MIC_RING];
static s16 mic_buffer[1024] __attribute__((aligned(32)));
vu32 mic_written;
static vu32 mic_peak;
static u32 mic_taken;

static void mic_heard(void *data, int bytes) {
    const s16 *in = memUncached(data);
    u32 at = mic_written;
    s32 low = 32767, high = -32768;
    for (int i = 0; i < bytes / 2; i++) {
        s32 v = in[i];
        mic_ring[at++ & (MIC_RING - 1)] = v;
        if (v < low) low = v;
        if (v > high) high = v;
    }
    mic_written = at;
    mic_peak = high > low ? (high - low) / 2 : 0; // half the swing: silence is not centered on zero
}
bool mic_on;
u32 nds_mic_start(u32 rate) {
#ifdef NDS_ARM7
    if (!mic_on && !nds7_claim_mic()) return 0;
#else
    mic_on = true;
#endif
    mic_written = mic_taken = mic_peak = 0;
    DC_FlushRange(mic_buffer, sizeof(mic_buffer));
    u32 ok = soundMicRecord(mic_buffer, sizeof(mic_buffer), MicFormat_12Bit, rate < 1000 ? 1000 : rate > 16000 ? 16000 : rate, mic_heard) != 0;
#ifdef NDS_ARM7
    mic_on = ok;
    if (!ok) nds7_release_mic();
#endif
    return ok;
}
// Copy the game's samples from number `from` on, and leave them for the game. None if they are gone or it started again.
u32 mic_peek(s16 *out, u32 from, u32 room) {
    u32 n = mic_written - from;
    if (n > MIC_RING) return 0;
    if (n > room) n = room;
    for (u32 i = 0; i < n; i++) out[i] = mic_ring[(from + i) & (MIC_RING - 1)];
    return n;
}
void nds_mic_stop(void) {
#ifdef NDS_ARM7
    if (!mic_on) return;
#endif
    soundMicOff();
    mic_on = false;
#ifdef NDS_ARM7
    // The stop command is asynchronous. ARM7 also checks TIMER_ENABLE.
    nds7_release_mic();
#endif
}
u32 nds_mic_level(void) { return mic_peak; }
// The samples since the last call, oldest first; what did not fit in the ring is lost.
u32 nds_mic_read(s16 *out, u32 room) {
    u32 end = mic_written, n = 0;
    if (end - mic_taken > MIC_RING) mic_taken = end - MIC_RING;
    while (mic_taken != end && n < room) out[n++] = mic_ring[mic_taken++ & (MIC_RING - 1)];
    return n;
}
