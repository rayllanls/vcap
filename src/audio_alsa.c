/* audio_alsa.c - backend ALSA direto (bypass do servidor de som).
 *
 * Caminho mais curto possivel: snd_pcm_readi da placa de captura ->
 * ring -> snd_pcm_writei na saida. Use "hw:X,Y" nos dois lados para
 * evitar plug/resample. Exige que o PipeWire nao esteja segurando o
 * dispositivo (veja o README).
 */
#ifdef HAVE_ALSA

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>
#include <sched.h>
#include <alsa/asoundlib.h>

#include "audio.h"
#include "audio_backend.h"

typedef struct {
    snd_pcm_t *cap, *play;
    pthread_t cap_t, play_t;
    int cap_run, play_run;
    _Atomic int quit;

    Ring rb;
    DriftCtl drift;
    int ch, rate, quantum;
    _Atomic int mute;
    _Atomic int gain_q;
    char in_name[AUD_DESCLEN], out_name[AUD_DESCLEN];
} AlsaAudio;

static int setup_pcm(snd_pcm_t *pcm, int rate, int ch, int *period_frames,
                     int periods, int playback)
{
    snd_pcm_hw_params_t *hw;
    snd_pcm_sw_params_t *sw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_sw_params_alloca(&sw);

    int err;
    if ((err = snd_pcm_hw_params_any(pcm, hw)) < 0) return err;
    if ((err = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) return err;
    if ((err = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0) return err;
    if ((err = snd_pcm_hw_params_set_channels(pcm, hw, (unsigned)ch)) < 0) return err;

    unsigned rrate = (unsigned)rate;
    if ((err = snd_pcm_hw_params_set_rate_near(pcm, hw, &rrate, 0)) < 0) return err;

    snd_pcm_uframes_t per = (snd_pcm_uframes_t)*period_frames;
    if ((err = snd_pcm_hw_params_set_period_size_near(pcm, hw, &per, 0)) < 0) return err;

    unsigned nper = (unsigned)periods;
    if ((err = snd_pcm_hw_params_set_periods_near(pcm, hw, &nper, 0)) < 0) {
        snd_pcm_uframes_t buf = per * periods;
        if ((err = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buf)) < 0) return err;
    }
    if ((err = snd_pcm_hw_params(pcm, hw)) < 0) return err;

    snd_pcm_hw_params_get_period_size(hw, &per, 0);
    snd_pcm_uframes_t bufsz = per * periods;
    snd_pcm_hw_params_get_buffer_size(hw, &bufsz);
    *period_frames = (int)per;

    if ((err = snd_pcm_sw_params_current(pcm, sw)) < 0) return err;
    snd_pcm_sw_params_set_avail_min(pcm, sw, per);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, playback ? per * 2 : 1);
    snd_pcm_sw_params_set_stop_threshold(pcm, sw, bufsz);
    if ((err = snd_pcm_sw_params(pcm, sw)) < 0) return err;

    return 0;
}

static void try_realtime(void)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = 20;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp); /* best effort */
}

static void *cap_thread(void *p)
{
    AlsaAudio *a = (AlsaAudio *)p;
    int n = a->quantum;
    int16_t *tmp = (int16_t *)malloc((size_t)n * a->ch * sizeof(int16_t));
    float *f = (float *)malloc((size_t)n * a->ch * sizeof(float));
    if (!tmp || !f) { free(tmp); free(f); return NULL; }

    try_realtime();
    snd_pcm_start(a->cap);

    while (!atomic_load_explicit(&a->quit, memory_order_relaxed)) {
        snd_pcm_sframes_t got = snd_pcm_readi(a->cap, tmp, (snd_pcm_uframes_t)n);
        if (got < 0) {
            if (got == -EAGAIN) continue;
            if (snd_pcm_recover(a->cap, (int)got, 1) < 0) break;
            snd_pcm_start(a->cap);
            continue;
        }
        for (snd_pcm_sframes_t i = 0; i < got * a->ch; i++)
            f[i] = (float)tmp[i] * (1.0f / 32768.0f);
        ring_write(&a->rb, f, (uint32_t)got);
    }
    free(tmp);
    free(f);
    return NULL;
}

