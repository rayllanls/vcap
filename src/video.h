/* video.h - captura V4L2 com fila curta (latencia minima) */
#ifndef VIDEO_H
#define VIDEO_H

#include <stdint.h>
#include <stddef.h>

#define VID_MAX_DEVS 24

typedef enum {
    VPIX_NONE = 0,
    VPIX_YUY2,     /* YUYV 4:2:2 empacotado   -> textura YUY2  */
    VPIX_UYVY,
    VPIX_NV12,
    VPIX_IYUV,     /* Y + U + V planar 4:2:0                   */
    VPIX_RGB24
} VideoPix;

typedef struct {
    char path[64];
    char card[72];
    char driver[24];
    char bus[48];
    int  score;        /* heuristica: placa de captura real > loopback */
} VideoDevInfo;

typedef struct {
    VideoDevInfo dev[VID_MAX_DEVS];
    int n;
} VideoDevList;

typedef struct {
    char path[64];
    int width, height;     /* 0 = escolher automaticamente             */
    int fps;               /* 0 = maior disponivel                     */
    uint32_t fourcc;       /* 0 = preferencia automatica               */
    int nbufs;             /* buffers V4L2 (2..8). 3 e um bom default  */
    int drain_latest;      /* 1 = sempre pular para o frame mais novo  */
} VideoConfig;

typedef struct {
    const uint8_t *plane[3];
    int pitch[3];
    VideoPix pix;
    int w, h;
    uint64_t ts_us;        /* timestamp monotonico do driver           */
    int skipped;           /* frames descartados neste ciclo           */
    int index;             /* uso interno                              */
} VideoFrame;

typedef struct Video Video;

int   video_enumerate(VideoDevList *list);
void  video_print_formats(const char *path);

Video *video_open(const VideoConfig *cfg, char *err, size_t errlen);
void   video_close(Video *v);
int    video_fd(const Video *v);
int    video_wait(Video *v, int timeout_ms);          /* 1=pronto 0=timeout -1=erro */
int    video_get(Video *v, VideoFrame *f);            /* 1=ok 0=nada -1=erro */
void   video_release(Video *v, VideoFrame *f);

const char *video_fourcc_name(uint32_t fourcc);
void  video_describe(const Video *v, char *out, size_t n);
int   video_width(const Video *v);
int   video_height(const Video *v);
double video_fps_nominal(const Video *v);
VideoPix video_pix(const Video *v);
const char *video_card(const Video *v);
const char *video_path(const Video *v);

#endif
