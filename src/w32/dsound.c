/*
 * DSOUND: IDirectSound and IDirectSoundBuffer as guest objects whose vtables
 * are host bridges (COM methods are stdcall, `this` first). Buffer memory is
 * guest heap, so Lock hands WA plain guest pointers. Our own mixer reads every
 * playing buffer (8/16-bit, mono/stereo, any rate; volume, pan, frequency) and
 * feeds one SDL audio stream; the play cursor is where the mixer has read.
 *
 * WA_MUTE=1 mixes as usual but plays silence (test runs). WA_WAV_DUMP=path
 * also writes the mix to a 16-bit WAV file, to check the sound without
 * listening.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <SDL3/SDL.h>

#include "w32.h"

#define DS_OK                 0u
#define DSERR_INVALIDPARAM    0x80070057u
#define DSERR_ALLOCATED       0x8878000Au
#define DSERR_INVALIDCALL     0x88780032u
#define DSERR_ALREADYINIT     0x88780082u
#define DSERR_BADFORMAT       0x88780064u
#define E_NOINTERFACE         0x80004002u

#define DSBCAPS_PRIMARYBUFFER 0x00000001u
#define DSBCAPS_CTRLFREQUENCY 0x00000020u
#define DSBCAPS_CTRLPAN       0x00000040u
#define DSBCAPS_CTRLVOLUME    0x00000080u
#define DSBCAPS_LOCSOFTWARE   0x00000008u
#define DSBLOCK_FROMWRITECURSOR 1u
#define DSBLOCK_ENTIREBUFFER  2u
#define DSBPLAY_LOOPING       1u
#define DSBSTATUS_PLAYING     1u
#define DSBSTATUS_LOOPING     4u

#define OUT_RATE   44100
#define SND_MAX    1024
#define WRITE_LEAD_MS 15

typedef struct {
    uint32_t va, bytes;
    int refs;
} SndData;

typedef struct {
    uint32_t obj;               /* guest object: [vtbl][index] */
    int refs;
    int primary;
    SndData *data;
    uint32_t flags;
    uint16_t channels, bits, block;
    uint32_t rate, freq;        /* format rate; current playback rate */
    int32_t vol, pan;
    float gl, gr;
    int playing, looping;
    double pos;                 /* in frames */
} Snd;

static SDL_Mutex *g_ds_lock;
static Snd *g_snd[SND_MAX];
static uint32_t g_ds_vt, g_dsb_vt, g_ds_obj;
static SDL_AudioStream *g_stream;
static int g_trace_ds;
/* Primary buffer format (SetFormat): only logged; the mix rate is ours. */
static uint32_t g_primary_rate = 22050;
static uint16_t g_primary_bits = 16, g_primary_ch = 2;

static SDL_IOStream *g_dump;
static uint32_t g_dump_bytes;

/* ---- the mixer (SDL audio thread) ---- */

static float sample_at(const Snd *s, const uint8_t *p, uint32_t frame, int ch)
{
    uint32_t c = s->channels > 1 ? (uint32_t)ch : 0u;
    if (s->bits == 8) return ((float)p[frame * s->block + c] - 128.0f) / 128.0f;
    return (float)(int16_t)(p[frame * s->block + 2 * c] | (p[frame * s->block + 2 * c + 1] << 8)) / 32768.0f;
}

static void mix_one(Snd *s, float *out, int n)
{
    const uint8_t *p = (const uint8_t *)G2H(s->data->va);
    uint32_t frames = s->data->bytes / s->block;
    double step = (double)s->freq / OUT_RATE;
    int i;
    if (!frames) { s->playing = 0; return; }
    for (i = 0; i < n; i++) {
        uint32_t a = (uint32_t)s->pos, b = a + 1;
        float f = (float)(s->pos - a), l, r;
        if (b >= frames) b = s->looping ? 0 : a;
        l = sample_at(s, p, a, 0) + (sample_at(s, p, b, 0) - sample_at(s, p, a, 0)) * f;
        r = s->channels > 1 ? sample_at(s, p, a, 1) + (sample_at(s, p, b, 1) - sample_at(s, p, a, 1)) * f : l;
        out[2 * i] += l * s->gl;
        out[2 * i + 1] += r * s->gr;
        s->pos += step;
        if (s->pos >= frames) {
            if (s->looping) s->pos = fmod(s->pos, (double)frames);
            else { s->playing = 0; s->pos = 0; return; }
        }
    }
}

