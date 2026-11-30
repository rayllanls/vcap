/* audio_pipewire.c - backend PipeWire: captura -> ring -> playback.
 *
 * Dois pw_streams no mesmo thread-loop RT. O quantum pedido via
 * PW_KEY_NODE_LATENCY define a latencia de cada ponta; o ring com
 * compensacao de drift absorve a diferenca de clock entre a placa de
 * captura (clock do USB) e a placa de som de saida.
 */
#ifdef HAVE_PIPEWIRE

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

#include "audio.h"
#include "audio_backend.h"

typedef struct {
    struct pw_thread_loop *loop;
    struct pw_stream *cap, *play;
    struct spa_hook cap_listener, play_listener;

    Ring rb;
    DriftCtl drift;
    int ch, rate, quantum;
    int in_rate, in_ch;
    _Atomic int mute;
    _Atomic int gain_q;          /* ganho * 1000                      */
    char in_name[AUD_DESCLEN];
    char out_name[AUD_DESCLEN];
    int started;
} PwAudio;

/* ---------------- callbacks RT ------------------------------------ */

static void on_cap_process(void *userdata)
{
    PwAudio *a = (PwAudio *)userdata;
    struct pw_buffer *b;

    while ((b = pw_stream_dequeue_buffer(a->cap)) != NULL) {
        struct spa_buffer *buf = b->buffer;
        struct spa_data *d = &buf->datas[0];
        if (d->data && d->chunk->size) {
            const float *src = (const float *)((uint8_t *)d->data + d->chunk->offset);
            uint32_t n = d->chunk->size / (sizeof(float) * a->ch);
            ring_write(&a->rb, src, n);
        }
        pw_stream_queue_buffer(a->cap, b);
    }
}

static void on_play_process(void *userdata)
{
    PwAudio *a = (PwAudio *)userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->play);
    if (!b) return;

    struct spa_buffer *buf = b->buffer;
    struct spa_data *d = &buf->datas[0];
    uint32_t stride = sizeof(float) * a->ch;
    uint32_t n = b->requested ? (uint32_t)b->requested : d->maxsize / stride;
    if (n * stride > d->maxsize) n = d->maxsize / stride;

    if (d->data) {
        float *dst = (float *)d->data;
        double ratio = drift_update(&a->drift, &a->rb);
        if (ratio <= 0.0) {
            memset(dst, 0, (size_t)n * stride);
        } else {
            float g = atomic_load_explicit(&a->mute, memory_order_relaxed)
                        ? 0.0f
                        : (float)atomic_load_explicit(&a->gain_q, memory_order_relaxed) / 1000.0f;
            ring_read_varispeed(&a->rb, dst, n, ratio, g);
        }
    }

    d->chunk->offset = 0;
    d->chunk->stride = (int32_t)stride;
    d->chunk->size = n * stride;
    pw_stream_queue_buffer(a->play, b);
}

static void on_cap_param_changed(void *userdata, uint32_t id, const struct spa_pod *param)
{
    PwAudio *a = (PwAudio *)userdata;
    struct spa_audio_info info;

    if (!param || id != SPA_PARAM_Format) return;
    if (spa_format_parse(param, &info.media_type, &info.media_subtype) < 0) return;
    if (info.media_type != SPA_MEDIA_TYPE_audio ||
        info.media_subtype != SPA_MEDIA_SUBTYPE_raw) return;
    if (spa_format_audio_raw_parse(param, &info.info.raw) < 0) return;

    a->in_rate = (int)info.info.raw.rate;
    a->in_ch = (int)info.info.raw.channels;
}

static const struct pw_stream_events cap_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_cap_param_changed,
    .process = on_cap_process,
};

static const struct pw_stream_events play_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = on_play_process,
};

/* ---------------- enumeracao via registry ------------------------- */

struct enum_data {
    struct pw_main_loop *loop;
    AudioDevList *src, *sink;
    struct spa_hook reg_hook, core_hook;
};

static void dev_add(AudioDevList *l, const char *name, const char *desc)
{
    if (!l || l->n >= AUD_MAX_DEVS || !name) return;
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->dev[i].name, name)) return;
    snprintf(l->dev[l->n].name, AUD_NAMELEN, "%s", name);
    snprintf(l->dev[l->n].desc, AUD_DESCLEN, "%s", desc ? desc : name);
    l->n++;
}

