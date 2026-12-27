/*
    FSB5 (FMOD sample bank) reader for the Android 0.13+ asset packs.

    The Pocket Edition assets ship every sound as a single-sub sound .fsb bank
    whose payload is FMOD's FADPCM (mode 0x10): 0x8c byte frames, each with a
    0xc byte header (two 4-byte coef/shift tables + two int16 history samples)
    followed by 8 x 4 x 8 nibbles, i.e. 256 samples per frame, mono.

    The decoder follows FMOD's own arithmetic (XA/PSX style ADPCM with tweaked
    coefficients); see the notes in the code.
*/

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FSB_FRAME_BYTES 0x8c
#define FSB_SAMPLES_PER_FRAME 256

static const int8_t fadpcm_coefs[7][2] = {
    {   0,   0 },
    {  60,   0 },
    { 122,  60 },
    { 115,  52 },
    {  98,  55 },
    {   0,   0 },
    {   0,   0 },
};

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int16_t clamp16(int32_t v) {
    if (v < -32768) return -32768;
    if (v > 32767) return 32767;
    return (int16_t)v;
}

static const int fsb_rates[11] = { 4000, 8000, 11000, 11025, 16000, 22050, 24000, 32000, 44100, 48000, 96000 };

static void fadpcm_decode_mono(const unsigned char *data, uint32_t bytes, int32_t num_samples,
                               int16_t *out) {
    int32_t written = 0;
    int32_t hist1 = 0, hist2 = 0;
    uint32_t pos = 0;

    while (pos + FSB_FRAME_BYTES <= bytes && written < num_samples) {
        const unsigned char *fr = data + pos;
        pos += FSB_FRAME_BYTES;

        uint32_t coefs = rd32(fr + 0x00);
        uint32_t shifts = rd32(fr + 0x04);
        hist1 = (int16_t)(fr[0x08] | (fr[0x09] << 8));
        hist2 = (int16_t)(fr[0x0a] | (fr[0x0b] << 8));

        for (int i = 0; i < 8; i++) {
            int index = (int)((coefs >> (i * 4)) & 0x0f) % 7;
            int shift = 22 - (int)((shifts >> (i * 4)) & 0x0f);
            int coef1 = fadpcm_coefs[index][0];
            int coef2 = fadpcm_coefs[index][1];

            for (int j = 0; j < 4; j++) {
                uint32_t nibbles = rd32(fr + 0x0c + 0x10 * i + 0x04 * j);

                for (int k = 0; k < 8; k++) {
                    int32_t sample = (int32_t)((nibbles >> (k * 4)) & 0x0f);
                    sample = (sample << 28) >> shift; /* sign extend + scale */
                    sample = (sample - hist2 * coef2 + hist1 * coef1) >> 6;
                    sample = clamp16(sample);

                    if (written < num_samples) out[written++] = (int16_t)sample;

                    hist2 = hist1;
                    hist1 = sample;
                }
            }
        }
    }

    while (written < num_samples) out[written++] = 0;
}

/* Multichannel FADPCM: FSB5 stores one 0x8c byte block per channel, blocks
   interleaved per frame ([ch0 f0][ch1 f0][ch0 f1][ch1 f1]... - same layout
   vgmstream opens as layout_interleave with block size 0x8c).  Each channel
   keeps its own history, and the result is written interleaved. */
static void fadpcm_decode_multi(const unsigned char *data, uint32_t bytes, int32_t num_samples,
                                int channels, int16_t *out) {
    int32_t written = 0;            /* frames written */
    int32_t hist1[8], hist2[8];
    int16_t scratch[8][FSB_SAMPLES_PER_FRAME];
    uint32_t pos = 0;
    const uint32_t block = FSB_FRAME_BYTES * (uint32_t)channels;

    for (int c = 0; c < channels && c < 8; c++) {
        hist1[c] = 0;
        hist2[c] = 0;
    }

    while (pos + block <= bytes && written < num_samples) {
        const unsigned char *frame = data + pos;
        pos += block;

        int32_t produced = FSB_SAMPLES_PER_FRAME;
        if (num_samples - written < produced) produced = num_samples - written;

        for (int c = 0; c < channels; c++) {
            const unsigned char *fr = frame + FSB_FRAME_BYTES * c;
            uint32_t coefs = rd32(fr + 0x00);
            uint32_t shifts = rd32(fr + 0x04);
            int32_t h1 = (int16_t)(fr[0x08] | (fr[0x09] << 8));
            int32_t h2 = (int16_t)(fr[0x0a] | (fr[0x0b] << 8));
            int n = 0;

            for (int i = 0; i < 8; i++) {
                int index = (int)((coefs >> (i * 4)) & 0x0f) % 7;
                int shift = 22 - (int)((shifts >> (i * 4)) & 0x0f);
                int coef1 = fadpcm_coefs[index][0];
                int coef2 = fadpcm_coefs[index][1];

                for (int j = 0; j < 4; j++) {
                    uint32_t nibbles = rd32(fr + 0x0c + 0x10 * i + 0x04 * j);

                    for (int k = 0; k < 8; k++) {
                        int32_t sample = (int32_t)((nibbles >> (k * 4)) & 0x0f);
                        sample = (sample << 28) >> shift;
                        sample = (sample - h2 * coef2 + h1 * coef1) >> 6;
                        sample = clamp16(sample);

                        scratch[c][n++] = (int16_t)sample;
                        h2 = h1;
                        h1 = sample;
                    }
                }
            }
            hist1[c] = h1;
            hist2[c] = h2;
        }

        for (int32_t s = 0; s < produced; s++) {
            for (int c = 0; c < channels; c++)
                out[(size_t)written * channels + (size_t)c] = scratch[c][s];
            written++;
        }
    }

    while (written < num_samples) {
        for (int c = 0; c < channels; c++)
            out[(size_t)written * channels + (size_t)c] = 0;
        written++;
    }
    (void)hist1;
    (void)hist2;
}