static void dump_header(void)
{
    uint8_t h[44];
    uint32_t v;
    memcpy(h, "RIFF", 4); v = 36 + g_dump_bytes; memcpy(h + 4, &v, 4);
    memcpy(h + 8, "WAVEfmt ", 8); v = 16; memcpy(h + 16, &v, 4);
    h[20] = 1; h[21] = 0; h[22] = 2; h[23] = 0;
    v = OUT_RATE; memcpy(h + 24, &v, 4);
    v = OUT_RATE * 4; memcpy(h + 28, &v, 4);
    h[32] = 4; h[33] = 0; h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4); memcpy(h + 40, &g_dump_bytes, 4);
    SDL_SeekIO(g_dump, 0, SDL_IO_SEEK_SET);
    SDL_WriteIO(g_dump, h, 44);
    SDL_SeekIO(g_dump, 0, SDL_IO_SEEK_END);
}

static void SDLCALL audio_cb(void *ud, SDL_AudioStream *st, int additional, int total)
{
    static float buf[2 * 4096];
    (void)ud; (void)total;
    while (additional > 0) {
        int n = additional / 8, i;
        if (n > 4096) n = 4096;
        if (n <= 0) break;
        memset(buf, 0, sizeof(float) * 2 * (size_t)n);
        SDL_LockMutex(g_ds_lock);
        for (i = 0; i < SND_MAX; i++)
            if (g_snd[i] && g_snd[i]->playing && !g_snd[i]->primary) mix_one(g_snd[i], buf, n);
        SDL_UnlockMutex(g_ds_lock);
        for (i = 0; i < 2 * n; i++) buf[i] = buf[i] > 1.0f ? 1.0f : buf[i] < -1.0f ? -1.0f : buf[i];
        if (g_dump) {
            int16_t pcm[2 * 4096];
            for (i = 0; i < 2 * n; i++) pcm[i] = (int16_t)lrintf(buf[i] * 32767.0f);
            SDL_WriteIO(g_dump, pcm, (size_t)n * 4);
            g_dump_bytes += (uint32_t)n * 4;
            dump_header();
        }
        SDL_PutAudioStreamData(st, buf, n * 8);
        additional -= n * 8;
    }
}

static int audio_open(void)
{
    SDL_AudioSpec spec;
    const char *dump = getenv("WA_WAV_DUMP");
    if (g_stream) return 1;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        port_log("[DSOUND] no audio: %s\n", SDL_GetError());
        return 0;
    }
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    spec.format = SDL_AUDIO_F32;
    spec.channels = 2;
    spec.freq = OUT_RATE;
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_cb, NULL);
    if (!g_stream) {
        port_log("[DSOUND] no audio device: %s\n", SDL_GetError());
        return 0;
    }
    if (getenv("WA_MUTE") && atoi(getenv("WA_MUTE"))) SDL_SetAudioStreamGain(g_stream, 0.0f);
    if (dump && *dump && (g_dump = SDL_IOFromFile(dump, "wb"))) dump_header();
    SDL_ResumeAudioStreamDevice(g_stream);
    port_log("[DSOUND] mixing at %d Hz stereo%s%s\n", OUT_RATE,
             getenv("WA_MUTE") && atoi(getenv("WA_MUTE")) ? " (muted)" : "", g_dump ? " (dumping)" : "");
    return 1;
}

/* ---- objects ---- */

static Snd *snd_of(uint32_t obj)
{
    uint32_t i = MEM32(obj + 4);
    return i < SND_MAX && g_snd[i] && g_snd[i]->obj == obj ? g_snd[i] : NULL;
}

static float db_gain(int32_t hundredths) { return hundredths <= -10000 ? 0.0f : powf(10.0f, (float)hundredths / 2000.0f); }