static void reg_global(void *data, uint32_t id, uint32_t permissions,
                       const char *type, uint32_t version,
                       const struct spa_dict *props)
{
    struct enum_data *e = (struct enum_data *)data;
    if (!props || !type || strcmp(type, PW_TYPE_INTERFACE_Node) != 0) return;

    const char *mc = spa_dict_lookup(props, PW_KEY_MEDIA_CLASS);
    const char *nm = spa_dict_lookup(props, PW_KEY_NODE_NAME);
    const char *ds = spa_dict_lookup(props, PW_KEY_NODE_DESCRIPTION);
    if (!mc || !nm) return;

    if (strstr(mc, "Audio/Source") || strstr(mc, "Audio/Duplex"))
        dev_add(e->src, nm, ds);
    else if (strstr(mc, "Audio/Sink"))
        dev_add(e->sink, nm, ds);
}

static const struct pw_registry_events reg_events = {
    PW_VERSION_REGISTRY_EVENTS,
    .global = reg_global,
};

static void core_done(void *data, uint32_t id, int seq)
{
    struct enum_data *e = (struct enum_data *)data;
    if (id == PW_ID_CORE) pw_main_loop_quit(e->loop);
}

static void core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
    struct enum_data *e = (struct enum_data *)data;
    fprintf(stderr, "[pw] erro %d: %s\n", res, message ? message : "?");
    pw_main_loop_quit(e->loop);
}

static const struct pw_core_events core_events = {
    PW_VERSION_CORE_EVENTS,
    .done = core_done,
    .error = core_error,
};

int pwaudio_list(AudioDevList *sources, AudioDevList *sinks)
{
    struct enum_data e;
    memset(&e, 0, sizeof(e));
    e.src = sources;
    e.sink = sinks;

    pw_init(NULL, NULL);
    e.loop = pw_main_loop_new(NULL);
    if (!e.loop) return -1;

    struct pw_context *ctx = pw_context_new(pw_main_loop_get_loop(e.loop), NULL, 0);
    if (!ctx) { pw_main_loop_destroy(e.loop); return -1; }

    struct pw_core *core = pw_context_connect(ctx, NULL, 0);
    if (!core) { pw_context_destroy(ctx); pw_main_loop_destroy(e.loop); return -1; }

    struct pw_registry *reg = pw_core_get_registry(core, PW_VERSION_REGISTRY, 0);
    pw_registry_add_listener(reg, &e.reg_hook, &reg_events, &e);
    pw_core_add_listener(core, &e.core_hook, &core_events, &e);
    pw_core_sync(core, PW_ID_CORE, 0);

    pw_main_loop_run(e.loop);

    spa_hook_remove(&e.reg_hook);
    spa_hook_remove(&e.core_hook);
    pw_proxy_destroy((struct pw_proxy *)reg);
    pw_core_disconnect(core);
    pw_context_destroy(ctx);
    pw_main_loop_destroy(e.loop);
    return 0;
}

/* ---------------- start / stop ------------------------------------ */

static struct pw_stream *mk_stream(PwAudio *a, int capture, const char *target,
                                   const char *latency, const char *node_name)
{
    struct pw_properties *p = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, capture ? "Capture" : "Playback",
        PW_KEY_MEDIA_ROLE, "Production",
        PW_KEY_NODE_NAME, node_name,
        PW_KEY_NODE_LATENCY, latency,
        PW_KEY_NODE_ALWAYS_PROCESS, "true",
        PW_KEY_APP_NAME, "vcap",
        NULL);
    if (target && *target)
        pw_properties_set(p, PW_KEY_TARGET_OBJECT, target);

    struct pw_stream *s = pw_stream_new_simple(
        pw_thread_loop_get_loop(a->loop), node_name, p,
        capture ? &cap_events : &play_events, a);
    return s;
}

