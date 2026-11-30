/* render.c - despacho entre os backends de apresentacao */
#include <string.h>
#include <stdio.h>

#include "render_internal.h"

static const char *FILT_NAMES[FILT_COUNT] = {
    "bilinear", "nearest", "catmull-rom", "fsr1"
};
static const char *TGT_NAMES[RT_COUNT] = { "surface", "1440p", "2160p" };

const char *filter_name(Filter f)
{
    return (f >= 0 && f < FILT_COUNT) ? FILT_NAMES[f] : "?";
}

const char *target_name(RTarget t)
{
    return (t >= 0 && t < RT_COUNT) ? TGT_NAMES[t] : "?";
}

Filter filter_parse(const char *s)
{
    if (!s) return FILT_BILINEAR;
    for (int i = 0; i < FILT_COUNT; i++)
        if (!strcasecmp(s, FILT_NAMES[i])) return (Filter)i;
    if (!strcasecmp(s, "fsr")) return FILT_FSR;
    if (!strcasecmp(s, "catmull") || !strcasecmp(s, "bicubic")) return FILT_CATMULL;
    if (!strcasecmp(s, "linear")) return FILT_BILINEAR;
    if (!strcasecmp(s, "point")) return FILT_NEAREST;
    return FILT_BILINEAR;
}

RTarget target_parse(const char *s)
{
    if (!s) return RT_SURFACE;
    for (int i = 0; i < RT_COUNT; i++)
        if (!strcasecmp(s, TGT_NAMES[i])) return (RTarget)i;
    if (!strcasecmp(s, "qhd") || !strcasecmp(s, "2560x1440")) return RT_1440P;
    if (!strcasecmp(s, "4k") || !strcasecmp(s, "2160") ||
        !strcasecmp(s, "3840x2160")) return RT_2160P;
    if (!strcasecmp(s, "1440")) return RT_1440P;
    return RT_SURFACE;
}

Renderer *render_create(SDL_Window *win, RenderBackendReq req, int vsync,
                        const RenderCfg *cfg, char *err, size_t errn)
{
    Renderer *r = NULL;
    if (err && errn) err[0] = 0;

    if (req == RB_GL || req == RB_AUTO) {
        char gerr[256] = { 0 };
        r = rgl_create(win, vsync, cfg, gerr, sizeof(gerr));
        if (r) return r;
        if (req == RB_GL) {
            snprintf(err, errn, "%s", gerr);
            return NULL;
        }
        fprintf(stderr, "[render] OpenGL indisponivel (%s), usando SDL\n", gerr);
    }
    return rsdl_create(win, vsync, cfg, err, errn);
}

void render_destroy(Renderer *r)
{
    if (r) r->ops->destroy(r);
}

const char *render_name(const Renderer *r) { return r ? r->name : "-"; }
int render_is_gl(const Renderer *r) { return r ? r->is_gl : 0; }
int render_has_shaders(const Renderer *r) { return r ? r->has_shaders : 0; }
double render_gpu_ms(const Renderer *r) { return r ? r->gpu_ms : 0.0; }

void render_set_vsync(Renderer *r, int on)
{
    if (r) r->ops->set_vsync(r, on);
}

void render_configure(Renderer *r, const RenderCfg *cfg)
{
    if (r) r->ops->configure(r, cfg);
}

void render_output_size(const Renderer *r, int *w, int *h)
{
    *w = *h = 0;
    if (r) r->ops->output_size(r, w, h);
}

void render_target_size(const Renderer *r, int *w, int *h)
{
    *w = r ? r->tgt_w : 0;
    *h = r ? r->tgt_h : 0;
}

int render_submit(Renderer *r, const VideoFrame *f)
{
    return r ? r->ops->submit(r, f) : -1;
}

int render_has_image(const Renderer *r)
{
    return r && r->img_w > 0 && r->img_h > 0;
}

void render_image_size(const Renderer *r, int *w, int *h)
{
    *w = r ? r->img_w : 0;
    *h = r ? r->img_h : 0;
}

void render_begin(Renderer *r) { if (r) r->ops->begin(r); }
void render_video(Renderer *r, const SDL_Rect *dst) { if (r) r->ops->video(r, dst); }
void render_present(Renderer *r) { if (r) r->ops->present(r); }

int render_selftest(Renderer *r, char *report, size_t n)
{
    if (!r) { snprintf(report, n, "sem renderer"); return -1; }
    if (!r->ops->selftest) {
        snprintf(report, n, "backend %s nao tem autoteste", r->name);
        return 1;
    }
    return r->ops->selftest(r, report, n);
}

void render_rects(Renderer *r, const SDL_Rect *rects, int n,
                  uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca)
{
    if (r && n > 0) r->ops->rects(r, rects, n, cr, cg, cb, ca);
}