static void snd_gains(Snd *s)
{
    float g = db_gain(s->vol);
    s->gl = g * (s->pan > 0 ? db_gain(-s->pan) : 1.0f);
    s->gr = g * (s->pan < 0 ? db_gain(s->pan) : 1.0f);
}

/* New buffer object; data shared with `share` (DuplicateSoundBuffer) or fresh. */
static Snd *snd_new(void)
{
    int i;
    Snd *s;
    for (i = 0; i < SND_MAX; i++) if (!g_snd[i]) break;
    if (i == SND_MAX) return NULL;
    s = (Snd *)SDL_calloc(1, sizeof(Snd));
    s->obj = guest_malloc(8, 1);
    MEM32(s->obj) = g_dsb_vt;
    MEM32(s->obj + 4) = (uint32_t)i;
    s->refs = 1;
    g_snd[i] = s;
    return s;
}

static void snd_free(Snd *s)
{
    uint32_t i = MEM32(s->obj + 4);
    g_snd[i] = NULL;
    if (s->data && --s->data->refs == 0) {
        guest_free(s->data->va);
        SDL_free(s->data);
    }
    MEM32(s->obj) = 0;
    guest_free(s->obj);
    SDL_free(s);
}

static int set_format(Snd *s, uint32_t wfx)
{
    uint16_t tag = MEM16(wfx), ch = MEM16(wfx + 2), bits = MEM16(wfx + 14);
    uint32_t rate = MEM32(wfx + 4);
    if (tag != 1 || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) || !rate) return 0;
    s->channels = ch;
    s->bits = bits;
    s->block = (uint16_t)(ch * bits / 8);
    s->rate = s->freq = rate;
    return 1;
}

/* ---- IDirectSound ---- */

W32(ds_QueryInterface) { if (ARG(2)) MEM32(ARG(2)) = 0; RET(3, E_NOINTERFACE); }
W32(ds_AddRef) { RET(1, 2); }
W32(ds_Release) { RET(1, 1); }   /* one device object for the whole run */

/* CreateSoundBuffer(this, DSBUFFERDESC*, IDirectSoundBuffer**, outer) */
W32(ds_CreateSoundBuffer)
{
    uint32_t d = ARG(1), flags = MEM32(d + 4), bytes = MEM32(d + 8), wfx = MEM32(d + 16);
    Snd *s;
    MEM32(ARG(2)) = 0;
    SDL_LockMutex(g_ds_lock);
    s = snd_new();
    if (!s) { SDL_UnlockMutex(g_ds_lock); RET(4, DSERR_ALLOCATED); }
    s->flags = flags;
    s->vol = 0; s->pan = 0;
    snd_gains(s);
    if (flags & DSBCAPS_PRIMARYBUFFER) {
        s->primary = 1;
        s->channels = g_primary_ch; s->bits = g_primary_bits;
        s->block = (uint16_t)(s->channels * s->bits / 8);
        s->rate = s->freq = g_primary_rate;
    } else if (!wfx || !set_format(s, wfx) || bytes < 4 || bytes > (64u << 20)) {
        port_log("[DSOUND] CreateSoundBuffer: bad format (flags %X bytes %u wfx %08X)\n", flags, bytes, wfx);
        snd_free(s);
        SDL_UnlockMutex(g_ds_lock);
        RET(4, wfx ? DSERR_BADFORMAT : DSERR_INVALIDPARAM);
    } else {
        s->data = (SndData *)SDL_calloc(1, sizeof(SndData));
        s->data->bytes = bytes - bytes % s->block;
        s->data->va = guest_malloc(bytes, 1);
        s->data->refs = 1;
        if (s->bits == 8) memset(G2H(s->data->va), 0x80, bytes);
    }
    SDL_UnlockMutex(g_ds_lock);
    if (g_trace_ds)
        port_log("[DSOUND] CreateSoundBuffer(flags %X, %u bytes, %u Hz %u-bit %u ch) -> %08X\n", flags, bytes,
                 s->rate, s->bits, s->channels, s->obj);
    MEM32(ARG(2)) = s->obj;
    RET(4, DS_OK);
}

