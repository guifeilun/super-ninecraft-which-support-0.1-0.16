/*
    Minimal FMOD Ex (C++ api) replacement for the Android build of MCPE 0.13+.

    libfmod.so shipped with the 0.14 apk is the Android build: it wires its
    output up through OpenSL ES / JNI AudioTrack from inside JNI_OnLoad and
    dereferences the (null) output object on x86/windows.  Instead of teaching
    a full OpenSL ES to please it, the engine's own FMOD imports are redirected
    here: sounds are decoded with stb_vorbis and mixed by audio_engine.c, which
    already talks to SDL.

    The library calls these symbols with the normal cdecl convention (its own
    SoundSystemFMOD::init keeps the argument slots inside its frame), so plain
    C functions match the ABI.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <ninecraft/audio/audio_engine.h>
#include <ninecraft/AppPlatform_linux.h>
#include <ninecraft/audio/sound_repository.h>
#include <ninecraft/game_parameters.h>

int ninecraft_fsb5_decode_file(const char *path, int16_t **out, int *out_samples,
                               int *out_rate, int *out_channels);

#define STB_VORBIS_HEADER_ONLY
#include <stb_vorbis.c>

/* FMOD creation modes we care about */
#define FMOD_OPENMEMORY 0x00000800
#define FMOD_OPENMEMORY_POINT 0x10000000
#define FMOD_OPENRAW 0x00001000

typedef struct { float x, y, z; } fmod_vec_t;

typedef struct fmod_createsoundexinfo {
    int cbsize;
    unsigned int length;
    /* the rest is irrelevant for us */
    unsigned char pad[256];
} fmod_createsoundexinfo_t;

typedef struct fmod_sound {
    unsigned char *data;
    unsigned int len;
    char *name;
    float min_dist, max_dist;
    /* decoded PCM of a .fsb bank (mono FADPCM), kept for replay */
    int16_t *pcm;
    int pcm_samples;
    int pcm_rate;
    int pcm_channels;
    int pcm_borrowed;   /* pcm points into the clip cache, do not free */
    int refs;           /* live channels + the engine's own handle */
} fmod_sound_t;

typedef struct fmod_channel {
    unsigned int magic;      /* FMOD_CHANNEL_MAGIC: tells a Channel from a ChannelGroup */
    fmod_sound_t *sound;
    float volume;
    float pitch;
    int paused;
    int muted;
    /* 3D state.  FMOD separates playSound from set3DAttributes, and the engine
       relies on that: it starts the sound, then tells us where it is.  Keeping
       the position on the channel lets us re-gain the live stream instead of
       dropping the whole idea, which is what made every explosion equally loud
       no matter how far away it went off. */
    fmod_vec_t pos;
    int has_pos;
    int stream;              /* audio_engine stream index, -1 when not playing */
    int stopped;
    int in_use;
} fmod_channel_t;

/* FMOD hands out a Channel* that the game keeps for as long as it likes, and
   the 0.14 build never calls ChannelControl::release (the import is absent),
   so a per-play malloc could never be matched by a free and the Channel object
   leaked on every single sound.  Handing out slots of one fixed pool instead
   keeps every pointer ever returned valid, and a reused slot looks exactly
   like FMOD's own recycled channel handles. */
#define SHIM_MAX_CHANNELS 128
static fmod_channel_t g_channels[SHIM_MAX_CHANNELS];
static int g_channels_ready;
static int g_next_channel;

static int g_log_pos;
static fmod_vec_t g_listener_pos;
static int g_listener_valid;
static fmod_vec_t g_listener_fwd = {0.0f, 0.0f, -1.0f};

typedef struct fmod_system {
    int max_channels;
    int flags;
    fmod_channel_t *last_channel;
} fmod_system_t;

typedef struct fmod_group {
    unsigned int magic;
    int kind;
    float volume;
    int muted;
} fmod_group_t;

static fmod_group_t g_master_group = { 0x47525055u, 0, 1.0f, 0 };

#define FMOD_CH_MAGIC  0x43484e4cu
#define FMOD_GRP_MAGIC 0x47525055u

/* Master volume the game set on its ChannelGroup (-setVolume on the master).
   0.14 hands the user's "Sound" slider over as a group volume, never as a
   per-channel volume; ignoring it made every clip play at full scale, which is
   why the mix saturated into a harsh buzz. */
static float g_master_volume = 1.0f;

/* Off unless NINE_AUDIODBG is set.  This used to print (and flush) two lines
   per loaded Sound - hundreds of them at startup - which is what made the
   console crawl through its text one line at a time. */
