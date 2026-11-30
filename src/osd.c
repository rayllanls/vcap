#include <time.h>
#include <stdio.h>
#include <string.h>

#include "osd.h"
#include "font.h"

/* controles, na ordem em que aparecem na barra */
enum { C_NONE = -1, C_MUTE = 0, C_SLIDER, C_FS, C_HUD, C_BAR };

/* Geometria em unidades de "u" (= scale). Largura total = 110u.       */
#define U_BTN     10
#define U_PAD      4
#define U_GAP      4
#define U_TRACK   40
#define U_TEXT    16
#define U_BAR_W  110
#define U_BAR_H   18

typedef struct {
    int u;
    SDL_Rect bar, mute, hit_slider, track, knob, fs, hud;
    int text_x, text_y;
} Layout;

static uint64_t osd_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void layout(int ww, int wh, float gain, Layout *L)
{
    int u = wh / 380;
    if (u < 2) u = 2;
    if (u > 6) u = 6;
    while (u > 1 && U_BAR_W * u > ww - 8) u--;
    L->u = u;

    int bw = U_BAR_W * u, bh = U_BAR_H * u;
    int bx = (ww - bw) / 2;
    int by = wh - bh - 6 * u;
    if (bx < 0) bx = 0;
    if (by < 0) by = 0;

    L->bar = (SDL_Rect){ bx, by, bw, bh };
    L->mute = (SDL_Rect){ bx + U_PAD * u, by + U_PAD * u, U_BTN * u, U_BTN * u };

    int tx = bx + (U_PAD + U_BTN + U_GAP) * u;          /* 18u */
    L->track = (SDL_Rect){ tx, by + bh / 2 - u, U_TRACK * u, 2 * u };
    L->hit_slider = (SDL_Rect){ tx - 2 * u, by + U_PAD * u,
                                (U_TRACK + 4) * u, U_BTN * u };

    float g = gain < 0.0f ? 0.0f : (gain > 2.0f ? 2.0f : gain);
    int kx = tx + (int)(g / 2.0f * (float)(U_TRACK * u) + 0.5f);
    L->knob = (SDL_Rect){ kx - 2 * u, by + U_PAD * u, 4 * u, U_BTN * u };

    L->text_x = tx + (U_TRACK + U_GAP) * u;             /* 62u */
    L->text_y = by + 6 * u;
    L->fs  = (SDL_Rect){ bx + 82 * u, by + U_PAD * u, U_BTN * u, U_BTN * u };
    L->hud = (SDL_Rect){ bx + 96 * u, by + U_PAD * u, U_BTN * u, U_BTN * u };
}