/* DSCAPS: software mixing only, every format, any rate. */
W32(ds_GetCaps)
{
    uint32_t c = ARG(1);
    uint32_t size = MEM32(c);
    if (size < 96) RET(2, DSERR_INVALIDPARAM);
    memset(G2H(c + 4), 0, size - 4);
    MEM32(c + 4) = 0x1u | 0x2u | 0x4u | 0x8u | 0x10u | 0x100u | 0x200u | 0x400u | 0x800u;
    MEM32(c + 8) = 100;                 /* dwMinSecondarySampleRate */
    MEM32(c + 12) = 200000;             /* dwMaxSecondarySampleRate */
    MEM32(c + 16) = 1;                  /* dwPrimaryBuffers */
    RET(2, DS_OK);
}

W32(ds_DuplicateSoundBuffer)
{
    Snd *src, *s;
    MEM32(ARG(2)) = 0;
    SDL_LockMutex(g_ds_lock);
    src = snd_of(ARG(1));
    if (!src || src->primary) { SDL_UnlockMutex(g_ds_lock); RET(3, DSERR_INVALIDCALL); }
    s = snd_new();
    if (!s) { SDL_UnlockMutex(g_ds_lock); RET(3, DSERR_ALLOCATED); }
    s->flags = src->flags;
    s->channels = src->channels; s->bits = src->bits; s->block = src->block;
    s->rate = src->rate; s->freq = src->freq;
    s->vol = src->vol; s->pan = src->pan;
    snd_gains(s);
    s->data = src->data;
    s->data->refs++;
    SDL_UnlockMutex(g_ds_lock);
    MEM32(ARG(2)) = s->obj;
    RET(3, DS_OK);
}

W32(ds_SetCooperativeLevel) { RET(3, DS_OK); }
W32(ds_Compact) { RET(1, DS_OK); }
W32(ds_GetSpeakerConfig) { MEM32(ARG(1)) = 4; RET(2, DS_OK); }   /* DSSPEAKER_STEREO */
W32(ds_SetSpeakerConfig) { RET(2, DS_OK); }
W32(ds_Initialize) { RET(2, DSERR_ALREADYINIT); }

/* ---- IDirectSoundBuffer ---- */

#define LOCKED_SND(nargs)                                               \
    Snd *s;                                                             \
    SDL_LockMutex(g_ds_lock);                                           \
    s = snd_of(ARG(0));                                                 \
    if (!s) { SDL_UnlockMutex(g_ds_lock); RET(nargs, DSERR_INVALIDCALL); }
#define DONE(nargs, v) do { SDL_UnlockMutex(g_ds_lock); RET(nargs, v); } while (0)

W32(dsb_QueryInterface) { if (ARG(2)) MEM32(ARG(2)) = 0; RET(3, E_NOINTERFACE); }
W32(dsb_AddRef) { LOCKED_SND(1) DONE(1, ++s->refs); }
W32(dsb_Release)
{
    int r;
    LOCKED_SND(1)
    r = --s->refs;
    if (r <= 0) { snd_free(s); r = 0; }
    DONE(1, r);
}

W32(dsb_GetCaps)
{
    uint32_t c = ARG(1);
    LOCKED_SND(2)
    MEM32(c + 4) = s->flags | DSBCAPS_LOCSOFTWARE;
    MEM32(c + 8) = s->data ? s->data->bytes : 0;
    MEM32(c + 12) = 0;
    MEM32(c + 16) = 0;
    DONE(2, DS_OK);
}

static uint32_t play_cursor(const Snd *s)
{
    return s->data ? ((uint32_t)s->pos * s->block) % (s->data->bytes ? s->data->bytes : 1u) : 0u;
}

static uint32_t write_cursor(const Snd *s)
{
    uint32_t lead;
    if (!s->data || !s->playing) return play_cursor(s);
    lead = (s->freq * WRITE_LEAD_MS / 1000u) * s->block;
    return (play_cursor(s) + lead) % s->data->bytes;
}

W32(dsb_GetCurrentPosition)
{
    LOCKED_SND(3)
    if (ARG(1)) MEM32(ARG(1)) = play_cursor(s);
    if (ARG(2)) MEM32(ARG(2)) = write_cursor(s);
    DONE(3, DS_OK);
}

