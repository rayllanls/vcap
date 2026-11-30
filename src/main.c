/* vcap - visualizador de placa de captura com latencia minima
 *
 * Caminho do video:  V4L2 mmap -> SDL_Texture (YUY2/NV12/IYUV) -> GPU.
 *   Nenhuma conversao de cor na CPU, nenhuma fila de frames na
 *   aplicacao: um frame por ciclo, sempre o mais recente.
 * Caminho do audio:  captura -> ring SPSC -> saida, com compensacao
 *   suave de drift de clock (veja ring.h / audio.h).
 */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <time.h>
#include <ctype.h>
#include <unistd.h>
#include <stdint.h>
#include <linux/videodev2.h>

#include "video.h"
#include "audio.h"
#include "settings.h"
#include "font.h"
#include "render.h"
#include "osd.h"
#include "tearing.h"

#define APP_NAME "vcap"

static volatile sig_atomic_t g_quit = 0;
static void on_signal(int s) { (void)s; g_quit = 1; }

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

typedef struct {
    Settings cfg;
    SDL_Window *win;
    Renderer *ren;
    RenderBackendReq rbackend;
    RenderCfg rcfg;

    Video *vid;
    AudioCtx *aud;
    char verr[256];

    VideoDevList vlist;
    AudioDevList asrc, asink;

    /* estatisticas */
    double fps_ema;        /* intervalo entre frames (ms) -> fps      */
    double lat_ema;        /* captura -> present (ms)                 */
    double lat_max;
    uint64_t frames, skipped;
    uint64_t last_frame_us;
    uint64_t last_reset_us;

    Osd osd;
    int cursor_shown;
    Tearing *tear;

    int repaint;
    int print_stats;
    const char *press;     /* teclas a injetar (--press), para teste */
    size_t press_i;
    uint64_t press_next_us;
    int selftest;
    uint64_t next_stats_us;
    uint64_t next_try_us;
    char status[160];
    uint64_t status_until;
} App;

/* ------------------------------------------------------------------ */
/* utilidades                                                          */
/* ------------------------------------------------------------------ */

static void toast(App *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->status, sizeof(a->status), fmt, ap);
    va_end(ap);
    a->status_until = now_us() + 2500000ull;
    fprintf(stderr, "[%s] %s\n", APP_NAME, a->status);
}

static uint32_t parse_fourcc(const char *s)
{
    char b[4] = { ' ', ' ', ' ', ' ' };
    for (int i = 0; i < 4 && s[i]; i++) b[i] = (char)toupper((unsigned char)s[i]);
    return v4l2_fourcc(b[0], b[1], b[2], b[3]);
}

static int str_tokens_match(const char *hay, const char *needle_words)
{
    /* conta quantas palavras (>=3 letras) de needle_words aparecem em hay */
    int score = 0;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", needle_words);
    for (char *t = strtok(tmp, " -_:,.()[]/"); t; t = strtok(NULL, " -_:,.()[]/")) {
        if (strlen(t) < 3) continue;
        if (strcasestr(hay, t)) score += 2;
    }
    return score;
}

/* Escolhe a fonte de audio mais provavel da placa de captura. */
static void pick_audio_source(const AudioDevList *l, const char *card_hint,
                              char *out, size_t outn)
{
    int best = -1, best_score = 0;
    for (int i = 0; i < l->n; i++) {
        const char *nm = l->dev[i].name;
        const char *ds = l->dev[i].desc;
        int sc = 0;
        if (card_hint && *card_hint) {
            sc += str_tokens_match(nm, card_hint);
            sc += str_tokens_match(ds, card_hint);
        }
        /* placas de captura aparecem como USB/HDMI/"Video"/"Capture"  */
        if (strcasestr(nm, "usb") || strcasestr(ds, "usb")) sc += 2;
        if (strcasestr(nm, "hdmi") || strcasestr(ds, "hdmi")) sc += 2;
        if (strcasestr(nm, "capture") || strcasestr(ds, "capture")) sc += 2;
        if (strcasestr(nm, "video") || strcasestr(ds, "video")) sc += 3;
        /* nao queremos microfone interno nem monitor de saida         */
        if (strcasestr(nm, "monitor")) sc -= 10;
        if (strcasestr(ds, "microfone") || strcasestr(ds, "microphone")) sc -= 4;
        if (sc > best_score) { best_score = sc; best = i; }
    }
    if (best >= 0) snprintf(out, outn, "%s", l->dev[best].name);
    else if (outn) out[0] = 0;
}

static int devlist_index(const AudioDevList *l, const char *name)
{
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->dev[i].name, name)) return i;
    return -1;
}

static const char *devlist_desc(const AudioDevList *l, const char *name)
{
    int i = devlist_index(l, name);
    return i >= 0 ? l->dev[i].desc : (name && *name ? name : "(padrao)");
}

/* ------------------------------------------------------------------ */
/* video + textura                                                     */
/* ------------------------------------------------------------------ */

static void close_video(App *a)
{
    if (a->vid) { video_close(a->vid); a->vid = NULL; }
}

