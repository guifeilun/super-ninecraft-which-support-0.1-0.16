#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define AUDIO_ENGINE_MAX_STREAMS 64

#define PCM_S 1
#define PCM_U 2
#define PCM_F 3
#define PCM_BE 1
#define PCM_LE 2

typedef struct {
    bool active;
    bool owns_buffer;
    uint8_t *buffer;
    uint32_t buffer_size;
    uint32_t num_channels;
    uint32_t bits_per_sample;
    uint32_t freq;
    uint32_t format;
    uint32_t endianess;
    float gain;
    float target_gain;
    float pitch;
    uint32_t frame_size;
    uint32_t frame_count;
    float sample_pos;
    float rate_ratio;
    float base_ratio;   /* rate_ratio at pitch 1.0 */
    float pan;          /* -1 left .. +1 right */
    int paused;
    uintptr_t src_key;
} audio_engine_stream_t;

static audio_engine_stream_t audio_engine_streams[AUDIO_ENGINE_MAX_STREAMS];
static SDL_AudioDeviceID audio_engine_device = 0;
static SDL_AudioSpec audio_engine_audio_spec;

static bool audio_engine_initialized = false;

static float audio_engine_decode_sample(uint8_t *sample_data, uint32_t sample_size, uint32_t format) {
    float sample = 0;
    if (sample_size == 1 && format == PCM_S) {
        int8_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample /= 128.0;
    } else if (sample_size == 2 && format == PCM_S) {
        int16_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample /= 32768.0;
    } else if (sample_size == 4 && format == PCM_S) {
        int32_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample /= 2147483648.0;
    } else if (sample_size == 1 && format == PCM_U) {
        uint8_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample -= 128.0;
        sample /= 128.0;
    } else if (sample_size == 2 && format == PCM_U) {
        uint16_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample -= 32768.0;
        sample /= 32768.0;
    } else if (sample_size == 4 && format == PCM_U) {
        uint32_t tmp;
        memcpy(&tmp, sample_data, sizeof(tmp));
        sample = (float)tmp;
        sample -= 2147483648.0;
        sample /= 2147483648.0;
    } else if (sample_size == 4 && format == PCM_F) {
        memcpy(&sample, sample_data, sizeof(sample));
    }
    return sample;
}

static void audio_engine_mix(audio_engine_stream_t *stream, Uint8 *out_stream, int len) {
    int sample_count = len / 4;
    int sample_size = stream->bits_per_sample / 8;
    float *out = (float *)out_stream;
    if (!stream->buffer || !stream->frame_size || stream->frame_count < 2) {
        stream->active = false;
        return;
    }
    /* Almost every sound in the game ships as 16-bit signed PCM, and the
       generic path below pays a function call plus a memcpy for every single
       sample.  With 64 streams live the callback was doing hundreds of
       thousands of those, which is exactly the window where the main thread
       blocks in SDL_LockAudioDevice while an explosion asks for new sounds. */
    if (sample_size == 2 && stream->format == PCM_S) {
        const int16_t *src = (const int16_t *)stream->buffer;
        int stride = (int)(stream->frame_size / 2);
        float gain = stream->gain, ratio = stream->rate_ratio, pos = stream->sample_pos;
        int outch = audio_engine_audio_spec.channels;
        for (int i = 0; i + outch <= sample_count; i += outch) {
            size_t frame_pos = (size_t)pos;
            const int16_t *f1, *f2;
            float frac;
            int ch;
            if (frame_pos + 1 >= stream->frame_count) { stream->active = false; break; }
            frac = pos - (float)frame_pos;
            f1 = src + frame_pos * stride;
            f2 = f1 + stride;
            for (ch = 0; ch < outch; ++ch) {
                int s1 = f1[ch % stream->num_channels];
                int s2 = f2[ch % stream->num_channels];
                float v = (float)s1 + ((float)s2 - (float)s1) * frac;
                out[i + ch] += v * (gain * (1.0f / 32768.0f));
                if (out[i + ch] > 1.0f) out[i + ch] = 1.0f;
                else if (out[i + ch] < -1.0f) out[i + ch] = -1.0f;
            }
            pos += ratio;
        }
        stream->sample_pos = pos;
        if ((uint32_t)pos >= stream->frame_count) stream->active = false;
        return;
    }
    for (int i = 0; i + audio_engine_audio_spec.channels <= sample_count;
         i += audio_engine_audio_spec.channels) {
        size_t frame_pos = (size_t)stream->sample_pos;
        if (frame_pos + 1 >= stream->frame_count) {
            stream->active = false;
            break;
        }
        float frac = stream->sample_pos - (float)frame_pos;
        uint8_t *frame1 = &stream->buffer[frame_pos * stream->frame_size];
        uint8_t *frame2 = &stream->buffer[(frame_pos + 1) * stream->frame_size];
        uint32_t num_channels = (stream->num_channels < audio_engine_audio_spec.channels) ? audio_engine_audio_spec.channels : stream->num_channels;

        for (int ch = 0; ch < num_channels; ++ch) {
            size_t idx1 = i + (ch % audio_engine_audio_spec.channels);
            size_t idx2 = (ch % stream->num_channels) * sample_size;
            float sample1 = audio_engine_decode_sample(&frame1[idx2], sample_size, stream->format);
            float sample2 = audio_engine_decode_sample(&frame2[idx2], sample_size, stream->format);
            float interpolated = sample1 + (sample2 - sample1) * frac;

            interpolated *= stream->gain;
            out[idx1] += interpolated;

            if (out[idx1] > 1.0f) {
                out[idx1] = 1.0f;
            }
            if (out[idx1] < -1.0f) {
                out[idx1] = -1.0f;
            }
        }
        stream->sample_pos += stream->rate_ratio;
    }
    if ((uint32_t)stream->sample_pos >= stream->frame_count) {
        stream->active = false;
    }
}

