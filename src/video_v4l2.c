/* video_v4l2.c - captura V4L2 mmap, fila curta, zero-copy ate a GPU.
 *
 * Decisoes de latencia:
 *  - REQBUFS com poucos buffers (default 3): a fila do driver nao pode
 *    virar um reservatorio de frames velhos.
 *  - video_get() faz DQBUF em loop ate EAGAIN e usa somente o frame
 *    mais recente, devolvendo os antigos na hora (drain_latest).
 *  - Formatos nativos (YUYV/UYVY/NV12) vao direto para a textura; a
 *    conversao YUV->RGB acontece no shader da GPU, nao na CPU.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/videodev2.h>

#ifdef HAVE_TURBOJPEG
#include <turbojpeg.h>
#endif

#include "video.h"

#define MAX_BUFS 8

typedef struct {
    void *start;
    size_t length;
} VBuf;

struct Video {
    int fd;
    VBuf buf[MAX_BUFS];
    int nbufs;
    int w, h;
    uint32_t fourcc;
    VideoPix pix;
    double fps;
    int drain_latest;
    char card[72];
    char path[64];
    int streaming;

#ifdef HAVE_TURBOJPEG
    tjhandle tj;
    uint8_t *jplane[3];
    int jpitch[3];
    uint8_t *jrgb;
    int jrgb_pitch;
#endif
};

const char *video_fourcc_name(uint32_t f)
{
    static char s[8];
    s[0] = (char)(f & 0xff);
    s[1] = (char)((f >> 8) & 0xff);
    s[2] = (char)((f >> 16) & 0xff);
    s[3] = (char)((f >> 24) & 0xff);
    s[4] = 0;
    return s;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do { r = ioctl(fd, req, arg); } while (r == -1 && errno == EINTR);
    return r;
}

/* ---------------- enumeracao -------------------------------------- */

static int dev_caps_ok(const struct v4l2_capability *cap)
{
    uint32_t c = (cap->capabilities & V4L2_CAP_DEVICE_CAPS)
                   ? cap->device_caps : cap->capabilities;
    return (c & V4L2_CAP_VIDEO_CAPTURE) && (c & V4L2_CAP_STREAMING);
}

static int cmp_dev(const void *a, const void *b)
{
    const VideoDevInfo *x = (const VideoDevInfo *)a;
    const VideoDevInfo *y = (const VideoDevInfo *)b;
    if (x->score != y->score) return y->score - x->score;
    return strcmp(x->path, y->path);
}

int video_enumerate(VideoDevList *list)
{
    list->n = 0;
    DIR *d = opendir("/dev");
    if (!d) return -1;

    struct dirent *e;
    while ((e = readdir(d)) && list->n < VID_MAX_DEVS) {
        if (strncmp(e->d_name, "video", 5) != 0) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/%.48s", e->d_name);

        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        struct v4l2_capability cap;
        memset(&cap, 0, sizeof(cap));
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && dev_caps_ok(&cap)) {
            VideoDevInfo *di = &list->dev[list->n++];
            memset(di, 0, sizeof(*di));
            snprintf(di->path, sizeof(di->path), "%.56s", path);
            snprintf(di->card, sizeof(di->card), "%s", (const char *)cap.card);
            snprintf(di->driver, sizeof(di->driver), "%s", (const char *)cap.driver);
            snprintf(di->bus, sizeof(di->bus), "%s", (const char *)cap.bus_info);
            /* placas reais (USB/PCI) antes de loopbacks virtuais */
            di->score = 10;
            if (strstr(di->bus, "usb") || strstr(di->bus, "PCI")) di->score += 10;
            if (strstr(di->driver, "loopback")) di->score -= 15;
            if (strstr(di->card, "Virtual")) di->score -= 5;
        }
        close(fd);
    }
    closedir(d);
    qsort(list->dev, list->n, sizeof(list->dev[0]), cmp_dev);
    return list->n;
}