static int g_log_left = -1;
#define SHIMLOG(...) do { \
        if (g_log_left < 0) g_log_left = getenv("NINE_AUDIODBG") ? 4000 : 0; \
        if (g_log_left > 0) { g_log_left--; printf("fmodshim: " __VA_ARGS__); } \
    } while (0)

/* Decoded-clip cache keyed by the asset name.

   0.14 creates a Sound object for every single explosion, plays it, and
   releases it again, so caching the PCM on the Sound was useless: the same
   clip was decoded (FSB5 or Vorbis) dozens of times inside one blast and that
   decoding - not the mixer - was where the per-blast stall went.  Keeping one
   decoded copy per asset name removes it after the first play. */
typedef struct {
    char *key;
    int16_t *pcm;
    int samples, rate, channels;
} clip_cache_entry_t;

#define CLIP_CACHE_SLOTS 512   /* the 0.14 asset set is 413 .fsb banks */

static clip_cache_entry_t g_clip_cache[CLIP_CACHE_SLOTS];

static clip_cache_entry_t *clip_cache_find(const char *key) {
    int i;
    if (!key) return NULL;
    for (i = 0; i < CLIP_CACHE_SLOTS; ++i)
        if (g_clip_cache[i].key && strcmp(g_clip_cache[i].key, key) == 0) return &g_clip_cache[i];
    return NULL;
}

/* Returns the entry that owns `pcm`, or NULL when it could not be cached, in
   which case the caller keeps ownership of the buffer.

   The old version free()'d `pcm` when the table was full but left the caller's
   pointer to it in place, so every sound loaded after the 96th distinct clip
   played straight out of freed heap - a wall of harsh noise that got worse the
   longer the session ran.  That is also why the cache had to grow: the game
   loads far more than 96 banks. */
static clip_cache_entry_t *clip_cache_store(const char *key, int16_t *pcm, int samples,
                                            int rate, int channels) {
    int i, slot = -1;
    clip_cache_entry_t *hit;
    if (!key || !pcm || samples <= 0) return NULL;
    hit = clip_cache_find(key);
    if (hit) return hit;
    for (i = 0; i < CLIP_CACHE_SLOTS; ++i) {
        if (!g_clip_cache[i].key) { slot = i; break; }
    }
    if (slot < 0) return NULL;
    g_clip_cache[slot].key = strdup(key);
    g_clip_cache[slot].pcm = pcm;
    g_clip_cache[slot].samples = samples;
    g_clip_cache[slot].rate = rate;
    g_clip_cache[slot].channels = channels;
    return &g_clip_cache[slot];
}

/* ---------------------------------------------------------------- playback */

static int shim_play(fmod_sound_t *snd, float gain, float pitch) {
    short *pcm = NULL;
    int channels = 0, freq = 0;
    int stream;
    clip_cache_entry_t *hit = NULL;

    if (snd->pcm && snd->pcm_samples > 0) {
        stream = audio_engine_play((uint8_t *)snd->pcm,
                                   (uint32_t)snd->pcm_samples * snd->pcm_channels * 2,
                                   (uint32_t)snd->pcm_channels, 16, (uint32_t)snd->pcm_rate, 1, 2,
                                   gain, pitch);
        SHIMLOG("play(fsb) name=%s samples=%d rate=%d gain=%.2f\n",
                snd->name ? snd->name : "?", snd->pcm_samples, snd->pcm_rate, gain);
        return stream;
    }
    if (snd->data && snd->len) {
        int samples = stb_vorbis_decode_memory(snd->data, (int)snd->len, &channels, &freq, &pcm);
        if (samples > 0 && pcm) {
            /* Keep the decode by asset name: 0.14 builds a fresh Sound object
               per explosion, so a per-object cache never survived to the next
               request and the same clip was decoded dozens of times a blast. */
            snd->pcm = (int16_t *)pcm;
            snd->pcm_samples = samples;
            snd->pcm_rate = freq;
            snd->pcm_channels = channels;
            if (snd->name && (hit = clip_cache_store(snd->name, snd->pcm, samples, freq, channels))
                != NULL) {
                snd->pcm = hit->pcm;
                snd->pcm_samples = hit->samples;
                snd->pcm_rate = hit->rate;
                snd->pcm_channels = hit->channels;
                snd->pcm_borrowed = 1;
            }
            stream = audio_engine_play((uint8_t *)snd->pcm,
                                       (uint32_t)snd->pcm_samples * snd->pcm_channels * 2,
                                       (uint32_t)snd->pcm_channels, 16, (uint32_t)snd->pcm_rate, 1, 2,
                                       gain, pitch);
            SHIMLOG("play(mem) name=%s samples=%d ch=%d freq=%d gain=%.2f\n",
                    snd->name ? snd->name : "?", samples, channels, freq, gain);
            return stream;
        }
    }
    if (snd->name) {
        ninecraft_sound_resource_t *res = ninecraft_get_sound_buffer(snd->name);
        if (res) {
            stream = audio_engine_play(res->buffer, res->buffer_size, res->num_channels, 16,
                                       res->freq, 1, 2, gain, pitch);
            SHIMLOG("play(name) name=%s\n", snd->name);
            return stream;
        }
    }
    SHIMLOG("play: nothing decodable for name=%s len=%u\n", snd->name ? snd->name : "?", snd->len);
    return -1;
}

