/* audio_backend.h - simbolos internos de cada backend */
#ifndef AUDIO_BACKEND_H
#define AUDIO_BACKEND_H

#include "audio.h"

#ifdef HAVE_PIPEWIRE
void *pwaudio_start(const AudioConfig *cfg);
void  pwaudio_stop(void *h);
void  pwaudio_set_mute(void *h, int m);
int   pwaudio_get_mute(void *h);
void  pwaudio_set_gain(void *h, float g);
float pwaudio_get_gain(void *h);
void  pwaudio_stats(void *h, AudioStats *st);
int   pwaudio_list(AudioDevList *sources, AudioDevList *sinks);
#endif

#ifdef HAVE_ALSA
void *alsaaudio_start(const AudioConfig *cfg);
void  alsaaudio_stop(void *h);
void  alsaaudio_set_mute(void *h, int m);
int   alsaaudio_get_mute(void *h);
void  alsaaudio_set_gain(void *h, float g);
float alsaaudio_get_gain(void *h);
void  alsaaudio_stats(void *h, AudioStats *st);
int   alsaaudio_list(AudioDevList *sources, AudioDevList *sinks);
#endif

#endif