static void *play_thread(void *p)
{
    AlsaAudio *a = (AlsaAudio *)p;
    int n = a->quantum;
    int16_t *tmp = (int16_t *)malloc((size_t)n * a->ch * sizeof(int16_t));
    float *f = (float *)malloc((size_t)n * a->ch * sizeof(float));
    if (!tmp || !f) { free(tmp); free(f); return NULL; }

    try_realtime();

    while (!atomic_load_explicit(&a->quit, memory_order_relaxed)) {
        double ratio = drift_update(&a->drift, &a->rb);
        if (ratio <= 0.0) {
            memset(f, 0, (size_t)n * a->ch * sizeof(float));
        } else {
            float g = atomic_load_explicit(&a->mute, memory_order_relaxed)
                        ? 0.0f
                        : (float)atomic_load_explicit(&a->gain_q, memory_order_relaxed) / 1000.0f;
            ring_read_varispeed(&a->rb, f, (uint32_t)n, ratio, g);
        }
        for (int i = 0; i < n * a->ch; i++) {
            float v = f[i];
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            tmp[i] = (int16_t)(v * 32767.0f);
        }
        snd_pcm_sframes_t wrote = snd_pcm_writei(a->play, tmp, (snd_pcm_uframes_t)n);
        if (wrote < 0) {
            if (wrote == -EAGAIN) continue;
            if (snd_pcm_recover(a->play, (int)wrote, 1) < 0) break;
        }
    }
    free(tmp);
    free(f);
    return NULL;
}

void *alsaaudio_start(const AudioConfig *cfg)
{
    AlsaAudio *a = (AlsaAudio *)calloc(1, sizeof(AlsaAudio));
    if (!a) return NULL;

    a->ch = cfg->channels;
    a->rate = cfg->rate;
    a->quantum = cfg->quantum < 32 ? 32 : cfg->quantum;
    atomic_store(&a->mute, 0);
    atomic_store(&a->gain_q, 1000);

    const char *in = (cfg->in_dev && *cfg->in_dev) ? cfg->in_dev : "default";
    const char *out = (cfg->out_dev && *cfg->out_dev) ? cfg->out_dev : "default";
    snprintf(a->in_name, sizeof(a->in_name), "%s", in);
    snprintf(a->out_name, sizeof(a->out_name), "%s", out);

    int err;
    if ((err = snd_pcm_open(&a->cap, in, SND_PCM_STREAM_CAPTURE, 0)) < 0) {
        fprintf(stderr, "[alsa] captura '%s': %s\n", in, snd_strerror(err));
        free(a);
        return NULL;
    }
    if ((err = snd_pcm_open(&a->play, out, SND_PCM_STREAM_PLAYBACK, 0)) < 0) {
        fprintf(stderr, "[alsa] saida '%s': %s\n", out, snd_strerror(err));
        snd_pcm_close(a->cap);
        free(a);
        return NULL;
    }

    int cper = a->quantum, pper = a->quantum;
    if ((err = setup_pcm(a->cap, a->rate, a->ch, &cper, 3, 0)) < 0) {
        fprintf(stderr, "[alsa] params captura: %s\n", snd_strerror(err));
        goto fail;
    }
    if ((err = setup_pcm(a->play, a->rate, a->ch, &pper, 3, 1)) < 0) {
        fprintf(stderr, "[alsa] params saida: %s\n", snd_strerror(err));
        goto fail;
    }
    a->quantum = cper < pper ? cper : pper;

    uint32_t target = (uint32_t)(cfg->target_ms * a->rate / 1000.0);
    if (target < (uint32_t)a->quantum * 2) target = (uint32_t)a->quantum * 2;
    if (ring_init(&a->rb, target * 8, a->ch) < 0) goto fail;
    drift_init(&a->drift, (double)target);

    snd_pcm_prepare(a->cap);
    snd_pcm_prepare(a->play);

    if (pthread_create(&a->cap_t, NULL, cap_thread, a) == 0) a->cap_run = 1;
    if (pthread_create(&a->play_t, NULL, play_thread, a) == 0) a->play_run = 1;
    if (!a->cap_run || !a->play_run) {
        atomic_store(&a->quit, 1);
        if (a->cap_run) pthread_join(a->cap_t, NULL);
        if (a->play_run) pthread_join(a->play_t, NULL);
        ring_free(&a->rb);
        goto fail;
    }
    fprintf(stderr, "[alsa] in=%s out=%s periodo=%d frames (%.1f ms)\n",
            in, out, a->quantum, a->quantum * 1000.0 / a->rate);
    return a;

fail:
    if (a->cap) snd_pcm_close(a->cap);
    if (a->play) snd_pcm_close(a->play);
    free(a);
    return NULL;
}

