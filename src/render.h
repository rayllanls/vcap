/* render.h - abstracao do caminho de apresentacao
 *
 * Dois backends:
 *   sdl : SDL_Renderer (o de sempre; sem shader customizado)
 *   gl  : OpenGL direto (upload por PBO, conversao de cor propria,
 *         filtros de upscale incluindo FSR 1, medicao de tempo de GPU)
 */
#ifndef VCAP_RENDER_H
#define VCAP_RENDER_H

#include <SDL2/SDL.h>
#include <stdint.h>
#include <stddef.h>
#include "video.h"

typedef enum { RB_AUTO = 0, RB_GL, RB_SDL } RenderBackendReq;

typedef enum {
    FILT_BILINEAR = 0,
    FILT_NEAREST,
    FILT_CATMULL,
    FILT_FSR,
    FILT_COUNT
} Filter;

/* Resolucao em que o upscale acontece. SURFACE = direto no tamanho da
 * janela. 1440P/2160P renderizam num alvo fixo e depois reduzem para a
 * janela (supersampling), ou vao 1:1 se o painel tiver esse tamanho.  */
typedef enum { RT_SURFACE = 0, RT_1440P, RT_2160P, RT_COUNT } RTarget;

typedef struct {
    Filter  filter;
    RTarget target;
    float   sharpness;   /* 0.0 = maximo, 2.0 = suave (convencao RCAS) */
    int     yuv;         /* 0 auto | 601 | 709 | 1 (full range)        */
    int     stretch;
} RenderCfg;

typedef struct Renderer Renderer;

const char *filter_name(Filter f);
const char *target_name(RTarget t);
Filter      filter_parse(const char *s);
RTarget     target_parse(const char *s);

/* Para o backend GL a janela precisa ter SDL_WINDOW_OPENGL.           */
Renderer *render_create(SDL_Window *win, RenderBackendReq req, int vsync,
                        const RenderCfg *cfg, char *err, size_t errn);
void        render_destroy(Renderer *r);
const char *render_name(const Renderer *r);
int         render_is_gl(const Renderer *r);
int         render_has_shaders(const Renderer *r);

void render_set_vsync(Renderer *r, int on);
void render_configure(Renderer *r, const RenderCfg *cfg);
void render_output_size(const Renderer *r, int *w, int *h);
void render_target_size(const Renderer *r, int *w, int *h);

int  render_submit(Renderer *r, const VideoFrame *f);
int  render_has_image(const Renderer *r);
void render_image_size(const Renderer *r, int *w, int *h);

void render_begin(Renderer *r);
void render_video(Renderer *r, const SDL_Rect *dst);
void render_rects(Renderer *r, const SDL_Rect *rects, int n,
                  uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca);
void render_present(Renderer *r);

double render_gpu_ms(const Renderer *r);     /* 0 se nao medido        */

/* Autoteste: compila todos os shaders e roda o pipeline contra um
 * frame sintetico, conferindo cores e orientacao. Nao usa dispositivo
 * de captura nem o framebuffer da janela. 0 = tudo certo.            */
int render_selftest(Renderer *r, char *report, size_t n);

#endif /* VCAP_RENDER_H */
