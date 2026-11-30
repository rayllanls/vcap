#include "tearing.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#if defined(HAVE_TEARING) && defined(SDL_VIDEO_DRIVER_WAYLAND)
#define TEARING_IMPL 1
#endif

#ifdef TEARING_IMPL

#include <SDL2/SDL_syswm.h>
#include <wayland-client.h>
#include "tearing-control-v1-client-protocol.h"

struct Tearing {
    struct wl_display    *dpy;
    struct wl_event_queue *queue;
    struct wp_tearing_control_manager_v1 *mgr;
    struct wp_tearing_control_v1 *ctl;
    struct wl_surface    *surface;
    int   async;
    char  why[64];
};

/* O SDL tambem consome eventos deste wl_display. Criamos uma fila
 * propria e registramos nossos objetos nela, para nao roubar eventos
 * que pertencem ao SDL.                                             */
static void reg_global(void *data, struct wl_registry *r, uint32_t name,
                       const char *iface, uint32_t ver)
{
    Tearing *t = (Tearing *)data;
    if (!strcmp(iface, wp_tearing_control_manager_v1_interface.name) && !t->mgr)
        t->mgr = wl_registry_bind(r, name,
                                  &wp_tearing_control_manager_v1_interface, 1);
}

static void reg_remove(void *data, struct wl_registry *r, uint32_t name)
{
    (void)data; (void)r; (void)name;
}

static const struct wl_registry_listener REG_L = { reg_global, reg_remove };

Tearing *tearing_create(SDL_Window *win)
{
    if (!win) return NULL;

    Tearing *t = (Tearing *)calloc(1, sizeof(*t));
    if (!t) return NULL;

    SDL_SysWMinfo wm;
    SDL_VERSION(&wm.version);
    if (!SDL_GetWindowWMInfo(win, &wm) || wm.subsystem != SDL_SYSWM_WAYLAND) {
        snprintf(t->why, sizeof(t->why), "so no Wayland");
        return t;
    }
    t->dpy = wm.info.wl.display;
    t->surface = wm.info.wl.surface;
    if (!t->dpy || !t->surface) {
        snprintf(t->why, sizeof(t->why), "sem superficie Wayland");
        return t;
    }

    t->queue = wl_display_create_queue(t->dpy);
    if (!t->queue) {
        snprintf(t->why, sizeof(t->why), "sem fila de eventos");
        return t;
    }

    struct wl_display *dpy_w = (struct wl_display *)wl_proxy_create_wrapper(t->dpy);
    if (!dpy_w) {
        snprintf(t->why, sizeof(t->why), "sem wrapper de display");
        return t;
    }
    wl_proxy_set_queue((struct wl_proxy *)dpy_w, t->queue);
    struct wl_registry *reg = wl_display_get_registry(dpy_w);
    wl_proxy_wrapper_destroy(dpy_w);
    if (!reg) {
        snprintf(t->why, sizeof(t->why), "sem registry");
        return t;
    }
    wl_registry_add_listener(reg, &REG_L, t);
    wl_display_roundtrip_queue(t->dpy, t->queue);
    wl_registry_destroy(reg);

    if (!t->mgr) {
        snprintf(t->why, sizeof(t->why), "compositor nao oferece");
        return t;
    }
    wl_proxy_set_queue((struct wl_proxy *)t->mgr, t->queue);

    t->ctl = wp_tearing_control_manager_v1_get_tearing_control(t->mgr, t->surface);
    if (!t->ctl) {
        snprintf(t->why, sizeof(t->why), "o compositor recusou");
        return t;
    }
    wl_proxy_set_queue((struct wl_proxy *)t->ctl, t->queue);
    return t;
}

void tearing_destroy(Tearing *t)
{
    if (!t) return;
    if (t->ctl) wp_tearing_control_v1_destroy(t->ctl);
    if (t->mgr) wp_tearing_control_manager_v1_destroy(t->mgr);
    if (t->queue) wl_event_queue_destroy(t->queue);
    free(t);
}

int tearing_available(const Tearing *t) { return t && t->ctl != NULL; }

int tearing_set(Tearing *t, int async)
{
    if (!tearing_available(t)) return -1;
    t->async = async ? 1 : 0;
    wp_tearing_control_v1_set_presentation_hint(
        t->ctl, t->async ? WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC
                         : WP_TEARING_CONTROL_V1_PRESENTATION_HINT_VSYNC);
    /* Estado duplo-bufferizado: vale no proximo commit, que o
     * SDL_GL_SwapWindow faz. So garantimos que o pedido saiu.        */
    wl_display_flush(t->dpy);
    return 0;
}

const char *tearing_status(const Tearing *t)
{
    if (!t) return "INDISPONIVEL";
    if (!t->ctl) return t->why[0] ? t->why : "INDISPONIVEL";
    return t->async ? "ON" : "OFF";
}

#else  /* sem suporte compilado */

struct Tearing { int dummy; };

Tearing *tearing_create(SDL_Window *win) { (void)win; return NULL; }
void tearing_destroy(Tearing *t) { (void)t; }
int  tearing_set(Tearing *t, int async) { (void)t; (void)async; return -1; }
int  tearing_available(const Tearing *t) { (void)t; return 0; }
const char *tearing_status(const Tearing *t) { (void)t; return "NAO COMPILADO"; }

#endif
