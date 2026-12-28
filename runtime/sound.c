// Sound: the console's mixer (AX). The game sets up voices, each a stretch of
// samples in its memory with a pitch and volumes; every 3 ms they are mixed to
// 96 stereo samples at 32 kHz, which a thread of its own hands to ALSA.
// Not done: reverb (the aux buses), the GamePad's and Wii remotes' speakers. WAV=<file> also writes what is heard; SOUND=0 or 1 overrides
// whether it plays (it does unless HIDDEN is set).
#include "runtime.h"
#include <dlfcn.h>
#include <math.h>
#include <time.h>
#ifndef SOUND_LIBRARY
#define SOUND_LIBRARY "libasound.so.2"
#endif

enum { VOICES = 96, FRAME = 96, RATE = 32000, CHANNELS = 6 };
enum { V_INDEX = 0, V_STATE = 4, V_PRIORITY = 0x1c, V_CALLBACK = 0x20, V_USER = 0x24, V_OFFSETS = 0x34, V_CALLBACK_EX = 0x48, V_SIZE = 0x58 };
enum { ADPCM = 0, PCM16 = 10, PCM8 = 25 };

// Places are absolute: nibbles from the start of memory for ADPCM, else samples.
typedef struct {
    bool used, playing, loop, stream, lpf;  // stream: a loop keeps the decoder's history
    u32 format, data, loops, ratio, fraction;
    u64 at, end, loop_at;
    s16 coef[16], history[2], loop_history[2]; u16 scale, loop_scale;
    s32 last, now;                                // the two samples being blended
    s32 volume, delta, mix[CHANNELS], mix_delta[CHANNELS];
    s32 lpf_a, lpf_b, lpf_y;
    bool biquad; s16 bi_x[2], bi_y[2], bi_b[3], bi_a[2];   // 1.0 is 1 << 14: in the game's band passes 2 b0 - a2 is
} Voice;
KEPT static Voice voices[VOICES];
KEPT static u32 voices_guest;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

// An offset can be negative: music's next buffer may lie before the one playing.
static u64 place(u32 format, u32 data, u32 offset) { return (u64)((s64)(format == ADPCM ? (u64)data * 2 : format == PCM16 ? data / 2 : data) + (s32)offset); }
static u32 offset_from(u32 format, u32 data, u64 at) { return (u32)(at - place(format, data, 0)); }
static Voice *voice(u32 guest) { u32 n = voices_guest ? (guest - voices_guest) / V_SIZE : VOICES; return n < VOICES ? &voices[n] : NULL; }
// A call about one voice: V is it, locked while the body runs.
#define VOICE(name, body) FN(snd_core_##name) { (void)m; Voice *V = voice(A(0)); if (!V) RET(0); pthread_mutex_lock(&lock); body pthread_mutex_unlock(&lock); RET(0); }

static u32 acquire(u8 *m, u32 priority, u32 callback, u32 callback_ex, u32 user) {
    pthread_mutex_lock(&lock);
    if (!voices_guest) voices_guest = system_alloc(VOICES * V_SIZE, 32);
    u32 n = 0, at = 0; while (n < VOICES && voices[n].used) n++;
    if (n < VOICES) {
        voices[n] = (Voice){.used = true, .ratio = 0x10000};
        at = voices_guest + n * V_SIZE; memset(m + at, 0, V_SIZE);
        S32(at + V_INDEX, n); S32(at + V_PRIORITY, priority); S32(at + V_CALLBACK, callback); S32(at + V_CALLBACK_EX, callback_ex); S32(at + V_USER, user);
    }
    pthread_mutex_unlock(&lock);
    return at;                                    // 0: the game leaves the sound out
}
FN(snd_core_AXAcquireVoice) { RET(acquire(m, A(0), A(1), 0, A(2))); }
FN(snd_core_AXAcquireVoiceEx) { RET(acquire(m, A(0), 0, A(1), A(2))); }
VOICE(AXFreeVoice, V->used = V->playing = false; S32(A(0) + V_STATE, 0);)
VOICE(AXSetVoiceState, V->playing = A(1) == 1; S32(A(0) + V_STATE, A(1));)
VOICE(AXSetVoicePriority, S32(A(0) + V_PRIORITY, A(1));)
VOICE(AXSetVoiceType, V->stream = A(1) != 0;)
VOICE(AXSetVoiceOffsets, u32 o = A(1);
    V->format = L16(o); V->loop = L16(o + 2) != 0; V->data = L32(o + 16); V->loops = 0;
    V->loop_at = place(V->format, V->data, L32(o + 4)); V->end = place(V->format, V->data, L32(o + 8)); V->at = place(V->format, V->data, L32(o + 12));)
