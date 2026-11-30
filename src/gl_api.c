#include <SDL2/SDL.h>
#include <stdio.h>
#include "gl_api.h"

#define X(ret, name, args) PFN_##name p_##name = NULL;
VCAP_GL_FUNCS(X)
#undef X

int gl_api_load(char *missing, size_t n)
{
    int bad = 0;
    if (missing && n) missing[0] = 0;

#define X(ret, nm, args)                                                   \
    do {                                                                   \
        p_##nm = (PFN_##nm)SDL_GL_GetProcAddress(#nm);                     \
        if (!p_##nm) {                                                     \
            bad++;                                                         \
            if (missing && n) {                                            \
                size_t l = strlen(missing);                                \
                if (l + strlen(#nm) + 2 < n)                               \
                    snprintf(missing + l, n - l, "%s%s", l ? " " : "", #nm); \
            }                                                              \
        }                                                                  \
    } while (0);
    VCAP_GL_FUNCS(X)
#undef X

    return bad ? -1 : 0;
}
