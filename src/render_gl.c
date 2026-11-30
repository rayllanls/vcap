/* render_gl.c - backend OpenGL: upload por PBO, conversao de cor
 * propria e filtros de upscale (bilinear / nearest / Catmull-Rom /
 * FSR 1 EASU+RCAS), com medicao de tempo de GPU.
 *
 * Orientacao: todas as texturas e FBOs guardam a linha 0 = topo da
 * imagem. So o passe que escreve no framebuffer da janela inverte Y
 * (uFlipY), porque a origem do GL e embaixo.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <SDL2/SDL.h>

#include "render_internal.h"
#include "gl_api.h"

#ifdef HAVE_FFX
#include "ffx_embed.h"      /* FFX_A_GLSL e FFX_FSR1_GLSL (gerados) */
#endif

#define NPBO 3
#define NQRY 3

/* ------------------------------------------------------------------ */
/* shaders                                                             */
/* ------------------------------------------------------------------ */

static const char *VS_FULL =
"out vec2 vUV;\n"
"uniform float uFlipY;\n"
"void main(){\n"
"  vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));\n"
"  vUV = vec2(p.x, uFlipY > 0.5 ? 1.0 - p.y : p.y);\n"
"  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
"}\n";

static const char *FS_CONVERT =
"in vec2 vUV;\n"
"out vec4 oCol;\n"
"uniform sampler2D uT0;\n"
"uniform sampler2D uT1;\n"
"uniform sampler2D uT2;\n"
"uniform int  uMode;\n"      /* 0 YUY2 1 UYVY 2 NV12 3 IYUV 4 RGB */
"uniform int  uSrcW;\n"
"uniform mat3 uM;\n"
"uniform vec3 uOff;\n"
"uniform vec3 uScale;\n"
"void main(){\n"
"  ivec2 p = ivec2(gl_FragCoord.xy);\n"
"  vec3 yuv;\n"
"  if (uMode == 0 || uMode == 1) {\n"
"    int g0 = p.x >> 1;\n"
"    int g1 = min(g0 + 1, (uSrcW >> 1) - 1);\n"
"    vec4 t0 = texelFetch(uT0, ivec2(g0, p.y), 0);\n"
"    vec4 t1 = texelFetch(uT0, ivec2(g1, p.y), 0);\n"
"    float w = ((p.x & 1) == 1) ? 0.5 : 0.0;\n"
"    if (uMode == 0) {\n"
"      yuv.x  = ((p.x & 1) == 0) ? t0.r : t0.b;\n"
"      yuv.yz = mix(t0.ga, t1.ga, w);\n"
"    } else {\n"
"      yuv.x  = ((p.x & 1) == 0) ? t0.g : t0.a;\n"
"      yuv.yz = mix(t0.rb, t1.rb, w);\n"
"    }\n"
"  } else if (uMode == 2) {\n"
"    yuv.x  = texelFetch(uT0, p, 0).r;\n"
"    yuv.yz = texture(uT1, vUV).rg;\n"
"  } else if (uMode == 3) {\n"
"    yuv.x = texelFetch(uT0, p, 0).r;\n"
"    yuv.y = texture(uT1, vUV).r;\n"
"    yuv.z = texture(uT2, vUV).r;\n"
"  } else {\n"
"    oCol = vec4(texelFetch(uT0, p, 0).rgb, 1.0);\n"
"    return;\n"
"  }\n"
"  vec3 c = uM * ((yuv - uOff) * uScale);\n"
/* clamp obrigatorio: YUV limited-range gera RGB levemente negativo,
 * e o RCAS do FSR devolve NaN com entrada negativa.                  */
"  oCol = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
"}\n";

static const char *FS_SCALE =
"in vec2 vUV;\n"
"out vec4 oCol;\n"
"uniform sampler2D uT;\n"
"uniform int  uMode;\n"        /* 0 linear 1 nearest 2 catmull 3 box */
"uniform vec2 uSrcSize;\n"
"uniform vec2 uBoxTap;\n"
"vec4 catmull(vec2 uv, vec2 texSize){\n"
"  vec2 samplePos = uv * texSize;\n"
"  vec2 texPos1 = floor(samplePos - 0.5) + 0.5;\n"
"  vec2 f = samplePos - texPos1;\n"
"  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));\n"
"  vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
"  vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));\n"
"  vec2 w3 = f * f * (-0.5 + 0.5 * f);\n"
"  vec2 w12 = w1 + w2;\n"
"  vec2 off12 = w2 / w12;\n"
"  vec2 tp0 = (texPos1 - 1.0) / texSize;\n"
"  vec2 tp3 = (texPos1 + 2.0) / texSize;\n"
"  vec2 tp12 = (texPos1 + off12) / texSize;\n"
"  vec4 r = vec4(0.0);\n"
"  r += texture(uT, vec2(tp0.x,  tp0.y))  * w0.x  * w0.y;\n"
"  r += texture(uT, vec2(tp12.x, tp0.y))  * w12.x * w0.y;\n"
"  r += texture(uT, vec2(tp3.x,  tp0.y))  * w3.x  * w0.y;\n"
"  r += texture(uT, vec2(tp0.x,  tp12.y)) * w0.x  * w12.y;\n"
"  r += texture(uT, vec2(tp12.x, tp12.y)) * w12.x * w12.y;\n"
"  r += texture(uT, vec2(tp3.x,  tp12.y)) * w3.x  * w12.y;\n"
"  r += texture(uT, vec2(tp0.x,  tp3.y))  * w0.x  * w3.y;\n"
"  r += texture(uT, vec2(tp12.x, tp3.y))  * w12.x * w3.y;\n"
"  r += texture(uT, vec2(tp3.x,  tp3.y))  * w3.x  * w3.y;\n"
"  return r;\n"
"}\n"
"void main(){\n"
"  if (uMode == 2) {\n"
"    oCol = catmull(vUV, uSrcSize);\n"
"  } else if (uMode == 3) {\n"
"    vec4 s = texture(uT, vUV + vec2(-uBoxTap.x, -uBoxTap.y))\n"
"           + texture(uT, vUV + vec2( uBoxTap.x, -uBoxTap.y))\n"
"           + texture(uT, vUV + vec2(-uBoxTap.x,  uBoxTap.y))\n"
"           + texture(uT, vUV + vec2( uBoxTap.x,  uBoxTap.y));\n"
"    oCol = s * 0.25;\n"
"  } else {\n"
"    oCol = texture(uT, vUV);\n"
"  }\n"
"  oCol = vec4(clamp(oCol.rgb, 0.0, 1.0), 1.0);\n"
"}\n";