/* GetFormat(this, WAVEFORMATEX*, size, *written) */
W32(dsb_GetFormat)
{
    uint8_t w[18];
    uint32_t n;
    LOCKED_SND(4)
    memset(w, 0, sizeof(w));
    w[0] = 1;
    memcpy(w + 2, &s->channels, 2);
    memcpy(w + 4, &s->rate, 4);
    { uint32_t avg = s->rate * s->block; memcpy(w + 8, &avg, 4); }
    memcpy(w + 12, &s->block, 2);
    memcpy(w + 14, &s->bits, 2);
    n = ARG(2) < sizeof(w) ? ARG(2) : (uint32_t)sizeof(w);
    if (ARG(1)) memcpy(ARGP(1), w, n);
    if (ARG(3)) MEM32(ARG(3)) = ARG(1) ? n : (uint32_t)sizeof(w);
    DONE(4, DS_OK);
}

W32(dsb_GetVolume) { LOCKED_SND(2) MEM32(ARG(1)) = (uint32_t)s->vol; DONE(2, DS_OK); }
W32(dsb_GetPan) { LOCKED_SND(2) MEM32(ARG(1)) = (uint32_t)s->pan; DONE(2, DS_OK); }
W32(dsb_GetFrequency) { LOCKED_SND(2) MEM32(ARG(1)) = s->freq; DONE(2, DS_OK); }
W32(dsb_GetStatus)
{
    LOCKED_SND(2)
    MEM32(ARG(1)) = s->playing ? DSBSTATUS_PLAYING | (s->looping ? DSBSTATUS_LOOPING : 0u) : 0u;
    DONE(2, DS_OK);
}
W32(dsb_Initialize) { RET(3, DSERR_ALREADYINIT); }

/* Lock(this, offset, bytes, *p1, *n1, *p2, *n2, flags) */
W32(dsb_Lock)
{
    uint32_t off = ARG(1), n = ARG(2), flags = ARG(7), size, first;
    LOCKED_SND(8)
    if (!s->data) DONE(8, DSERR_INVALIDCALL);
    size = s->data->bytes;
    if (flags & DSBLOCK_FROMWRITECURSOR) off = write_cursor(s);
    if (flags & DSBLOCK_ENTIREBUFFER) n = size;
    if (off >= size || n > size || !n) DONE(8, DSERR_INVALIDPARAM);
    first = size - off < n ? size - off : n;
    MEM32(ARG(3)) = s->data->va + off;
    MEM32(ARG(4)) = first;
    if (ARG(5)) MEM32(ARG(5)) = n > first ? s->data->va : 0;
    if (ARG(6)) MEM32(ARG(6)) = n - first;
    DONE(8, DS_OK);
}

W32(dsb_Play)
{
    LOCKED_SND(4)
    s->looping = (ARG(3) & DSBPLAY_LOOPING) != 0;
    s->playing = 1;
    DONE(4, DS_OK);
}

W32(dsb_SetCurrentPosition)
{
    LOCKED_SND(2)
    if (s->data && s->block) s->pos = (double)((ARG(1) % (s->data->bytes ? s->data->bytes : 1u)) / s->block);
    DONE(2, DS_OK);
}

W32(dsb_SetFormat)
{
    uint32_t wfx = ARG(1);
    LOCKED_SND(2)
    if (!s->primary) DONE(2, DSERR_INVALIDCALL);
    g_primary_ch = MEM16(wfx + 2);
    g_primary_rate = MEM32(wfx + 4);
    g_primary_bits = MEM16(wfx + 14);
    port_log("[DSOUND] primary format %u Hz %u-bit %u ch (we mix at %d Hz)\n", g_primary_rate, g_primary_bits,
             g_primary_ch, OUT_RATE);
    DONE(2, DS_OK);
}

W32(dsb_SetVolume)
{
    int32_t v = (int32_t)ARG(1);
    LOCKED_SND(2)
    if (v > 0 || v < -10000) DONE(2, DSERR_INVALIDPARAM);
    if (g_trace_ds && v != s->vol) port_log("[DSOUND] %08X volume %d (1/100 dB)\n", s->obj, v);
    s->vol = v;
    snd_gains(s);
    DONE(2, DS_OK);
}