static void audio_engine_stream_stop(audio_engine_stream_t *stream) {
    stream->active = false;
    if (stream->owns_buffer) {
        free(stream->buffer);
    }
    stream->buffer = NULL;
    stream->owns_buffer = false;
}

static void SDLCALL audio_engine_audio_callback(void *userdata, Uint8 *stream, int len) {
    memset(stream, 0, len);
    for (int i = 0; i < AUDIO_ENGINE_MAX_STREAMS; ++i) {
        audio_engine_stream_t *audio_engine_stream = &audio_engine_streams[i];
        if (audio_engine_stream->active) {
            audio_engine_mix(audio_engine_stream, stream, len);
            if (!audio_engine_stream->active) {
                if (audio_engine_stream->owns_buffer) free(audio_engine_stream->buffer);
                audio_engine_stream->buffer = NULL;
                audio_engine_stream->owns_buffer = false;
            }
        }
    }
}

void audio_engine_init() {
    if (getenv("NINE_NOAUDIO") != NULL) {
        printf("audio: disabled by NINE_NOAUDIO\n");
        return;
    }
    if (!audio_engine_initialized) {
        SDL_AudioSpec desired_spec;

        if (SDL_Init(SDL_INIT_AUDIO) < 0) {
            printf("SDL_Init Audio failed: %s\n", SDL_GetError());
            return;
        }

        memset(&desired_spec, 0, sizeof(desired_spec));
        memset(&audio_engine_audio_spec, 0, sizeof(audio_engine_audio_spec));

        desired_spec.freq = 44100;
        desired_spec.format = AUDIO_F32LSB;
        desired_spec.channels = 2;
        desired_spec.samples = 1024;
        desired_spec.callback = audio_engine_audio_callback;

        audio_engine_device = SDL_OpenAudioDevice(NULL, 0, &desired_spec, &audio_engine_audio_spec, 0);

        if (!audio_engine_device) {
            printf("SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
            return;
        }

        SDL_PauseAudioDevice(audio_engine_device, 0);
        memset(audio_engine_streams, 0, sizeof(audio_engine_streams));
        audio_engine_initialized = true;
    }
}

void audio_engine_destroy() {
    if (audio_engine_initialized) {
        if (audio_engine_device) {
            SDL_CloseAudioDevice(audio_engine_device);
            audio_engine_device = 0;
        }
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_engine_initialized = false;
    }
}

void audio_engine_tick() {} // this is a stub and should not be modified

int audio_engine_play(uint8_t *buffer, uint32_t buffer_size, uint32_t num_channels, uint32_t bits_per_sample, uint32_t freq, uint32_t format, uint32_t endianess, float gain, float pitch) {
    uint8_t *copy;
    int slot = -1;
    if (!audio_engine_initialized || !buffer || !buffer_size) return -1;
    if (num_channels == 0 || num_channels > 2 || bits_per_sample == 0) return -1;
    if ((bits_per_sample % 8) != 0 || buffer_size > (8u << 20)) return -1;
    /* A burst of explosions asks for dozens of sounds in one frame.  Checking
       for a free slot before allocating keeps the main thread from copying tens
       of KB and then throwing the copy away because the mixer is saturated. */
    {
        uintptr_t key = (uintptr_t)buffer ^ (uintptr_t)buffer_size;
        int same = 0, free_slot = 0, i;
        for (i = 0; i < AUDIO_ENGINE_MAX_STREAMS; ++i) {
            if (!audio_engine_streams[i].active) free_slot = 1;
            else if (audio_engine_streams[i].src_key == key) same++;
        }
        /* A wall of TNT hands us the same explosion clip dozens of times in one
           frame.  Four overlapping copies already sound like a single blast, so
           everything past that is pure mixer cost. */
        if (!free_slot || same >= 4) return -1;
    }
    /* The engine hands us buffers it may recycle as soon as the enqueue call
       returns (OpenSL BufferQueue does exactly that), so playing straight from
       the caller's memory produced the garbled/echoing mess.  Own the data. */
    copy = (uint8_t *)malloc(buffer_size);
    if (!copy) return -1;
    memcpy(copy, buffer, buffer_size);
    {
        SDL_LockAudioDevice(audio_engine_device);
        for (int i = 0; i < AUDIO_ENGINE_MAX_STREAMS; ++i) {
            audio_engine_stream_t *audio_engine_stream = &audio_engine_streams[i];
            if (!audio_engine_stream->active) {
                audio_engine_stream->active = true;
                audio_engine_stream->buffer = copy;
                audio_engine_stream->owns_buffer = true;
                audio_engine_stream->buffer_size = buffer_size;
                audio_engine_stream->num_channels = num_channels;
                audio_engine_stream->bits_per_sample = bits_per_sample;
                audio_engine_stream->freq = freq;
                audio_engine_stream->format = format;
                audio_engine_stream->endianess = endianess;
                audio_engine_stream->gain = gain;
                audio_engine_stream->target_gain = gain;
                audio_engine_stream->pitch = pitch;
                audio_engine_stream->pan = 0.0f;
                audio_engine_stream->paused = 0;
                audio_engine_stream->frame_size = (bits_per_sample / 8) * num_channels;
                audio_engine_stream->frame_count = buffer_size / audio_engine_stream->frame_size;
                audio_engine_stream->sample_pos = 0;
                audio_engine_stream->src_key = (uintptr_t)buffer ^ (uintptr_t)buffer_size;
                /* Two callers feed this: the OpenSL shim passes kHz, the direct
                   AppPlatform::playSound path passes the real sample rate from
                   stb_vorbis (44.1 kHz).  Guessing kHz unconditionally made
                   every sound play ~1000x too fast.  Normalise instead. */
                {
                    float freq_hz = (freq > 1000u) ? (float)freq : (float)freq * 1000.0f;
                    float ratio;
                    if (freq_hz < 1000.0f) freq_hz = 44100.0f;
                    if (freq_hz > 192000.0f) freq_hz = 192000.0f;
                    if (!audio_engine_audio_spec.freq) audio_engine_audio_spec.freq = 44100;
                    ratio = (freq_hz * pitch) / (float)audio_engine_audio_spec.freq;
                    if (!(ratio > 0.02f)) ratio = 1.0f;   /* NaN / 0 guard */
                    if (ratio > 16.0f) ratio = 16.0f;
                    audio_engine_stream->rate_ratio = ratio;
                    audio_engine_stream->base_ratio = ratio / ((pitch > 0.0f) ? pitch : 1.0f);
                    if (!(audio_engine_stream->base_ratio > 0.01f)) audio_engine_stream->base_ratio = 1.0f;
                }
                copy = NULL;
                slot = i;
                if (getenv("NINE_AUDIODBG")) {
                    printf("audio: play freq=%u ch=%u bps=%u frames=%u ratio=%.4f gain=%.2f pitch=%.2f\n",
                           freq, num_channels, bits_per_sample,
                           audio_engine_stream->frame_count, audio_engine_stream->rate_ratio,
                           gain, pitch);
                    fflush(stdout);
                }
                break;
            }
        }
        SDL_UnlockAudioDevice(audio_engine_device);
    }
    if (copy) free(copy);  /* no free stream slot */
    return slot;
}

void audio_engine_set_gain(int stream_index, float gain) {
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return;
    if (!(gain >= 0.0f)) gain = 0.0f;
    if (gain > 4.0f) gain = 4.0f;
    audio_engine_streams[stream_index].gain = gain;
    audio_engine_streams[stream_index].target_gain = gain;
}

void audio_engine_set_pan(int stream_index, float pan) {
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return;
    if (!(pan == pan)) pan = 0.0f;             /* NaN guard */
    if (pan < -0.85f) pan = -0.85f;
    if (pan > 0.85f) pan = 0.85f;
    audio_engine_streams[stream_index].pan = pan;
}

void audio_engine_set_paused(int stream_index, int paused) {
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return;
    audio_engine_streams[stream_index].paused = paused ? 1 : 0;
}

void audio_engine_set_pitch(int stream_index, float pitch) {
    audio_engine_stream_t *s;
    float r;
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return;
    s = &audio_engine_streams[stream_index];
    if (!(pitch > 0.05f)) pitch = 1.0f;
    if (pitch > 4.0f) pitch = 4.0f;
    s->pitch = pitch;
    r = s->base_ratio * pitch;
    if (!(r > 0.02f)) r = 1.0f;
    if (r > 16.0f) r = 16.0f;
    s->rate_ratio = r;
}

int audio_engine_is_active(int stream_index) {
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return 0;
    return audio_engine_streams[stream_index].active ? 1 : 0;
}

void audio_engine_stop(int stream_index) {
    if (stream_index < 0 || stream_index >= AUDIO_ENGINE_MAX_STREAMS) return;
    if (!audio_engine_device) {
        audio_engine_stream_stop(&audio_engine_streams[stream_index]);
        return;
    }
    /* The mixer may be inside this stream right now, so take the device lock
       the same way play does. */
    SDL_LockAudioDevice(audio_engine_device);
    audio_engine_stream_stop(&audio_engine_streams[stream_index]);
    SDL_UnlockAudioDevice(audio_engine_device);
}