/* tearing.h - apresentacao sem esperar o vblank (Wayland)
 *
 * Por padrao o compositor segura o quadro ate o proximo vblank, o que
 * custa ate um periodo de refresh inteiro entre o nosso present e os
 * fotons -- medido em 5,7 ms num painel de 160 Hz, mais que todo o
 * resto que o programa gasta somado.
 *
 * O protocolo wp_tearing_control_v1 permite pedir apresentacao
 * imediata. O SDL2 nao o implementa (o SDL3 sim), entao pegamos a
 * wl_surface pelo SDL_GetWindowWMInfo e falamos direto com o
 * compositor. Em X11 ou em compositor sem o protocolo, tudo aqui vira
 * no-op silencioso e o programa segue igual.
 *
 * O efeito so aparece em tela cheia: compositores nao rasgam a
 * composicao de uma janela comum.
 */
#ifndef VCAP_TEARING_H
#define VCAP_TEARING_H

#include <SDL2/SDL.h>

typedef struct Tearing Tearing;

/* Devolve NULL se o caminho nao existe nesta sessao (X11, compositor
 * sem o protocolo, build sem wayland-client). Nunca e um erro fatal. */
Tearing *tearing_create(SDL_Window *win);
void     tearing_destroy(Tearing *t);

/* async != 0 pede apresentacao imediata. O estado e duplo-bufferizado
 * no protocolo: vale a partir do proximo quadro apresentado.         */
int  tearing_set(Tearing *t, int async);

/* 1 se o compositor aceita o pedido (protocolo presente).            */
int  tearing_available(const Tearing *t);

/* Texto curto para o HUD / mensagens: "ON", "OFF" ou o motivo de nao
 * estar disponivel. Aceita t == NULL.                                */
const char *tearing_status(const Tearing *t);

#endif /* VCAP_TEARING_H */