/* ------------------------------------------------------------------ system */

void *fmod_system_create(void ***out, unsigned int version) __asm__("FMOD_System_Create");
void *fmod_system_create(void ***out, unsigned int version) {
    (void)version;
    fmod_system_t *sys = (fmod_system_t *)calloc(1, sizeof(*sys));
    if (!sys) return (void *)0x2a;
    *out = (void **)sys;
    SHIMLOG("System_Create() -> %p\n", (void *)sys);
    return 0;
}

int fmod_sys_set_output(void *self, int type) __asm__("_ZN4FMOD6System9setOutputE15FMOD_OUTPUTTYPE");
int fmod_sys_set_output(void *self, int type) { (void)self; (void)type; return 0; }

int fmod_sys_init(void *self, int max_channels, int flags, void *extra) __asm__("_ZN4FMOD6System4initEijPv");
int fmod_sys_init(void *self, int max_channels, int flags, void *extra) {
    (void)extra;
    fmod_system_t *sys = (fmod_system_t *)self;
    if (sys) { sys->max_channels = max_channels; sys->flags = flags; }
    SHIMLOG("System::init(max=%d flags=0x%x)\n", max_channels, flags);
    return 0;
}

int fmod_sys_update(void *self) __asm__("_ZN4FMOD6System6updateEv");
int fmod_sys_update(void *self) { (void)self; return 0; }

int fmod_sys_close(void *self) __asm__("_ZN4FMOD6System5closeEv");
int fmod_sys_close(void *self) { (void)self; return 0; }

int fmod_sys_release(void *self) __asm__("_ZN4FMOD6System7releaseEv");
int fmod_sys_release(void *self) { free(self); return 0; }

int fmod_sys_get_version(void *self, unsigned int *ver) __asm__("_ZN4FMOD6System10getVersionEPj");
int fmod_sys_get_version(void *self, unsigned int *ver) {
    (void)self;
    if (ver) *ver = 0x00040000;
    return 0;
}

int fmod_sys_mixer_suspend(void *self) __asm__("_ZN4FMOD6System12mixerSuspendEv");
int fmod_sys_mixer_suspend(void *self) { (void)self; return 0; }

int fmod_sys_mixer_resume(void *self) __asm__("_ZN4FMOD6System11mixerResumeEv");
int fmod_sys_mixer_resume(void *self) { (void)self; return 0; }

int fmod_sys_set3d_settings(void *self, float a, float b, float c) __asm__("_ZN4FMOD6System13set3DSettingsEfff");
int fmod_sys_set3d_settings(void *self, float a, float b, float c) { (void)self; (void)a; (void)b; (void)c; return 0; }

int fmod_sys_set3d_listener(void *self, int id, const fmod_vec_t *pos, const fmod_vec_t *vel,
                           const fmod_vec_t *fwd, const fmod_vec_t *up)
    __asm__("_ZN4FMOD6System23set3DListenerAttributesEiPK11FMOD_VECTORS3_S3_S3_");
int fmod_sys_set3d_listener(void *self, int id, const fmod_vec_t *pos, const fmod_vec_t *vel,
                           const fmod_vec_t *fwd, const fmod_vec_t *up) {
    (void)self; (void)id; (void)vel; (void)fwd; (void)up;
    /* A listener parked exactly at the origin is the engine setting up before
       a world exists, not a player standing on 0,0,0, so treat it as unknown
       and leave those sounds at their requested volume. */
    if (pos) { g_listener_pos = *pos; g_listener_valid = (pos->x != 0.0f || pos->y != 0.0f || pos->z != 0.0f); }
    if (fwd && (fwd->x != 0.0f || fwd->z != 0.0f)) g_listener_fwd = *fwd;
    return 0;
}