static const char *VS_RECT =
"layout(location = 0) in vec2 aPos;\n"
"void main(){ gl_Position = vec4(aPos, 0.0, 1.0); }\n";

static const char *FS_RECT =
"out vec4 oCol;\n"
"uniform vec4 uColor;\n"
"void main(){ oCol = uColor; }\n";

#ifdef HAVE_FFX
static const char *FSR_PREAMBLE =
"#define A_GPU 1\n#define A_GLSL 1\n";

static const char *EASU_MID =
"uniform sampler2D uT;\n"
"AF4 FsrEasuRF(AF2 p){ return AF4(textureGather(uT, p, 0)); }\n"
"AF4 FsrEasuGF(AF2 p){ return AF4(textureGather(uT, p, 1)); }\n"
"AF4 FsrEasuBF(AF2 p){ return AF4(textureGather(uT, p, 2)); }\n"
"#define FSR_EASU_F 1\n";

static const char *EASU_TAIL =
"out vec4 oCol;\n"
"uniform uvec4 con0;\nuniform uvec4 con1;\nuniform uvec4 con2;\nuniform uvec4 con3;\n"
"uniform ivec2 uOrigin;\nuniform int uOutH;\nuniform float uFlipY;\n"
"void main(){\n"
"  ivec2 ip = ivec2(gl_FragCoord.xy) - uOrigin;\n"
"  if (uFlipY > 0.5) ip.y = uOutH - 1 - ip.y;\n"
"  AF3 c;\n"
"  FsrEasuF(c, AU2(ip), con0, con1, con2, con3);\n"
"  oCol = vec4(c, 1.0);\n"
"}\n";

static const char *RCAS_MID =
"uniform sampler2D uT;\n"
"AF4 FsrRcasLoadF(ASU2 p){ return AF4(texelFetch(uT, ivec2(p), 0)); }\n"
"void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b){}\n"
"#define FSR_RCAS_F 1\n";

static const char *RCAS_TAIL =
"out vec4 oCol;\n"
"uniform uvec4 rcon;\n"
"uniform ivec2 uOrigin;\nuniform int uOutH;\nuniform float uFlipY;\n"
"void main(){\n"
"  ivec2 ip = ivec2(gl_FragCoord.xy) - uOrigin;\n"
"  if (uFlipY > 0.5) ip.y = uOutH - 1 - ip.y;\n"
"  AF3 c;\n"
"  FsrRcasF(c.r, c.g, c.b, AU2(ip), rcon);\n"
"  oCol = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
"}\n";
#endif

/* ------------------------------------------------------------------ */

typedef struct {
    Renderer base;
    SDL_GLContext ctx;
    int glsl;                    /* 450 ou 330                        */

    GLuint vao;
    GLuint prog_conv, prog_scale, prog_rect;
    GLuint prog_easu, prog_rcas;
    int fsr_tried, fsr_ok;

    GLuint tex[3];
    int txw[3], txh[3];
    VideoPix pix;
    int planes;

    GLuint pbo[NPBO];
    int pbo_i;
    size_t pbo_sz;

    GLuint fbo_a, tx_a; int aw, ah;    /* RGB na resolucao da fonte    */
    GLuint fbo_b, tx_b; int bw, bh;    /* upscale                      */
    GLuint fbo_c, tx_c; int cw, ch;    /* pos-RCAS (quando reduz)      */

    GLuint rect_vbo;
    float *rect_buf;
    int rect_cap;

    GLuint q[NQRY];
    int q_i, q_live[NQRY], q_active;

    int out_w, out_h;
} RGl;

/* ---- utilidades -------------------------------------------------- */

static GLuint compile_one(RGl *g, GLenum type, const char **parts, int n,
                          char *log, size_t logn)
{
    char ver[32];
    snprintf(ver, sizeof(ver), "#version %d core\n", g->glsl);

    const char *src[16];
    int k = 0;
    src[k++] = ver;
    for (int i = 0; i < n && k < 15; i++) src[k++] = parts[i];

    GLuint s = glCreateShader(type);
    glShaderSource(s, k, src, NULL);
    glCompileShader(s);

    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLsizei n2 = 0;
        if (log && logn) glGetShaderInfoLog(s, (GLsizei)logn - 1, &n2, log);
        if (log && logn) log[n2 < (GLsizei)logn ? n2 : (GLsizei)logn - 1] = 0;
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint link_prog(RGl *g, const char **vs, int nvs,
                        const char **fs, int nfs, char *log, size_t logn)
{
    GLuint v = compile_one(g, GL_VERTEX_SHADER, vs, nvs, log, logn);
    if (!v) return 0;
    GLuint f = compile_one(g, GL_FRAGMENT_SHADER, fs, nfs, log, logn);
    if (!f) { glDeleteShader(v); return 0; }

    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);

    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLsizei n2 = 0;
        if (log && logn) glGetProgramInfoLog(p, (GLsizei)logn - 1, &n2, log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

static void set1i(GLuint p, const char *n, int v)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform1i(l, v);
}
static void set1f(GLuint p, const char *n, float v)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform1f(l, v);
}
static void set2f(GLuint p, const char *n, float a, float b)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform2f(l, a, b);
}
static void set2i(GLuint p, const char *n, int a, int b)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform2i(l, a, b);
}
static void set3f(GLuint p, const char *n, float a, float b, float c)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform3f(l, a, b, c);
}
static void set4f(GLuint p, const char *n, float a, float b, float c, float d)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform4f(l, a, b, c, d);
}
static void set4u(GLuint p, const char *n, const GLuint *v)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniform4uiv(l, 1, v);
}
static void setm3(GLuint p, const char *n, const float *m)
{
    GLint l = glGetUniformLocation(p, n);
    if (l >= 0) glUniformMatrix3fv(l, 1, GL_FALSE, m);
}

