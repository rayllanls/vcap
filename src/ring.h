/* ring.h - buffer circular SPSC (lock-free) com leitura "varispeed"
 *
 * Produtor: thread/callback de captura de áudio.
 * Consumidor: callback de playback.
 *
 * A leitura varispeed resample por interpolação linear com uma razão
 * ligeiramente diferente de 1.0 para compensar drift de clock entre o
 * clock da placa de captura e o clock da placa de som de saída, sem
 * estalos (nada de drop/insert de blocos).
 */
#ifndef RING_H
#define RING_H

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef struct {
    float *data;             /* cap * ch floats, intercalado          */
    uint32_t cap;            /* capacidade em frames, potencia de 2   */
    uint32_t mask;
    int ch;

    _Atomic uint32_t w;      /* indice de escrita (frames, monotonico) */
    _Atomic uint32_t r;      /* indice de leitura  (frames, monotonico)*/
    _Atomic uint32_t overruns;
    _Atomic uint32_t underruns;

    /* estado exclusivo do consumidor */
    double frac;             /* posicao fracionaria dentro do frame r  */
    float gain_cur;          /* ganho aplicado, com rampa              */
    float last[8];           /* ultimo frame emitido (hold no underrun)*/
} Ring;

static inline uint32_t ring_next_pow2(uint32_t v)
{
    uint32_t p = 1;
    while (p < v) p <<= 1;
    return p;
}

static inline int ring_init(Ring *rb, uint32_t frames, int ch)
{
    memset(rb, 0, sizeof(*rb));
    rb->cap = ring_next_pow2(frames < 256 ? 256 : frames);
    rb->mask = rb->cap - 1;
    rb->ch = ch;
    rb->data = (float *)calloc((size_t)rb->cap * ch, sizeof(float));
    rb->gain_cur = 1.0f;
    return rb->data ? 0 : -1;
}

static inline void ring_free(Ring *rb)
{
    free(rb->data);
    rb->data = NULL;
}

static inline uint32_t ring_avail(const Ring *rb)
{
    uint32_t w = atomic_load_explicit(&rb->w, memory_order_acquire);
    uint32_t r = atomic_load_explicit(&rb->r, memory_order_acquire);
    return w - r;                      /* wrap-safe (unsigned)         */
}

static inline void ring_reset(Ring *rb)
{
    uint32_t w = atomic_load_explicit(&rb->w, memory_order_acquire);
    atomic_store_explicit(&rb->r, w, memory_order_release);
    rb->frac = 0.0;
}

/* ---- produtor ---------------------------------------------------- */

static inline void ring_write(Ring *rb, const float *src, uint32_t frames)
{
    uint32_t w = atomic_load_explicit(&rb->w, memory_order_relaxed);
    uint32_t r = atomic_load_explicit(&rb->r, memory_order_acquire);
    uint32_t used = w - r;

    if (frames > rb->cap) {            /* bloco absurdo: pega o fim    */
        src += (size_t)(frames - rb->cap) * rb->ch;
        frames = rb->cap;
    }
    if (used + frames > rb->cap) {
        /* overrun: o consumidor nao acompanha. Descarta o mais antigo
         * avancando r -- preferivel a travar o callback de captura.    */
        uint32_t drop = used + frames - rb->cap;
        atomic_store_explicit(&rb->r, r + drop, memory_order_release);
        atomic_fetch_add_explicit(&rb->overruns, 1, memory_order_relaxed);
    }

    uint32_t idx = w & rb->mask;
    uint32_t first = rb->cap - idx;
    if (first > frames) first = frames;
    memcpy(rb->data + (size_t)idx * rb->ch, src,
           (size_t)first * rb->ch * sizeof(float));
    if (frames > first)
        memcpy(rb->data, src + (size_t)first * rb->ch,
               (size_t)(frames - first) * rb->ch * sizeof(float));

    atomic_store_explicit(&rb->w, w + frames, memory_order_release);
}

/* ---- consumidor -------------------------------------------------- */

/* Le `frames` frames aplicando a razao `ratio` (1.0 = velocidade
 * nativa) e um ganho com rampa suave. Em underrun mantem o ultimo
 * frame com fade para zero (evita o "click" do silencio abrupto).    */
static inline void ring_read_varispeed(Ring *rb, float *dst, uint32_t frames,
                                       double ratio, float gain_target)
{
    const int ch = rb->ch;
    uint32_t r = atomic_load_explicit(&rb->r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&rb->w, memory_order_acquire);
    double frac = rb->frac;
    float g = rb->gain_cur;
    /* rampa de ganho: ~2 ms para 48 kHz                               */
    const float gstep = 1.0f / 96.0f;

    for (uint32_t i = 0; i < frames; i++) {
        /* precisa de r e r+1 disponiveis para interpolar              */
        if ((uint32_t)(w - r) < 2) {
            atomic_fetch_add_explicit(&rb->underruns, 1,
                                      memory_order_relaxed);
            /* fade-out do resto do bloco                              */
            float fade = 1.0f;
            float fstep = 1.0f / (float)(frames - i > 0 ? frames - i : 1);
            for (; i < frames; i++) {
                for (int c = 0; c < ch; c++)
                    dst[(size_t)i * ch + c] = rb->last[c] * fade * g;
                fade -= fstep;
                if (fade < 0.0f) fade = 0.0f;
            }
            memset(rb->last, 0, sizeof(rb->last));
            break;
        }

        uint32_t i0 = r & rb->mask;
        uint32_t i1 = (r + 1) & rb->mask;
        const float *a = rb->data + (size_t)i0 * ch;
        const float *b = rb->data + (size_t)i1 * ch;

        if (g < gain_target) { g += gstep; if (g > gain_target) g = gain_target; }
        else if (g > gain_target) { g -= gstep; if (g < gain_target) g = gain_target; }

        for (int c = 0; c < ch; c++) {
            float v = a[c] + (b[c] - a[c]) * (float)frac;
            if (c < 8) rb->last[c] = v;
            dst[(size_t)i * ch + c] = v * g;
        }

        frac += ratio;
        while (frac >= 1.0) { frac -= 1.0; r++; }
    }

    rb->frac = frac;
    rb->gain_cur = g;
    atomic_store_explicit(&rb->r, r, memory_order_release);
}

#endif /* RING_H */