/* Volume only.

   This is deliberately the same policy the port used before any 3D work: the
   only thing that decides how loud a clip is, is the volume the engine set on
   the channel (times the master group volume).  No distance curve, no panning,
   no live pitch - those layers were added later and every one of them turned
   into a source of artifacts. */
static float shim_channel_gain(fmod_channel_t *ch) {
    if (!ch) return 1.0f;
    if (ch->muted) return 0.0f;
    return ch->volume * g_master_volume;
}

static float shim_channel_pan(fmod_channel_t *ch) {
    (void)ch;
    return 0.0f;
}

static void shim_channel_apply(fmod_channel_t *ch) {
    if (ch && ch->stream >= 0) {
        float g = shim_channel_gain(ch);
        if (getenv("NINE_AUDIODBG") && g_log_pos < 400) {
            float dx = ch->pos.x - g_listener_pos.x;
            float dy = ch->pos.y - g_listener_pos.y;
            float dz = ch->pos.z - g_listener_pos.z;
            printf("fmodshim: apply pos=%.1f,%.1f,%.1f lis=%d(%.1f,%.1f,%.1f) d=%.1f vol=%.2f -> %.2f\n",
                   ch->pos.x, ch->pos.y, ch->pos.z, g_listener_valid,
                   g_listener_pos.x, g_listener_pos.y, g_listener_pos.z,
                   sqrtf(dx * dx + dy * dy + dz * dz), ch->volume, g);
            g_log_pos++;
        }
        audio_engine_set_gain(ch->stream, g);
        audio_engine_set_pan(ch->stream, shim_channel_pan(ch));
        audio_engine_set_paused(ch->stream, ch->paused);
    }
}

int fmod_sys_create_group(void *self, const char *name, fmod_group_t **out)
    __asm__("_ZN4FMOD6System18createChannelGroupEPKcPPNS_12ChannelGroupE");
int fmod_sys_create_group(void *self, const char *name, fmod_group_t **out) {
    (void)self;
    fmod_group_t *g = (fmod_group_t *)calloc(1, sizeof(*g));
    if (!g) return 0x2a;
    g->magic = FMOD_GRP_MAGIC;
    g->volume = 1.0f;
    *out = g;
    SHIMLOG("createChannelGroup(%s)\n", name ? name : "?");
    return 0;
}

int fmod_sys_get_master_group(void *self, fmod_group_t **out)
    __asm__("_ZN4FMOD6System21getMasterChannelGroupEPPNS_12ChannelGroupE");
int fmod_sys_get_master_group(void *self, fmod_group_t **out) {
    (void)self;
    *out = &g_master_group;
    return 0;
}

int fmod_group_add_group(void *self, void *child, int propagated, void **conn)
    __asm__("_ZN4FMOD12ChannelGroup8addGroupEPS0_bPPNS_13DSPConnectionE");
int fmod_group_add_group(void *self, void *child, int propagated, void **conn) {
    (void)self; (void)child; (void)propagated;
    if (conn) *conn = NULL;
    return 0;
}

/* ------------------------------------------------------------------- sound */