void *pwaudio_start(const AudioConfig *cfg)
{
    PwAudio *a = (PwAudio *)calloc(1, sizeof(PwAudio));
    if (!a) return NULL;

    a->ch = cfg->channels;
    a->rate = cfg->rate;
    a->quantum = cfg->quantum;
    a->in_rate = cfg->rate;
    a->in_ch = cfg->channels;
    atomic_store(&a->mute, 0);
    atomic_store(&a->gain_q, 1000);

    uint32_t target = (uint32_t)(cfg->target_ms * cfg->rate / 1000.0);
    if (target < (uint32_t)cfg->quantum * 2) target = cfg->quantum * 2;
    if (ring_init(&a->rb, target * 8, cfg->channels) < 0) { free(a); return NULL; }
    drift_init(&a->drift, (double)target);

    snprintf(a->in_name, sizeof(a->in_name), "%s",
             (cfg->in_dev && *cfg->in_dev) ? cfg->in_dev : "(fonte padrao)");
    snprintf(a->out_name, sizeof(a->out_name), "%s",
             (cfg->out_dev && *cfg->out_dev) ? cfg->out_dev : "(saida padrao)");

    pw_init(NULL, NULL);
    a->loop = pw_thread_loop_new("vcap-audio", NULL);
    if (!a->loop) { ring_free(&a->rb); free(a); return NULL; }

    char lat[64];
    snprintf(lat, sizeof(lat), "%d/%d", cfg->quantum, cfg->rate);

    pw_thread_loop_lock(a->loop);

    a->cap = mk_stream(a, 1, cfg->in_dev, lat, "vcap-in");
    a->play = mk_stream(a, 0, cfg->out_dev, lat, "vcap-out");
    if (!a->cap || !a->play) {
        pw_thread_loop_unlock(a->loop);
        pw_thread_loop_destroy(a->loop);
        ring_free(&a->rb);
        free(a);
        return NULL;
    }

    uint8_t pod[1024];
    struct spa_pod_builder bb = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
    struct spa_audio_info_raw raw = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_F32,
        .rate = (uint32_t)cfg->rate,
        .channels = (uint32_t)cfg->channels);
    const struct spa_pod *params[1];
    params[0] = spa_format_audio_raw_build(&bb, SPA_PARAM_EnumFormat, &raw);

    enum pw_stream_flags flags = PW_STREAM_FLAG_AUTOCONNECT |
                                 PW_STREAM_FLAG_MAP_BUFFERS |
                                 PW_STREAM_FLAG_RT_PROCESS;

    int r1 = pw_stream_connect(a->cap, PW_DIRECTION_INPUT, PW_ID_ANY, flags, params, 1);

    struct spa_pod_builder bb2 = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
    const struct spa_pod *params2[1];
    params2[0] = spa_format_audio_raw_build(&bb2, SPA_PARAM_EnumFormat, &raw);
    int r2 = pw_stream_connect(a->play, PW_DIRECTION_OUTPUT, PW_ID_ANY, flags, params2, 1);

    pw_thread_loop_unlock(a->loop);

    if (r1 < 0 || r2 < 0) {
        fprintf(stderr, "[pw] falha ao conectar streams (%d/%d)\n", r1, r2);
        pw_thread_loop_destroy(a->loop);
        ring_free(&a->rb);
        free(a);
        return NULL;
    }

    if (pw_thread_loop_start(a->loop) < 0) {
        pw_thread_loop_destroy(a->loop);
        ring_free(&a->rb);
        free(a);
        return NULL;
    }
    a->started = 1;
    return a;
}

void pwaudio_stop(void *h)
{
    PwAudio *a = (PwAudio *)h;
    if (!a) return;
    if (a->started) pw_thread_loop_stop(a->loop);
    pw_thread_loop_lock(a->loop);
    if (a->cap) pw_stream_destroy(a->cap);
    if (a->play) pw_stream_destroy(a->play);
    pw_thread_loop_unlock(a->loop);
    pw_thread_loop_destroy(a->loop);
    ring_free(&a->rb);
    free(a);
}

void pwaudio_set_mute(void *h, int m)
{
    PwAudio *a = (PwAudio *)h;
    if (a) atomic_store(&a->mute, m ? 1 : 0);
}

int pwaudio_get_mute(void *h)
{
    PwAudio *a = (PwAudio *)h;
    return a ? atomic_load(&a->mute) : 0;
}

void pwaudio_set_gain(void *h, float g)
{
    PwAudio *a = (PwAudio *)h;
    if (a) atomic_store(&a->gain_q, (int)(g * 1000.0f));
}

float pwaudio_get_gain(void *h)
{
    PwAudio *a = (PwAudio *)h;
    return a ? (float)atomic_load(&a->gain_q) / 1000.0f : 0.0f;
}

void pwaudio_stats(void *h, AudioStats *st)
{
    PwAudio *a = (PwAudio *)h;
    memset(st, 0, sizeof(*st));
    st->backend = "pipewire";
    if (!a) return;
    st->ok = 1;
    st->ring_ms = a->drift.avg * 1000.0 / a->rate;
    st->target_ms = a->drift.target * 1000.0 / a->rate;
    st->ratio_ppm = (a->drift.ratio - 1.0) * 1e6;
    st->underruns = atomic_load_explicit(&a->rb.underruns, memory_order_relaxed);
    st->overruns = atomic_load_explicit(&a->rb.overruns, memory_order_relaxed);
    st->in_rate = a->in_rate;
    st->in_ch = a->in_ch;
    snprintf(st->in_name, sizeof(st->in_name), "%s", a->in_name);
    snprintf(st->out_name, sizeof(st->out_name), "%s", a->out_name);
}

#endif /* HAVE_PIPEWIRE */