VOICE(AXGetVoiceOffsets, u32 o = A(1);
    S16(o, V->format); S16(o + 2, V->loop); S32(o + 4, offset_from(V->format, V->data, V->loop_at)); S32(o + 8, offset_from(V->format, V->data, V->end));
    S32(o + 12, offset_from(V->format, V->data, V->at)); S32(o + 16, V->data);)
VOICE(AXSetVoiceLoop, V->loop = (A(1) & 0xffff) != 0;)
VOICE(AXSetVoiceLoopOffsetEx, V->loop_at = place(V->format, A(2), A(1));)
VOICE(AXSetVoiceEndOffsetEx, V->end = place(V->format, A(2), A(1));)
FN(snd_core_AXGetVoiceLoopCount) { (void)m; Voice *V = voice(A(0)); RET(V ? V->loops : 0); }
FN(snd_core_AXGetVoiceCurrentOffsetEx) { (void)m; Voice *V = voice(A(0)); if (!V) RET(0); pthread_mutex_lock(&lock); u32 o = offset_from(V->format, A(1), V->at); pthread_mutex_unlock(&lock); RET(o); }
VOICE(AXSetVoiceAdpcm, u32 o = A(1); for (int i = 0; i < 16; i++) V->coef[i] = (s16)L16(o + i * 2); V->scale = L16(o + 0x22); V->history[0] = (s16)L16(o + 0x24); V->history[1] = (s16)L16(o + 0x26);)
VOICE(AXSetVoiceAdpcmLoop, u32 o = A(1); V->loop_scale = L16(o); V->loop_history[0] = (s16)L16(o + 2); V->loop_history[1] = (s16)L16(o + 4);)
VOICE(AXSetVoiceSrc, u32 o = A(1); V->ratio = L32(o); V->fraction = L16(o + 4); V->last = V->now = (s16)L16(o + 6);)
FN(snd_core_AXSetVoiceSrcRatio) { (void)m; Voice *V = voice(A(0)); double r = c->f[1][0]; if (V && r >= 0 && r < 65536) V->ratio = (u32)(r * 65536); RET(0); }
FN(snd_core_AXSetVoiceSrcType) { (void)m; RET(0); }   // always blended
VOICE(AXSetVoiceVe, V->volume = L16(A(1)); V->delta = (s16)L16(A(1) + 2);)
VOICE(AXSetVoiceDeviceMix, if (A(1) == 0) for (u32 i = 0; i < CHANNELS; i++) { V->mix[i] = L16(A(3) + i * 16); V->mix_delta[i] = (s16)L16(A(3) + i * 16 + 2); })
// The low pass: y = a x + b y.
FN(snd_core_AXComputeLpfCoefs) {
    double x = 2 - cos(2 * 3.14159265358979 * (A(0) & 0xffff) / RATE), b = x - sqrt(x * x - 1);
    u32 q = (u32)(b * 32768); if (q > 32767) q = 32767;
    S16(A(1), 32767 - q); S16(A(2), q); RET(0);
}
VOICE(AXSetVoiceLpf, u32 o = A(1); V->lpf = L16(o) == 1; V->lpf_y = (s16)L16(o + 2); V->lpf_a = L16(o + 4); V->lpf_b = L16(o + 6);)
VOICE(AXSetVoiceLpfCoefs, V->lpf_a = A(1) & 0xffff; V->lpf_b = A(2) & 0xffff;)
// y = b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2.
VOICE(AXSetVoiceBiquad, u32 o = A(1); V->biquad = L16(o) != 0; for (u32 i = 0; i < 2; i++) { V->bi_x[i] = (s16)L16(o + 2 + i * 2); V->bi_y[i] = (s16)L16(o + 6 + i * 2); V->bi_a[i] = (s16)L16(o + 16 + i * 2); } for (u32 i = 0; i < 3; i++) V->bi_b[i] = (s16)L16(o + 10 + i * 2);)
VOICE(AXSetVoiceBiquadCoefs, for (u32 i = 0; i < 3; i++) V->bi_b[i] = (s16)A(1 + i); V->bi_a[0] = (s16)A(4); V->bi_a[1] = (s16)A(5);)
FN(snd_core_AXGetDeviceMode) { if (A(1)) S32(A(1), 0); RET(0); }   // stereo