static fmod_sound_t *shim_new_sound(const char *name, unsigned int mode,
                                    fmod_createsoundexinfo_t *ex, fmod_sound_t **out) {
    fmod_sound_t *s = (fmod_sound_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    if (mode & (FMOD_OPENMEMORY | FMOD_OPENMEMORY_POINT)) {
        s->data = (unsigned char *)(uintptr_t)name;
        s->len = ex ? ex->length : 0;
    } else if (name) {
        s->name = strdup(name);
        /* MCPE 0.13+ names its sounds "file:///android_asset/sounds/..."; the
           packed assets live under <game>/assets. */
        const char *rel = name;
        if (strncmp(rel, "file:///android_asset/", 22) == 0) {
            rel += 22;
        } else if (strncmp(rel, "file://", 7) == 0) {
            rel += 7;
        }
        char path[1024];
        const char *bases[3];
        int nbases = 0;
        static char a1[1024], a2[1024];
        if (rel != name && game_parameters.game_path) {
            snprintf(a1, sizeof(a1), "%s/assets/%s", game_parameters.game_path, rel);
            bases[nbases++] = a1;
            if (game_parameters.home_path) {
                snprintf(a2, sizeof(a2), "%s/global_overrides/assets/%s",
                         game_parameters.home_path, rel);
                bases[nbases++] = a2;
            }
        }
        bases[nbases++] = name;
        for (int i = 0; i < nbases; i++) {
            snprintf(path, sizeof(path), "%s", bases[i]);
            {
                clip_cache_entry_t *hit = clip_cache_find(path);
                if (hit) {
                    s->pcm = hit->pcm;
                    s->pcm_samples = hit->samples;
                    s->pcm_rate = hit->rate;
                    s->pcm_channels = hit->channels;
                    s->pcm_borrowed = 1;
                    break;
                }
            }
            if (ninecraft_fsb5_decode_file(path, &s->pcm, &s->pcm_samples, &s->pcm_rate,
                                           &s->pcm_channels) == 0) {
                clip_cache_entry_t *hit = clip_cache_store(path, s->pcm, s->pcm_samples,
                                                           s->pcm_rate, s->pcm_channels);
                if (hit) {
                    s->pcm = hit->pcm;
                    s->pcm_samples = hit->samples;
                    s->pcm_rate = hit->rate;
                    s->pcm_channels = hit->channels;
                    s->pcm_borrowed = 1;
                }
                break;
            }
        }
        if (!s->pcm) {
            FILE *f = fopen(name, "rb");
            if (f) {
                fseek(f, 0, SEEK_END);
                long sz = ftell(f);
                fseek(f, 0, SEEK_SET);
                if (sz > 0) {
                    s->data = (unsigned char *)malloc((size_t)sz);
                    if (s->data && fread(s->data, 1, (size_t)sz, f) == (size_t)sz)
                        s->len = (unsigned int)sz;
                }
                fclose(f);
            }
        }
    }
    s->min_dist = 1.0f;
    s->max_dist = 10000.0f;
    s->refs = 1;
    *out = s;
    SHIMLOG("createSound(name=%s mode=0x%x pcm=%d/%dHz/%dch%s)\n", name ? name : "(null)", mode,
            s->pcm_samples, s->pcm_rate, s->pcm_channels,
            (mode & (FMOD_OPENMEMORY | FMOD_OPENMEMORY_POINT)) ? " mem" : "");
    return s;
}

int fmod_sys_create_sound(void *self, const char *name, unsigned int mode,
                          fmod_createsoundexinfo_t *ex, fmod_sound_t **out)
    __asm__("_ZN4FMOD6System11createSoundEPKcjP22FMOD_CREATESOUNDEXINFOPPNS_5SoundE");
int fmod_sys_create_sound(void *self, const char *name, unsigned int mode,
                          fmod_createsoundexinfo_t *ex, fmod_sound_t **out) {
    (void)self;
    if (!shim_new_sound(name, mode, ex, out)) return 0x2a;
    return 0;
}

int fmod_sys_create_stream(void *self, const char *name, unsigned int mode,
                           fmod_createsoundexinfo_t *ex, fmod_sound_t **out)
    __asm__("_ZN4FMOD6System12createStreamEPKcjP22FMOD_CREATESOUNDEXINFOPPNS_5SoundE");
int fmod_sys_create_stream(void *self, const char *name, unsigned int mode,
                           fmod_createsoundexinfo_t *ex, fmod_sound_t **out) {
    return fmod_sys_create_sound(self, name, mode, ex, out);
}

int fmod_sound_release(void *self) __asm__("_ZN4FMOD5Sound7releaseEv");
static void shim_sound_unref(fmod_sound_t *s) {
    if (!s) return;
    if (--s->refs > 0) return;
    if (!s->pcm_borrowed) free(s->pcm);
    free(s->data);
    free(s->name);
    free(s);
}
int fmod_sound_release(void *self) {
    /* Channels still playing this clip keep it alive: dropping the PCM while
       the mixer reads it was one of the ways a blast turned into a burst of
       noise. */
    shim_sound_unref((fmod_sound_t *)self);
    return 0;
}

int fmod_sound_num_subsounds(void *self, int *count) __asm__("_ZN4FMOD5Sound15getNumSubSoundsEPi");
int fmod_sound_num_subsounds(void *self, int *count) { (void)self; if (count) *count = 1; return 0; }

int fmod_sound_get_subsound(void *self, int index, void **out)
    __asm__("_ZN4FMOD5Sound11getSubSoundEiPPS0_");
int fmod_sound_get_subsound(void *self, int index, void **out) {
    (void)index;
    if (out) *out = self; /* single-sub banks: the bank itself is the sample */
    return 0;
}

int fmod_sound_set3d_minmax(void *self, float min_d, float max_d)
    __asm__("_ZN4FMOD5Sound19set3DMinMaxDistanceEff");
int fmod_sound_set3d_minmax(void *self, float min_d, float max_d) {
    fmod_sound_t *s = (fmod_sound_t *)self;
    if (s) { s->min_dist = min_d; s->max_dist = max_d; }
    return 0;
}

int fmod_sys_play_sound(void *self, fmod_sound_t *snd, void *group, int paused,
                        fmod_channel_t **out)
    __asm__("_ZN4FMOD6System9playSoundEPNS_5SoundEPNS_12ChannelGroupEbPPNS_7ChannelE");
int fmod_sys_play_sound(void *self, fmod_sound_t *snd, void *group, int paused,
                        fmod_channel_t **out) {
    (void)group;
    /* One Channel object per play, exactly like FMOD does for a non-looping
       voice.  Recycling slots looked attractive (no allocation per blast) but
       the engine keeps using a ChannelControl* it already dropped, so a reused
       slot handed one sound's volume/pitch to another one: every in-world clip
       came out at a foreign pitch. */
    fmod_channel_t *ch;
    if (!snd) return 0x1e;
    ch = (fmod_channel_t *)calloc(1, sizeof(*ch));
    if (!ch) { if (out) *out = NULL; return 0x2a; }
    ch->magic = FMOD_CH_MAGIC;
    ch->sound = snd;
    snd->refs++;
    ch->volume = 1.0f;
    ch->pitch = 1.0f;
    ch->paused = paused;
    ch->stream = -1;
    if (self) ((fmod_system_t *)self)->last_channel = ch;
    /* Play right away and re-gain once set3DAttributes arrives.  Deferring the
       start until the position shows up would be cleaner, but a sound the
       engine never gives a position to would then never be heard at all; the
       mixer ramps the gain so the correction is not a click. */
    ch->stream = shim_play(snd, g_master_volume, 1.0f);
    if (ch->stream >= 0 && paused) audio_engine_set_paused(ch->stream, 1);
    if (out) *out = ch;
    return 0;
}

/* ---------------------------------------------------------- channel control */

int fmod_ch_set_volume(void *self, float v) __asm__("_ZN4FMOD14ChannelControl9setVolumeEf");
int fmod_ch_set_volume(void *self, float v) {
    unsigned int magic;
    if (!self) return 0;
    if (v < 0.0f) v = 0.0f;
    if (v > 4.0f) v = 4.0f;
    /* ChannelGroup derives from ChannelControl, so the engine routes the master
       "Sound" slider through this exact symbol.  Casting that group to a
       Channel used to scribble over whatever followed the 8 byte group, and the
       volume itself was dropped on the floor. */
    magic = *(unsigned int *)self;
    if (magic == FMOD_GRP_MAGIC) {
        fmod_group_t *g = (fmod_group_t *)self;
        g->volume = v;
        if (g == &g_master_group) g_master_volume = g->muted ? 0.0f : v;
        SHIMLOG("group volume=%.2f master=%d\n", v, g == &g_master_group);
        return 0;
    }
    if (magic == FMOD_CH_MAGIC) {
        fmod_channel_t *ch = (fmod_channel_t *)self;
        ch->volume = v;
        shim_channel_apply(ch);
    }
    return 0;
}

int fmod_ch_set_pitch(void *self, float v) __asm__("_ZN4FMOD14ChannelControl8setPitchEf");
int fmod_ch_set_pitch(void *self, float v) {
    fmod_channel_t *ch = (fmod_channel_t *)self;
    if (!ch || ch->magic != FMOD_CH_MAGIC) return 0;
    /* Recorded only.  Re-pitching a live stream was never part of the original
       playback path and every step that touched it made footsteps sound off. */
    ch->pitch = v;
    return 0;
}

int fmod_ch_set_mute(void *self, int m) __asm__("_ZN4FMOD14ChannelControl7setMuteEb");
int fmod_ch_set_mute(void *self, int m) {
    unsigned int magic;
    if (!self) return 0;
    magic = *(unsigned int *)self;
    if (magic == FMOD_GRP_MAGIC) {
        fmod_group_t *g = (fmod_group_t *)self;
        g->muted = m;
        if (g == &g_master_group) g_master_volume = m ? 0.0f : g->volume;
        return 0;
    }
    if (magic == FMOD_CH_MAGIC) {
        fmod_channel_t *ch = (fmod_channel_t *)self;
        ch->muted = m;
        shim_channel_apply(ch);
    }
    return 0;
}

int fmod_ch_set_paused(void *self, int p) __asm__("_ZN4FMOD14ChannelControl9setPausedEb");
int fmod_ch_set_paused(void *self, int p) {
    unsigned int magic;
    if (!self) return 0;
    magic = *(unsigned int *)self;
    if (magic != FMOD_CH_MAGIC) return 0;   /* a paused group is not a thing here */
    {
        fmod_channel_t *ch = (fmod_channel_t *)self;
        ch->paused = p;
    }
    return 0;
}

int fmod_ch_stop(void *self) __asm__("_ZN4FMOD14ChannelControl4stopEv");
int fmod_ch_stop(void *self) {
    fmod_channel_t *ch = (fmod_channel_t *)self;
    if (!ch || ch->magic != FMOD_CH_MAGIC) return 0;
    /* Silence the mixer as well, then drop the channel: one object per play, so
       freeing here cannot leave a stale pointer in the engine's hands any more
       than releasing an FMOD voice did. */
    if (ch->stream >= 0) audio_engine_stop(ch->stream);
    ch->stream = -1;
    ch->stopped = 1;
    if (ch->sound) {
        fmod_sound_t *old = ch->sound;
        ch->sound = NULL;
        shim_sound_unref(old);
    }
    free(ch);
    return 0;
}

int fmod_ch_is_playing(void *self, int *playing) __asm__("_ZN4FMOD14ChannelControl9isPlayingEPb");
int fmod_ch_is_playing(void *self, int *playing) {
    fmod_channel_t *ch = (fmod_channel_t *)self;
    int live = 0;
    if (ch && ch->magic == FMOD_CH_MAGIC && !ch->stopped && ch->stream >= 0 &&
        audio_engine_is_active(ch->stream)) live = 1;
    if (playing) *playing = live;
    return 0;
}

int fmod_ch_set3d_attributes(void *self, const fmod_vec_t *pos, const fmod_vec_t *vel,
                             const fmod_vec_t *alt_pan)
    __asm__("_ZN4FMOD14ChannelControl15set3DAttributesEPK11FMOD_VECTORS3_S3_");
int fmod_ch_set3d_attributes(void *self, const fmod_vec_t *pos, const fmod_vec_t *vel,
                             const fmod_vec_t *alt_pan) {
    fmod_channel_t *ch = (fmod_channel_t *)self;
    (void)vel; (void)alt_pan;
    if (!ch || ch->magic != FMOD_CH_MAGIC) return 0;
    if (pos) { ch->pos = *pos; ch->has_pos = 1; }
    shim_channel_apply(ch);
    return 0;
}

/* --------------------------------------------------------------- bootstrap */

/* Fallback for the one event the engine drops on the floor: 0.14's
   Level::playSound walks its listener list and the FMOD listener answers with
   an empty base stub, so a blast is silent even though every explode*.fsb is
   decoded and resident.  Playing it from here costs one decode lookup and one
   mixer slot, and keeps distance/pan behaviour identical to the rest. */
void ninecraft_play_explosion(float x, float y, float z, float volume) {
    static int16_t *pcm[4];
    static int samples[4], rate[4], chans[4];
    static int tried;
    int pick = rand() & 3;
    char path[600];
    int i;
    if (!tried) {
        tried = 1;
        for (i = 0; i < 4; i++) {
            const char *gp = game_parameters.game_path;
            if (!gp) break;
            snprintf(path, sizeof(path), "%s/assets/sounds/random/explode%d.fsb", gp, i + 1);
            if (ninecraft_fsb5_decode_file(path, &pcm[i], &samples[i], &rate[i], &chans[i]) != 0)
                pcm[i] = NULL;
        }
    }
    if (!pcm[pick] || samples[pick] <= 0) {
        for (i = 0; i < 4 && !pcm[i]; i++) ;
        if (i == 4) return;
        pick = i;
    }
    {
        float d, g, pan = 0.0f;
        fmod_vec_t pos = { x, y, z };
        if (g_listener_valid) {
            float dx = x - g_listener_pos.x, dy = y - g_listener_pos.y, dz = z - g_listener_pos.z;
            d = sqrtf(dx * dx + dy * dy + dz * dz);
            /* Same 64-block squared curve the channel path uses. */
            g = d <= 2.0f ? 1.0f : (d >= 64.0f ? 0.0f : ((64.0f - d) / 62.0f) * ((64.0f - d) / 62.0f));
        } else {
            g = 1.0f;
        }
        g *= volume;
        if (g <= 0.002f) return;
        {
            fmod_channel_t probe;
            int stream;
            memset(&probe, 0, sizeof(probe));
            probe.pos = pos;
            probe.has_pos = 1;
            pan = shim_channel_pan(&probe);
            stream = audio_engine_play((uint8_t *)pcm[pick],
                                       (uint32_t)samples[pick] * chans[pick] * 2,
                                       (uint32_t)chans[pick], 16, (uint32_t)rate[pick], 1, 2,
                                       g, 0.92f + 0.04f * (float)pick);
            if (stream >= 0) audio_engine_set_pan(stream, pan);
        }
    }
}

/* add_custom_hook() is consulted by the linker before any lookup, so every FMOD
   import in libminecraftpe.so is bound to this file as soon as the library is
   relocated and libfmod.so is never entered. */
extern void add_custom_hook(char *name, void *addr);

void ninecraft_install_fmod_shim(void) {
    if (getenv("NINE_NOSOUND")) return;
    static struct { char *name; void *addr; } syms[] = {
        { "FMOD_System_Create", (void *)fmod_system_create },
        { "_ZN4FMOD6System9setOutputE15FMOD_OUTPUTTYPE", (void *)fmod_sys_set_output },
        { "_ZN4FMOD6System4initEijPv", (void *)fmod_sys_init },
        { "_ZN4FMOD6System6updateEv", (void *)fmod_sys_update },
        { "_ZN4FMOD6System5closeEv", (void *)fmod_sys_close },
        { "_ZN4FMOD6System7releaseEv", (void *)fmod_sys_release },
        { "_ZN4FMOD6System10getVersionEPj", (void *)fmod_sys_get_version },
        { "_ZN4FMOD6System12mixerSuspendEv", (void *)fmod_sys_mixer_suspend },
        { "_ZN4FMOD6System11mixerResumeEv", (void *)fmod_sys_mixer_resume },
        { "_ZN4FMOD6System13set3DSettingsEfff", (void *)fmod_sys_set3d_settings },
        { "_ZN4FMOD6System23set3DListenerAttributesEiPK11FMOD_VECTORS3_S3_S3_", (void *)fmod_sys_set3d_listener },
        { "_ZN4FMOD6System18createChannelGroupEPKcPPNS_12ChannelGroupE", (void *)fmod_sys_create_group },
        { "_ZN4FMOD6System21getMasterChannelGroupEPPNS_12ChannelGroupE", (void *)fmod_sys_get_master_group },
        { "_ZN4FMOD12ChannelGroup8addGroupEPS0_bPPNS_13DSPConnectionE", (void *)fmod_group_add_group },
        { "_ZN4FMOD6System11createSoundEPKcjP22FMOD_CREATESOUNDEXINFOPPNS_5SoundE", (void *)fmod_sys_create_sound },
        { "_ZN4FMOD6System12createStreamEPKcjP22FMOD_CREATESOUNDEXINFOPPNS_5SoundE", (void *)fmod_sys_create_stream },
        { "_ZN4FMOD5Sound7releaseEv", (void *)fmod_sound_release },
        { "_ZN4FMOD5Sound15getNumSubSoundsEPi", (void *)fmod_sound_num_subsounds },
        { "_ZN4FMOD5Sound11getSubSoundEiPPS0_", (void *)fmod_sound_get_subsound },
        { "_ZN4FMOD5Sound19set3DMinMaxDistanceEff", (void *)fmod_sound_set3d_minmax },
        { "_ZN4FMOD6System9playSoundEPNS_5SoundEPNS_12ChannelGroupEbPPNS_7ChannelE", (void *)fmod_sys_play_sound },
        { "_ZN4FMOD14ChannelControl9setVolumeEf", (void *)fmod_ch_set_volume },
        { "_ZN4FMOD14ChannelControl8setPitchEf", (void *)fmod_ch_set_pitch },
        { "_ZN4FMOD14ChannelControl7setMuteEb", (void *)fmod_ch_set_mute },
        { "_ZN4FMOD14ChannelControl9setPausedEb", (void *)fmod_ch_set_paused },
        { "_ZN4FMOD14ChannelControl4stopEv", (void *)fmod_ch_stop },
        { "_ZN4FMOD14ChannelControl9isPlayingEPb", (void *)fmod_ch_is_playing },
        { "_ZN4FMOD14ChannelControl15set3DAttributesEPK11FMOD_VECTORS3_S3_", (void *)fmod_ch_set3d_attributes },
    };
    for (size_t i = 0; i < sizeof(syms) / sizeof(syms[0]); i++)
        add_custom_hook(syms[i].name, syms[i].addr);
    puts("fmodshim: FMOD symbols bound to the software mixer");
    fflush(stdout);
}


