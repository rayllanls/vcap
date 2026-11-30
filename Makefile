# vcap - visualizador de placa de captura com latencia minima
#
#   make            compila (detecta PipeWire/ALSA/turbojpeg)
#   make native     idem, com -march=native (um pouco mais rapido)
#   make run        compila e executa
#   make install    instala em ~/.local/bin
#   make clean

CC      ?= gcc
PREFIX  ?= $(HOME)/.local
BIN      = vcap
SRCDIR   = src
OBJDIR   = build
ARCH    ?= $(shell uname -m)
APPIMG   = $(BIN)-$(ARCH).AppImage
APPDEST  = $(PREFIX)/lib/vcap

BASE_CFLAGS = -std=gnu11 -O2 -pipe -fno-plt -Wall -Wextra \
              -Wno-unused-parameter -Wno-unused-result -D_GNU_SOURCE=1
CFLAGS  ?= $(BASE_CFLAGS)
LDFLAGS ?=

SDL_CFLAGS := $(shell pkg-config --cflags sdl2)
SDL_LIBS   := $(shell pkg-config --libs sdl2)

SRCS = $(SRCDIR)/main.c $(SRCDIR)/video_v4l2.c $(SRCDIR)/audio.c \
       $(SRCDIR)/font.c $(SRCDIR)/settings.c $(SRCDIR)/render.c \
       $(SRCDIR)/render_sdl.c $(SRCDIR)/render_gl.c $(SRCDIR)/gl_api.c \
       $(SRCDIR)/osd.c $(SRCDIR)/tearing.c

DEFS =
EXTRA_CFLAGS =
EXTRA_LIBS =

HAVE_PW := $(shell pkg-config --exists libpipewire-0.3 && echo yes)
ifeq ($(HAVE_PW),yes)
  DEFS += -DHAVE_PIPEWIRE
  EXTRA_CFLAGS += $(shell pkg-config --cflags libpipewire-0.3)
  EXTRA_LIBS   += $(shell pkg-config --libs libpipewire-0.3)
  SRCS += $(SRCDIR)/audio_pipewire.c
endif

HAVE_ALSA := $(shell pkg-config --exists alsa && echo yes)
ifeq ($(HAVE_ALSA),yes)
  DEFS += -DHAVE_ALSA
  EXTRA_CFLAGS += $(shell pkg-config --cflags alsa)
  EXTRA_LIBS   += $(shell pkg-config --libs alsa)
  SRCS += $(SRCDIR)/audio_alsa.c
endif

HAVE_TJ := $(shell pkg-config --exists libturbojpeg && echo yes)
ifeq ($(HAVE_TJ),yes)
  DEFS += -DHAVE_TURBOJPEG
  EXTRA_CFLAGS += $(shell pkg-config --cflags libturbojpeg)
  EXTRA_LIBS   += $(shell pkg-config --libs libturbojpeg)
endif

# FSR 1 (FidelityFX, MIT) embutido como fonte GLSL
FFX_HDRS = third_party/ffx_a.h third_party/ffx_fsr1.h
FFX_EMBED = $(OBJDIR)/ffx_embed.h
HAVE_FFX := $(shell test -f third_party/ffx_a.h -a -f third_party/ffx_fsr1.h && echo yes)
ifeq ($(HAVE_FFX),yes)
  DEFS += -DHAVE_FFX
  EXTRA_CFLAGS += -I$(OBJDIR)
endif

# tearing-control do Wayland: apresentar sem esperar o vblank.
# O SDL2 nao implementa esse protocolo, entao falamos direto com o
# compositor. Precisa de wayland-scanner, do XML e de wayland-client.
WL_PROTO_DIR := $(shell pkg-config --variable=pkgdatadir wayland-protocols 2>/dev/null)
TEAR_XML     := $(WL_PROTO_DIR)/staging/tearing-control/tearing-control-v1.xml
TEAR_SRC      = $(OBJDIR)/tearing-control-v1-protocol.c
TEAR_HDR      = $(OBJDIR)/tearing-control-v1-client-protocol.h
HAVE_TEAR := $(shell command -v wayland-scanner >/dev/null 2>&1 && \
                     pkg-config --exists wayland-client && \
                     test -f "$(TEAR_XML)" && echo yes)
# src/tearing.c entra sempre: sem o protocolo ele compila como no-op
# (e preciso, senao main.c fica com referencias soltas).
ifeq ($(HAVE_TEAR),yes)
  DEFS += -DHAVE_TEARING
  EXTRA_CFLAGS += $(shell pkg-config --cflags wayland-client) -I$(OBJDIR)
  EXTRA_LIBS   += $(shell pkg-config --libs wayland-client)
endif

OBJS = $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(SRCS))
ifeq ($(HAVE_TEAR),yes)
  OBJS += $(OBJDIR)/tearing-control-v1-protocol.o
endif
ALL_CFLAGS = $(CFLAGS) $(DEFS) $(SDL_CFLAGS) $(EXTRA_CFLAGS)
ALL_LIBS   = $(SDL_LIBS) $(EXTRA_LIBS) -lm -lpthread

.PHONY: all native run install install-desktop install-appimage uninstall clean info appdir appimage icon

all: $(BIN)

native:
	$(MAKE) CFLAGS="$(BASE_CFLAGS) -march=native -mtune=native" all