static int ensure_fbo(GLuint *fbo, GLuint *tex, int *cw, int *chh,
                      int w, int h)
{
    if (*fbo && *cw == w && *chh == h) return 0;
    if (*tex) { glDeleteTextures(1, tex); *tex = 0; }
    if (*fbo) { glDeleteFramebuffers(1, fbo); *fbo = 0; }

    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (st != GL_FRAMEBUFFER_COMPLETE) return -1;

    *cw = w;
    *chh = h;
    return 0;
}

/* ---- matriz YUV -------------------------------------------------- */

static void yuv_matrix(int mode, int h, float *m, float *off, float *scale)
{
    int full = (mode == 1);
    float kr, kb;
    if (mode == 601) { kr = 0.299f; kb = 0.114f; }
    else if (mode == 709) { kr = 0.2126f; kb = 0.0722f; }
    else if (full) { kr = 0.299f; kb = 0.114f; }
    else { /* auto */
        if (h >= 720) { kr = 0.2126f; kb = 0.0722f; }
        else { kr = 0.299f; kb = 0.114f; }
    }
    float kg = 1.0f - kr - kb;

    /* coluna-major (GL): m[col*3 + row] */
    float r[9] = {
        1.0f, 0.0f,                        2.0f * (1.0f - kr),
        1.0f, -2.0f * kb * (1.0f - kb) / kg, -2.0f * kr * (1.0f - kr) / kg,
        1.0f, 2.0f * (1.0f - kb),          0.0f
    };
    /* r[] esta em linha-major (R,G,B x Y,Cb,Cr) -> transpoe */
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 3; col++)
            m[col * 3 + row] = r[row * 3 + col];

    if (full) {
        off[0] = 0.0f; off[1] = 0.5f; off[2] = 0.5f;
        scale[0] = scale[1] = scale[2] = 1.0f;
    } else {
        off[0] = 16.0f / 255.0f; off[1] = 0.5f; off[2] = 0.5f;
        scale[0] = 255.0f / 219.0f;
        scale[1] = scale[2] = 255.0f / 224.0f;
    }
}

/* ---- constantes do FSR (transcritas de ffx_fsr1.h) ---------------- */