static s32 clamp16(s32 v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
// The voice's next sample; stops it at its end.
static s32 sample_next(u8 *m, Voice *v) {
    s32 s;
    if (v->format == ADPCM) {
        if ((v->at & 15) == 0) { v->scale = m[(u32)(v->at >> 1)]; v->at += 2; }
        u8 b = m[(u32)(v->at >> 1)]; s32 n = v->at & 1 ? b & 15 : b >> 4; if (n > 7) n -= 16;
        const s16 *k = &v->coef[(v->scale >> 4 & 7) * 2];
        s = clamp16((s32)(((s64)n * (1 << (v->scale & 15)) * 2048 + 1024 + (s64)k[0] * v->history[0] + (s64)k[1] * v->history[1]) >> 11));
        v->history[1] = v->history[0]; v->history[0] = (s16)s;
    } else if (v->format == PCM16) s = (s16)L16((u32)(v->at << 1));
    else s = (s8)m[(u32)v->at] * 256;
    // Only right at the end: music loops into its next buffer, which may be past
    // the end the game has yet to move.
    const bool ended = v->loop ? v->at == v->end : v->at >= v->end;
    v->at++;
    if (ended) {
        if (v->loop) {
            v->at = v->loop_at; v->loops++;
            if (v->format == ADPCM) { v->scale = v->loop_scale; if (!v->stream) memcpy(v->history, v->loop_history, sizeof v->history); }
        } else v->playing = false;
    }
    return s;
}

// --- to the speaker ---

enum { RING = 64 };                               // blocks of 3 ms
static s16 ring[RING][FRAME * 2];
static u32 ring_in, ring_out, dropped;
static pthread_cond_t ring_filled = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static void *speaker(void *unused) {
    (void)unused;
    void *l = dlopen(SOUND_LIBRARY, RTLD_NOW), *pcm = NULL;
    int (*open_)(void **, const char *, int, int) = l ? (int (*)(void **, const char *, int, int))dlsym(l, "snd_pcm_open") : NULL;
    int (*params)(void *, int, int, unsigned, unsigned, int, unsigned) = l ? (int (*)(void *, int, int, unsigned, unsigned, int, unsigned))dlsym(l, "snd_pcm_set_params") : NULL;
    long (*writei)(void *, const void *, unsigned long) = l ? (long (*)(void *, const void *, unsigned long))dlsym(l, "snd_pcm_writei") : NULL;
    int (*recover)(void *, int, int) = l ? (int (*)(void *, int, int))dlsym(l, "snd_pcm_recover") : NULL;
    const char *device = getenv("ALSA_DEVICE") ? getenv("ALSA_DEVICE") : "default"; int e = -1;
    if (!open_ || !params || !writei || !recover || (e = open_(&pcm, device, 0, 0)) < 0 || (e = params(pcm, 2, 3, 2, RATE, 1, 60000)) < 0) {   // 16 bit little endian, interleaved
        fprintf(stderr, "sound: no device (%d)\n", e); pcm = NULL;
    } else fprintf(stderr, "sound: ready\n");
    for (;;) {
        s16 block[FRAME * 2];
        pthread_mutex_lock(&ring_lock);
        while (ring_in == ring_out) pthread_cond_wait(&ring_filled, &ring_lock);
        // Far behind, after a stall: skip to 30 ms.
        if (ring_in - ring_out > 30) { dropped += ring_in - ring_out - 10; ring_out = ring_in - 10; }
        memcpy(block, ring[ring_out++ % RING], sizeof block);
        pthread_mutex_unlock(&ring_lock);
        if (!pcm) continue;
        for (long done = 0; done < FRAME;) {
            long n = writei(pcm, block + done * 2, (unsigned long)(FRAME - done));
            if (n >= 0) done += n;
            else if (recover(pcm, (int)n, 1) < 0) { fprintf(stderr, "sound: lost the device (%ld)\n", n); pcm = NULL; break; }
        }
    }
    return NULL;
}
static void wav_write(FILE *f, const s16 *out) {
    static u32 bytes; bytes += FRAME * 4;
    const struct { char riff[4]; u32 size; char wave[8]; u32 n; u16 kind, channels; u32 rate, speed; u16 each, bits; char data[4]; u32 bytes; } h =
        {{'R', 'I', 'F', 'F'}, bytes + 36, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, 2, RATE, RATE * 4, 4, 16, {'d', 'a', 't', 'a'}, bytes};
    if (bytes == FRAME * 4 || bytes % (RATE * 4) == 0) { fseek(f, 0, SEEK_SET); fwrite(&h, sizeof h, 1, f); fseek(f, 0, SEEK_END); }
    fwrite(out, 4, FRAME, f);
}

static int loudness = 100;                     // VOLUME, in percent
void sound_settings(void) { loudness = getenv("VOLUME") ? atoi(getenv("VOLUME")) : 100; }
// Every 3 ms, after the game's own work for it.
// A block at a volume that moves by delta each sample; most stand still, many at nothing.
static void scaled(s32 *to, const s32 *from, s32 *volume, s32 delta) {
    s32 g = *volume;
    if (!delta && g == 0) { memset(to, 0, FRAME * 4); return; }
    if (!delta && g > 0 && g <= 0xffff) { for (int i = 0; i < FRAME; i++) to[i] = (s32)((s64)from[i] * g >> 15); return; }
    for (int i = 0; i < FRAME; i++) { to[i] = (s32)((s64)from[i] * g >> 15); g += delta; if (g < 0) g = 0; if (g > 0xffff) g = 0xffff; }
    *volume = g;
}
void sound_mix(u8 *m) {
    static int on = -1; static FILE *wav;
    if (on < 0) {
        on = getenv("SOUND") ? atoi(getenv("SOUND")) : !getenv("HIDDEN");
        if (getenv("WAV")) wav = fopen(getenv("WAV"), "wb+");
        pthread_t t; if (on && pthread_create(&t, NULL, speaker, NULL)) on = 0;
    }
    s32 bus[FRAME][2] = {{0}}; u32 playing = 0, clipped = 0;
    pthread_mutex_lock(&lock);
    for (u32 n = 0; n < VOICES; n++) {
        Voice *v = &voices[n];
        if (!v->used || !v->playing) continue;
        playing++;
        s32 line[FRAME], to[CHANNELS][FRAME];     // left, right, the two behind, center, bass
        u32 fraction = v->fraction; const u32 ratio = v->ratio; s32 last = v->last, next = v->now;
        for (int i = 0; i < FRAME; i++) {
            fraction += ratio;
            for (u32 k = fraction >> 16; k; k--) { last = next; next = v->playing ? sample_next(m, v) : 0; }
            fraction &= 0xffff;
            line[i] = last + (s32)(((s64)(next - last) * fraction) >> 16);
        }
        v->fraction = fraction; v->last = last; v->now = next;
        if (v->lpf) {
            const s32 a = v->lpf_a, b = v->lpf_b; s32 y = v->lpf_y;
            for (int i = 0; i < FRAME; i++) line[i] = y = clamp16((line[i] * a + y * b) >> 15);
            v->lpf_y = y;
        }
        if (v->biquad) for (int i = 0; i < FRAME; i++) {
            const s32 s = line[i], y = clamp16((s32)(((s64)v->bi_b[0] * s + (s64)v->bi_b[1] * v->bi_x[0] + (s64)v->bi_b[2] * v->bi_x[1] + (s64)v->bi_a[0] * v->bi_y[0] + (s64)v->bi_a[1] * v->bi_y[1]) >> 14));
            v->bi_x[1] = v->bi_x[0]; v->bi_x[0] = (s16)clamp16(s); v->bi_y[1] = v->bi_y[0]; v->bi_y[0] = (s16)y; line[i] = y;
        }
        scaled(line, line, &v->volume, v->delta);
        for (int k = 0; k < CHANNELS; k++) scaled(to[k], line, &v->mix[k], v->mix_delta[k]);
        for (int i = 0; i < FRAME; i++) {
            const s32 middle = (to[4][i] + to[5][i]) * 181 >> 8;
            bus[i][0] += to[0][i] + (to[2][i] * 181 >> 8) + middle; bus[i][1] += to[1][i] + (to[3][i] * 181 >> 8) + middle;
        }
        if (!v->playing) S32(voices_guest + n * V_SIZE + V_STATE, 0);
    }
    pthread_mutex_unlock(&lock);
    s16 out[FRAME * 2];
    for (int i = 0; i < FRAME * 2; i++) { s32 s = (s32)((s64)bus[i / 2][i & 1] * loudness / 100); clipped += s != clamp16(s); out[i] = (s16)clamp16(s); }
    if (wav) wav_write(wav, out);
    if (on) {
        pthread_mutex_lock(&ring_lock);
        if (ring_in - ring_out < RING) memcpy(ring[ring_in++ % RING], out, sizeof out); else dropped++;
        pthread_cond_signal(&ring_filled); pthread_mutex_unlock(&ring_lock);
    }
    static u32 beats, most, clips;
    if (playing > most) most = playing;
    clips += clipped;
    if (++beats % 10000 == 0) { fprintf(stderr, "sound: at most %u voices, %u samples clipped, %u blocks dropped\n", most, clips, dropped); most = clips = 0; }
}