void video_print_formats(const char *path)
{
    int fd = open(path, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("  (nao foi possivel abrir %s)\n", path); return; }

    struct v4l2_fmtdesc fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (fmt.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fmt) == 0; fmt.index++) {
        printf("    %s", video_fourcc_name(fmt.pixelformat));
        struct v4l2_frmsizeenum fs;
        memset(&fs, 0, sizeof(fs));
        fs.pixel_format = fmt.pixelformat;
        int shown = 0;
        for (fs.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0; fs.index++) {
            if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) continue;
            double best = 0;
            struct v4l2_frmivalenum fi;
            memset(&fi, 0, sizeof(fi));
            fi.pixel_format = fmt.pixelformat;
            fi.width = fs.discrete.width;
            fi.height = fs.discrete.height;
            for (fi.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) == 0; fi.index++) {
                if (fi.type != V4L2_FRMIVAL_TYPE_DISCRETE) continue;
                double f = (double)fi.discrete.denominator / (double)fi.discrete.numerator;
                if (f > best) best = f;
            }
            printf("%s %ux%u@%.0f", shown++ ? "," : ":",
                   fs.discrete.width, fs.discrete.height, best);
            if (shown >= 8) { printf(" ..."); break; }
        }
        printf("\n");
    }
    close(fd);
}

/* ---------------- escolha de formato ------------------------------ */

static VideoPix pix_of(uint32_t fourcc)
{
    switch (fourcc) {
    case V4L2_PIX_FMT_YUYV: return VPIX_YUY2;
    case V4L2_PIX_FMT_UYVY: return VPIX_UYVY;
    case V4L2_PIX_FMT_NV12: return VPIX_NV12;
    case V4L2_PIX_FMT_YUV420: return VPIX_IYUV;
#ifdef HAVE_TURBOJPEG
    case V4L2_PIX_FMT_MJPEG:
    case V4L2_PIX_FMT_JPEG: return VPIX_IYUV;   /* decodificado        */
#endif
    default: return VPIX_NONE;
    }
}

static int fmt_supported(int fd, uint32_t fourcc)
{
    struct v4l2_fmtdesc fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (fmt.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &fmt) == 0; fmt.index++)
        if (fmt.pixelformat == fourcc) return 1;
    return 0;
}

/* melhor (w,h,fps) para um pixelformat: maior area com fps mais alto */
static void best_size(int fd, uint32_t fourcc, int want_w, int want_h,
                      int want_fps, int *ow, int *oh, double *ofps)
{
    int bw = 0, bh = 0;
    double bfps = 0;
    long bscore = -1;

    struct v4l2_frmsizeenum fs;
    memset(&fs, 0, sizeof(fs));
    fs.pixel_format = fourcc;
    for (fs.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) == 0; fs.index++) {
        int w, h;
        if (fs.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
            w = (int)fs.discrete.width;
            h = (int)fs.discrete.height;
        } else {
            w = want_w ? want_w : (int)fs.stepwise.max_width;
            h = want_h ? want_h : (int)fs.stepwise.max_height;
        }
        if (want_w && want_h && (w != want_w || h != want_h)) continue;

        double fps = 0;
        struct v4l2_frmivalenum fi;
        memset(&fi, 0, sizeof(fi));
        fi.pixel_format = fourcc;
        fi.width = (uint32_t)w;
        fi.height = (uint32_t)h;
        for (fi.index = 0; xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) == 0; fi.index++) {
            if (fi.type != V4L2_FRMIVAL_TYPE_DISCRETE) continue;
            double f = (double)fi.discrete.denominator / (double)fi.discrete.numerator;
            if (want_fps) {
                if ((int)(f + 0.5) == want_fps) { fps = f; break; }
            } else if (f > fps) {
                fps = f;
            }
        }
        if (want_fps && (int)(fps + 0.5) != want_fps) continue;

        /* prioriza fps (gameplay) e depois area                       */
        long score = (long)(fps * 1000.0) * 100 + (long)((w * (long)h) / 10000);
        if (score > bscore) { bscore = score; bw = w; bh = h; bfps = fps; }
        if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) break;
    }

    *ow = bw ? bw : (want_w ? want_w : 1920);
    *oh = bh ? bh : (want_h ? want_h : 1080);
    *ofps = bfps ? bfps : (want_fps ? want_fps : 60);
}

/* ---------------- abrir / fechar ---------------------------------- */

