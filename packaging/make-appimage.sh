#!/usr/bin/env bash
# Monta o AppDir e gera vcap-x86_64.AppImage.
#
#   ./packaging/make-appimage.sh                 # AppDir + AppImage
#   ./packaging/make-appimage.sh --appdir-only   # so o AppDir (para testar)
#   APPIMAGETOOL=/caminho/appimagetool ./packaging/make-appimage.sh
#
# Bundle: libSDL2, libpipewire (+ modulos, plugins SPA e client.conf) e
# libturbojpeg. NAO sao empacotados libc/libm/libgcc_s (nunca se empacota)
# nem bibliotecas acopladas aos drivers do host (libGL, libX11, libwayland,
# libasound): o SDL2 do bundle carrega essas do sistema via dlopen.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APPDIR="$ROOT/AppDir"
ARCH="${ARCH:-$(uname -m)}"
APPDIR_ONLY=0
[ "${1:-}" = "--appdir-only" ] && APPDIR_ONLY=1

say() { printf '\033[1;36m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31merro:\033[0m %s\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------- build
say "compilando"
make -C "$ROOT" >/dev/null
[ -x "$ROOT/vcap" ] || die "vcap nao foi gerado"

# ---------------------------------------------------------------- AppDir
say "montando AppDir"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib/fallback" \
         "$APPDIR/usr/share/applications" \
         "$APPDIR/usr/share/icons/hicolor/256x256/apps"
install -m755 "$ROOT/vcap" "$APPDIR/usr/bin/vcap"

# resolve o caminho real de uma biblioteca conforme o ldd do binario
libpath() { ldd "$ROOT/vcap" | awk -v n="$1" '$1==n {print $3; exit}'; }

for lib in libSDL2-2.0.so.0 libpipewire-0.3.so.0 libturbojpeg.so.0; do
    src="$(libpath "$lib")"
    [ -n "$src" ] && [ -e "$src" ] || die "nao encontrei $lib"
    cp -L "$src" "$APPDIR/usr/lib/$lib"
    say "  bundle: $lib  ($( du -hL "$src" | cut -f1))"
done

# Bibliotecas acopladas ao host, mas que o binario precisa para carregar.
# Cada uma vai para fallback/<nome>/ e so entra no LD_LIBRARY_PATH se o
# host nao tiver aquela especifica -- um diretorio por biblioteca, para
# que faltar uma nao faca o bundle sobrepor as outras.
#   libasound        : os plugins ALSA ("default" -> PipeWire) moram no host
#   libwayland-client: so existe em sessao Wayland; num host X11 puro o
#                      binario nao carregaria sem esta copia
for lib in libasound.so.2 libwayland-client.so.0; do
    src="$(libpath "$lib" || true)"
    [ -n "$src" ] && [ -e "$src" ] || continue
    mkdir -p "$APPDIR/usr/lib/fallback/$lib"
    cp -L "$src" "$APPDIR/usr/lib/fallback/$lib/$lib"
    say "  fallback: $lib"
done

# --- PipeWire: modulos do cliente, plugins SPA e configuracao -----------
PWLIB="$(dirname "$(libpath libpipewire-0.3.so.0)")"
PW_MODULES="rt protocol-native client-node client-device adapter metadata session-manager"
if [ -d "$PWLIB/pipewire-0.3" ]; then
    mkdir -p "$APPDIR/usr/lib/pipewire-0.3"
    for m in $PW_MODULES; do
        f="$PWLIB/pipewire-0.3/libpipewire-module-$m.so"
        [ -e "$f" ] && cp -L "$f" "$APPDIR/usr/lib/pipewire-0.3/"
    done
fi
if [ -d "$PWLIB/spa-0.2" ]; then
    mkdir -p "$APPDIR/usr/lib/spa-0.2"
    [ -e "$PWLIB/spa-0.2/libspa.so" ] && cp -L "$PWLIB/spa-0.2/libspa.so" "$APPDIR/usr/lib/spa-0.2/"
    for d in support audioconvert control; do
        [ -d "$PWLIB/spa-0.2/$d" ] && cp -rL "$PWLIB/spa-0.2/$d" "$APPDIR/usr/lib/spa-0.2/"
    done
fi
for cfgdir in /usr/share/pipewire /usr/local/share/pipewire; do
    if [ -f "$cfgdir/client.conf" ]; then
        mkdir -p "$APPDIR/usr/share/pipewire"
        cp -L "$cfgdir/client.conf" "$APPDIR/usr/share/pipewire/"
        break
    fi
done

# ---------------------------------------------------------------- metadados
# a logo entra em todos os tamanhos: o 256 e o que o AppImage mostra, os
# menores sao os que o menu do sistema usa depois de integrar o app
for n in 256 128 64 48 32; do
    src="$ROOT/packaging/icons/${n}x${n}.png"
    [ -e "$src" ] || continue
    mkdir -p "$APPDIR/usr/share/icons/hicolor/${n}x${n}/apps"
    cp "$src" "$APPDIR/usr/share/icons/hicolor/${n}x${n}/apps/vcap.png"
done
if [ -e "$ROOT/packaging/vcap.svg" ]; then
    mkdir -p "$APPDIR/usr/share/icons/hicolor/scalable/apps"
    cp "$ROOT/packaging/vcap.svg" "$APPDIR/usr/share/icons/hicolor/scalable/apps/vcap.svg"
fi
cp "$ROOT/packaging/vcap.png" "$APPDIR/vcap.png"
ln -sf vcap.png "$APPDIR/.DirIcon"

sed '/^Icon=/d' "$ROOT/vcap.desktop" \
    | grep -v '^$' > "$APPDIR/usr/share/applications/vcap.desktop"
echo "Icon=vcap" >> "$APPDIR/usr/share/applications/vcap.desktop"
cp "$APPDIR/usr/share/applications/vcap.desktop" "$APPDIR/vcap.desktop"

# ---------------------------------------------------------------- AppRun
cat > "$APPDIR/AppRun" <<'APPRUN'
#!/bin/sh
# AppRun do vcap: prepara o ambiente do bundle e executa o binario.
HERE="$(dirname "$(readlink -f "$0")")"

# Bibliotecas do bundle tem prioridade (SDL2/PipeWire/turbojpeg).
LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# Para cada biblioteca acoplada ao host: prefere sempre a do sistema e so
# usa a copia do bundle se o host nao tiver aquela. Um diretorio por
# biblioteca, para nao sobrepor as que o host tem.
for lib in libasound.so.2 libwayland-client.so.0; do
    found=0
    for d in /usr/lib64 /usr/lib/x86_64-linux-gnu /usr/lib /lib64 /lib/x86_64-linux-gnu; do
        [ -e "$d/$lib" ] && found=1 && break
    done
    if [ "$found" = 0 ] && [ -d "$HERE/usr/lib/fallback/$lib" ]; then
        LD_LIBRARY_PATH="$LD_LIBRARY_PATH:$HERE/usr/lib/fallback/$lib"
    fi
done
export LD_LIBRARY_PATH

# PipeWire do bundle precisa achar seus proprios modulos/plugins/config.
[ -d "$HERE/usr/lib/spa-0.2" ]      && export SPA_PLUGIN_DIR="$HERE/usr/lib/spa-0.2"
[ -d "$HERE/usr/lib/pipewire-0.3" ] && export PIPEWIRE_MODULE_DIR="$HERE/usr/lib/pipewire-0.3"
[ -f "$HERE/usr/share/pipewire/client.conf" ] && export PIPEWIRE_CONFIG_DIR="$HERE/usr/share/pipewire"

exec "$HERE/usr/bin/vcap" "$@"
APPRUN
chmod +x "$APPDIR/AppRun"

say "AppDir pronto: $APPDIR ($(du -sh "$APPDIR" | cut -f1))"
[ "$APPDIR_ONLY" = 1 ] && exit 0

# ---------------------------------------------------------------- AppImage
TOOL="${APPIMAGETOOL:-}"
if [ -z "$TOOL" ]; then
    CACHE="$ROOT/packaging/.cache"
    TOOL="$CACHE/appimagetool-$ARCH.AppImage"
    if [ ! -x "$TOOL" ]; then
        mkdir -p "$CACHE"
        say "baixando appimagetool"
        curl -fsSL -o "$TOOL" \
          "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-$ARCH.AppImage" \
          || die "download falhou; baixe manualmente e use APPIMAGETOOL=/caminho"
        chmod +x "$TOOL"
    fi
fi

say "gerando AppImage"
OUT="$ROOT/vcap-$ARCH.AppImage"
rm -f "$OUT"
# --appimage-extract-and-run evita exigir FUSE para rodar o proprio appimagetool
ARCH="$ARCH" "$TOOL" --appimage-extract-and-run "$APPDIR" "$OUT" \
  || ARCH="$ARCH" "$TOOL" "$APPDIR" "$OUT" \
  || die "appimagetool falhou"
chmod +x "$OUT"
say "pronto: $OUT ($(du -h "$OUT" | cut -f1))"
