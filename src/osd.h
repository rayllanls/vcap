/* osd.h - barra de controles que aparece ao mexer o mouse
 *
 * Desenhada apenas quando visivel, com retangulos (o mesmo caminho do
 * HUD), para nao custar nada no estado normal de jogo. Toda a logica de
 * posicao fica em osd.c: main.c so repassa eventos e aplica as acoes.
 */
#ifndef VCAP_OSD_H
#define VCAP_OSD_H

#include <SDL2/SDL.h>
#include <stdint.h>
#include <stddef.h>
#include "render.h"

/* tempo sem mexer o mouse ate a barra sumir */
#define OSD_HIDE_US 2200000ull

typedef enum {
    OSD_NONE = 0,
    OSD_VOLUME,        /* usa o->gain (0..2)                          */
    OSD_MUTE,
    OSD_FULLSCREEN,
    OSD_HUD
} OsdAction;

typedef struct {
    int      visible;
    uint64_t hide_at_us;
    int      mx, my;
    int      hover;      /* controle sob o mouse (ver osd.c)          */
    int      drag;       /* arrastando o slider de volume             */
    float    gain;       /* volume pedido pelo mouse                  */
} Osd;

void osd_init(Osd *o);
void osd_wake(Osd *o);                  /* mouse mexeu: mostra a barra */
void osd_hide(Osd *o);                  /* mouse saiu da janela        */
int  osd_tick(Osd *o);                  /* 1 = visibilidade mudou      */

/* Eventos. ww/wh = tamanho atual da area de desenho.                  */
OsdAction osd_motion(Osd *o, int x, int y, int ww, int wh);
OsdAction osd_press(Osd *o, int x, int y, int ww, int wh);
void      osd_release(Osd *o);

void osd_draw(Renderer *r, const Osd *o, float gain, int mute,
              int fullscreen, int hud);

/* Confere geometria e acerto do mouse em varios tamanhos de janela,
 * sem GL e sem janela. 0 = tudo certo.                               */
int osd_selftest(char *report, size_t n);

#endif /* VCAP_OSD_H */