static void unmap_all(Video *v)
{
    for (int i = 0; i < v->nbufs; i++) {
        if (v->buf[i].start && v->buf[i].start != MAP_FAILED)
            munmap(v->buf[i].start, v->buf[i].length);
        v->buf[i].start = NULL;
    }
    v->nbufs = 0;
}

Video *video_open(const VideoConfig *cfg, char *err, size_t errlen)
{
#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); goto fail; } while (0)

    Video *v = (Video *)calloc(1, sizeof(Video));
    if (!v) { snprintf(err, errlen, "sem memoria"); return NULL; }
    v->fd = -1;
    v->drain_latest = cfg->drain_latest;
    snprintf(v->path, sizeof(v->path), "%s", cfg->path);

    v->fd = open(cfg->path, O_RDWR | O_NONBLOCK);
    if (v->fd < 0) FAIL("open %s: %s", cfg->path, strerror(errno));

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(v->fd, VIDIOC_QUERYCAP, &cap) < 0)
        FAIL("%s nao e um dispositivo V4L2", cfg->path);
    if (!dev_caps_ok(&cap))
        FAIL("%s nao suporta captura com streaming", cfg->path);
    snprintf(v->card, sizeof(v->card), "%s", (const char *)cap.card);

    /* ordem de preferencia: sem conversao na CPU primeiro            */
    static const uint32_t pref[] = {
        V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_UYVY, V4L2_PIX_FMT_NV12,
        V4L2_PIX_FMT_YUV420,
#ifdef HAVE_TURBOJPEG
        V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_JPEG,
#endif
    };

    uint32_t chosen = 0;
    if (cfg->fourcc) {
        if (!fmt_supported(v->fd, cfg->fourcc))
            FAIL("formato %s nao suportado por %s",
                 video_fourcc_name(cfg->fourcc), cfg->path);
        if (pix_of(cfg->fourcc) == VPIX_NONE)
            FAIL("formato %s nao e suportado por este programa",
                 video_fourcc_name(cfg->fourcc));
        chosen = cfg->fourcc;
    } else {
        for (size_t i = 0; i < sizeof(pref) / sizeof(pref[0]); i++) {
            if (fmt_supported(v->fd, pref[i])) { chosen = pref[i]; break; }
        }
        if (!chosen) FAIL("nenhum formato conhecido em %s", cfg->path);
    }

    int w, h;
    double fps;
    best_size(v->fd, chosen, cfg->width, cfg->height, cfg->fps, &w, &h, &fps);

    struct v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = (uint32_t)w;
    fmt.fmt.pix.height = (uint32_t)h;
    fmt.fmt.pix.pixelformat = chosen;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (xioctl(v->fd, VIDIOC_S_FMT, &fmt) < 0)
        FAIL("S_FMT %dx%d %s: %s", w, h, video_fourcc_name(chosen), strerror(errno));

    v->w = (int)fmt.fmt.pix.width;
    v->h = (int)fmt.fmt.pix.height;
    v->fourcc = fmt.fmt.pix.pixelformat;
    v->pix = pix_of(v->fourcc);
    if (v->pix == VPIX_NONE)
        FAIL("driver entregou %s, que este programa nao exibe",
             video_fourcc_name(v->fourcc));

    /* framerate */
    struct v4l2_streamparm parm;
    memset(&parm, 0, sizeof(parm));
    parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(v->fd, VIDIOC_G_PARM, &parm) == 0 &&
        (parm.parm.capture.capability & V4L2_CAP_TIMEPERFRAME)) {
        parm.parm.capture.timeperframe.numerator = 1;
        parm.parm.capture.timeperframe.denominator = (uint32_t)(fps + 0.5);
        xioctl(v->fd, VIDIOC_S_PARM, &parm);
        if (parm.parm.capture.timeperframe.numerator)
            fps = (double)parm.parm.capture.timeperframe.denominator /
                  (double)parm.parm.capture.timeperframe.numerator;
    }
    v->fps = fps;

    /* buffers: poucos, de proposito */
    int want = cfg->nbufs ? cfg->nbufs : 3;
    if (want < 2) want = 2;
    if (want > MAX_BUFS) want = MAX_BUFS;

    struct v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = (uint32_t)want;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (xioctl(v->fd, VIDIOC_REQBUFS, &req) < 0)
        FAIL("REQBUFS: %s", strerror(errno));
    if (req.count < 2) FAIL("buffers insuficientes (%u)", req.count);
    v->nbufs = (int)req.count;

    for (int i = 0; i < v->nbufs; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = (uint32_t)i;
        if (xioctl(v->fd, VIDIOC_QUERYBUF, &b) < 0) FAIL("QUERYBUF: %s", strerror(errno));
        v->buf[i].length = b.length;
        v->buf[i].start = mmap(NULL, b.length, PROT_READ | PROT_WRITE,
                               MAP_SHARED, v->fd, b.m.offset);
        if (v->buf[i].start == MAP_FAILED) FAIL("mmap: %s", strerror(errno));
    }