void alsaaudio_stop(void *h)
{
    AlsaAudio *a = (AlsaAudio *)h;
    if (!a) return;
    atomic_store(&a->quit, 1);
    if (a->cap) snd_pcm_drop(a->cap);
    if (a->play) snd_pcm_drop(a->play);
    if (a->cap_run) pthread_join(a->cap_t, NULL);
    if (a->play_run) pthread_join(a->play_t, NULL);
    if (a->cap) snd_pcm_close(a->cap);
    if (a->play) snd_pcm_close(a->play);
    ring_free(&a->rb);
    free(a);
}

void alsaaudio_set_mute(void *h, int m)
{
    AlsaAudio *a = (AlsaAudio *)h;
    if (a) atomic_store(&a->mute, m ? 1 : 0);
}

int alsaaudio_get_mute(void *h)
{
    AlsaAudio *a = (AlsaAudio *)h;
    return a ? atomic_load(&a->mute) : 0;
}

void alsaaudio_set_gain(void *h, float g)
{
    AlsaAudio *a = (AlsaAudio *)h;
    if (a) atomic_store(&a->gain_q, (int)(g * 1000.0f));
}

float alsaaudio_get_gain(void *h)
{
    AlsaAudio *a = (AlsaAudio *)h;
    return a ? (float)atomic_load(&a->gain_q) / 1000.0f : 0.0f;
}

void alsaaudio_stats(void *h, AudioStats *st)
{
    AlsaAudio *a = (AlsaAudio *)h;
    memset(st, 0, sizeof(*st));
    st->backend = "alsa";
    if (!a) return;
    st->ok = 1;
    st->ring_ms = a->drift.avg * 1000.0 / a->rate;
    st->target_ms = a->drift.target * 1000.0 / a->rate;
    st->ratio_ppm = (a->drift.ratio - 1.0) * 1e6;
    st->underruns = atomic_load_explicit(&a->rb.underruns, memory_order_relaxed);
    st->overruns = atomic_load_explicit(&a->rb.overruns, memory_order_relaxed);
    st->in_rate = a->rate;
    st->in_ch = a->ch;
    snprintf(st->in_name, sizeof(st->in_name), "%s", a->in_name);
    snprintf(st->out_name, sizeof(st->out_name), "%s", a->out_name);
}

/* ---- enumeracao -------------------------------------------------- */

static void adev_add(AudioDevList *l, const char *name, const char *desc)
{
    if (!l || l->n >= AUD_MAX_DEVS || !name) return;
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->dev[i].name, name)) return;
    snprintf(l->dev[l->n].name, AUD_NAMELEN, "%s", name);
    snprintf(l->dev[l->n].desc, AUD_DESCLEN, "%s", desc ? desc : name);
    l->n++;
}

static void list_stream(AudioDevList *l, snd_pcm_stream_t stream)
{
    if (!l) return;
    adev_add(l, "default", "default (servidor de som / plug)");

    int card = -1;
    while (snd_card_next(&card) >= 0 && card >= 0) {
        char ctlname[32];
        snprintf(ctlname, sizeof(ctlname), "hw:%d", card);

        snd_ctl_t *ctl;
        if (snd_ctl_open(&ctl, ctlname, 0) < 0) continue;

        snd_ctl_card_info_t *cinfo;
        snd_ctl_card_info_alloca(&cinfo);
        if (snd_ctl_card_info(ctl, cinfo) < 0) { snd_ctl_close(ctl); continue; }

        int dev = -1;
        while (snd_ctl_pcm_next_device(ctl, &dev) >= 0 && dev >= 0) {
            snd_pcm_info_t *pinfo;
            snd_pcm_info_alloca(&pinfo);
            snd_pcm_info_set_device(pinfo, (unsigned)dev);
            snd_pcm_info_set_subdevice(pinfo, 0);
            snd_pcm_info_set_stream(pinfo, stream);
            if (snd_ctl_pcm_info(ctl, pinfo) < 0) continue;

            char name[64], desc[AUD_DESCLEN];
            snprintf(name, sizeof(name), "hw:%d,%d", card, dev);
            snprintf(desc, sizeof(desc), "%s - %s",
                     snd_ctl_card_info_get_name(cinfo),
                     snd_pcm_info_get_name(pinfo));
            adev_add(l, name, desc);
        }
        snd_ctl_close(ctl);
    }
}

int alsaaudio_list(AudioDevList *sources, AudioDevList *sinks)
{
    list_stream(sources, SND_PCM_STREAM_CAPTURE);
    list_stream(sinks, SND_PCM_STREAM_PLAYBACK);
    return 0;
}

#endif /* HAVE_ALSA */
