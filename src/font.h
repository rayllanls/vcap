/* font.h - fonte bitmap 3x5 embutida (HUD sem dependencia de SDL_ttf) */
#ifndef VCAP_FONT_H
#define VCAP_FONT_H

#include <stdint.h>
#include "render.h"

#define FONT_CW 3
#define FONT_CH 5
#define FONT_ADV 4      /* largura + 1 de espacamento */

int  font_text_width(const char *s, int scale);
int  font_line_height(int scale);
/* rgba = 0xRRGGBBAA */
void font_draw(Renderer *r, int x, int y, int scale,
               uint32_t rgba, const char *s);

#endif /* VCAP_FONT_H */
