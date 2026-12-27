#ifndef NINECRAFT_AUDIO_AUDIO_ENGINE_H
#define NINECRAFT_AUDIO_AUDIO_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void audio_engine_init();

void audio_engine_destroy();

void audio_engine_tick();

int audio_engine_play(uint8_t *buffer, uint32_t buffer_size, uint32_t num_channels, uint32_t bits_per_sample, uint32_t freq, uint32_t format, uint32_t endianess, float gain, float pitch);

/* Retune a stream that is already mixing.  The 3D shim needs this: FMOD sets
   the source position after playSound, and the mixer keeps running meanwhile,
   so gain has to be adjustable rather than fixed at enqueue time.  -1 ignored. */
void audio_engine_set_gain(int stream_index, float gain);

/* Stereo position, -1 = hard left, 0 = centre, +1 = hard right.  Applied as a
   balance on top of the distance gain so a sound behind the player's left
   shoulder actually sits on the left. */
void audio_engine_set_pan(int stream_index, float pan);

/* FMOD lets a sound start paused and un-pause it later; the mixer has to hold
   the read position rather than drop the stream, otherwise the clip is already
   half over by the time the engine asks for it. */
void audio_engine_set_paused(int stream_index, int paused);

/* Live pitch, so ChannelControl::setPitch retunes a running clip instead of
   being silently dropped (every footstep used to play at 1.0). */
void audio_engine_set_pitch(int stream_index, float pitch);

/* 1 while the stream is still mixing, 0 once it ran out or was stopped.  The
   shim answers ChannelControl::isPlaying from this instead of always lying. */
int audio_engine_is_active(int stream_index);

/* Hard stop, used by ChannelControl::stop.  Frees the buffer immediately and
   leaves the slot reusable. */
void audio_engine_stop(int stream_index);

#endif