static GLuint f2u(float f)
{
    GLuint u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void fsr_easu_con(GLuint c0[4], GLuint c1[4], GLuint c2[4], GLuint c3[4],
                         float inViewX, float inViewY,
                         float inSizeX, float inSizeY,
                         float outX, float outY)
{
    c0[0] = f2u(inViewX / outX);
    c0[1] = f2u(inViewY / outY);
    c0[2] = f2u(0.5f * inViewX / outX - 0.5f);
    c0[3] = f2u(0.5f * inViewY / outY - 0.5f);
    c1[0] = f2u(1.0f / inSizeX);
    c1[1] = f2u(1.0f / inSizeY);
    c1[2] = f2u(1.0f / inSizeX);
    c1[3] = f2u(-1.0f / inSizeY);
    c2[0] = f2u(-1.0f / inSizeX);
    c2[1] = f2u(2.0f / inSizeY);
    c2[2] = f2u(1.0f / inSizeX);
    c2[3] = f2u(2.0f / inSizeY);
    c3[0] = f2u(0.0f);
    c3[1] = f2u(4.0f / inSizeY);
    c3[2] = 0;
    c3[3] = 0;
}

static void fsr_rcas_con(GLuint con[4], float sharpness)
{
    /* o caminho FP32 do RCAS le apenas con.x; con.y e o par em FP16 */
    float s = powf(2.0f, -sharpness);
    con[0] = f2u(s);
    con[1] = 0;
    con[2] = 0;
    con[3] = 0;
}

/* ---- texturas da fonte ------------------------------------------- */

static void drop_textures(RGl *g)
{
    for (int i = 0; i < 3; i++) {
        if (g->tex[i]) { glDeleteTextures(1, &g->tex[i]); g->tex[i] = 0; }
        g->txw[i] = g->txh[i] = 0;
    }
    g->planes = 0;
    g->base.img_w = g->base.img_h = 0;
}

static void mk_tex(GLuint *t, int w, int h, GLint ifmt, GLenum fmt, int linear)
{
    glGenTextures(1, t);
    glBindTexture(GL_TEXTURE_2D, *t);
    glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static int setup_textures(RGl *g, const VideoFrame *f)
{
    drop_textures(g);
    switch (f->pix) {
    case VPIX_YUY2:
    case VPIX_UYVY:
        mk_tex(&g->tex[0], (f->w + 1) / 2, f->h, GL_RGBA8, GL_RGBA, 0);
        g->txw[0] = (f->w + 1) / 2; g->txh[0] = f->h;
        g->planes = 1;
        break;
    case VPIX_NV12:
        mk_tex(&g->tex[0], f->w, f->h, GL_R8, GL_RED, 0);
        g->txw[0] = f->w; g->txh[0] = f->h;
        mk_tex(&g->tex[1], (f->w + 1) / 2, (f->h + 1) / 2, GL_RG8, GL_RG, 1);
        g->txw[1] = (f->w + 1) / 2; g->txh[1] = (f->h + 1) / 2;
        g->planes = 2;
        break;
    case VPIX_IYUV:
        mk_tex(&g->tex[0], f->w, f->h, GL_R8, GL_RED, 0);
        g->txw[0] = f->w; g->txh[0] = f->h;
        for (int i = 1; i < 3; i++) {
            mk_tex(&g->tex[i], (f->w + 1) / 2, (f->h + 1) / 2, GL_R8, GL_RED, 1);
            g->txw[i] = (f->w + 1) / 2; g->txh[i] = (f->h + 1) / 2;
        }
        g->planes = 3;
        break;
    case VPIX_RGB24:
        mk_tex(&g->tex[0], f->w, f->h, GL_RGB8, GL_RGB, 0);
        g->txw[0] = f->w; g->txh[0] = f->h;
        g->planes = 1;
        break;
    default:
        return -1;
    }
    g->pix = f->pix;
    g->base.img_w = f->w;
    g->base.img_h = f->h;
    return 0;
}

static int plane_bytes(VideoPix pix, int plane, int w, int h, int *pw, int *ph, int *bpp)
{
    switch (pix) {
    case VPIX_YUY2:
    case VPIX_UYVY:
        *pw = (w + 1) / 2; *ph = h; *bpp = 4; return 1;
    case VPIX_NV12:
        if (plane == 0) { *pw = w; *ph = h; *bpp = 1; }
        else { *pw = (w + 1) / 2; *ph = (h + 1) / 2; *bpp = 2; }
        return 1;
    case VPIX_IYUV:
        if (plane == 0) { *pw = w; *ph = h; *bpp = 1; }
        else { *pw = (w + 1) / 2; *ph = (h + 1) / 2; *bpp = 1; }
        return 1;
    case VPIX_RGB24:
        *pw = w; *ph = h; *bpp = 3; return 1;
    default:
        return 0;
    }
}

/* ---- consulta de tempo de GPU ------------------------------------ */

static void query_begin(RGl *g)
{
    if (g->q_active) return;
    glBeginQuery(GL_TIME_ELAPSED, g->q[g->q_i]);
    g->q_active = 1;
}

static void query_end(RGl *g)
{
    if (!g->q_active) return;
    glEndQuery(GL_TIME_ELAPSED);
    g->q_live[g->q_i] = 1;
    g->q_active = 0;
    g->q_i = (g->q_i + 1) % NQRY;

    /* le o resultado mais antigo, sem bloquear */
    int old = g->q_i;
    if (g->q_live[old]) {
        GLint avail = 0;
        glGetQueryObjectiv(g->q[old], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
            GLuint64 ns = 0;
            glGetQueryObjectui64v(g->q[old], GL_QUERY_RESULT, &ns);
            g->base.gpu_ms = (double)ns / 1.0e6;
            g->q_live[old] = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* operacoes                                                           */
/* ------------------------------------------------------------------ */

static void gl_destroy(Renderer *r)
{
    RGl *g = (RGl *)r;
    if (g->ctx) {
        SDL_GL_MakeCurrent(r->win, g->ctx);
        drop_textures(g);
        if (g->tx_a) glDeleteTextures(1, &g->tx_a);
        if (g->tx_b) glDeleteTextures(1, &g->tx_b);
        if (g->tx_c) glDeleteTextures(1, &g->tx_c);
        if (g->fbo_a) glDeleteFramebuffers(1, &g->fbo_a);
        if (g->fbo_b) glDeleteFramebuffers(1, &g->fbo_b);
        if (g->fbo_c) glDeleteFramebuffers(1, &g->fbo_c);
        if (g->pbo[0]) glDeleteBuffers(NPBO, g->pbo);
        if (g->rect_vbo) glDeleteBuffers(1, &g->rect_vbo);
        if (g->vao) glDeleteVertexArrays(1, &g->vao);
        if (g->prog_conv) glDeleteProgram(g->prog_conv);
        if (g->prog_scale) glDeleteProgram(g->prog_scale);
        if (g->prog_rect) glDeleteProgram(g->prog_rect);
        if (g->prog_easu) glDeleteProgram(g->prog_easu);
        if (g->prog_rcas) glDeleteProgram(g->prog_rcas);
        if (g->q[0]) glDeleteQueries(NQRY, g->q);
        SDL_GL_DeleteContext(g->ctx);
    }
    free(g->rect_buf);
    free(g);
}

static void gl_set_vsync(Renderer *r, int on)
{
    (void)r;
    SDL_GL_SetSwapInterval(on ? 1 : 0);
}

static void gl_configure(Renderer *r, const RenderCfg *cfg)
{
    r->cfg = *cfg;
}

static void gl_output_size(const Renderer *r, int *w, int *h)
{
    SDL_GL_GetDrawableSize(r->win, w, h);
}

static int gl_submit(Renderer *r, const VideoFrame *f)
{
    RGl *g = (RGl *)r;

    if (g->pix != f->pix || r->img_w != f->w || r->img_h != f->h) {
        if (setup_textures(g, f) < 0) return -1;
    }

    /* tamanho total empacotado */
    size_t off[3] = { 0, 0, 0 };
    size_t total = 0;
    for (int i = 0; i < g->planes; i++) {
        int pw, ph, bpp;
        plane_bytes(f->pix, i, f->w, f->h, &pw, &ph, &bpp);
        off[i] = total;
        total += (size_t)pw * ph * bpp;
        total = (total + 63) & ~(size_t)63;
    }

    query_begin(g);

    GLuint pbo = g->pbo[g->pbo_i];
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    if (g->pbo_sz < total) {
        for (int i = 0; i < NPBO; i++) {
            glBindBuffer(GL_PIXEL_UNPACK_BUFFER, g->pbo[i]);
            glBufferData(GL_PIXEL_UNPACK_BUFFER, (GLsizeiptr)total, NULL, GL_STREAM_DRAW);
        }
        g->pbo_sz = total;
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    }

    /* INVALIDATE_BUFFER = orfanar: o driver entrega memoria nova e a
     * CPU nunca espera a GPU terminar de ler o frame anterior.        */
    void *map = glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, (GLsizeiptr)total,
                                 GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
    if (!map) {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        return -1;
    }
    for (int i = 0; i < g->planes; i++) {
        int pw, ph, bpp;
        plane_bytes(f->pix, i, f->w, f->h, &pw, &ph, &bpp);
        const uint8_t *src = f->plane[i];
        if (!src) continue;
        size_t rowb = (size_t)pw * bpp;
        int pitch = f->pitch[i] > 0 ? f->pitch[i] : (int)rowb;
        uint8_t *dst = (uint8_t *)map + off[i];
        if ((size_t)pitch == rowb) {
            memcpy(dst, src, rowb * ph);
        } else {
            for (int y = 0; y < ph; y++)
                memcpy(dst + (size_t)y * rowb, src + (size_t)y * pitch, rowb);
        }
    }
    glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);

    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    static const GLenum FMT_RGBA = GL_RGBA, FMT_RED = GL_RED,
                        FMT_RG = GL_RG, FMT_RGB = GL_RGB;
    for (int i = 0; i < g->planes; i++) {
        int pw, ph, bpp;
        plane_bytes(f->pix, i, f->w, f->h, &pw, &ph, &bpp);
        GLenum fmt = FMT_RGBA;
        if (f->pix == VPIX_RGB24) fmt = FMT_RGB;
        else if (f->pix == VPIX_NV12) fmt = (i == 0) ? FMT_RED : FMT_RG;
        else if (f->pix == VPIX_IYUV) fmt = FMT_RED;
        glBindTexture(GL_TEXTURE_2D, g->tex[i]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, pw, ph, fmt, GL_UNSIGNED_BYTE,
                        (const void *)off[i]);
    }
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    g->pbo_i = (g->pbo_i + 1) % NPBO;

    /* passe de conversao: YUV -> RGB (linha 0 = topo)                 */
    if (ensure_fbo(&g->fbo_a, &g->tx_a, &g->aw, &g->ah, f->w, f->h) < 0) return -1;

    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_a);
    glViewport(0, 0, f->w, f->h);
    glUseProgram(g->prog_conv);
    glBindVertexArray(g->vao);

    int mode = (f->pix == VPIX_YUY2) ? 0 : (f->pix == VPIX_UYVY) ? 1 :
               (f->pix == VPIX_NV12) ? 2 : (f->pix == VPIX_IYUV) ? 3 : 4;
    float m[9], o[3], s[3];
    yuv_matrix(r->cfg.yuv, f->h, m, o, s);
    set1i(g->prog_conv, "uMode", mode);
    set1i(g->prog_conv, "uSrcW", f->w);
    set1f(g->prog_conv, "uFlipY", 0.0f);
    setm3(g->prog_conv, "uM", m);
    set3f(g->prog_conv, "uOff", o[0], o[1], o[2]);
    set3f(g->prog_conv, "uScale", s[0], s[1], s[2]);
    for (int i = 0; i < 3; i++) {
        char nm[8];
        snprintf(nm, sizeof(nm), "uT%d", i);
        set1i(g->prog_conv, nm, i);
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, g->tex[i < g->planes ? i : 0]);
    }
    glActiveTexture(GL_TEXTURE0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    return 0;
}

static void gl_begin(Renderer *r)
{
    RGl *g = (RGl *)r;
    gl_output_size(r, &g->out_w, &g->out_h);
    query_begin(g);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, g->out_w, g->out_h);
    glDisable(GL_BLEND);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

#ifdef HAVE_FFX
static int build_fsr(RGl *g)
{
    if (g->fsr_tried) return g->fsr_ok;
    g->fsr_tried = 1;
    if (g->glsl < 450) return 0;

    char log[1024];
    const char *vs[] = { VS_FULL };

    const char *easu[] = { FSR_PREAMBLE, FFX_A_GLSL, EASU_MID, FFX_FSR1_GLSL, EASU_TAIL };
    g->prog_easu = link_prog(g, vs, 1, easu, 5, log, sizeof(log));
    if (!g->prog_easu) {
        fprintf(stderr, "[gl] EASU falhou: %.400s\n", log);
        return 0;
    }
    const char *rcas[] = { FSR_PREAMBLE, FFX_A_GLSL, RCAS_MID, FFX_FSR1_GLSL, RCAS_TAIL };
    g->prog_rcas = link_prog(g, vs, 1, rcas, 5, log, sizeof(log));
    if (!g->prog_rcas) {
        fprintf(stderr, "[gl] RCAS falhou: %.400s\n", log);
        glDeleteProgram(g->prog_easu);
        g->prog_easu = 0;
        return 0;
    }
    g->fsr_ok = 1;
    fprintf(stderr, "[gl] FSR 1 compilado\n");
    return 1;
}
#else
static int build_fsr(RGl *g) { (void)g; return 0; }
#endif

/* desenha um quad de tela cheia com o programa ja selecionado        */
static void draw_quad(RGl *g)
{
    glBindVertexArray(g->vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void target_dims(const Renderer *r, const SDL_Rect *dst, int *tw, int *th)
{
    int sw = r->img_w, sh = r->img_h;
    switch (r->cfg.target) {
    case RT_1440P:
        *th = 1440;
        *tw = sh ? (int)((double)sw * 1440.0 / sh + 0.5) : 2560;
        break;
    case RT_2160P:
        *th = 2160;
        *tw = sh ? (int)((double)sw * 2160.0 / sh + 0.5) : 3840;
        break;
    default:
        *tw = dst->w;
        *th = dst->h;
        break;
    }
    if (*tw < 16) *tw = 16;
    if (*th < 16) *th = 16;
}

static void gl_video(Renderer *r, const SDL_Rect *dst)
{
    RGl *g = (RGl *)r;
    if (!g->tx_a || r->img_w <= 0) return;

    int tw, th;
    target_dims(r, dst, &tw, &th);
    r->tgt_w = tw;
    r->tgt_h = th;

    Filter filt = r->cfg.filter;
    if (filt == FILT_FSR && !build_fsr(g)) filt = FILT_CATMULL;

    int direct = (tw == dst->w && th == dst->h);   /* sem reducao final */

    /* ensure_fbo cria texturas e, com isso, mexe no binding da unidade
     * de textura ativa. Por isso TODO FBO necessario e alocado aqui,
     * antes de qualquer glBindTexture dos passes abaixo.              */
    int need_b = (filt == FILT_FSR) || !direct;
    int need_c = (filt == FILT_FSR) && !direct;
    if (need_b && ensure_fbo(&g->fbo_b, &g->tx_b, &g->bw, &g->bh, tw, th) < 0) return;
    if (need_c && ensure_fbo(&g->fbo_c, &g->tx_c, &g->cw, &g->ch, tw, th) < 0) return;

    /* ---- estagio de upscale ---- */
    GLuint src_tex = g->tx_a;
    int src_w = g->aw, src_h = g->ah;

    if (filt == FILT_FSR) {
        /* EASU sempre para um FBO; o RCAS fecha o caminho            */
        GLuint c0[4], c1[4], c2[4], c3[4];
        fsr_easu_con(c0, c1, c2, c3,
                     (float)src_w, (float)src_h,
                     (float)src_w, (float)src_h,
                     (float)tw, (float)th);
        glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_b);
        glViewport(0, 0, tw, th);
        glUseProgram(g->prog_easu);
        set1f(g->prog_easu, "uFlipY", 0.0f);
        set2i(g->prog_easu, "uOrigin", 0, 0);
        set1i(g->prog_easu, "uOutH", th);
        set4u(g->prog_easu, "con0", c0);
        set4u(g->prog_easu, "con1", c1);
        set4u(g->prog_easu, "con2", c2);
        set4u(g->prog_easu, "con3", c3);
        set1i(g->prog_easu, "uT", 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        draw_quad(g);

        GLuint rcon[4];
        fsr_rcas_con(rcon, r->cfg.sharpness);
        glUseProgram(g->prog_rcas);
        set4u(g->prog_rcas, "rcon", rcon);
        set1i(g->prog_rcas, "uT", 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g->tx_b);

        if (direct) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(dst->x, g->out_h - (dst->y + dst->h), dst->w, dst->h);
            set1f(g->prog_rcas, "uFlipY", 1.0f);
            set2i(g->prog_rcas, "uOrigin", dst->x, g->out_h - (dst->y + dst->h));
            set1i(g->prog_rcas, "uOutH", dst->h);
            draw_quad(g);
            return;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_c);
        glViewport(0, 0, tw, th);
        set1f(g->prog_rcas, "uFlipY", 0.0f);
        set2i(g->prog_rcas, "uOrigin", 0, 0);
        set1i(g->prog_rcas, "uOutH", th);
        draw_quad(g);
        src_tex = g->tx_c;
        src_w = tw;
        src_h = th;
    } else {
        int smode = (filt == FILT_NEAREST) ? 1 : (filt == FILT_CATMULL) ? 2 : 0;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, src_tex);
        GLint f = (filt == FILT_NEAREST) ? GL_NEAREST : GL_LINEAR;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);

        glUseProgram(g->prog_scale);
        set1i(g->prog_scale, "uT", 0);
        set1i(g->prog_scale, "uMode", smode);
        set2f(g->prog_scale, "uSrcSize", (float)src_w, (float)src_h);
        set2f(g->prog_scale, "uBoxTap", 0.0f, 0.0f);

        if (direct) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(dst->x, g->out_h - (dst->y + dst->h), dst->w, dst->h);
            set1f(g->prog_scale, "uFlipY", 1.0f);
            draw_quad(g);
            return;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_b);
        glViewport(0, 0, tw, th);
        set1f(g->prog_scale, "uFlipY", 0.0f);
        draw_quad(g);
        src_tex = g->tx_b;
        src_w = tw;
        src_h = th;
    }

    /* ---- reducao final para a janela (supersampling) ---- */
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(dst->x, g->out_h - (dst->y + dst->h), dst->w, dst->h);
    glUseProgram(g->prog_scale);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    set1i(g->prog_scale, "uT", 0);
    int down = (dst->w < src_w || dst->h < src_h);
    set1i(g->prog_scale, "uMode", down ? 3 : 0);
    set2f(g->prog_scale, "uSrcSize", (float)src_w, (float)src_h);
    set2f(g->prog_scale, "uBoxTap",
          0.25f * (float)src_w / (float)dst->w / (float)src_w,
          0.25f * (float)src_h / (float)dst->h / (float)src_h);
    set1f(g->prog_scale, "uFlipY", 1.0f);
    draw_quad(g);
}

static void gl_rects(Renderer *r, const SDL_Rect *rects, int n,
                     uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca)
{
    RGl *g = (RGl *)r;
    if (n <= 0) return;

    int need = n * 12;        /* 6 vertices x 2 floats */
    if (need > g->rect_cap) {
        float *nb = (float *)realloc(g->rect_buf, (size_t)need * sizeof(float));
        if (!nb) return;
        g->rect_buf = nb;
        g->rect_cap = need;
    }

    float W = (float)g->out_w, H = (float)g->out_h;
    if (W <= 0 || H <= 0) return;
    float *v = g->rect_buf;
    for (int i = 0; i < n; i++) {
        float x0 = 2.0f * (float)rects[i].x / W - 1.0f;
        float x1 = 2.0f * (float)(rects[i].x + rects[i].w) / W - 1.0f;
        float y0 = 1.0f - 2.0f * (float)rects[i].y / H;
        float y1 = 1.0f - 2.0f * (float)(rects[i].y + rects[i].h) / H;
        float q[12] = { x0,y0, x1,y0, x1,y1, x0,y0, x1,y1, x0,y1 };
        memcpy(v + i * 12, q, sizeof(q));
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, g->out_w, g->out_h);
    if (ca < 255) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }
    glUseProgram(g->prog_rect);
    set4f(g->prog_rect, "uColor", cr / 255.0f, cg / 255.0f, cb / 255.0f, ca / 255.0f);
    glBindVertexArray(g->vao);
    glBindBuffer(GL_ARRAY_BUFFER, g->rect_vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)need * (GLsizeiptr)sizeof(float),
                 g->rect_buf, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (const void *)0);
    glDrawArrays(GL_TRIANGLES, 0, n * 6);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDisable(GL_BLEND);
}