static int inside(const SDL_Rect *r, int x, int y)
{
    return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

static int hit_test(const Layout *L, int x, int y)
{
    if (inside(&L->mute, x, y)) return C_MUTE;
    if (inside(&L->hit_slider, x, y)) return C_SLIDER;
    if (inside(&L->fs, x, y)) return C_FS;
    if (inside(&L->hud, x, y)) return C_HUD;
    if (inside(&L->bar, x, y)) return C_BAR;
    return C_NONE;
}

static float gain_from_x(const Layout *L, int x)
{
    float t = (float)(x - L->track.x) / (float)L->track.w;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float g = t * 2.0f;
    /* encaixe suave em 100%: o ponto mais usado nao precisa de pontaria */
    if (g > 0.94f && g < 1.06f) g = 1.0f;
    return g;
}

/* ------------------------------------------------------------------ */

void osd_init(Osd *o)
{
    memset(o, 0, sizeof(*o));
    o->hover = C_NONE;
    o->gain = 1.0f;
}

void osd_wake(Osd *o)
{
    o->visible = 1;
    o->hide_at_us = osd_now_us() + OSD_HIDE_US;
}

void osd_hide(Osd *o)
{
    if (o->drag) return;
    o->visible = 0;
    o->hover = C_NONE;
    o->hide_at_us = 0;
}

int osd_tick(Osd *o)
{
    if (!o->visible) return 0;
    /* com o mouse sobre a barra (ou arrastando) ela nao desaparece    */
    if (o->drag || o->hover != C_NONE) {
        o->hide_at_us = osd_now_us() + OSD_HIDE_US;
        return 0;
    }
    if (osd_now_us() >= o->hide_at_us) {
        o->visible = 0;
        o->hover = C_NONE;
        return 1;
    }
    return 0;
}

OsdAction osd_motion(Osd *o, int x, int y, int ww, int wh)
{
    o->mx = x;
    o->my = y;
    osd_wake(o);

    Layout L;
    layout(ww, wh, o->gain, &L);
    o->hover = hit_test(&L, x, y);

    if (o->drag) {
        o->gain = gain_from_x(&L, x);
        return OSD_VOLUME;
    }
    return OSD_NONE;
}

OsdAction osd_press(Osd *o, int x, int y, int ww, int wh)
{
    o->mx = x;
    o->my = y;
    /* primeiro clique com a barra escondida apenas a mostra           */
    if (!o->visible) { osd_wake(o); return OSD_NONE; }
    osd_wake(o);

    Layout L;
    layout(ww, wh, o->gain, &L);
    switch (hit_test(&L, x, y)) {
    case C_MUTE:   return OSD_MUTE;
    case C_FS:     return OSD_FULLSCREEN;
    case C_HUD:    return OSD_HUD;
    case C_SLIDER:
        o->drag = 1;
        o->gain = gain_from_x(&L, x);
        return OSD_VOLUME;
    default:
        return OSD_NONE;
    }
}

void osd_release(Osd *o)
{
    o->drag = 0;
    if (o->visible) o->hide_at_us = osd_now_us() + OSD_HIDE_US;
}

/* ------------------------------------------------------------------ */
/* desenho                                                             */
/* ------------------------------------------------------------------ */

static void fill(Renderer *r, SDL_Rect q, uint32_t rgba)
{
    render_rects(r, &q, 1, (uint8_t)(rgba >> 24), (uint8_t)(rgba >> 16),
                 (uint8_t)(rgba >> 8), (uint8_t)rgba);
}

static void fill_n(Renderer *r, const SDL_Rect *q, int n, uint32_t rgba)
{
    render_rects(r, q, n, (uint8_t)(rgba >> 24), (uint8_t)(rgba >> 16),
                 (uint8_t)(rgba >> 8), (uint8_t)rgba);
}

/* fundo do botao: destaca o que esta sob o mouse / o que esta ligado  */
static void button_bg(Renderer *r, SDL_Rect b, int u, int hover, int active)
{
    if (!hover && !active) return;
    SDL_Rect q = { b.x - u, b.y - u, b.w + 2 * u, b.h + 2 * u };
    fill(r, q, hover ? 0xFFFFFF33u : 0xFFFFFF1Au);
    if (active) {
        SDL_Rect bar = { b.x - u, b.y + b.h + u / 2, b.w + 2 * u, u / 2 + 1 };
        fill(r, bar, 0xFFE678FFu);
    }
}

static void icon_speaker(Renderer *r, SDL_Rect b, int u, int mute, uint32_t c)
{
    SDL_Rect q[9];
    int n = 0;
    q[n++] = (SDL_Rect){ b.x + u,      b.y + 4 * u, 2 * u, 2 * u };
    q[n++] = (SDL_Rect){ b.x + 3 * u,  b.y + 3 * u, u,     4 * u };
    q[n++] = (SDL_Rect){ b.x + 4 * u,  b.y + 2 * u, u,     6 * u };
    q[n++] = (SDL_Rect){ b.x + 5 * u,  b.y + u,     u,     8 * u };
    if (mute) {
        /* X de 3x3 ao lado do cone                                    */
        q[n++] = (SDL_Rect){ b.x + 7 * u, b.y + 3 * u, u, u };
        q[n++] = (SDL_Rect){ b.x + 9 * u, b.y + 3 * u, u, u };
        q[n++] = (SDL_Rect){ b.x + 8 * u, b.y + 4 * u, u, u };
        q[n++] = (SDL_Rect){ b.x + 7 * u, b.y + 5 * u, u, u };
        q[n++] = (SDL_Rect){ b.x + 9 * u, b.y + 5 * u, u, u };
    } else {
        q[n++] = (SDL_Rect){ b.x + 7 * u, b.y + 3 * u, u, 4 * u };
        q[n++] = (SDL_Rect){ b.x + 9 * u, b.y + u,     u, 8 * u };
    }
    fill_n(r, q, n, c);
}

static void icon_fullscreen(Renderer *r, SDL_Rect b, int u, int on, uint32_t c)
{
    SDL_Rect q[8];
    int n = 0;
    if (!on) {                       /* quatro cantos para fora        */
        q[n++] = (SDL_Rect){ b.x + u,     b.y + u,     4 * u, u };
        q[n++] = (SDL_Rect){ b.x + u,     b.y + u,     u,     4 * u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + u,     4 * u, u };
        q[n++] = (SDL_Rect){ b.x + 8 * u, b.y + u,     u,     4 * u };
        q[n++] = (SDL_Rect){ b.x + u,     b.y + 8 * u, 4 * u, u };
        q[n++] = (SDL_Rect){ b.x + u,     b.y + 5 * u, u,     4 * u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + 8 * u, 4 * u, u };
        q[n++] = (SDL_Rect){ b.x + 8 * u, b.y + 5 * u, u,     4 * u };
    } else {                         /* cantos para dentro (sair)      */
        q[n++] = (SDL_Rect){ b.x + 2 * u, b.y + 4 * u, 3 * u, u };
        q[n++] = (SDL_Rect){ b.x + 4 * u, b.y + 2 * u, u,     3 * u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + 4 * u, 3 * u, u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + 2 * u, u,     3 * u };
        q[n++] = (SDL_Rect){ b.x + 2 * u, b.y + 5 * u, 3 * u, u };
        q[n++] = (SDL_Rect){ b.x + 4 * u, b.y + 5 * u, u,     3 * u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + 5 * u, 3 * u, u };
        q[n++] = (SDL_Rect){ b.x + 5 * u, b.y + 5 * u, u,     3 * u };
    }
    fill_n(r, q, n, c);
}

static void icon_hud(Renderer *r, SDL_Rect b, int u, uint32_t c)
{
    SDL_Rect q[3];
    q[0] = (SDL_Rect){ b.x + u, b.y + 2 * u, 8 * u, u };
    q[1] = (SDL_Rect){ b.x + u, b.y + 5 * u, 8 * u, u };
    q[2] = (SDL_Rect){ b.x + u, b.y + 8 * u, 5 * u, u };
    fill_n(r, q, 3, c);
}

void osd_draw(Renderer *r, const Osd *o, float gain, int mute,
              int fullscreen, int hud)
{
    if (!o->visible) return;

    int ww, wh;
    render_output_size(r, &ww, &wh);
    Layout L;
    layout(ww, wh, gain, &L);
    int u = L.u;

    const uint32_t FG = 0xFFFFFFFFu, DIM = 0x9A9A9AFFu, ACC = 0xFFE678FFu;

    fill(r, L.bar, 0x14141ADCu);                         /* fundo      */
    SDL_Rect top = { L.bar.x, L.bar.y, L.bar.w, u / 2 + 1 };
    fill(r, top, 0xFFFFFF26u);                           /* filete     */

    /* mudo */
    button_bg(r, L.mute, u, o->hover == C_MUTE, mute);
    icon_speaker(r, L.mute, u, mute, mute ? DIM : FG);

    /* volume */
    fill(r, L.track, 0xFFFFFF33u);
    SDL_Rect fillbar = L.track;
    fillbar.w = L.knob.x + L.knob.w / 2 - L.track.x;
    if (fillbar.w < 0) fillbar.w = 0;
    if (fillbar.w > L.track.w) fillbar.w = L.track.w;
    fill(r, fillbar, mute ? DIM : ACC);
    /* marca do 100% */
    SDL_Rect tick = { L.track.x + L.track.w / 2 - u / 4,
                      L.track.y - 2 * u, u / 2 + 1, 2 * u };
    fill(r, tick, 0xFFFFFF4Du);
    fill(r, L.knob, (o->hover == C_SLIDER || o->drag) ? FG : 0xDCDCDCFFu);

    char pct[8];
    snprintf(pct, sizeof(pct), "%d%%", (int)(gain * 100.0f + 0.5f));
    font_draw(r, L.text_x, L.text_y, u, mute ? DIM : FG, pct);

    /* tela cheia e indicadores */
    button_bg(r, L.fs, u, o->hover == C_FS, fullscreen);
    icon_fullscreen(r, L.fs, u, fullscreen, FG);
    button_bg(r, L.hud, u, o->hover == C_HUD, hud);
    icon_hud(r, L.hud, u, hud ? ACC : FG);
}

/* ------------------------------------------------------------------ */
/* autoteste de geometria (sem GL, sem janela, sem dispositivo)        */
/* ------------------------------------------------------------------ */

static int rects_overlap(const SDL_Rect *a, const SDL_Rect *b)
{
    return a->x < b->x + b->w && b->x < a->x + a->w &&
           a->y < b->y + b->h && b->y < a->y + a->h;
}

static int r_inside(const SDL_Rect *in, const SDL_Rect *out)
{
    return in->x >= out->x && in->y >= out->y &&
           in->x + in->w <= out->x + out->w &&
           in->y + in->h <= out->y + out->h;
}

int osd_selftest(char *report, size_t n)
{
    static const int sizes[][2] = {
        { 320, 200 }, { 640, 360 }, { 1280, 720 }, { 1920, 1080 },
        { 2560, 1440 }, { 3440, 1440 }, { 3840, 2160 }
    };
    size_t off = 0;
    int bad = 0;
#define SAY(...) do { if (off < n) off += (size_t)snprintf(report + off, n - off, __VA_ARGS__); } while (0)
#define CHECK(cond, what) do { \
        if (!(cond)) { SAY("  %dx%d: FALHOU %s\n", ww, wh, what); bad = 1; } \
    } while (0)

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        int ww = sizes[i][0], wh = sizes[i][1];
        Layout L;
        layout(ww, wh, 1.0f, &L);
        SDL_Rect win = { 0, 0, ww, wh };

        CHECK(r_inside(&L.bar, &win), "barra dentro da janela");
        CHECK(r_inside(&L.mute, &L.bar), "mudo dentro da barra");
        CHECK(r_inside(&L.hit_slider, &L.bar), "slider dentro da barra");
        CHECK(r_inside(&L.fs, &L.bar), "tela cheia dentro da barra");
        CHECK(r_inside(&L.hud, &L.bar), "hud dentro da barra");
        CHECK(!rects_overlap(&L.mute, &L.hit_slider), "mudo x slider");
        CHECK(!rects_overlap(&L.hit_slider, &L.fs), "slider x tela cheia");
        CHECK(!rects_overlap(&L.fs, &L.hud), "tela cheia x hud");
        CHECK(L.text_x + font_text_width("200%", L.u) <= L.fs.x,
              "texto do volume invade o botao");

        /* o mouse acerta o que ve */
        CHECK(hit_test(&L, L.mute.x + L.mute.w / 2, L.mute.y + L.mute.h / 2) == C_MUTE,
              "clique no mudo");
        CHECK(hit_test(&L, L.track.x + L.track.w / 2, L.bar.y + L.bar.h / 2) == C_SLIDER,
              "clique no slider");
        CHECK(hit_test(&L, L.fs.x + L.fs.w / 2, L.fs.y + L.fs.h / 2) == C_FS,
              "clique na tela cheia");
        CHECK(hit_test(&L, L.hud.x + L.hud.w / 2, L.hud.y + L.hud.h / 2) == C_HUD,
              "clique no hud");
        CHECK(hit_test(&L, 0, 0) == C_NONE, "clique fora da barra");

        /* escala do volume e posicao do botao em todo o curso */
        CHECK(gain_from_x(&L, L.track.x) == 0.0f, "volume 0%");
        CHECK(gain_from_x(&L, L.track.x + L.track.w) == 2.0f, "volume 200%");
        CHECK(gain_from_x(&L, L.track.x + L.track.w / 2) == 1.0f, "volume 100%");
        for (int k = 0; k <= 4; k++) {
            Layout M;
            layout(ww, wh, k * 0.5f, &M);
            CHECK(r_inside(&M.knob, &M.bar), "botao do slider dentro da barra");
        }
    }

    SAY("%s\n", bad ? "osd: erros acima" : "  osd: geometria e mouse ok");
#undef CHECK
#undef SAY
    return bad ? -1 : 0;
}