#ifdef HAVE_TURBOJPEG
    if (v->fourcc == V4L2_PIX_FMT_MJPEG || v->fourcc == V4L2_PIX_FMT_JPEG) {
        v->tj = tjInitDecompress();
        if (!v->tj) FAIL("turbojpeg: %s", tjGetErrorStr());
        v->jpitch[0] = v->w;
        v->jpitch[1] = v->jpitch[2] = (v->w + 1) / 2;
        v->jplane[0] = (uint8_t *)malloc((size_t)v->w * v->h);
        v->jplane[1] = (uint8_t *)malloc((size_t)v->jpitch[1] * ((v->h + 1) / 2));
        v->jplane[2] = (uint8_t *)malloc((size_t)v->jpitch[2] * ((v->h + 1) / 2));
        v->jrgb_pitch = v->w * 3;
        v->jrgb = (uint8_t *)malloc((size_t)v->jrgb_pitch * v->h);
        if (!v->jplane[0] || !v->jplane[1] || !v->jplane[2] || !v->jrgb)
            FAIL("sem memoria para decodificar MJPEG");
    }
#endif

    for (int i = 0; i < v->nbufs; i++) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = (uint32_t)i;
        if (xioctl(v->fd, VIDIOC_QBUF, &b) < 0) FAIL("QBUF: %s", strerror(errno));
    }

    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(v->fd, VIDIOC_STREAMON, &type) < 0)
        FAIL("STREAMON: %s (ha sinal na entrada?)", strerror(errno));
    v->streaming = 1;

    return v;

fail:
    if (v) {
        unmap_all(v);
        if (v->fd >= 0) close(v->fd);
#ifdef HAVE_TURBOJPEG
        if (v->tj) tjDestroy(v->tj);
        free(v->jplane[0]); free(v->jplane[1]); free(v->jplane[2]); free(v->jrgb);
#endif
        free(v);
    }
    return NULL;
#undef FAIL
}

void video_close(Video *v)
{
    if (!v) return;
    if (v->streaming) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        xioctl(v->fd, VIDIOC_STREAMOFF, &type);
    }
    unmap_all(v);
#ifdef HAVE_TURBOJPEG
    if (v->tj) tjDestroy(v->tj);
    free(v->jplane[0]); free(v->jplane[1]); free(v->jplane[2]); free(v->jrgb);
#endif
    if (v->fd >= 0) close(v->fd);
    free(v);
}

int video_fd(const Video *v) { return v ? v->fd : -1; }
int video_width(const Video *v) { return v ? v->w : 0; }
int video_height(const Video *v) { return v ? v->h : 0; }
double video_fps_nominal(const Video *v) { return v ? v->fps : 0; }
VideoPix video_pix(const Video *v) { return v ? v->pix : VPIX_NONE; }
const char *video_card(const Video *v) { return v ? v->card : "-"; }
const char *video_path(const Video *v) { return v ? v->path : "-"; }

void video_describe(const Video *v, char *out, size_t n)
{
    if (!v) { snprintf(out, n, "-"); return; }
    snprintf(out, n, "%s %dx%d@%.0f", video_fourcc_name(v->fourcc),
             v->w, v->h, v->fps);
}

