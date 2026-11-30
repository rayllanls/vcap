/* render_sdl.c - backend SDL_Renderer (sem shader customizado).
 *
 * E o caminho original do vcap, mantido como referencia e fallback: o
 * upscale aqui e o que o SDL oferecer (bilinear ou nearest).
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "render_internal.h"

typedef struct {
    Renderer base;
    SDL_Renderer *ren;
    SDL_Texture *tex;
    VideoPix pix;
} RSdl;

static void sdl_apply_hint(const RenderCfg *cfg)
{
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY,
                cfg->filter == FILT_NEAREST ? "nearest" : "linear");
}

static void sdl_destroy(Renderer *r)
{
    RSdl *s = (RSdl *)r;
    if (s->tex) SDL_DestroyTexture(s->tex);
    if (s->ren) SDL_DestroyRenderer(s->ren);
    free(s);
}

static void sdl_set_vsync(Renderer *r, int on)
{
    RSdl *s = (RSdl *)r;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    SDL_RenderSetVSync(s->ren, on);
#else
    (void)s; (void)on;
#endif
}

static void sdl_configure(Renderer *r, const RenderCfg *cfg)
{
    RSdl *s = (RSdl *)r;
    int refilter = (cfg->filter != r->cfg.filter);
    r->cfg = *cfg;
    switch (cfg->yuv) {
    case 601: SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT601); break;
    case 709: SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_BT709); break;
    case 1:   SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_JPEG); break;
    default:  SDL_SetYUVConversionMode(SDL_YUV_CONVERSION_AUTOMATIC); break;
    }
    if (refilter && s->tex) {
        /* a qualidade de escala e fixada na criacao da textura */
        sdl_apply_hint(cfg);
        SDL_DestroyTexture(s->tex);
        s->tex = NULL;
        r->img_w = r->img_h = 0;
    }
}

static void sdl_output_size(const Renderer *r, int *w, int *h)
{
    SDL_GetRendererOutputSize(((RSdl *)r)->ren, w, h);
}

static Uint32 sdl_format_of(VideoPix p)
{
    switch (p) {
    case VPIX_YUY2:  return SDL_PIXELFORMAT_YUY2;
    case VPIX_UYVY:  return SDL_PIXELFORMAT_UYVY;
    case VPIX_NV12:  return SDL_PIXELFORMAT_NV12;
    case VPIX_IYUV:  return SDL_PIXELFORMAT_IYUV;
    case VPIX_RGB24: return SDL_PIXELFORMAT_RGB24;
    default:         return SDL_PIXELFORMAT_UNKNOWN;
    }
}

static int sdl_submit(Renderer *r, const VideoFrame *f)
{
    RSdl *s = (RSdl *)r;

    if (!s->tex || r->img_w != f->w || r->img_h != f->h || s->pix != f->pix) {
        if (s->tex) SDL_DestroyTexture(s->tex);
        Uint32 fmt = sdl_format_of(f->pix);
        if (fmt == SDL_PIXELFORMAT_UNKNOWN) return -1;
        sdl_apply_hint(&r->cfg);
        s->tex = SDL_CreateTexture(s->ren, fmt, SDL_TEXTUREACCESS_STREAMING,
                                   f->w, f->h);
        if (!s->tex) { r->img_w = r->img_h = 0; return -1; }
        SDL_SetTextureBlendMode(s->tex, SDL_BLENDMODE_NONE);
        r->img_w = f->w;
        r->img_h = f->h;
        s->pix = f->pix;
    }
    r->tgt_w = f->w;
    r->tgt_h = f->h;

    switch (f->pix) {
    case VPIX_YUY2:
    case VPIX_UYVY:
    case VPIX_RGB24:
        return SDL_UpdateTexture(s->tex, NULL, f->plane[0], f->pitch[0]);
    case VPIX_IYUV:
        return SDL_UpdateYUVTexture(s->tex, NULL,
                                    f->plane[0], f->pitch[0],
                                    f->plane[1], f->pitch[1],
                                    f->plane[2], f->pitch[2]);
    case VPIX_NV12:
#if SDL_VERSION_ATLEAST(2, 0, 16)
        return SDL_UpdateNVTexture(s->tex, NULL,
                                   f->plane[0], f->pitch[0],
                                   f->plane[1], f->pitch[1]);
#else
        return SDL_UpdateTexture(s->tex, NULL, f->plane[0], f->pitch[0]);
#endif
    default:
        return -1;
    }
}

static void sdl_begin(Renderer *r)
{
    RSdl *s = (RSdl *)r;
    SDL_SetRenderDrawColor(s->ren, 0, 0, 0, 255);
    SDL_RenderClear(s->ren);
}

static void sdl_video(Renderer *r, const SDL_Rect *dst)
{
    RSdl *s = (RSdl *)r;
    if (s->tex) SDL_RenderCopy(s->ren, s->tex, NULL, dst);
}

static void sdl_rects(Renderer *r, const SDL_Rect *rects, int n,
                      uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca)
{
    RSdl *s = (RSdl *)r;
    SDL_SetRenderDrawBlendMode(s->ren, ca < 255 ? SDL_BLENDMODE_BLEND
                                                : SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(s->ren, cr, cg, cb, ca);
    SDL_RenderFillRects(s->ren, rects, n);
}

static void sdl_present(Renderer *r)
{
    SDL_RenderPresent(((RSdl *)r)->ren);
}

static const RenderOps SDL_OPS = {
    .destroy = sdl_destroy,
    .set_vsync = sdl_set_vsync,
    .configure = sdl_configure,
    .output_size = sdl_output_size,
    .submit = sdl_submit,
    .begin = sdl_begin,
    .video = sdl_video,
    .rects = sdl_rects,
    .present = sdl_present,
};

Renderer *rsdl_create(SDL_Window *win, int vsync, const RenderCfg *cfg,
                      char *err, size_t errn)
{
    RSdl *s = (RSdl *)calloc(1, sizeof(RSdl));
    if (!s) { snprintf(err, errn, "sem memoria"); return NULL; }

    s->base.ops = &SDL_OPS;
    s->base.win = win;
    s->base.is_gl = 0;
    s->base.has_shaders = 0;
    s->base.cfg = *cfg;

    sdl_apply_hint(cfg);
    Uint32 flags = SDL_RENDERER_ACCELERATED | (vsync ? SDL_RENDERER_PRESENTVSYNC : 0);
    s->ren = SDL_CreateRenderer(win, -1, flags);
    if (!s->ren) s->ren = SDL_CreateRenderer(win, -1, 0);
    if (!s->ren) {
        snprintf(err, errn, "SDL_CreateRenderer: %s", SDL_GetError());
        free(s);
        return NULL;
    }

    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(s->ren, &ri) == 0)
        snprintf(s->base.name, sizeof(s->base.name), "sdl/%s", ri.name);
    else
        snprintf(s->base.name, sizeof(s->base.name), "sdl");

    sdl_configure(&s->base, cfg);
    return &s->base;
}