$(BIN): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) $(ALL_LIBS)
	@echo "==> $(BIN) pronto. PipeWire=$(if $(HAVE_PW),sim,nao) ALSA=$(if $(HAVE_ALSA),sim,nao) MJPEG=$(if $(HAVE_TJ),sim,nao) FSR=$(if $(HAVE_FFX),sim,nao) TEARING=$(if $(filter yes,$(HAVE_TEAR)),sim,nao)"

$(FFX_EMBED): $(FFX_HDRS) tools/embed_ffx.py | $(OBJDIR)
	python3 tools/embed_ffx.py $(FFX_HDRS) $@

ifeq ($(HAVE_FFX),yes)
$(OBJDIR)/render_gl.o: $(FFX_EMBED)
endif

ifeq ($(HAVE_TEAR),yes)
$(TEAR_SRC) $(TEAR_HDR): $(TEAR_XML) | $(OBJDIR)
	wayland-scanner private-code   $(TEAR_XML) $(TEAR_SRC)
	wayland-scanner client-header  $(TEAR_XML) $(TEAR_HDR)

$(OBJDIR)/tearing-control-v1-protocol.o: $(TEAR_SRC)
	$(CC) $(ALL_CFLAGS) -w -c $< -o $@

$(OBJDIR)/tearing.o: $(TEAR_HDR)
endif

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(ALL_CFLAGS) -MMD -MP -c $< -o $@

$(OBJDIR):
	@mkdir -p $(OBJDIR)

run: $(BIN)
	./$(BIN) --hud

ICON_SIZES = 256 128 64 48 32

# Regera a logo (PNGs + SVG). Nao roda sozinho: os arquivos sao versionados.
icon:
	python3 packaging/make-icon.py

# atalho no menu + icones. Usado pelos dois tipos de instalacao.
install-desktop:
	@mkdir -p $(PREFIX)/bin $(PREFIX)/share/applications \
	          $(PREFIX)/share/icons/hicolor/scalable/apps
	install -m644 vcap.desktop $(PREFIX)/share/applications/vcap.desktop
	@for n in $(ICON_SIZES); do \
	    d=$(PREFIX)/share/icons/hicolor/$${n}x$${n}/apps; \
	    mkdir -p $$d; \
	    install -m644 packaging/icons/$${n}x$${n}.png $$d/vcap.png; \
	done
	install -m644 packaging/vcap.svg \
	    $(PREFIX)/share/icons/hicolor/scalable/apps/vcap.svg
	-@gtk-update-icon-cache -qtf $(PREFIX)/share/icons/hicolor 2>/dev/null || true
	-@update-desktop-database -q $(PREFIX)/share/applications 2>/dev/null || true

# Instalacao normal: o binario compilado aqui, usando as libs do sistema.
install: $(BIN) install-desktop
	install -m755 $(BIN) $(PREFIX)/bin/$(BIN)
	@echo "==> instalado em $(PREFIX)/bin/$(BIN) (+ atalho e icone no menu)"

# Instalacao do AppImage: para distro atomica (Bazzite, Silverblue, Kinoite)
# ou qualquer host sem as libs de desenvolvimento. O AppImage vai para
# $(APPDEST) e $(PREFIX)/bin/vcap vira um wrapper que o chama.
install-appimage: $(APPIMG) install-desktop
	@mkdir -p $(APPDEST)
	install -m755 $(APPIMG) $(APPDEST)/$(APPIMG)
	@printf '%s\n' \
	  '#!/bin/sh' \
	  '# wrapper do vcap (AppImage). O runtime do AppImage monta a imagem' \
	  '# com FUSE; sem fusermount no host, cai para extrair-e-rodar, que' \
	  '# funciona igual e so demora um pouco mais para abrir.' \
	  'APP="$(APPDEST)/$(APPIMG)"' \
	  'if command -v fusermount3 >/dev/null 2>&1 || \' \
	  '   command -v fusermount  >/dev/null 2>&1; then' \
	  '    exec "$$APP" "$$@"' \
	  'fi' \
	  'exec "$$APP" --appimage-extract-and-run "$$@"' \
	  > $(PREFIX)/bin/$(BIN)
	@chmod 755 $(PREFIX)/bin/$(BIN)
	@echo "==> AppImage instalado em $(APPDEST)/$(APPIMG)"
	@echo "    comando: $(PREFIX)/bin/$(BIN)   (+ atalho e icone no menu)"

uninstall:
	rm -f $(PREFIX)/bin/$(BIN) $(PREFIX)/share/applications/vcap.desktop
	rm -f $(PREFIX)/share/icons/hicolor/scalable/apps/vcap.svg
	rm -f $(APPDEST)/$(APPIMG)
	@for n in $(ICON_SIZES); do \
	    rm -f $(PREFIX)/share/icons/hicolor/$${n}x$${n}/apps/vcap.png; \
	done
	-@rmdir $(APPDEST) 2>/dev/null || true

appdir: $(BIN)
	./packaging/make-appimage.sh --appdir-only

$(APPIMG): $(BIN) packaging/make-appimage.sh packaging/vcap.png
	./packaging/make-appimage.sh

appimage: $(APPIMG)

clean:
	rm -rf $(OBJDIR) $(BIN) AppDir vcap-*.AppImage

info:
	@echo "SRCS      = $(SRCS)"
	@echo "CFLAGS    = $(ALL_CFLAGS)"
	@echo "LIBS      = $(ALL_LIBS)"

-include $(OBJS:.o=.d)