int video_wait(Video *v, int timeout_ms)
{
    struct pollfd p;
    p.fd = v->fd;
    p.events = POLLIN;
    p.revents = 0;
    int r = poll(&p, 1, timeout_ms);
    if (r < 0) return (errno == EINTR) ? 0 : -1;
    if (r == 0) return 0;
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;
    return 1;
}

static void requeue(Video *v, uint32_t index)
{
    struct v4l2_buffer b;
    memset(&b, 0, sizeof(b));
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    xioctl(v->fd, VIDIOC_QBUF, &b);
}

int video_get(Video *v, VideoFrame *f)
{
    struct v4l2_buffer cur;
    int have = 0, skipped = 0;

    for (;;) {
        struct v4l2_buffer b;
        memset(&b, 0, sizeof(b));
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(v->fd, VIDIOC_DQBUF, &b) < 0) {
            if (errno == EAGAIN) break;
            if (errno == ENODEV) return -1;
            return have ? 1 : -1;
        }
        if (have) { requeue(v, cur.index); skipped++; }
        cur = b;
        have = 1;
        if (!v->drain_latest) break;
    }
    if (!have) return 0;

    memset(f, 0, sizeof(*f));
    f->index = (int)cur.index;
    f->w = v->w;
    f->h = v->h;
    f->pix = v->pix;
    f->skipped = skipped;
    f->ts_us = (uint64_t)cur.timestamp.tv_sec * 1000000ull +
               (uint64_t)cur.timestamp.tv_usec;

    uint8_t *data = (uint8_t *)v->buf[cur.index].start;

    switch (v->fourcc) {
    case V4L2_PIX_FMT_YUYV:
    case V4L2_PIX_FMT_UYVY:
        f->plane[0] = data;
        f->pitch[0] = v->w * 2;
        break;
    case V4L2_PIX_FMT_NV12:
        f->plane[0] = data;
        f->pitch[0] = v->w;
        f->plane[1] = data + (size_t)v->w * v->h;
        f->pitch[1] = v->w;
        break;
    case V4L2_PIX_FMT_YUV420:
        f->plane[0] = data;
        f->pitch[0] = v->w;
        f->plane[1] = data + (size_t)v->w * v->h;
        f->pitch[1] = v->w / 2;
        f->plane[2] = f->plane[1] + (size_t)(v->w / 2) * (v->h / 2);
        f->pitch[2] = v->w / 2;
        break;
#ifdef HAVE_TURBOJPEG
    case V4L2_PIX_FMT_MJPEG:
    case V4L2_PIX_FMT_JPEG: {
        int jw = 0, jh = 0, jsub = 0, jcs = 0;
        if (tjDecompressHeader3(v->tj, data, cur.bytesused, &jw, &jh, &jsub, &jcs) == 0 &&
            jw == v->w && jh == v->h && jsub == TJSAMP_420) {
            uint8_t *planes[3] = { v->jplane[0], v->jplane[1], v->jplane[2] };
            if (tjDecompressToYUVPlanes(v->tj, data, cur.bytesused, planes,
                                        jw, v->jpitch, jh, TJFLAG_FASTDCT) == 0) {
                f->pix = VPIX_IYUV;
                f->plane[0] = v->jplane[0]; f->pitch[0] = v->jpitch[0];
                f->plane[1] = v->jplane[1]; f->pitch[1] = v->jpitch[1];
                f->plane[2] = v->jplane[2]; f->pitch[2] = v->jpitch[2];
                break;
            }
        }
        /* subsampling diferente de 4:2:0 -> caminho RGB (mais caro)   */
        if (tjDecompress2(v->tj, data, cur.bytesused, v->jrgb, v->w,
                          v->jrgb_pitch, v->h, TJPF_RGB, TJFLAG_FASTDCT) == 0) {
            f->pix = VPIX_RGB24;
            f->plane[0] = v->jrgb;
            f->pitch[0] = v->jrgb_pitch;
        } else {
            requeue(v, cur.index);
            return 0;    /* frame corrompido: ignora                   */
        }
        break;
    }
#endif
    default:
        requeue(v, cur.index);
        return -1;
    }

    return 1;
}

void video_release(Video *v, VideoFrame *f)
{
    if (!v || !f || f->index < 0) return;
    requeue(v, (uint32_t)f->index);
    f->index = -1;
}
