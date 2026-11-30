#!/usr/bin/env python3
"""Gera build/ffx_embed.h: os headers do FidelityFX como strings GLSL.

Os arquivos de third_party/ sao embutidos literalmente (licenca MIT da
AMD, veja third_party/LICENSE-FidelityFX.txt). Nada e reescrito: o
shader recebe exatamente o codigo publicado pela AMD.
"""
import sys, os

def emit(name, path, out):
    out.write(f"static const char {name}[] =\n")
    with open(path, "rb") as f:
        data = f.read()
    for line in data.split(b"\n"):
        line = line.rstrip(b"\r")
        s = []
        for b in line:
            c = chr(b)
            if c == '\\':   s.append('\\\\')
            elif c == '"':  s.append('\\"')
            elif c == '?':  s.append('\\?')        # evita trigrafos
            elif 32 <= b < 127: s.append(c)
            elif b == 9:    s.append('\\t')
            else:           s.append('\\%03o' % b)
        out.write('"' + "".join(s) + '\\n"\n')
    out.write(";\n\n")

def main():
    if len(sys.argv) != 4:
        print("uso: embed_ffx.py ffx_a.h ffx_fsr1.h saida.h", file=sys.stderr)
        return 2
    a, fsr1, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(os.path.dirname(dst) or ".", exist_ok=True)
    with open(dst, "w", encoding="ascii") as out:
        out.write("/* gerado por tools/embed_ffx.py - nao editar */\n")
        out.write("#ifndef VCAP_FFX_EMBED_H\n#define VCAP_FFX_EMBED_H\n\n")
        emit("FFX_A_GLSL", a, out)
        emit("FFX_FSR1_GLSL", fsr1, out)
        out.write("#endif\n")
    print(f"ffx_embed.h: {os.path.getsize(dst)//1024} KB")
    return 0

sys.exit(main())
