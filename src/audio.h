/* audio.h - interface comum dos backends de audio (PipeWire / ALSA) */
#ifndef AUDIO_H
#define AUDIO_H

#include <stdint.h>
#include "ring.h"

#define AUD_MAX_DEVS 32
#define AUD_NAMELEN  128
#define AUD_DESCLEN  160

typedef struct {
    char name[AUD_NAMELEN];   /* id tecnico usado para abrir         */
    char desc[AUD_DESCLEN];   /* nome amigavel                        */
} AudioDev;

typedef struct {
    AudioDev dev[AUD_MAX_DEVS];
    int n;
} AudioDevList;

typedef struct {
    const char *in_dev;       /* NULL/"" = auto (placa de captura)    */
    const char *out_dev;      /* NULL/"" = saida padrao do sistema    */
    int rate;                 /* 48000                                 */
    int channels;             /* 2                                     */
    int quantum;              /* frames por periodo (64..1024)         */
    double target_ms;         /* latencia-alvo do ring (ex. 12 ms)     */
    int realtime;             /* tentar SCHED_FIFO nas threads         */
} AudioConfig;

typedef struct {
    double ring_ms;           /* ocupacao atual do ring em ms          */
    double target_ms;
    double ratio_ppm;         /* desvio de clock aplicado (ppm)        */
    uint32_t underruns, overruns;
    int in_rate, in_ch;
    char in_name[AUD_DESCLEN];
    char out_name[AUD_DESCLEN];
    const char *backend;
    int ok;
} AudioStats;

typedef struct AudioCtx AudioCtx;

/* backend: "pipewire", "alsa" ou "auto" */
AudioCtx *audio_start(const char *backend, const AudioConfig *cfg);
void      audio_stop(AudioCtx *a);
void      audio_set_mute(AudioCtx *a, int mute);
int       audio_get_mute(AudioCtx *a);
void      audio_set_gain(AudioCtx *a, float gain);   /* 0.0 .. 2.0    */
float     audio_get_gain(AudioCtx *a);
void      audio_get_stats(AudioCtx *a, AudioStats *st);
const char *audio_backend_name(AudioCtx *a);

/* Enumeracao. Retorna 0 em sucesso. */
int audio_list(const char *backend, AudioDevList *sources, AudioDevList *sinks);

/* ---- controle de drift (compartilhado pelos backends) -------------
 *
 * A ocupacao instantanea do ring oscila em +-1 periodo (quantizacao
 * natural dos blocos), o que nao e drift. Por isso o controlador age
 * sobre uma media exponencial lenta (~3 s) e com ganho pequeno: a
 * correcao final fica tipicamente abaixo de 200 ppm (inaudivel), e
 * ainda assim elimina o acumulo de erro entre os dois clocks.
 */
typedef struct {
    double ratio;             /* razao suavizada aplicada na leitura   */
    double target;            /* frames-alvo no ring                   */
    double avg;               /* ocupacao media (frames)               */
    int    primed;            /* ja encheu o buffer inicial?           */
} DriftCtl;

static inline void drift_init(DriftCtl *d, double target_frames)
{
    d->ratio = 1.0;
    d->target = target_frames;
    d->avg = target_frames;
    d->primed = 0;
}

static inline double drift_update(DriftCtl *d, const Ring *rb)
{
    double avail = (double)ring_avail(rb);

    if (!d->primed) {
        if (avail < d->target) return 0.0;   /* enchendo: emite silencio */
        d->primed = 1;
        d->avg = avail;
    }

    /* media lenta: ~3 s de constante de tempo em qualquer quantum      */
    d->avg += 0.002 * (avail - d->avg);

    double err = (d->avg - d->target) / d->target;
    double want = 1.0 + 0.01 * err;
    if (want < 0.997) want = 0.997;          /* +-0.3% (3000 ppm) max   */
    if (want > 1.003) want = 1.003;
    d->ratio += 0.05 * (want - d->ratio);

    /* protecao: se o ring encheu de verdade (overrun iminente ou
     * underrun), deixa a media reagir rapido para nao travar na borda  */
    if (avail < d->target * 0.25 || avail > d->target * 3.0)
        d->avg += 0.05 * (avail - d->avg);

    return d->ratio;
}

#endif /* AUDIO_H */
