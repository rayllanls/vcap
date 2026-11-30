#!/usr/bin/env python3
"""Gera a logo do vcap sem nenhuma dependencia externa.

Saidas (packaging/):
    vcap.png            256x256, usado pelo AppImage e pelo tema de icones
    icons/<n>x<n>.png   256, 128, 64, 48, 32 -- cada tamanho rasterizado
                        direto do SDF, nao reduzido do maior
    vcap.svg            mesma geometria em vetor, para README/divulgacao

A marca: quatro cantos de enquadramento (o que a placa captura) em volta de
um play solido. Le bem a 32 px, que e onde um icone costuma falhar.

    python3 packaging/make-icon.py          # tudo
    python3 packaging/make-icon.py 256 64   # so esses tamanhos
"""
import math, struct, zlib, os, sys

# ---------------------------------------------------------------- paleta
BG0, BG1 = (0x14, 0x1a, 0x26), (0x07, 0x0a, 0x10)   # fundo, gradiente diagonal
CY,  MT  = (0x4d, 0xd6, 0xff), (0x7e, 0xf0, 0xb0)   # ciano -> verde-agua
WH,  WH2 = (0xff, 0xff, 0xff), (0xd8, 0xf2, 0xff)   # play, leve gradiente

# ------------------------------------------------- geometria (espaco 256)
BG_R     = 56.0          # raio do quadrado arredondado
BRK_I    = 32.0          # recuo dos cantos
BRK_T    = 13.0          # espessura do traco
BRK_L    = 58.0          # comprimento de cada braco
TRI      = ((109.0, 90.0), (109.0, 166.0), (171.0, 128.0))
TRI_R    = 7.0           # arredondamento das pontas do play

def cl(v, a=0.0, b=1.0): return a if v < a else (b if v > b else v)

def rrect(x, y, cx, cy, hw, hh, r):
    dx, dy = abs(x - cx) - (hw - r), abs(y - cy) - (hh - r)
    return math.hypot(max(dx, 0.0), max(dy, 0.0)) + min(max(dx, dy), 0.0) - r

def seg(x, y, ax, ay, bx, by, t):
    """capsula: distancia ao segmento menos a meia-espessura"""
    px, py = x - ax, y - ay
    ex, ey = bx - ax, by - ay
    h = cl((px * ex + py * ey) / (ex * ex + ey * ey))
    return math.hypot(px - ex * h, py - ey * h) - t

def tri_sdf(x, y, pts, r):
    """poligono convexo (max dos semiplanos) deslocado por r"""
    cx = sum(p[0] for p in pts) / 3.0
    cy = sum(p[1] for p in pts) / 3.0
    worst = -1e9
    for i in range(3):
        x1, y1 = pts[i]
        x2, y2 = pts[(i + 1) % 3]
        nx, ny = (y2 - y1), -(x2 - x1)
        ln = math.hypot(nx, ny) or 1.0
        nx, ny = nx / ln, ny / ln
        if (cx - x1) * nx + (cy - y1) * ny > 0:
            nx, ny = -nx, -ny
        worst = max(worst, (x - x1) * nx + (y - y1) * ny)
    return worst - r

def mix(a, b, t):
    t = cl(t)
    return (a[0] + (b[0] - a[0]) * t,
            a[1] + (b[1] - a[1]) * t,
            a[2] + (b[2] - a[2]) * t)

def accent(x, y):
    return mix(CY, MT, (x + y - 40.0) / 300.0)

def brackets():
    """as quatro pecas em L, como pares de segmentos"""
    out = []
    o = BRK_I + BRK_T / 2.0
    arm = BRK_L - BRK_T / 2.0
    for sx, sy in ((1, 1), (-1, 1), (1, -1), (-1, -1)):
        ox = o if sx > 0 else 256.0 - o
        oy = o if sy > 0 else 256.0 - o
        out.append(((ox, oy), (ox + sx * arm, oy), (ox, oy + sy * arm)))
    return out

BRK = brackets()