static void gl_present(Renderer *r)
{
    RGl *g = (RGl *)r;
    query_end(g);
    SDL_GL_SwapWindow(r->win);
}

/* ------------------------------------------------------------------ */
/* autoteste: valida shaders, cores e orientacao sem placa de captura  */
/* ------------------------------------------------------------------ */

/* referencia de CPU, escrita direto da formula (independente do shader) */
static void ref_yuv2rgb(int yuvY, int yuvU, int yuvV, int mode, int h, float out[3])
{
    float m[9], off[3], sc[3];
    yuv_matrix(mode, h, m, off, sc);
    float v[3] = { yuvY / 255.0f, yuvU / 255.0f, yuvV / 255.0f };
    for (int i = 0; i < 3; i++) v[i] = (v[i] - off[i]) * sc[i];
    for (int row = 0; row < 3; row++) {
        float acc = 0;
        for (int col = 0; col < 3; col++) acc += m[col * 3 + row] * v[col];
        out[row] = acc < 0 ? 0 : (acc > 1 ? 1 : acc);
    }
}

static int gl_selftest(Renderer *r, char *rep, size_t repn)
{
    RGl *g = (RGl *)r;
    const int W = 64, H = 32;
    int bad = 0;
    size_t used = 0;
#define SAY(...) do { if (used < repn) used += (size_t)snprintf(rep + used, repn - used, __VA_ARGS__); } while (0)

    rep[0] = 0;

    /* ---- frame sintetico YUY2: 4 faixas horizontais ---- */
    struct { int y, u, v; } band[4] = {
        { 235, 128, 128 },   /* branco  */
        {  16, 128, 128 },   /* preto   */
        {  81,  90, 240 },   /* vermelho*/
        { 145,  54,  34 },   /* verde   */
    };
    uint8_t *buf = (uint8_t *)malloc((size_t)W * H * 2);
    if (!buf) { SAY("sem memoria"); return -1; }
    for (int y = 0; y < H; y++) {
        int b = y / (H / 4);
        for (int x = 0; x < W; x += 2) {
            uint8_t *p = buf + ((size_t)y * W + x) * 2;
            p[0] = (uint8_t)band[b].y;   /* Y0 */
            p[1] = (uint8_t)band[b].u;   /* U  */
            p[2] = (uint8_t)band[b].y;   /* Y1 */
            p[3] = (uint8_t)band[b].v;   /* V  */
        }
    }

    VideoFrame f;
    memset(&f, 0, sizeof(f));
    f.plane[0] = buf;
    f.pitch[0] = W * 2;
    f.pix = VPIX_YUY2;
    f.w = W;
    f.h = H;
    f.index = -1;

    if (gl_submit(r, &f) != 0) { SAY("submit falhou\n"); free(buf); return -1; }
    glFinish();

    /* ---- le de volta o FBO de conversao ---- */
    uint8_t *px = (uint8_t *)malloc((size_t)W * H * 4);
    if (!px) { free(buf); return -1; }
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_a);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    SAY("shaders: convert/scale/rect ok\n");

    for (int b = 0; b < 4; b++) {
        int y = b * (H / 4) + 2;
        const uint8_t *p = px + ((size_t)y * W + 8) * 4;
        float ref[3];
        ref_yuv2rgb(band[b].y, band[b].u, band[b].v, r->cfg.yuv, H, ref);
        int er = (int)(ref[0] * 255.0f + 0.5f);
        int eg = (int)(ref[1] * 255.0f + 0.5f);
        int eb = (int)(ref[2] * 255.0f + 0.5f);
        int dr = abs((int)p[0] - er), dg = abs((int)p[1] - eg), db = abs((int)p[2] - eb);
        int ok = (dr <= 2 && dg <= 2 && db <= 2);
        if (!ok) bad++;
        SAY("  cor faixa %d: gpu(%3d,%3d,%3d) ref(%3d,%3d,%3d) %s\n",
            b, p[0], p[1], p[2], er, eg, eb, ok ? "ok" : "ERRO");
    }

    /* ---- orientacao: linha 0 do FBO deve ser a faixa 0 (branco) ---- */
    {
        const uint8_t *top = px + (0 * (size_t)W + 8) * 4;
        const uint8_t *bot = px + (((size_t)H - 1) * W + 8) * 4;
        int ok = (top[0] > 200 && bot[0] < 160);
        if (!ok) bad++;
        SAY("  orientacao: topo=%d base=%d %s\n", top[0], bot[0],
            ok ? "ok (sem inversao)" : "ERRO (imagem invertida)");
    }

    /* ---- FSR: compila e roda EASU+RCAS para 2x, so em FBO ---- */
    if (build_fsr(g)) {
        int tw = W * 2, th = H * 2;
        if (ensure_fbo(&g->fbo_b, &g->tx_b, &g->bw, &g->bh, tw, th) == 0 &&
            ensure_fbo(&g->fbo_c, &g->tx_c, &g->cw, &g->ch, tw, th) == 0) {
            GLuint c0[4], c1[4], c2[4], c3[4], rcon[4];
            fsr_easu_con(c0, c1, c2, c3, (float)W, (float)H,
                         (float)W, (float)H, (float)tw, (float)th);
            fsr_rcas_con(rcon, r->cfg.sharpness);

            glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_b);
            glViewport(0, 0, tw, th);
            glUseProgram(g->prog_easu);
            set1f(g->prog_easu, "uFlipY", 0.0f);
            set2i(g->prog_easu, "uOrigin", 0, 0);
            set1i(g->prog_easu, "uOutH", th);
            set4u(g->prog_easu, "con0", c0); set4u(g->prog_easu, "con1", c1);
            set4u(g->prog_easu, "con2", c2); set4u(g->prog_easu, "con3", c3);
            set1i(g->prog_easu, "uT", 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, g->tx_a);
            draw_quad(g);

            glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_c);
            glViewport(0, 0, tw, th);
            glUseProgram(g->prog_rcas);
            set1f(g->prog_rcas, "uFlipY", 0.0f);
            set2i(g->prog_rcas, "uOrigin", 0, 0);
            set1i(g->prog_rcas, "uOutH", th);
            set4u(g->prog_rcas, "rcon", rcon);
            set1i(g->prog_rcas, "uT", 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, g->tx_b);
            draw_quad(g);
            glFinish();

            uint8_t *up = (uint8_t *)malloc((size_t)tw * th * 4);
            if (up) {
                glBindFramebuffer(GL_FRAMEBUFFER, g->fbo_c);
                glReadPixels(0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, up);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                /* centro da faixa branca e da preta, longe das bordas */
                const uint8_t *wht = up + ((size_t)(th / 8) * tw + tw / 2) * 4;
                const uint8_t *blk = up + ((size_t)(th * 3 / 8) * tw + tw / 2) * 4;
                int ok = (wht[0] > 230 && blk[0] < 25);
                if (!ok) bad++;
                SAY("  fsr1 2x: branco=%d preto=%d %s\n", wht[0], blk[0],
                    ok ? "ok" : "ERRO");
                free(up);
            }
        }
        SAY("  fsr1: shaders EASU+RCAS compilados\n");
    } else {
        SAY("  fsr1: INDISPONIVEL (glsl=%d)\n", g->glsl);
        bad++;
    }

    /* ---- caminho completo ate o framebuffer da janela ----
     * E aqui que mora a inversao de Y: o passe final precisa colocar o
     * topo da imagem no topo da janela. Testa os quatro filtros e os
     * dois modos de alvo (direto e com reducao).                      */
    {
        int ow, oh;
        gl_output_size(r, &ow, &oh);
        uint8_t *scr = (uint8_t *)malloc((size_t)ow * oh * 4);
        struct { Filter f; RTarget t; } cases[] = {
            { FILT_BILINEAR, RT_SURFACE }, { FILT_NEAREST, RT_SURFACE },
            { FILT_CATMULL,  RT_SURFACE }, { FILT_FSR,     RT_SURFACE },
            { FILT_FSR,      RT_1440P   }, { FILT_BILINEAR, RT_1440P  },
        };
        RenderCfg save = r->cfg;

        if (scr && ow > 8 && oh > 8) {
            for (size_t ci = 0; ci < sizeof(cases) / sizeof(cases[0]); ci++) {
                if (cases[ci].f == FILT_FSR && !g->fsr_ok) continue;
                r->cfg.filter = cases[ci].f;
                r->cfg.target = cases[ci].t;

                if (gl_submit(r, &f) != 0) { bad++; continue; }
                SDL_Rect dst = { 0, 0, ow, oh };
                gl_begin(r);
                gl_video(r, &dst);
                glFinish();

                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, scr);

                /* glReadPixels le de baixo para cima: a ultima linha
                 * lida e o topo da janela.                            */
                const uint8_t *wtop = scr + ((size_t)(oh - 3) * ow + ow / 2) * 4;
                const uint8_t *wbot = scr + ((size_t)2 * ow + ow / 2) * 4;
                /* topo = faixa branca, base = faixa verde             */
                int ok_top = (wtop[0] > 200 && wtop[1] > 200 && wtop[2] > 200);
                int ok_bot = (wbot[1] > 200 && wbot[0] < 80);
                if (!ok_top || !ok_bot) bad++;
                SAY("  tela %-12s %-7s topo(%3d,%3d,%3d) base(%3d,%3d,%3d) %s\n",
                    filter_name(cases[ci].f), target_name(cases[ci].t),
                    wtop[0], wtop[1], wtop[2], wbot[0], wbot[1], wbot[2],
                    (ok_top && ok_bot) ? "ok" : "ERRO DE ORIENTACAO/COR");
            }

            /* retangulos do HUD: canto superior esquerdo da janela    */
            gl_begin(r);
            SDL_Rect hud = { 0, 0, ow, 10 };
            gl_rects(r, &hud, 1, 255, 0, 0, 255);
            glFinish();
            glReadPixels(0, 0, ow, oh, GL_RGBA, GL_UNSIGNED_BYTE, scr);
            const uint8_t *hp = scr + ((size_t)(oh - 3) * ow + 4) * 4;
            int ok = (hp[0] > 200 && hp[1] < 50);
            if (!ok) bad++;
            SAY("  hud: canto(%3d,%3d,%3d) %s\n", hp[0], hp[1], hp[2],
                ok ? "ok" : "ERRO");
        }
        r->cfg = save;
        free(scr);
    }

    free(px);
    free(buf);
    drop_textures(g);
    SAY("%s\n", bad ? "FALHOU" : "tudo ok");
