/* audio.c - despacho entre backends */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "audio.h"
#include "audio_backend.h"

struct AudioCtx {
    int kind;            /* 0 = pipewire, 1 = alsa */
    void *h;
};

static int backend_kind(const char *backend)
{
    if (!backend || !*backend || !strcmp(backend, "auto")) {
#ifdef HAVE_PIPEWIRE
        return 0;
#elif defined(HAVE_ALSA)
        return 1;
#else
        return -1;
#endif
    }
#ifdef HAVE_PIPEWIRE
    if (!strcmp(backend, "pipewire") || !strcmp(backend, "pw")) return 0;
#endif
#ifdef HAVE_ALSA
    if (!strcmp(backend, "alsa")) return 1;
#endif
    if (!strcmp(backend, "none") || !strcmp(backend, "off")) return -2;
    return -1;
}

AudioCtx *audio_start(const char *backend, const AudioConfig *cfg)
{
    int kind = backend_kind(backend);
    void *h = NULL;
    int automatic = (!backend || !*backend || !strcmp(backend, "auto"));

    if (kind < 0) {
        if (kind == -1)
            fprintf(stderr, "[audio] backend '%s' indisponivel nesta build\n",
                    backend ? backend : "auto");
        return NULL;
    }

    if (kind == 0) {
#ifdef HAVE_PIPEWIRE
        h = pwaudio_start(cfg);
#endif
#ifdef HAVE_ALSA
        if (!h && automatic) {
            fprintf(stderr, "[audio] PipeWire indisponivel, tentando ALSA direto\n");
            h = alsaaudio_start(cfg);
            if (h) kind = 1;
        }
#endif
    } else {
#ifdef HAVE_ALSA
        h = alsaaudio_start(cfg);
#endif
    }
    if (!h) return NULL;

    AudioCtx *a = (AudioCtx *)calloc(1, sizeof(AudioCtx));
    if (!a) return NULL;
    a->kind = kind;
    a->h = h;
    return a;
}

void audio_stop(AudioCtx *a)
{
    if (!a) return;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) pwaudio_stop(a->h);
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) alsaaudio_stop(a->h);
#endif
    free(a);
}

void audio_set_mute(AudioCtx *a, int m)
{
    if (!a) return;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) pwaudio_set_mute(a->h, m);
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) alsaaudio_set_mute(a->h, m);
#endif
}

int audio_get_mute(AudioCtx *a)
{
    if (!a) return 0;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) return pwaudio_get_mute(a->h);
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) return alsaaudio_get_mute(a->h);
#endif
    return 0;
}

void audio_set_gain(AudioCtx *a, float g)
{
    if (!a) return;
    if (g < 0.0f) g = 0.0f;
    if (g > 2.0f) g = 2.0f;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) pwaudio_set_gain(a->h, g);
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) alsaaudio_set_gain(a->h, g);
#endif
}

float audio_get_gain(AudioCtx *a)
{
    if (!a) return 0.0f;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) return pwaudio_get_gain(a->h);
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) return alsaaudio_get_gain(a->h);
#endif
    return 0.0f;
}

void audio_get_stats(AudioCtx *a, AudioStats *st)
{
    memset(st, 0, sizeof(*st));
    st->backend = "-";
    if (!a) return;
#ifdef HAVE_PIPEWIRE
    if (a->kind == 0) { pwaudio_stats(a->h, st); return; }
#endif
#ifdef HAVE_ALSA
    if (a->kind == 1) { alsaaudio_stats(a->h, st); return; }
#endif
}

const char *audio_backend_name(AudioCtx *a)
{
    if (!a) return "off";
    return a->kind == 0 ? "pipewire" : "alsa";
}

int audio_list(const char *backend, AudioDevList *sources, AudioDevList *sinks)
{
    int kind = backend_kind(backend);
    int automatic = (!backend || !*backend || !strcmp(backend, "auto"));
    if (sources) sources->n = 0;
    if (sinks) sinks->n = 0;

    if (kind == 0) {
#ifdef HAVE_PIPEWIRE
        if (pwaudio_list(sources, sinks) == 0 &&
            ((sources && sources->n) || (sinks && sinks->n)))
            return 0;
#endif
#ifdef HAVE_ALSA
        if (automatic) return alsaaudio_list(sources, sinks);
#endif
        return -1;
    }
    if (kind == 1) {
#ifdef HAVE_ALSA
        return alsaaudio_list(sources, sinks);
#endif
    }
    return -1;
}