/* Decodes the first subsound of a FSB5 memory image.  Returns 0 on success and
   hands back malloc'ed interleaved int16 samples. */
int ninecraft_fsb5_decode_mem(const unsigned char *d, size_t size, int16_t **out,
                              int *out_samples, int *out_rate, int *out_channels) {
    if (size < 0x40 || memcmp(d, "FSB5", 4) != 0) return -1;

    uint32_t version = rd32(d + 0x04);
    uint32_t num_subsounds = rd32(d + 0x08);
    uint32_t sample_header_size = rd32(d + 0x0c);
    uint32_t name_table_size = rd32(d + 0x10);
    uint32_t data_size = rd32(d + 0x14);
    uint32_t mode = rd32(d + 0x18);

    uint32_t base = (version == 1) ? 0x3c : 0x40;
    if (num_subsounds == 0) return -1;
    if ((size_t)base + sample_header_size + name_table_size + data_size > size) return -1;

    uint64_t hdr = rd64(d + base);
    uint32_t next_chunk = (uint32_t)(hdr & 1);
    uint32_t freq_idx = (uint32_t)((hdr >> 1) & 0x0f);
    uint32_t ch_bits = (uint32_t)((hdr >> 5) & 0x03);
    int32_t num_samples = (int32_t)((hdr >> 34) & 0x3fffffff);

    int channels = 1;
    switch (ch_bits) {
        case 0: channels = 1; break;
        case 1: channels = 2; break;
        case 2: channels = 6; break;
        default: channels = 8; break;
    }
    int rate = (freq_idx < 11) ? fsb_rates[freq_idx] : 0;

    /* optional metadata chunks follow the sample header */
    uint32_t off = base + 8;
    uint32_t limit = base + sample_header_size;
    while (next_chunk && off + 4 <= limit) {
        uint32_t flag = rd32(d + off);
        uint32_t type = (flag >> 25) & 0x7f;
        uint32_t fsize = (flag >> 1) & 0xffffff;
        uint32_t cont = flag & 1;
        if (type == 0x01 && fsize >= 1) {
            channels = d[off + 4];
        } else if (type == 0x02 && fsize >= 4) {
            /* This is the real rate: FMOD stores a per-bank frequency here
               (37035 Hz for step/stone1.fsb, and so on), and the header index
               is only a coarse default.  Reading it is correct - 22784 samples
               at 37035 Hz is a 0.6 s footstep, at the table value it would be
               a 5 s drone. */
            rate = (int)rd32(d + off + 4);
        }
        off += 4 + fsize;
        if (!cont) break;
    }
    /* A few banks carry no usable rate index and no frequency chunk.  Refusing
       them made the engine's loader throw, so fall back to the rate the whole
       MCPE sound set is authored at instead. */
    if (rate <= 0) rate = 22050;
    if (num_samples <= 0) return -1;

    const unsigned char *data = d + base + sample_header_size + name_table_size;

    /* FMOD_SOUND_FORMAT_FADPCM */
    if ((mode & 0x7f) != 0x10) {
        printf("fsb5: unsupported codec mode 0x%x\n", mode & 0x7f);
        return -1;
    }
    if (channels != 1 && channels != 2) {
        printf("fsb5: %d channels not supported yet\n", channels);
        return -1;
    }

    int16_t *pcm = (int16_t *)malloc(sizeof(int16_t) * (size_t)num_samples * (size_t)channels);
    if (!pcm) return -1;
    if (channels == 1)
        fadpcm_decode_mono(data, data_size, num_samples, pcm);
    else
        fadpcm_decode_multi(data, data_size, num_samples, channels, pcm);

    *out = pcm;
    *out_samples = num_samples;
    *out_rate = rate;
    *out_channels = channels;
    return 0;
}

/* Same, but resolving a MCPE asset url ("file:///android_asset/sounds/x.fsb")
   against the game directory. */
/* A bank whose codec this decoder cannot handle is asked for again and again -
   the engine re-tries the sound on every event instead of remembering the
   failure, and each retry re-opens and re-reads the whole .fsb.  Remembering
   the misses turns a per-frame storm of file reads into a pointer compare. */
static struct { char path[160]; } g_fsb_fail[64];
static int g_fsb_fail_n;

int ninecraft_fsb5_decode_file(const char *path, int16_t **out, int *out_samples,
                               int *out_rate, int *out_channels) {
    int i;
    for (i = 0; i < g_fsb_fail_n; ++i)
        if (strcmp(g_fsb_fail[i].path, path) == 0) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return -1;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    int rc = (got == (size_t)sz) ? ninecraft_fsb5_decode_mem(buf, got, out, out_samples, out_rate,
                                                             out_channels)
                                 : -1;
    free(buf);
    if (rc != 0 && g_fsb_fail_n < 64 && strlen(path) < sizeof(g_fsb_fail[0].path)) {
        strcpy(g_fsb_fail[g_fsb_fail_n].path, path);
        g_fsb_fail_n++;
    }
    return rc;
}
