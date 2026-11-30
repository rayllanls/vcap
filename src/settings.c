#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "settings.h"

static char g_path[512];

const char *settings_path(void)
{
    if (g_path[0]) return g_path;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) snprintf(g_path, sizeof(g_path), "%s/vcap", xdg);
    else if (home && *home) snprintf(g_path, sizeof(g_path), "%s/.config/vcap", home);
    else snprintf(g_path, sizeof(g_path), "/tmp/vcap");
    mkdir(g_path, 0755);
    size_t l = strlen(g_path);
    snprintf(g_path + l, sizeof(g_path) - l, "/config");
    return g_path;
}

void settings_defaults(Settings *s)
{
    memset(s, 0, sizeof(*s));
    s->nbufs = 3;
    snprintf(s->backend, sizeof(s->backend), "auto");
    s->quantum = 256;
    s->audio_ms = 14.0;
    s->gain = 1.0f;
    snprintf(s->render, sizeof(s->render), "auto");
    snprintf(s->filter, sizeof(s->filter), "bilinear");
    snprintf(s->target, sizeof(s->target), "surface");
    s->sharpness = 0.25f;
    s->vsync = 0;          /* latencia minima por padrao              */
    s->tearing = 0;        /* o usuario liga quando quiser            */
    s->overlay = 0;
    s->win_w = 1280;
    s->win_h = 720;
    s->yuv = 0;
    s->drain = 1;
    s->realtime = 1;
}

static void setkv(Settings *s, const char *k, const char *v)
{
    if (!strcmp(k, "video")) snprintf(s->video, sizeof(s->video), "%s", v);
    else if (!strcmp(k, "width")) s->width = atoi(v);
    else if (!strcmp(k, "height")) s->height = atoi(v);
    else if (!strcmp(k, "fps")) s->fps = atoi(v);
    else if (!strcmp(k, "fourcc")) snprintf(s->fourcc, sizeof(s->fourcc), "%s", v);
    else if (!strcmp(k, "nbufs")) s->nbufs = atoi(v);
    else if (!strcmp(k, "backend")) snprintf(s->backend, sizeof(s->backend), "%s", v);
    else if (!strcmp(k, "audio_in")) snprintf(s->audio_in, sizeof(s->audio_in), "%s", v);
    else if (!strcmp(k, "audio_out")) snprintf(s->audio_out, sizeof(s->audio_out), "%s", v);
    else if (!strcmp(k, "quantum")) s->quantum = atoi(v);
    else if (!strcmp(k, "audio_ms")) s->audio_ms = atof(v);
    else if (!strcmp(k, "gain")) s->gain = (float)atof(v);
    else if (!strcmp(k, "mute")) s->mute = atoi(v);
    else if (!strcmp(k, "render")) snprintf(s->render, sizeof(s->render), "%s", v);
    else if (!strcmp(k, "filter")) snprintf(s->filter, sizeof(s->filter), "%s", v);
    else if (!strcmp(k, "target")) snprintf(s->target, sizeof(s->target), "%s", v);
    else if (!strcmp(k, "sharpness")) s->sharpness = (float)atof(v);
    else if (!strcmp(k, "vsync")) s->vsync = atoi(v);
    else if (!strcmp(k, "tearing")) s->tearing = atoi(v);
    else if (!strcmp(k, "fullscreen")) s->fullscreen = atoi(v);
    else if (!strcmp(k, "stretch")) s->stretch = atoi(v);
    else if (!strcmp(k, "overlay")) s->overlay = atoi(v);
    else if (!strcmp(k, "win_w")) s->win_w = atoi(v);
    else if (!strcmp(k, "win_h")) s->win_h = atoi(v);
    else if (!strcmp(k, "yuv")) s->yuv = atoi(v);
    else if (!strcmp(k, "drain")) s->drain = atoi(v);
    else if (!strcmp(k, "realtime")) s->realtime = atoi(v);
}

void settings_load(Settings *s)
{
    FILE *f = fopen(settings_path(), "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (line[0] == '#' || !line[0]) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        setkv(s, line, eq + 1);
    }
    fclose(f);
}

void settings_save(const Settings *s)
{
    FILE *f = fopen(settings_path(), "w");
    if (!f) return;
    fprintf(f, "# vcap - gerado automaticamente\n");
    fprintf(f, "video=%s\n", s->video);
    fprintf(f, "width=%d\nheight=%d\nfps=%d\n", s->width, s->height, s->fps);
    fprintf(f, "fourcc=%s\n", s->fourcc);
    fprintf(f, "nbufs=%d\n", s->nbufs);
    fprintf(f, "backend=%s\n", s->backend);
    fprintf(f, "audio_in=%s\n", s->audio_in);
    fprintf(f, "audio_out=%s\n", s->audio_out);
    fprintf(f, "quantum=%d\naudio_ms=%.1f\ngain=%.3f\nmute=%d\n",
            s->quantum, s->audio_ms, s->gain, s->mute);
    fprintf(f, "render=%s\nfilter=%s\ntarget=%s\nsharpness=%.2f\n",
            s->render, s->filter, s->target, s->sharpness);
    fprintf(f, "vsync=%d\ntearing=%d\nfullscreen=%d\nstretch=%d\noverlay=%d\n",
            s->vsync, s->tearing, s->fullscreen, s->stretch, s->overlay);
    fprintf(f, "win_w=%d\nwin_h=%d\n", s->win_w, s->win_h);
    fprintf(f, "yuv=%d\ndrain=%d\nrealtime=%d\n", s->yuv, s->drain, s->realtime);
    fclose(f);
}
