/* settings.h - estado persistido entre execucoes (~/.config/vcap/config) */
#ifndef SETTINGS_H
#define SETTINGS_H

#include "audio.h"

typedef struct {
    char video[64];        /* /dev/videoN                             */
    int  width, height, fps;
    char fourcc[8];        /* "" = auto                               */
    int  nbufs;

    char backend[16];      /* auto | pipewire | alsa | none           */
    char audio_in[AUD_NAMELEN];
    char audio_out[AUD_NAMELEN];
    int  quantum;          /* frames por periodo de audio             */
    double audio_ms;       /* latencia-alvo do ring de audio          */
    float gain;
    int  mute;

    char render[8];        /* auto | gl | sdl                         */
    char filter[16];       /* bilinear | nearest | catmull-rom | fsr1  */
    char target[12];       /* surface | 1440p | 2160p                  */
    float sharpness;       /* RCAS: 0 = maximo, 2 = suave              */

    int  vsync;
    int  tearing;          /* apresentar sem esperar o vblank         */
    int  fullscreen;
    int  stretch;
    int  overlay;
    int  win_w, win_h;
    int  yuv;              /* 0=auto 601=BT601 709=BT709 1=JPEG/full  */
    int  drain;            /* pular para o frame mais novo            */
    int  realtime;
} Settings;

void settings_defaults(Settings *s);
void settings_load(Settings *s);
void settings_save(const Settings *s);
const char *settings_path(void);

#endif