def shade(x, y, s):
    """cor em (x,y) no espaco 256; s = pixels de saida por unidade"""
    def cov(d): return cl(0.5 - d * s)

    c = mix(BG0, BG1, (x * 0.6 + y) / 330.0)

    for (o, a, b) in BRK:
        d = min(seg(x, y, o[0], o[1], a[0], a[1], BRK_T / 2.0),
                seg(x, y, o[0], o[1], b[0], b[1], BRK_T / 2.0))
        c = mix(c, accent(x, y), cov(d))

    t = tri_sdf(x, y, TRI, TRI_R)
    c = mix(c, mix(WH, WH2, (y - 88.0) / 86.0), cov(t))
    return c

def alpha(x, y, s):
    return cl(0.5 - rrect(x, y, 128, 128, 124, 124, BG_R) * s)

# ---------------------------------------------------------------- PNG
def png_bytes(rows, w, h):
    raw = b"".join(b"\x00" + r for r in rows)
    def ch(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff))
    return (b"\x89PNG\r\n\x1a\n" +
            ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            ch(b"IDAT", zlib.compress(raw, 9)) + ch(b"IEND", b""))

def render(size):
    s = size / 256.0                      # pixels de saida por unidade
    ss = 4 if size <= 64 else 3           # supersampling
    rows = []
    for py in range(size):
        row = bytearray()
        for px in range(size):
            r = g = b = a = 0.0
            for sy in range(ss):
                for sx in range(ss):
                    fx = (px + (sx + 0.5) / ss) / s
                    fy = (py + (sy + 0.5) / ss) / s
                    cr, cg, cb = shade(fx, fy, s)
                    av = alpha(fx, fy, s)
                    r += cr * av; g += cg * av; b += cb * av; a += av
            if a > 0:
                row += bytes((int(cl(r / a, 0, 255)), int(cl(g / a, 0, 255)),
                              int(cl(b / a, 0, 255)), int(255 * a / (ss * ss))))
            else:
                row += b"\x00\x00\x00\x00"
        rows.append(bytes(row))
    return png_bytes(rows, size, size)

# ---------------------------------------------------------------- SVG
def svg_text():
    def h(c): return "#%02x%02x%02x" % c
    p = []
    for (o, a, b) in BRK:
        p.append('<path d="M%.1f %.1f L%.1f %.1f L%.1f %.1f" '
                 'stroke="url(#ac)" stroke-width="%.1f" fill="none" '
                 'stroke-linecap="round" stroke-linejoin="round"/>'
                 % (a[0], a[1], o[0], o[1], b[0], b[1], BRK_T))
    tri = " ".join("%.1f,%.1f" % q for q in TRI)
    return """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">
  <defs>
    <linearGradient id="bg" x1="0" y1="0" x2="145.6" y2="242.6" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="{bg0}"/><stop offset="1" stop-color="{bg1}"/>
    </linearGradient>
    <linearGradient id="ac" x1="20" y1="20" x2="170" y2="170" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="{cy}"/><stop offset="1" stop-color="{mt}"/>
    </linearGradient>
    <linearGradient id="pl" x1="0" y1="88" x2="0" y2="174" gradientUnits="userSpaceOnUse">
      <stop offset="0" stop-color="{wh}"/><stop offset="1" stop-color="{wh2}"/>
    </linearGradient>
  </defs>
  <rect x="4" y="4" width="248" height="248" rx="{r}" fill="url(#bg)"/>
  {brk}
  <polygon points="{tri}" fill="url(#pl)" stroke="url(#pl)"
           stroke-width="{tw}" stroke-linejoin="round"/>
</svg>
""".format(bg0=h(BG0), bg1=h(BG1), cy=h(CY), mt=h(MT), wh=h(WH), wh2=h(WH2),
           r=BG_R, brk="\n  ".join(p), tri=tri, tw=TRI_R * 2)

# ---------------------------------------------------------------- main
def main():
    here = os.path.dirname(os.path.abspath(__file__))
    sizes = [int(a) for a in sys.argv[1:]] or [256, 128, 64, 48, 32]
    os.makedirs(os.path.join(here, "icons"), exist_ok=True)
    for n in sizes:
        data = render(n)
        open(os.path.join(here, "icons", "%dx%d.png" % (n, n)), "wb").write(data)
        if n == 256:
            open(os.path.join(here, "vcap.png"), "wb").write(data)
        print("ok: %dx%d  %d bytes" % (n, n, len(data)))
    svg = os.path.join(here, "vcap.svg")
    open(svg, "w").write(svg_text())
    print("ok:", svg)

main()