#undef SAY
    return bad ? -1 : 0;
}

static const RenderOps GL_OPS = {
    .destroy = gl_destroy,
    .set_vsync = gl_set_vsync,
    .configure = gl_configure,
    .output_size = gl_output_size,
    .submit = gl_submit,
    .begin = gl_begin,
    .video = gl_video,
    .rects = gl_rects,
    .present = gl_present,
    .selftest = gl_selftest,
};

Renderer *rgl_create(SDL_Window *win, int vsync, const RenderCfg *cfg,
                     char *err, size_t errn)
{
    if (!(SDL_GetWindowFlags(win) & SDL_WINDOW_OPENGL)) {
        snprintf(err, errn, "janela sem SDL_WINDOW_OPENGL");
        return NULL;
    }

    RGl *g = (RGl *)calloc(1, sizeof(RGl));
    if (!g) { snprintf(err, errn, "sem memoria"); return NULL; }
    g->base.ops = &GL_OPS;
    g->base.win = win;
    g->base.is_gl = 1;
    g->base.cfg = *cfg;

    static const int TRY[][2] = { { 4, 5 }, { 3, 3 } };
    for (size_t i = 0; i < sizeof(TRY) / sizeof(TRY[0]) && !g->ctx; i++) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, TRY[i][0]);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, TRY[i][1]);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        g->ctx = SDL_GL_CreateContext(win);
        if (g->ctx) g->glsl = (TRY[i][0] == 4) ? 450 : 330;
    }
    if (!g->ctx) {
        snprintf(err, errn, "SDL_GL_CreateContext: %s", SDL_GetError());
        free(g);
        return NULL;
    }
    SDL_GL_MakeCurrent(win, g->ctx);
    SDL_GL_SetSwapInterval(vsync ? 1 : 0);

    char missing[256];
    if (gl_api_load(missing, sizeof(missing)) != 0) {
        snprintf(err, errn, "funcoes GL ausentes: %.180s", missing);
        SDL_GL_DeleteContext(g->ctx);
        free(g);
        return NULL;
    }

    char log[1024];
    const char *vs[] = { VS_FULL };
    const char *fsc[] = { FS_CONVERT };
    const char *fss[] = { FS_SCALE };
    const char *vsr[] = { VS_RECT };
    const char *fsr[] = { FS_RECT };

    glGenVertexArrays(1, &g->vao);
    glBindVertexArray(g->vao);

    g->prog_conv = link_prog(g, vs, 1, fsc, 1, log, sizeof(log));
    if (!g->prog_conv) { snprintf(err, errn, "shader convert: %.200s", log); goto fail; }
    g->prog_scale = link_prog(g, vs, 1, fss, 1, log, sizeof(log));
    if (!g->prog_scale) { snprintf(err, errn, "shader scale: %.200s", log); goto fail; }
    g->prog_rect = link_prog(g, vsr, 1, fsr, 1, log, sizeof(log));
    if (!g->prog_rect) { snprintf(err, errn, "shader rect: %.200s", log); goto fail; }

    glGenBuffers(NPBO, g->pbo);
    glGenBuffers(1, &g->rect_vbo);
    glGenQueries(NQRY, g->q);

    const unsigned char *ren = glGetString(GL_RENDERER);
    snprintf(g->base.name, sizeof(g->base.name), "gl%d/%.40s", g->glsl,
             ren ? (const char *)ren : "?");
#ifdef HAVE_FFX
    g->base.has_shaders = (g->glsl >= 450);
#else
    g->base.has_shaders = 0;
#endif
    return &g->base;

fail:
    SDL_GL_DeleteContext(g->ctx);
    free(g);
    return NULL;
}