static int open_video(App *a)
{
    close_video(a);

    if (!a->cfg.video[0]) {
        video_enumerate(&a->vlist);
        if (a->vlist.n == 0) {
            snprintf(a->verr, sizeof(a->verr), "nenhum dispositivo de captura encontrado");
            return -1;
        }
        snprintf(a->cfg.video, sizeof(a->cfg.video), "%s", a->vlist.dev[0].path);
    }

    VideoConfig vc;
    memset(&vc, 0, sizeof(vc));
    snprintf(vc.path, sizeof(vc.path), "%s", a->cfg.video);
    vc.width = a->cfg.width;
    vc.height = a->cfg.height;
    vc.fps = a->cfg.fps;
    vc.fourcc = a->cfg.fourcc[0] ? parse_fourcc(a->cfg.fourcc) : 0;
    vc.nbufs = a->cfg.nbufs;
    vc.drain_latest = a->cfg.drain;

    a->verr[0] = 0;
    a->vid = video_open(&vc, a->verr, sizeof(a->verr));
    if (!a->vid) {
        /* dispositivo salvo sumiu (porta trocada, cabo removido):
         * esquece o caminho para a proxima tentativa autodetectar    */
        if (access(a->cfg.video, R_OK) != 0) a->cfg.video[0] = 0;
        return -1;
    }

    char d[64];
    video_describe(a->vid, d, sizeof(d));
    char title[256];
    snprintf(title, sizeof(title), "%s - %s [%s] %s", APP_NAME,
             video_card(a->vid), video_path(a->vid), d);
    if (a->win) SDL_SetWindowTitle(a->win, title);
    fprintf(stderr, "[%s] video: %s %s (%s)\n", APP_NAME,
            video_card(a->vid), d, video_path(a->vid));

    a->fps_ema = 0;
    a->lat_ema = 0;
    a->lat_max = 0;
    a->frames = 0;
    a->skipped = 0;
    a->last_frame_us = 0;
    a->last_reset_us = now_us();
    return 0;
}

/* ------------------------------------------------------------------ */
/* audio                                                               */
/* ------------------------------------------------------------------ */

static void close_audio(App *a)
{
    if (a->aud) { audio_stop(a->aud); a->aud = NULL; }
}

static void open_audio(App *a)
{
    close_audio(a);
    if (!strcmp(a->cfg.backend, "none") || !strcmp(a->cfg.backend, "off")) return;

    audio_list(a->cfg.backend, &a->asrc, &a->asink);

    if (!a->cfg.audio_in[0]) {
        const char *hint = a->vid ? video_card(a->vid) : "";
        pick_audio_source(&a->asrc, hint, a->cfg.audio_in, sizeof(a->cfg.audio_in));
        if (a->cfg.audio_in[0])
            fprintf(stderr, "[%s] audio-in automatico: %s\n", APP_NAME,
                    devlist_desc(&a->asrc, a->cfg.audio_in));
    }

    AudioConfig ac;
    memset(&ac, 0, sizeof(ac));
    ac.in_dev = a->cfg.audio_in;
    ac.out_dev = a->cfg.audio_out;
    ac.rate = 48000;
    ac.channels = 2;
    ac.quantum = a->cfg.quantum;
    ac.target_ms = a->cfg.audio_ms;
    ac.realtime = a->cfg.realtime;

    a->aud = audio_start(a->cfg.backend, &ac);
    if (!a->aud) {
        fprintf(stderr, "[%s] audio desativado (falha ao iniciar)\n", APP_NAME);
        return;
    }
    audio_set_gain(a->aud, a->cfg.gain);
    audio_set_mute(a->aud, a->cfg.mute);
}

/* ------------------------------------------------------------------ */
/* desenho                                                             */
/* ------------------------------------------------------------------ */

static void dst_rect(const App *a, SDL_Rect *r)
{
    int ww, wh, iw, ih;
    render_output_size(a->ren, &ww, &wh);
    render_image_size(a->ren, &iw, &ih);
    if (a->cfg.stretch || iw <= 0 || ih <= 0) {
        r->x = 0; r->y = 0; r->w = ww; r->h = wh;
        return;
    }
    double sw = (double)ww / iw;
    double sh = (double)wh / ih;
    double s = sw < sh ? sw : sh;
    r->w = (int)(iw * s + 0.5);
    r->h = (int)(ih * s + 0.5);
    r->x = (ww - r->w) / 2;
    r->y = (wh - r->h) / 2;
}

static void hud_line(App *a, int *y, int scale, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    font_draw(a->ren, 10 * scale / 2, *y, scale, 0xFFFFFFFFu, buf);
    *y += font_line_height(scale);
}

static void draw_hud(App *a)
{
    int ww, wh;
    render_output_size(a->ren, &ww, &wh);
    int scale = wh / 380;
    if (scale < 2) scale = 2;
    if (scale > 6) scale = 6;

    AudioStats as;
    audio_get_stats(a->aud, &as);

    char vdesc[64] = "SEM SINAL";
    if (a->vid) video_describe(a->vid, vdesc, sizeof(vdesc));

    int tw, th;
    render_target_size(a->ren, &tw, &th);

    const int lines = 9;
    int lh = font_line_height(scale);
    SDL_Rect bg = { 0, 0, ww, lines * lh + lh / 2 };
    render_rects(a->ren, &bg, 1, 0, 0, 0, 150);

    int y = lh / 4;
    hud_line(a, &y, scale, "%s  %s  %s", APP_NAME,
             a->vid ? video_card(a->vid) : "-", a->cfg.video);
    hud_line(a, &y, scale, "VIDEO %s   FPS %.1f   BUFS %d%s", vdesc,
             a->fps_ema > 0 ? 1000.0 / a->fps_ema : 0.0, a->cfg.nbufs,
             a->cfg.drain ? " DRAIN" : "");
    hud_line(a, &y, scale, "LATENCIA CAPT-PRESENT %.1f MS  PICO %.1f MS  PULADOS %llu",
             a->lat_ema, a->lat_max, (unsigned long long)a->skipped);
    hud_line(a, &y, scale, "RENDER %s  FILTRO %s  ALVO %s %dX%d  GPU %.2f MS",
             render_name(a->ren), filter_name(a->rcfg.filter),
             target_name(a->rcfg.target), tw, th, render_gpu_ms(a->ren));
    hud_line(a, &y, scale, "AUDIO %s  IN %s", as.ok ? as.backend : "DESLIGADO",
             as.ok ? devlist_desc(&a->asrc, a->cfg.audio_in) : "-");
    hud_line(a, &y, scale, "OUT %s", as.ok ? devlist_desc(&a->asink, a->cfg.audio_out) : "-");
    hud_line(a, &y, scale, "BUF %.1f/%.1f MS  DRIFT %+.0f PPM  UR %u  OR %u  QUANTUM %d",
             as.ring_ms, as.target_ms, as.ratio_ppm, as.underruns, as.overruns,
             a->cfg.quantum);
    hud_line(a, &y, scale, "VSYNC %s  BAIXA LATENCIA %s  RCAS %.2f  VOL %d%%%s",
             a->cfg.vsync ? "ON" : "OFF", tearing_status(a->tear),
             a->rcfg.sharpness,
             (int)(a->cfg.gain * 100.0f + 0.5f), a->cfg.mute ? "  [MUDO]" : "");
    hud_line(a, &y, scale, "MOUSE = CONTROLES   F FILTRO  T ALVO  X BAIXA LATENCIA  F11 TELA  R RELOAD  Q SAIR");

    if (a->status_until > now_us()) {
        int sy = wh - lh * 2;
        SDL_Rect sb = { 0, sy - lh / 4, ww, lh + lh / 2 };
        render_rects(a->ren, &sb, 1, 0, 0, 0, 170);
        font_draw(a->ren, scale * 5, sy, scale, 0xFFE678FFu, a->status);
    }
}