W32(dsb_SetPan)
{
    int32_t v = (int32_t)ARG(1);
    LOCKED_SND(2)
    if (v > 10000 || v < -10000) DONE(2, DSERR_INVALIDPARAM);
    s->pan = v;
    snd_gains(s);
    DONE(2, DS_OK);
}

W32(dsb_SetFrequency)
{
    uint32_t f = ARG(1);
    LOCKED_SND(2)
    if (f && (f < 100 || f > 200000)) DONE(2, DSERR_INVALIDPARAM);
    s->freq = f ? f : s->rate;
    DONE(2, DS_OK);
}

W32(dsb_Stop) { LOCKED_SND(1) s->playing = 0; DONE(1, DS_OK); }
W32(dsb_Unlock) { RET(5, DS_OK); }
W32(dsb_Restore) { RET(1, DS_OK); }

static uint32_t make_vtable(const char *iface, const w32_handler *fns, const uint8_t *nargs, int n)
{
    uint32_t vt = guest_static_alloc(4u * (uint32_t)n);
    int i;
    for (i = 0; i < n; i++) {
        char label[64];
        snprintf(label, sizeof(label), "%s slot %d", iface, i);
        MEM32(vt + 4u * (uint32_t)i) = bridge_for_host(fns[i], SDL_strdup(label), nargs[i]);
    }
    return vt;
}

static void ds_init(void)
{
    static const w32_handler ds[] = {
        w_ds_QueryInterface, w_ds_AddRef, w_ds_Release, w_ds_CreateSoundBuffer, w_ds_GetCaps,
        w_ds_DuplicateSoundBuffer, w_ds_SetCooperativeLevel, w_ds_Compact, w_ds_GetSpeakerConfig,
        w_ds_SetSpeakerConfig, w_ds_Initialize,
    };
    static const uint8_t ds_n[] = { 3, 1, 1, 4, 2, 3, 3, 1, 2, 2, 2 };
    static const w32_handler dsb[] = {
        w_dsb_QueryInterface, w_dsb_AddRef, w_dsb_Release, w_dsb_GetCaps, w_dsb_GetCurrentPosition,
        w_dsb_GetFormat, w_dsb_GetVolume, w_dsb_GetPan, w_dsb_GetFrequency, w_dsb_GetStatus,
        w_dsb_Initialize, w_dsb_Lock, w_dsb_Play, w_dsb_SetCurrentPosition, w_dsb_SetFormat,
        w_dsb_SetVolume, w_dsb_SetPan, w_dsb_SetFrequency, w_dsb_Stop, w_dsb_Unlock, w_dsb_Restore,
    };
    static const uint8_t dsb_n[] = { 3, 1, 1, 2, 3, 4, 2, 2, 2, 2, 3, 8, 4, 2, 2, 2, 2, 2, 1, 5, 1 };
    if (g_ds_obj) return;
    g_trace_ds = getenv("WA_TRACE_SOUND") != NULL;
    g_ds_lock = SDL_CreateMutex();
    g_ds_vt = make_vtable("IDirectSound", ds, ds_n, (int)SDL_arraysize(ds));
    g_dsb_vt = make_vtable("IDirectSoundBuffer", dsb, dsb_n, (int)SDL_arraysize(dsb));
    g_ds_obj = guest_static_alloc(8);
    MEM32(g_ds_obj) = g_ds_vt;
}

/* DirectSoundCreate(guid, IDirectSound**, outer) */
W32(DirectSoundCreate)
{
    if (ARG(1)) MEM32(ARG(1)) = 0;
    ds_init();                                          /* before the mixer can run */
    if (getenv("WA_NO_SOUND") || !audio_open()) {
        port_log("[DSOUND] DirectSoundCreate: no sound device (DSERR_NODRIVER)\n");
        RET(3, 0x88780078u);
    }
    MEM32(ARG(1)) = g_ds_obj;
    RET(3, DS_OK);
}

const W32Export w32_dsound_exports[] = {
    XO(DirectSoundCreate, 1, 3),
    XEND
};
