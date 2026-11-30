/* render_internal.h - estrutura base compartilhada pelos backends */
#ifndef VCAP_RENDER_INTERNAL_H
#define VCAP_RENDER_INTERNAL_H

#include "render.h"

typedef struct RenderOps {
    void (*destroy)(Renderer *);
    void (*set_vsync)(Renderer *, int);
    void (*configure)(Renderer *, const RenderCfg *);
    void (*output_size)(const Renderer *, int *, int *);
    int  (*submit)(Renderer *, const VideoFrame *);
    void (*begin)(Renderer *);
    void (*video)(Renderer *, const SDL_Rect *);
    void (*rects)(Renderer *, const SDL_Rect *, int,
                  uint8_t, uint8_t, uint8_t, uint8_t);
    void (*present)(Renderer *);
    int  (*selftest)(Renderer *, char *, size_t);
} RenderOps;

struct Renderer {
    const RenderOps *ops;
    SDL_Window *win;
    char name[64];
    int is_gl;
    int has_shaders;
    int img_w, img_h;
    int tgt_w, tgt_h;
    RenderCfg cfg;
    double gpu_ms;
};

Renderer *rsdl_create(SDL_Window *win, int vsync, const RenderCfg *cfg,
                      char *err, size_t errn);
Renderer *rgl_create(SDL_Window *win, int vsync, const RenderCfg *cfg,
                     char *err, size_t errn);

#endif