static void draw_message(App *a, const char *l1, const char *l2)
{
    int ww, wh;
    render_output_size(a->ren, &ww, &wh);
    int scale = wh / 200;
    if (scale < 3) scale = 3;
    font_draw(a->ren, (ww - font_text_width(l1, scale)) / 2,
              wh / 2 - font_line_height(scale), scale, 0xFF5A46FFu, l1);
    if (l2) {
        int s2 = scale > 2 ? scale - 1 : scale;
        font_draw(a->ren, (ww - font_text_width(l2, s2)) / 2,
                  wh / 2 + font_line_height(scale) / 2, s2, 0xDCDCDCFFu, l2);
    }
}

static void present(App *a, int have_image)
{
    render_begin(a->ren);

    if (have_image && render_has_image(a->ren)) {
        SDL_Rect dst;
        dst_rect(a, &dst);
        render_video(a->ren, &dst);
    } else {
        char l2[256];
        snprintf(l2, sizeof(l2), "%s", a->verr[0] ? a->verr : "AGUARDANDO DISPOSITIVO");
        for (char *p = l2; *p; p++) *p = (char)toupper((unsigned char)*p);
        draw_message(a, "SEM SINAL", l2);
    }

    if (a->cfg.overlay) draw_hud(a);
    osd_draw(a->ren, &a->osd, a->cfg.gain, a->cfg.mute,
             a->cfg.fullscreen, a->cfg.overlay);
    render_present(a->ren);
    a->repaint = 0;
}

static void print_stats_line(App *a)
{
    AudioStats as;
    audio_get_stats(a->aud, &as);
    char vdesc[64] = "-";
    if (a->vid) video_describe(a->vid, vdesc, sizeof(vdesc));
    fprintf(stderr,
            "[stats] %s fps=%.1f lat=%.1fms pico=%.1fms pulados=%llu | "
            "audio=%s buf=%.1f/%.1fms drift=%+.0fppm ur=%u or=%u\n",
            vdesc, a->fps_ema > 0 ? 1000.0 / a->fps_ema : 0.0,
            a->lat_ema, a->lat_max, (unsigned long long)a->skipped,
            as.ok ? as.backend : "off", as.ring_ms, as.target_ms,
            as.ratio_ppm, as.underruns, as.overruns);
}

/* ------------------------------------------------------------------ */
/* teclado                                                             */
/* ------------------------------------------------------------------ */

/* Eventos de mouse vem em coordenadas de JANELA; o render e a barra
 * de controles trabalham em pixels do DRAWABLE. Com HighDPI os dois
 * diferem pelo fator de escala da tela, e sem esta conversao a barra
 * ficaria desenhada num lugar e clicavel em outro.                  */
static void mouse_to_drawable(const App *a, int *x, int *y)
{
    int ww, wh, dw, dh;
    SDL_GetWindowSize(a->win, &ww, &wh);
    render_output_size(a->ren, &dw, &dh);
    if (ww <= 0 || wh <= 0 || (dw == ww && dh == wh)) return;
    *x = (int)((int64_t)*x * dw / ww);
    *y = (int)((int64_t)*y * dh / wh);
}

/* O compositor so rasga a composicao de uma superficie em tela
 * cheia, entao em janela o pedido fica registrado mas sem efeito.   */
static void apply_tearing(App *a)
{
    if (!tearing_available(a->tear)) return;
    tearing_set(a->tear, a->cfg.tearing);
}

/* O cursor some junto com a barra de controles em tela cheia; em
 * janela ele fica sempre visivel (quem move a janela precisa dele).  */
static void update_cursor(App *a)
{
    int show = !a->cfg.fullscreen || a->osd.visible;
    if (show == a->cursor_shown) return;
    a->cursor_shown = show;
    SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
}

static void apply_gain(App *a, float g)
{
    if (g < 0.0f) g = 0.0f;
    if (g > 2.0f) g = 2.0f;
    a->cfg.gain = g;
    a->osd.gain = g;
    audio_set_gain(a->aud, g);
    a->repaint = 1;
}

static void toggle_fullscreen(App *a)
{
    a->cfg.fullscreen = !a->cfg.fullscreen;
    SDL_SetWindowFullscreen(a->win, a->cfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    update_cursor(a);
    apply_tearing(a);
    a->repaint = 1;
}

static void osd_apply(App *a, OsdAction act)
{
    switch (act) {
    case OSD_VOLUME:
        apply_gain(a, a->osd.gain);
        break;
    case OSD_MUTE:
        a->cfg.mute = !a->cfg.mute;
        audio_set_mute(a->aud, a->cfg.mute);
        a->repaint = 1;
        break;
    case OSD_FULLSCREEN:
        toggle_fullscreen(a);
        break;
    case OSD_HUD:
        a->cfg.overlay = !a->cfg.overlay;
        a->repaint = 1;
        break;
    case OSD_NONE:
        break;
    }
}

static void cycle_video(App *a)
{
    video_enumerate(&a->vlist);
    if (a->vlist.n == 0) { toast(a, "NENHUM DISPOSITIVO DE VIDEO"); return; }
    int idx = 0;
    for (int i = 0; i < a->vlist.n; i++)
        if (!strcmp(a->vlist.dev[i].path, a->cfg.video)) { idx = i; break; }
    idx = (idx + 1) % a->vlist.n;
    char path[sizeof(a->cfg.video)], card[72];
    snprintf(path, sizeof(path), "%s", a->vlist.dev[idx].path);
    snprintf(card, sizeof(card), "%s", a->vlist.dev[idx].card);
    memcpy(a->cfg.video, path, sizeof(a->cfg.video));
    /* ao trocar de placa, volta a resolucao/formato automaticos       */
    a->cfg.width = a->cfg.height = a->cfg.fps = 0;
    a->cfg.fourcc[0] = 0;
    if (open_video(a) == 0) toast(a, "VIDEO: %s", card);
    else toast(a, "FALHA: %s", a->verr);
}

static void cycle_audio(App *a, int sink)
{
    AudioDevList *l = sink ? &a->asink : &a->asrc;
    char *cur = sink ? a->cfg.audio_out : a->cfg.audio_in;
    size_t curn = sink ? sizeof(a->cfg.audio_out) : sizeof(a->cfg.audio_in);

    audio_list(a->cfg.backend, &a->asrc, &a->asink);
    if (l->n == 0) { toast(a, "NENHUM DISPOSITIVO DE AUDIO"); return; }

    int idx = devlist_index(l, cur);
    idx = (idx + 1) % l->n;
    char name[AUD_NAMELEN], desc[AUD_DESCLEN];
    snprintf(name, sizeof(name), "%s", l->dev[idx].name);
    snprintf(desc, sizeof(desc), "%s", l->dev[idx].desc);
    memcpy(cur, name, curn < sizeof(name) ? curn : sizeof(name));
    open_audio(a);
    toast(a, "%s: %s", sink ? "SAIDA" : "ENTRADA", desc);
}

static void handle_key(App *a, SDL_Keysym k)
{
    SDL_Keymod m = SDL_GetModState();

    switch (k.sym) {
    case SDLK_F11:
        toggle_fullscreen(a);
        break;
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (m & KMOD_ALT) toggle_fullscreen(a);
        break;
    case SDLK_ESCAPE:
        if (a->cfg.fullscreen) toggle_fullscreen(a);
        break;
    case SDLK_q:
        g_quit = 1;
        break;
    case SDLK_r:
        if (open_video(a) == 0) {
            open_audio(a);
            toast(a, "RECARREGADO");
        } else {
            toast(a, "FALHA: %s", a->verr);
        }
        break;
    case SDLK_m:
        a->cfg.mute = !a->cfg.mute;
        audio_set_mute(a->aud, a->cfg.mute);
        toast(a, a->cfg.mute ? "MUDO" : "SOM LIGADO");
        break;
    case SDLK_o:
        a->cfg.overlay = !a->cfg.overlay;
        a->repaint = 1;
        break;
    case SDLK_v:
        a->cfg.vsync = !a->cfg.vsync;
        render_set_vsync(a->ren, a->cfg.vsync);
        toast(a, a->cfg.vsync ? "VSYNC ON" : "VSYNC OFF (MENOR LATENCIA)");
        break;
    case SDLK_f: {               /* proximo filtro de escala          */
        Filter nf = (Filter)((a->rcfg.filter + 1) % FILT_COUNT);
        if (nf == FILT_FSR && !render_has_shaders(a->ren))
            nf = (Filter)((nf + 1) % FILT_COUNT);
        a->rcfg.filter = nf;
        render_configure(a->ren, &a->rcfg);
        a->repaint = 1;
        toast(a, "FILTRO: %s", filter_name(nf));
        break;
    }
    case SDLK_t:                 /* alvo de render                    */
        a->rcfg.target = (RTarget)((a->rcfg.target + 1) % RT_COUNT);
        render_configure(a->ren, &a->rcfg);
        a->repaint = 1;
        toast(a, "ALVO: %s", target_name(a->rcfg.target));
        break;
    case SDLK_COMMA:             /* RCAS mais suave                   */
        a->rcfg.sharpness += 0.25f;
        if (a->rcfg.sharpness > 2.0f) a->rcfg.sharpness = 2.0f;
        render_configure(a->ren, &a->rcfg);
        a->repaint = 1;
        toast(a, "RCAS %.2f (MAIOR = MAIS SUAVE)", a->rcfg.sharpness);
        break;
    case SDLK_PERIOD:            /* RCAS mais nitido                  */
        a->rcfg.sharpness -= 0.25f;
        if (a->rcfg.sharpness < 0.0f) a->rcfg.sharpness = 0.0f;
        render_configure(a->ren, &a->rcfg);
        a->repaint = 1;
        toast(a, "RCAS %.2f (MENOR = MAIS NITIDO)", a->rcfg.sharpness);
        break;
    case SDLK_x:
        if (!tearing_available(a->tear)) {
            toast(a, "BAIXA LATENCIA INDISPONIVEL: %s", tearing_status(a->tear));
            break;
        }
        a->cfg.tearing = !a->cfg.tearing;
        apply_tearing(a);
        if (!a->cfg.tearing)
            toast(a, "BAIXA LATENCIA OFF - ESPERA O MONITOR, IMAGEM INTEIRA");
        else if (a->cfg.fullscreen)
            toast(a, "BAIXA LATENCIA ON - QUADRO VAI DIRETO, PODE APARECER CORTE");
        else
            toast(a, "BAIXA LATENCIA ON - SO TEM EFEITO EM TELA CHEIA");
        break;
    case SDLK_z:
        a->cfg.stretch = !a->cfg.stretch;
        a->rcfg.stretch = a->cfg.stretch;
        render_configure(a->ren, &a->rcfg);
        a->repaint = 1;
        toast(a, a->cfg.stretch ? "ESTICAR" : "PROPORCAO ORIGINAL");
        break;
    case SDLK_c:
        cycle_video(a);
        break;
    case SDLK_a:
        cycle_audio(a, 0);
        break;
    case SDLK_s:
        cycle_audio(a, 1);
        break;
    case SDLK_PLUS:
    case SDLK_EQUALS:
    case SDLK_KP_PLUS:
        apply_gain(a, a->cfg.gain + 0.05f);
        toast(a, "VOL %d%%", (int)(a->cfg.gain * 100.0f + 0.5f));
        break;
    case SDLK_MINUS:
    case SDLK_KP_MINUS:
        apply_gain(a, a->cfg.gain - 0.05f);
        toast(a, "VOL %d%%", (int)(a->cfg.gain * 100.0f + 0.5f));
        break;
    case SDLK_LEFTBRACKET:          /* menos latencia de audio        */
        a->cfg.audio_ms -= 2.0;
        if (a->cfg.audio_ms < 3.0) a->cfg.audio_ms = 3.0;
        open_audio(a);
        toast(a, "AUDIO BUFFER ALVO %.0f MS", a->cfg.audio_ms);
        break;
    case SDLK_RIGHTBRACKET:         /* mais folga (sem underrun)      */
        a->cfg.audio_ms += 2.0;
        if (a->cfg.audio_ms > 80.0) a->cfg.audio_ms = 80.0;
        open_audio(a);
        toast(a, "AUDIO BUFFER ALVO %.0f MS", a->cfg.audio_ms);
        break;
    case SDLK_F5:
        a->lat_max = 0;
        a->skipped = 0;
        toast(a, "ESTATISTICAS ZERADAS");
        break;
    default:
        break;
    }
}

/* Injeta as teclas de --press, uma a cada 400 ms. Existe para que o
 * caminho do teclado possa ser exercitado sem ninguem na frente da
 * maquina: os toasts saem no stderr e viram o resultado do teste.   */
static void press_tick(App *a)
{
    if (!a->press || !a->press[a->press_i]) return;
    uint64_t t = now_us();
    if (a->press_next_us == 0) { a->press_next_us = t + 600000ull; return; }
    if (t < a->press_next_us) return;
    a->press_next_us = t + 400000ull;

    char c = a->press[a->press_i++];
    SDL_Keycode sym;
    if (c >= 'a' && c <= 'z')      sym = SDLK_a + (c - 'a');
    else if (c >= 'A' && c <= 'Z') sym = SDLK_a + (c - 'A');
    else if (c == ',')             sym = SDLK_COMMA;
    else if (c == '.')             sym = SDLK_PERIOD;
    else if (c == '+')             sym = SDLK_EQUALS;
    else if (c == '-')             sym = SDLK_MINUS;
    else if (c == '[')             sym = SDLK_LEFTBRACKET;
    else if (c == ']')             sym = SDLK_RIGHTBRACKET;
    else return;

    fprintf(stderr, "[press] tecla '%c'\n", c);
    SDL_Keysym k;
    memset(&k, 0, sizeof(k));
    k.sym = sym;
    handle_key(a, k);
}

/* ------------------------------------------------------------------ */
/* CLI                                                                 */
/* ------------------------------------------------------------------ */

static void usage(void)
{
    printf(
"%s - visualizador de placa de captura (V4L2 + SDL2 + PipeWire/ALSA)\n"
"\n"
"Uso: vcap [opcoes]\n"
"\n"
"Video:\n"
"  -d, --device PATH      dispositivo V4L2 (ex. /dev/video1)\n"
"      --size WxH         resolucao (ex. 1920x1080). Padrao: melhor disponivel\n"
"      --fps N            taxa de quadros desejada\n"
"      --format FOURCC    YUYV | UYVY | NV12 | MJPG ...\n"
"      --vbufs N          buffers V4L2 (2..8, padrao 3) -- menos = menos latencia\n"
"      --no-drain         nao pular frames acumulados (mais latencia, zero perda)\n"
"      --vsync / --no-vsync   padrao: no-vsync (latencia minima)\n"
"      --low-latency      nao esperar o monitor para mostrar o quadro\n"
"                         (Wayland, tela cheia). Tira ate um refresh\n"
"                         inteiro de atraso; em troca, pode aparecer uma\n"
"                         linha de corte. Apelido: --tearing\n"
"      --yuv auto|601|709|jpeg  matriz de cor YUV->RGB\n"
"  -f, --fullscreen       abrir em tela cheia borderless\n"
"      --stretch          esticar ignorando proporcao\n"
"      --hud              mostrar indicadores ao abrir\n"
"      --stats            imprimir 1 linha de diagnostico por segundo no terminal\n"
"\n"
"Escala (upscale):\n"
"      --render auto|gl|sdl   caminho de apresentacao (gl tem shaders)\n"
"      --filter bilinear|nearest|catmull-rom|fsr1\n"
"      --target surface|1440p|2160p   resolucao em que o upscale acontece\n"
"      --sharpness X      RCAS: 0 = mais nitido, 2 = mais suave (padrao 0.25)\n"
"\n"
"Audio:\n"
"      --audio BACKEND    auto | pipewire | alsa | none\n"
"      --audio-in NAME    fonte (nome do node PipeWire ou hw:X,Y no ALSA)\n"
"      --audio-out NAME   saida (idem; vazio = padrao do sistema)\n"
"      --audio-quantum N  frames por periodo (64..1024, padrao 256)\n"
"      --audio-ms X       latencia-alvo do buffer interno (padrao 14 ms)\n"
"      --gain X           volume (1.0 = original, max 2.0)\n"
"      --mute             iniciar sem som\n"
"\n"
"Outros:\n"
"  -l, --list             listar dispositivos de video/audio e sair\n"
"      --selftest         testar shaders/cores/orientacao e sair\n"
"                         (nao usa a placa de captura nem abre janela)\n"
"      --press TECLAS     apertar essas teclas sozinho, uma a cada 400 ms\n"
"                         (ex. --press xfft) -- para testar sem ninguem\n"
"                         na frente da maquina\n"
"      --reset            ignorar e reescrever a configuracao salva\n"
"  -h, --help             esta ajuda\n"
"\n"
"Mouse: mexer mostra a barra de controles (mudo, volume, tela cheia,\n"
"       indicadores); ela desaparece sozinha. Roda do mouse = volume,\n"
"       duplo clique = tela cheia.\n"
"\n"
"Teclas: F11/Alt+Enter tela cheia | R reload | M mudo | +/- volume |\n"
"        F filtro de escala | T alvo de render | , . nitidez do RCAS |\n"
"        C proxima placa | A proxima entrada | S proxima saida |\n"
"        O indicadores | V vsync | X baixa latencia | Z proporcao |\n"
"        [ ] buffer de audio |\n"
"        F5 zerar picos | Esc sair da tela cheia | Q sair\n"
"\n"
"Config salva em: %s\n", APP_NAME, settings_path());
}

static void do_list(const Settings *cfg)
{
    VideoDevList vl;
    video_enumerate(&vl);
    printf("Dispositivos de video (%d):\n", vl.n);
    for (int i = 0; i < vl.n; i++) {
        printf("  %s  %s  [%s %s]\n", vl.dev[i].path, vl.dev[i].card,
               vl.dev[i].driver, vl.dev[i].bus);
        video_print_formats(vl.dev[i].path);
    }

    AudioDevList src, sink;
    if (audio_list(cfg->backend, &src, &sink) == 0) {
        printf("\nEntradas de audio (%d):\n", src.n);
        for (int i = 0; i < src.n; i++)
            printf("  %-40s %s\n", src.dev[i].name, src.dev[i].desc);
        printf("\nSaidas de audio (%d):\n", sink.n);
        for (int i = 0; i < sink.n; i++)
            printf("  %-40s %s\n", sink.dev[i].name, sink.dev[i].desc);
    } else {
        printf("\n(backend de audio '%s' indisponivel)\n", cfg->backend);
    }
}

static int parse_args(App *a, int argc, char **argv, int *want_list)
{
    for (int i = 1; i < argc; i++) {
        const char *s = argv[i];
#define NEXT() (i + 1 < argc ? argv[++i] : "")
        if (!strcmp(s, "-h") || !strcmp(s, "--help")) { usage(); return 1; }
        else if (!strcmp(s, "-l") || !strcmp(s, "--list")) *want_list = 1;
        else if (!strcmp(s, "-d") || !strcmp(s, "--device"))
            snprintf(a->cfg.video, sizeof(a->cfg.video), "%s", NEXT());
        else if (!strcmp(s, "--size")) {
            const char *v = NEXT();
            int w = 0, h = 0;
            if (sscanf(v, "%dx%d", &w, &h) == 2) { a->cfg.width = w; a->cfg.height = h; }
        }
        else if (!strcmp(s, "--fps")) a->cfg.fps = atoi(NEXT());
        else if (!strcmp(s, "--format"))
            snprintf(a->cfg.fourcc, sizeof(a->cfg.fourcc), "%s", NEXT());
        else if (!strcmp(s, "--vbufs")) a->cfg.nbufs = atoi(NEXT());
        else if (!strcmp(s, "--no-drain")) a->cfg.drain = 0;
        else if (!strcmp(s, "--drain")) a->cfg.drain = 1;
        else if (!strcmp(s, "--vsync")) a->cfg.vsync = 1;
        else if (!strcmp(s, "--low-latency") || !strcmp(s, "--tearing"))
            a->cfg.tearing = 1;
        else if (!strcmp(s, "--no-low-latency") || !strcmp(s, "--no-tearing"))
            a->cfg.tearing = 0;
        else if (!strcmp(s, "--no-vsync")) a->cfg.vsync = 0;
        else if (!strcmp(s, "--yuv")) {
            const char *v = NEXT();
            if (!strcmp(v, "601")) a->cfg.yuv = 601;
            else if (!strcmp(v, "709")) a->cfg.yuv = 709;
            else if (!strcmp(v, "jpeg") || !strcmp(v, "full")) a->cfg.yuv = 1;
            else a->cfg.yuv = 0;
        }
        else if (!strcmp(s, "-f") || !strcmp(s, "--fullscreen")) a->cfg.fullscreen = 1;
        else if (!strcmp(s, "--windowed")) a->cfg.fullscreen = 0;
        else if (!strcmp(s, "--stretch")) a->cfg.stretch = 1;
        else if (!strcmp(s, "--hud")) a->cfg.overlay = 1;
        else if (!strcmp(s, "--stats")) a->print_stats = 1;
        else if (!strcmp(s, "--selftest")) a->selftest = 1;
        else if (!strcmp(s, "--press")) a->press = NEXT();
        else if (!strcmp(s, "--render"))
            snprintf(a->cfg.render, sizeof(a->cfg.render), "%s", NEXT());
        else if (!strcmp(s, "--filter"))
            snprintf(a->cfg.filter, sizeof(a->cfg.filter), "%s", NEXT());
        else if (!strcmp(s, "--target"))
            snprintf(a->cfg.target, sizeof(a->cfg.target), "%s", NEXT());
        else if (!strcmp(s, "--sharpness")) a->cfg.sharpness = (float)atof(NEXT());
        else if (!strcmp(s, "--audio"))
            snprintf(a->cfg.backend, sizeof(a->cfg.backend), "%s", NEXT());
        else if (!strcmp(s, "--audio-in"))
            snprintf(a->cfg.audio_in, sizeof(a->cfg.audio_in), "%s", NEXT());
        else if (!strcmp(s, "--audio-out"))
            snprintf(a->cfg.audio_out, sizeof(a->cfg.audio_out), "%s", NEXT());
        else if (!strcmp(s, "--audio-quantum")) a->cfg.quantum = atoi(NEXT());
        else if (!strcmp(s, "--audio-ms")) a->cfg.audio_ms = atof(NEXT());
        else if (!strcmp(s, "--mute")) a->cfg.mute = 1;
        else if (!strcmp(s, "--unmute")) a->cfg.mute = 0;
        else if (!strcmp(s, "--gain")) a->cfg.gain = (float)atof(NEXT());
        else if (!strcmp(s, "--reset")) { /* tratado antes */ }
        else {
            fprintf(stderr, "opcao desconhecida: %s (use --help)\n", s);
            return -1;
        }
#undef NEXT
    }
    return 0;
}

/* ------------------------------------------------------------------ */

/* Valida o caminho GL inteiro sem placa de captura e sem janela
 * visivel: util para conferir uma build enquanto o dispositivo esta
 * em uso por outro programa.                                        */
static int run_selftest(App *a)
{
    /* tenta primeiro o driver real (GPU de verdade, janela oculta) e
     * so depois o offscreen, que costuma cair em software             */
    char err[256], rep[4096];
    int rc = -1;

    for (int attempt = 0; attempt < 2 && rc != 0; attempt++) {
        if (attempt == 1) SDL_setenv("SDL_VIDEODRIVER", "offscreen", 1);

        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            fprintf(stderr, "[selftest] SDL_Init (%s): %s\n",
                    attempt ? "offscreen" : "padrao", SDL_GetError());
            continue;
        }
        printf("[selftest] driver de video: %s\n", SDL_GetCurrentVideoDriver());

        SDL_Window *w = SDL_CreateWindow("vcap-selftest", 0, 0, 320, 180,
                                         SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
        if (!w) {
            fprintf(stderr, "[selftest] janela: %s\n", SDL_GetError());
            SDL_Quit();
            continue;
        }
        Renderer *r = render_create(w, RB_GL, 0, &a->rcfg, err, sizeof(err));
        if (!r) {
            fprintf(stderr, "[selftest] render gl: %s\n", err);
            SDL_DestroyWindow(w);
            SDL_Quit();
            continue;
        }
        printf("[selftest] renderer: %s\n", render_name(r));
        rc = render_selftest(r, rep, sizeof(rep));
        fputs(rep, stdout);

        /* a barra tem que desenhar sem erro no caminho real           */
        Osd o;
        osd_init(&o);
        o.visible = 1;
        render_begin(r);
        osd_draw(r, &o, 1.0f, 0, 0, 1);
        render_present(r);
        printf("  osd: desenho ok\n");

        render_destroy(r);
        SDL_DestroyWindow(w);
        SDL_Quit();
    }
    /* geometria da barra de controles: puro calculo, sem GL           */
    rep[0] = 0;
    int osd_rc = osd_selftest(rep, sizeof(rep));
    fputs(rep, stdout);

    return (rc == 0 && osd_rc == 0) ? 0 : 1;
}

int main(int argc, char **argv)
{
    App app;
    memset(&app, 0, sizeof(app));
    settings_defaults(&app.cfg);

    int reset = 0;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--reset")) reset = 1;
    if (!reset) settings_load(&app.cfg);

    int want_list = 0;
    int pr = parse_args(&app, argc, argv, &want_list);
    if (pr) return pr > 0 ? 0 : 2;

    if (want_list) { do_list(&app.cfg); return 0; }

    if (app.selftest) {
        app.rcfg.filter = filter_parse(app.cfg.filter);
        app.rcfg.target = target_parse(app.cfg.target);
        app.rcfg.sharpness = app.cfg.sharpness;
        app.rcfg.yuv = app.cfg.yuv;
        return run_selftest(&app);
    }

    app.rbackend = !strcmp(app.cfg.render, "gl")  ? RB_GL :
                   !strcmp(app.cfg.render, "sdl") ? RB_SDL : RB_AUTO;
    app.rcfg.filter = filter_parse(app.cfg.filter);
    app.rcfg.target = target_parse(app.cfg.target);
    app.rcfg.sharpness = app.cfg.sharpness;
    app.rcfg.yuv = app.cfg.yuv;
    app.rcfg.stretch = app.cfg.stretch;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    /* Dicas de latencia/qualidade antes de inicializar o SDL          */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "1");
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    SDL_SetHint(SDL_HINT_RENDER_BATCHING, "1");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    Uint32 wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (app.rbackend != RB_SDL) wflags |= SDL_WINDOW_OPENGL;
    if (app.cfg.fullscreen) wflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    app.win = SDL_CreateWindow(APP_NAME, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               app.cfg.win_w > 0 ? app.cfg.win_w : 1280,
                               app.cfg.win_h > 0 ? app.cfg.win_h : 720, wflags);
    if (!app.win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    osd_init(&app.osd);
    app.osd.gain = app.cfg.gain;
    app.cursor_shown = 1;
    update_cursor(&app);

    char rerr[256] = { 0 };
    app.ren = render_create(app.win, app.rbackend, app.cfg.vsync, &app.rcfg,
                            rerr, sizeof(rerr));
    if (!app.ren) {
        fprintf(stderr, "render: %s\n", rerr);
        SDL_DestroyWindow(app.win);
        SDL_Quit();
        return 1;
    }
    fprintf(stderr, "[%s] render: %s  filtro=%s  alvo=%s\n", APP_NAME,
            render_name(app.ren), filter_name(app.rcfg.filter),
            target_name(app.rcfg.target));
    if (app.rcfg.filter == FILT_FSR && !render_has_shaders(app.ren))
        fprintf(stderr, "[%s] aviso: FSR indisponivel neste renderer\n", APP_NAME);

    app.tear = tearing_create(app.win);
    if (tearing_available(app.tear)) {
        apply_tearing(&app);
        fprintf(stderr, "[%s] baixa latencia: disponivel (%s)\n", APP_NAME,
                tearing_status(app.tear));
    } else {
        fprintf(stderr, "[%s] baixa latencia: indisponivel (%s)\n", APP_NAME,
                tearing_status(app.tear));
    }

    if (open_video(&app) != 0)
        fprintf(stderr, "[%s] video: %s\n", APP_NAME, app.verr);
    open_audio(&app);
    present(&app, 0);

    uint64_t last_present = now_us();

    while (!g_quit) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                g_quit = 1;
                break;
            case SDL_KEYDOWN:
                if (!ev.key.repeat) handle_key(&app, ev.key.keysym);
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    if (!app.cfg.fullscreen) {
                        app.cfg.win_w = ev.window.data1;
                        app.cfg.win_h = ev.window.data2;
                    }
                    app.repaint = 1;
                } else if (ev.window.event == SDL_WINDOWEVENT_EXPOSED) {
                    app.repaint = 1;
                } else if (ev.window.event == SDL_WINDOWEVENT_LEAVE ||
                           ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    osd_hide(&app.osd);
                    update_cursor(&app);
                    app.repaint = 1;
                }
                break;
            case SDL_MOUSEMOTION: {
                int ww, wh, mx = ev.motion.x, my = ev.motion.y;
                render_output_size(app.ren, &ww, &wh);
                mouse_to_drawable(&app, &mx, &my);
                osd_apply(&app, osd_motion(&app.osd, mx, my, ww, wh));
                update_cursor(&app);
                app.repaint = 1;
                break;
            }
            case SDL_MOUSEBUTTONDOWN: {
                if (ev.button.button != SDL_BUTTON_LEFT) break;
                int ww, wh, mx = ev.button.x, my = ev.button.y;
                render_output_size(app.ren, &ww, &wh);
                mouse_to_drawable(&app, &mx, &my);
                OsdAction act = osd_press(&app.osd, mx, my, ww, wh);
                update_cursor(&app);
                if (act != OSD_NONE) { osd_apply(&app, act); break; }
                /* clique fora da barra: duplo clique = tela cheia     */
                if (ev.button.clicks == 2) toggle_fullscreen(&app);
                break;
            }
            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT) osd_release(&app.osd);
                break;
            case SDL_MOUSEWHEEL:
                if (ev.wheel.y) {
                    apply_gain(&app, app.cfg.gain + 0.05f * (ev.wheel.y > 0 ? 1 : -1));
                    osd_wake(&app.osd);
                    update_cursor(&app);
                }
                break;
            default:
                break;
            }
        }
        if (g_quit) break;

        press_tick(&app);

        if (osd_tick(&app.osd)) {        /* barra sumiu por inatividade */
            update_cursor(&app);
            app.repaint = 1;
        }

        if (!app.vid) {
            uint64_t t = now_us();
            if (t >= app.next_try_us) {
                app.next_try_us = t + 1000000ull;   /* tenta 1x/s      */
                if (open_video(&app) == 0) {
                    open_audio(&app);
                    toast(&app, "DISPOSITIVO CONECTADO");
                }
            }
            present(&app, 0);
            SDL_Delay(16);
            continue;
        }

        int r = video_wait(app.vid, 8);
        if (r < 0) {
            toast(&app, "DISPOSITIVO PERDIDO");
            close_video(&app);
            app.next_try_us = now_us() + 500000ull;
            continue;
        }
        if (r == 0) {
            if (app.repaint) present(&app, render_has_image(app.ren));
            /* sinal ausente por muito tempo: tenta reabrir            */
            if (app.last_frame_us && now_us() - app.last_frame_us > 3000000ull) {
                snprintf(app.verr, sizeof(app.verr), "sem frames (sinal removido?)");
                close_video(&app);
                app.next_try_us = now_us() + 500000ull;
            }
            continue;
        }

        VideoFrame f;
        int g = video_get(app.vid, &f);
        if (g < 0) {
            toast(&app, "ERRO DE CAPTURA");
            close_video(&app);
            app.next_try_us = now_us() + 500000ull;
            continue;
        }
        if (g == 0) continue;

        if (render_submit(app.ren, &f) != 0)
            toast(&app, "FALHA NO UPLOAD DO FRAME");
        video_release(app.vid, &f);   /* devolve o buffer imediatamente */

        uint64_t t = now_us();
        double lat = (t > f.ts_us && f.ts_us) ? (t - f.ts_us) / 1000.0 : 0.0;
        app.lat_ema = app.lat_ema ? app.lat_ema * 0.9 + lat * 0.1 : lat;
        if (lat > app.lat_max) app.lat_max = lat;
        if (app.last_frame_us) {
            double dt = (t - app.last_frame_us) / 1000.0;
            app.fps_ema = app.fps_ema ? app.fps_ema * 0.9 + dt * 0.1 : dt;
        }
        app.last_frame_us = t;
        app.frames++;
        app.skipped += (uint64_t)f.skipped;

        present(&app, 1);
        last_present = now_us();
        (void)last_present;

        if (app.print_stats && t >= app.next_stats_us) {
            app.next_stats_us = t + 1000000ull;
            print_stats_line(&app);
        }
    }

    snprintf(app.cfg.filter, sizeof(app.cfg.filter), "%s", filter_name(app.rcfg.filter));
    snprintf(app.cfg.target, sizeof(app.cfg.target), "%s", target_name(app.rcfg.target));
    app.cfg.sharpness = app.rcfg.sharpness;
    app.cfg.mute = audio_get_mute(app.aud);
    app.cfg.gain = app.aud ? audio_get_gain(app.aud) : app.cfg.gain;
    settings_save(&app.cfg);

    close_audio(&app);
    close_video(&app);
    tearing_destroy(app.tear);
    render_destroy(app.ren);
    if (app.win) SDL_DestroyWindow(app.win);
    SDL_Quit();
    return 0;
}
