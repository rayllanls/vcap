<img src="packaging/icons/128x128.png" width="96" align="right" alt="logo do vcap">

# vcap — visualizador de placa de captura com latência mínima

Abre direto na imagem ao vivo da placa de captura (vídeo + áudio sincronizados),
sem menus, sem OBS, sem preview pesado. Feito para **jogar olhando por esta
janela**.

Plataforma: **Linux** (V4L2 + SDL2/GPU + PipeWire ou ALSA direto). ~5.500 linhas
de C, sem framework, sem runtime: um executável de ~430 KB — dos quais ~250 KB
são as fontes GLSL do FSR embutidas.

```bash
# pronto para usar, sem compilar nada
wget https://github.com/rayllanls/vcap/releases/latest/download/vcap-x86_64.AppImage
chmod +x vcap-x86_64.AppImage && ./vcap-x86_64.AppImage
```

O AppImage precisa de **glibc 2.38 ou mais nova** (Fedora 39+, Ubuntu 24.04+,
Arch, Bazzite). Em distro mais antiga, compile — são duas dependências.

## Latência medida

Placa `USB3 Video` (MACROSILICON, UVC genérica) em Ryzen 5 9600X + Radeon
RX 9070 XT, kernel 7.3.5:

| Caminho | Resultado medido |
|---|---|
| YUYV 1920x1080@60 | **60,0 fps · 17,3–17,4 ms** (captura → tela), 0 frames pulados |
| MJPG 1920x1080@60 | 60,0 fps · 18,8–19,0 ms (decode turbojpeg ≈ +1,5 ms) |
| Áudio ALSA direto `hw:3,0` → saída | buffer 12–15 ms, **0 underruns / 0 overruns**, drift corrigido ≈ 100–1500 ppm (inaudível) |

A segunda metade da cadeia, do nosso `present` até o pixel aceso, medida pelo
protocolo `presentation-time` do Wayland (o compositor devolve o instante exato,
pelo clock do hardware de vídeo) num painel de 160 Hz:

| Configuração | `present` → tela | quadros mostrados |
|---|---|---|
| em janela, vsync off | 5,84 ms | 799 de 4.411 |
| tela cheia, vsync off | 5,68 ms | 797 de 4.387 |
| tela cheia, **vsync on** | **17,06 ms** | 797 de 843 |
| tela cheia, **baixa latência** (`X`) | **≈ 0** | 4.096 de 4.344 |

O vsync custa 11,4 ms — quase três períodos de refresh. É por isso que o padrão
é `--no-vsync`. E no modo **baixa latência** o compositor para de segurar o quadro
até o vblank: os descartados caem de 3.588 para 17. O valor medido ali aparece como
negativo (−2,6 ms), o que é impossível e tem explicação: em flip assíncrono o
kernel carimba o **vblank anterior**, não o instante do flip. A faixa observada
é exatamente um período de refresh, que é a assinatura disso.

Sobre os 17,4 ms: o `uvcvideo` marca o timestamp no **início** da recepção do
quadro, e um quadro 1080p60 YUYV só termina de chegar pelo USB ~16,7 ms depois.
Ou seja, quase toda essa latência é da placa + USB; o que o programa acrescenta
(upload para a GPU + apresentação) fica **abaixo de 1 ms**. Esse é o piso físico
desta placa — nenhum software chega abaixo disso com ela. Em outra placa o número
muda; a parte que é do programa, não.

## Como funciona (as decisões que importam para latência)

**Vídeo** — `V4L2 mmap → SDL_Texture (YUY2/NV12/IYUV) → GPU`:

- Fila curta de propósito: `REQBUFS` com **3 buffers** (ajustável por `--vbufs`).
  Uma fila grande não "ajuda a suavizar", ela só guarda quadros velhos.
- `video_get()` faz `DQBUF` em laço até `EAGAIN` e usa **somente o quadro mais
  recente**, devolvendo os antigos na hora (`--no-drain` desliga).
- **Zero conversão de cor na CPU**: YUYV/UYVY/NV12 vão crus para a textura e o
  shader do SDL faz YUV→RGB na GPU.
- `--no-vsync` é o padrão (menor latência; pode causar tearing). `V` alterna.
- Loop único, sem thread de vídeo: `poll()` no fd → upload → present. Nenhum
  salto de thread entre a chegada do quadro e a tela.

**Áudio** — `captura → ring SPSC lock-free → saída`:

- Dois nós PipeWire no mesmo thread-loop RT (ou dois PCMs ALSA), com
  `PW_KEY_NODE_LATENCY = quantum/48000`.
- O clock da placa de captura e o da sua placa de som **não são o mesmo**. Em
  vez de dropar/duplicar blocos (o que estala), o leitor do ring faz
  *varispeed*: interpolação linear com razão levemente diferente de 1.0,
  controlada por uma média lenta (~3 s) da ocupação do buffer. A correção fica
  tipicamente abaixo de 0,15% (≈2 cents) — matematicamente inaudível.
- Underrun nunca corta em seco: há fade-out do último quadro.
- Mute e volume têm rampa de ~2 ms (sem clique).

## Upscale (escala de 1080p para a resolução da tela)

O sinal chega em 1080p e **sempre** é escalonado até os pixels do monitor —
a pergunta é com qual filtro. O caminho `--render gl` traz um pipeline próprio
em OpenGL onde isso é escolhível ao vivo pela tecla `F`:

| Filtro | Custo de GPU | Quando usar |
|---|---|---|
| `bilinear` | ~0 | padrão; é o que o caminho SDL faz |
| `nearest` | ~0 | escala inteira (1080p→4K é exatamente 2×), visual sem borrão |
| `catmull-rom` | ~0,05 ms | bicúbico de 9 taps; mais nítido que bilinear |
| `fsr1` | ~0,2 ms @1440p | **AMD FSR 1** (EASU + RCAS), adaptativo a bordas |

A tecla `T` troca o **alvo de render**, que é onde o upscale acontece:

- `surface` — direto no tamanho da janela (um passe a menos, o mais rápido)
- `1440p` / `2160p` — renderiza nessa resolução e depois reduz para a janela.
  Serve para quando houver um painel dessa resolução, e para experimentar
  **supersampling** (o FSR 1 trabalha no seu ponto ideal em 2× exato).

`,` e `.` ajustam o RCAS ao vivo (menor = mais nítido). O HUD (`O`) mostra o
tempo de GPU medido por `GL_TIME_ELAPSED`, para você ver o custo de cada
escolha em vez de confiar na promessa.

**O que o caminho GL muda além do filtro:**

- Upload por **PBO** com orfanamento, em vez de `SDL_UpdateTexture` — a CPU não
  espera o driver copiar os 4,1 MB do frame.
- **Conversão de cor própria**, com matriz BT.601/709 e faixa limitada
  explícitas, e reconstrução linear do croma 4:2:2 (melhor em texto colorido).
- `clamp` obrigatório para [0,1] antes do RCAS: YUV de faixa limitada produz RGB
  levemente negativo, e o RCAS devolve **NaN** com entrada negativa.

**Por que não FSR 2/3/4:** do FSR 2 em diante o algoritmo é temporal e exige
*motion vectors* e *depth buffer* do motor do jogo. Um sinal HDMI capturado é
só pixels prontos — esses dados não existem. É pelo mesmo motivo que o RSR da
própria AMD, aplicado no driver, é FSR 1. O código embutido em
[third_party/](third_party/) é o `ffx_a.h` + `ffx_fsr1.h` oficiais (MIT); a
matemática do EASU é idêntica à do FidelityFX SDK atual, que só renomeou as
variáveis.

### Autoteste

```bash
./vcap --selftest
```

Compila todos os shaders (inclusive os ~250 KB do FSR), roda um frame sintético
pelo pipeline inteiro — conversão de cor contra uma referência de CPU,
orientação, os quatro filtros e os dois modos de alvo até o framebuffer da
janela — e confere a geometria da barra de controles (cada botão dentro da
barra, sem sobreposição, o clique acertando o controle certo e a escala do
volume) em sete tamanhos de janela, de 320x200 a 3840x2160. **Não usa a placa de
captura e não abre janela visível**, então dá para conferir uma build enquanto o
dispositivo está em uso.

Para o que o autoteste não alcança — as teclas — existe `--press`, que aperta
sozinho a sequência que você der, uma tecla a cada 400 ms, com os avisos saindo
no terminal:

```bash
./vcap -f --press "xxfft"      # liga e desliga baixa latência, dois filtros, alvo
```

Foi assim que apareceram dois defeitos que nenhum teste de unidade pegaria: o
volume mostrando `99%` quando estava exatamente em 100% (truncamento em vez de
arredondamento) e a mensagem errada ao ligar baixa latência em janela.

## Logo

<img src="packaging/icons/64x64.png" width="64" alt="">
<img src="packaging/icons/48x48.png" width="48" alt="">
<img src="packaging/icons/32x32.png" width="32" alt="">

Quatro cantos de enquadramento — o que a placa captura — em volta de um play
sólido, em ciano→verde-água sobre fundo escuro. Os cantos dão uma silhueta que
continua legível a 32 px, que é onde um ícone costuma virar borrão.

```bash
make icon          # regera tudo a partir de packaging/make-icon.py
```

O gerador é Python puro, sem dependência nenhuma: descreve a marca como campos
de distância (SDF) e rasteriza **cada tamanho direto do vetor**, com
supersampling — nenhum tamanho é redução de outro. Da mesma geometria ele
também escreve [packaging/vcap.svg](packaging/vcap.svg), para onde precisar de
vetor. Os arquivos são versionados, então compilar não exige rodar o gerador.

| Arquivo | Uso |
|---|---|
| `packaging/vcap.png` | 256x256, o que o AppImage mostra |
| `packaging/icons/{256,128,64,48,32}.png` | tema de ícones do sistema |
| `packaging/vcap.svg` | vetor, para README e divulgação |

`make install` instala todos em `hicolor` e atualiza o cache de ícones.

## Dependências

Obrigatório: `gcc`, `make`, `pkg-config`, **SDL2**.
Opcional (detectado automaticamente): **libpipewire-0.3**, **alsa-lib**,
**libturbojpeg** (necessário só para placas que entregam MJPEG),
**wayland-client** + **wayland-protocols** + `wayland-scanner` (para o modo
tearing). O `make` imprime o que achou; o que faltar simplesmente não entra.

```bash
# Fedora / Nobara
sudo dnf install gcc make pkgconf-pkg-config SDL2-devel pipewire-devel \
                 alsa-lib-devel turbojpeg-devel

# Debian / Ubuntu / Pop!_OS
sudo apt install build-essential pkg-config libsdl2-dev libpipewire-0.3-dev \
                 libasound2-dev libturbojpeg0-dev

# Arch / Manjaro / SteamOS (dev container)
sudo pacman -S base-devel sdl2 libpipewire alsa-lib libjpeg-turbo
```

**Distros atômicas (Bazzite, Silverblue, Kinoite):** compile dentro de um
`distrobox`/`toolbox` Fedora e exporte o binário para o host:

```bash
distrobox create -n dev -i registry.fedoraproject.org/fedora:latest
distrobox enter dev -- bash -c 'sudo dnf -y install gcc make pkgconf-pkg-config \
  SDL2-devel pipewire-devel alsa-lib-devel turbojpeg-devel && cd '$PWD' && make'
distrobox-export --bin $PWD/vcap          # ou: make install
```

> Compilar de dentro do Flatpak do VS Code funciona, mas **não execute por ali**:
> o sandbox não expõe o socket nativo do PipeWire (foi por isso que, nos testes,
> o áudio caiu automaticamente para ALSA direto). Rode no host.

## AppImage (um arquivo, clica e roda)

```bash
make appimage          # gera vcap-x86_64.AppImage
chmod +x vcap-x86_64.AppImage
./vcap-x86_64.AppImage
```

O script [packaging/make-appimage.sh](packaging/make-appimage.sh) compila, monta
o `AppDir`, empacota as bibliotecas e chama o `appimagetool` (baixando-o em
`packaging/.cache/` na primeira vez). Para testar o conteudo sem gerar o
arquivo final: `make appdir && ./AppDir/AppRun`.

**O que vai dentro** (~6 MB):

| Empacotado | Deixado para o host | Por quê |
|---|---|---|
| `libSDL2-2.0.so.0` | — | versão garantida (texturas NV12/YUY2) |
| `libpipewire-0.3.so.0` + módulos do cliente + plugins SPA + `client.conf` | — | cliente auto-contido; o protocolo é compatível com qualquer servidor PipeWire |
| `libturbojpeg.so.0` | — | nem toda distro instala por padrão |
| `libasound.so.2` (só como *fallback*) | **preferida a do host** | os plugins ALSA (`default` → PipeWire/Pulse) moram no host; o `AppRun` só usa a cópia do bundle se o sistema não tiver nenhuma |
| — | `libGL`, `libEGL`, `libX11`, `libwayland-*`, `libdrm`, `libc` | acopladas aos drivers e ao kernel do host — empacotar quebra aceleração |

Isso funciona porque o SDL2 e o libpipewire usados aqui têm **apenas `libc` como
dependência direta**: Wayland, X11, OpenGL e ALSA são carregados por `dlopen` em
tempo de execução, sempre do sistema.

O `AppRun` exporta `SPA_PLUGIN_DIR`, `PIPEWIRE_MODULE_DIR` e
`PIPEWIRE_CONFIG_DIR` apontando para o bundle, para o cliente PipeWire achar os
próprios módulos.

**Detalhes de execução:**

- Se o AppImage não abrir com erro de *fuse*, use
  `./vcap-x86_64.AppImage --appimage-extract-and-run` (ou instale `fuse`/`fuse-libs`).
- A configuração continua indo para `~/.config/vcap/config`, fora do bundle.
- **glibc:** um AppImage só roda em hosts com glibc **igual ou mais nova** que a
  da máquina onde foi gerado. O AppImage publicado nos *releases* exige **2.38**
  (`objdump -T vcap | grep GLIBC_` mostra o piso de qualquer build). Para alcançar
  distros mais antigas, gere dentro de um container velho
  (`docker run -v $PWD:/s -w /s ubuntu:22.04`, instalando as `-dev` do
  [Dependências](#dependências)).

## Compilar e usar

```bash
make                 # compila (mostra quais backends foram detectados)
make native          # idem, com -march=native
./vcap               # clicou, abriu, jogou
./vcap --list        # lista placas de vídeo, formatos e dispositivos de áudio
```

### Instalar no menu do sistema

Um AppImage, por desenho, **não instala**: é um arquivo que roda e pronto, sem
atalho e sem ícone. Para ter as duas coisas, escolha um dos alvos — os dois são
em `~/.local`, sem `sudo`, e `make uninstall` desfaz:

| Alvo | Instala | Quando usar |
|---|---|---|
| `make install` | o binário compilado aqui | distro comum, com SDL2 e PipeWire no sistema |
| `make install-appimage` | o AppImage + um wrapper | **distros atômicas** (Bazzite, Silverblue, Kinoite) ou qualquer host sem as libs |

Os dois instalam o `vcap.desktop` e a logo em cinco tamanhos, então o programa
aparece no menu com ícone. O `install-appimage` guarda o AppImage em
`~/.local/lib/vcap/` e põe em `~/.local/bin/vcap` um wrapper que testa se o host
tem `fusermount` e, se não tiver, chama o AppImage com
`--appimage-extract-and-run` — sem isso ele falharia em silêncio quando chamado
pelo menu.

Sem argumento nenhum ele: detecta a placa de captura (ignora loopbacks como a
câmera virtual do OBS), escolhe o formato nativo de menor custo, escolhe o áudio
**da própria placa** por heurística de nome, e lembra tudo em
`~/.config/vcap/config` para a próxima vez. `--reset` ignora e reescreve.

### Mouse (barra de controles)

Mexer o mouse sobre a janela faz aparecer, embaixo e no centro, uma barra com
**mudo, volume, tela cheia e indicadores**. Ela desaparece sozinha depois de
2,2 s sem movimento — e não desaparece enquanto o ponteiro estiver sobre ela ou
você estiver arrastando o volume. Em tela cheia o cursor do mouse some junto com
a barra.

| Mouse | Ação |
|---|---|
| mexer | mostra a barra |
| clicar/arrastar no slider | volume de 0 a 200% (encaixa em 100%) |
| roda do mouse | volume, em passos de 5% |
| duplo-clique na imagem | tela cheia ↔ janela |

A barra só é desenhada quando está visível: no estado normal de jogo o custo é
zero, e visível são ~30 retângulos por frame no mesmo caminho do HUD.

### Teclas

Tudo que está na barra também tem tecla — ela não substitui nada.

| Tecla | Ação |
|---|---|
| `F11` / `Alt+Enter` / duplo-clique | tela cheia borderless ↔ janela |
| `Esc` | sair da tela cheia |
| `R` | recarregar placa e áudio (sinal mudou de resolução, cabo reconectado) |
| `M` | mudo · `+` / `-` volume |
| `C` | próxima placa de captura · `A` próxima entrada · `S` próxima saída |
| `O` | indicadores (fps, latência, buffer, drift, underruns) |
| `V` | vsync on/off · `X` baixa latência (Wayland, tela cheia) · `Z` proporção ↔ esticar |
| `F` | próximo filtro de escala · `T` alvo de render · `,` `.` nitidez do RCAS |
| `[` / `]` | menos / mais buffer de áudio (2 ms por toque, aplica na hora) |
| `F5` | zerar picos · `Q` sair |

### Opções principais

```
    --render auto|gl|sdl     --filter bilinear|nearest|catmull-rom|fsr1
    --target surface|1440p|2160p                 --sharpness 0.25
    --selftest
-d, --device /dev/videoN     --size 1920x1080    --fps 60
    --format YUYV|MJPG|NV12  --vbufs 3           --no-drain
    --vsync / --no-vsync     --low-latency / --no-low-latency
    --yuv auto|601|709|jpeg
-f, --fullscreen             --stretch           --hud    --stats
    --audio auto|pipewire|alsa|none
    --audio-in NOME          --audio-out NOME
    --audio-quantum 256      --audio-ms 14       --gain 1.0   --mute
-l, --list                   --reset             -h, --help
    --selftest               --press TECLAS
```

`--stats` imprime uma linha por segundo no terminal — é a forma mais rápida de
medir o efeito de cada ajuste abaixo.

## Extraindo o último milissegundo

Os parafusos estão todos em poucos lugares:

**1. Fila de vídeo** — `--vbufs` (padrão 3). Com `--vbufs 2` o driver fica com o
mínimo possível; se aparecerem `pulados` ou fps instável no `--stats`, volte
para 3. Código: `REQBUFS` em [src/video_v4l2.c](src/video_v4l2.c) e o laço de
descarte em `video_get()` do mesmo arquivo.

**2. Formato** — prefira sempre **YUYV** (ou NV12/UYVY) a **MJPG**: MJPEG custa
~1,5 ms de decode por quadro e artefatos de compressão. Veja a ordem de
preferência no vetor `pref[]` de [src/video_v4l2.c](src/video_v4l2.c).

**3. Caminho de render** — `--render gl` (padrão) usa o pipeline próprio;
`--render sdl` volta ao caminho original se algo parecer errado. Os dois
mostram a mesma métrica `lat`, então dá para comparar direto.

**4. Apresentação** — o maior ganho isolado que sobrou, e ele não está no
caminho do vídeo: está entre o `present` e o monitor.

- `--no-vsync` (padrão) apresenta no instante em que o quadro chega. Ligar o
  vsync (`V`) custou **11,4 ms** na medição acima. Só ligue se o tearing
  incomodar mais que o atraso.
- `--low-latency` ou a tecla `X` (Wayland, em tela cheia) pede ao compositor
  para **não esperar o vblank**: vale até um período de refresh inteiro — 5,7 ms
  a 160 Hz, 16,7 ms a 60 Hz. O mecanismo por trás chama-se *tearing* (o nome
  técnico, aceito como `--tearing`), porque o preço de não esperar é uma linha
  de corte quando a imagem muda muito entre dois quadros. O SDL2 não implementa esse protocolo, então o vcap
  fala direto com o compositor ([src/tearing.c](src/tearing.c)); fora do Wayland
  ou em compositor sem `wp_tearing_control_v1` vira no-op e o HUD diz o porquê.
  Em janela o pedido fica registrado mas sem efeito: compositores só rasgam a
  composição de uma superfície em tela cheia.
- No X11 o programa já pede bypass do compositor
  (`SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR`). Alternativa radical:
  `gamescope -f --immediate-flips -- vcap`.

Para comparação, o `memcpy` do quadro para a GPU — o candidato óbvio a
otimização — custa **0,168 ms** medidos com cache frio. O tearing rende 33 vezes
mais, por muito menos trabalho. Vale medir antes de otimizar.

**5. Quantum de áudio** — `--audio-quantum` (padrão 256 = 5,3 ms por período).
Com PipeWire, 128 ou 64 são viáveis e tiram ~2–5 ms; vale também baixar o
quantum global do servidor:

```bash
pw-metadata -n settings 0 clock.force-quantum 128   # volte com 0 para liberar
```

No backend ALSA o período vem de `setup_pcm()` em
[src/audio_alsa.c](src/audio_alsa.c) (3 períodos por buffer).

**6. Buffer-alvo do ring** — `--audio-ms` (padrão 14) ou as teclas `[` e `]` ao
vivo. Baixe até pouco antes de aparecerem `ur` (underruns) no HUD, e suba 2 ms.
Com PipeWire no host, 8–10 ms costuma ser estável.

**7. Agressividade da correção de drift** — constantes em `drift_update()` de
[src/audio.h](src/audio.h): a média (`0.002`), o ganho (`0.01`) e o limite
(`±0.3%`). Só mexa se o `drift` no HUD ficar colado no limite — aí o problema
provavelmente é outro (CPU governor, dispositivo errado).

**8. ALSA direto, sem servidor de som** — o caminho mais curto possível:

```bash
./vcap --audio alsa --audio-in hw:3,0 --audio-out hw:2,0
```

O PipeWire solta o dispositivo quando ele fica ocioso; se der
`Device or resource busy`, feche o que estiver usando a placa (OBS, por exemplo)
ou use `--audio pipewire`. Para prioridade de tempo real nas threads de áudio
(o programa já tenta `SCHED_FIFO`), garanta
`@audio - rtprio 95` em `/etc/security/limits.d/` e seu usuário no grupo
`audio` — sem isso a tentativa falha silenciosamente e tudo roda em prioridade
normal (o que já funcionou bem nos testes).

**9. Sistema** — `cpupower frequency-set -g performance` e, se possível, a placa
em uma porta **USB 3 ligada direto ao chipset** (sem hub) reduzem picos de
latência bem mais que qualquer ajuste de software.

## Problemas comuns

| Sintoma | Causa / solução |
|---|---|
| `SEM SINAL` + `Device or resource busy` | outro programa (OBS, navegador) está com a placa. Feche e aperte `R`. |
| `SEM SINAL` + `STREAMON` falhou | não há sinal na entrada HDMI, ou o console está em um modo que a placa não aceita. |
| Imagem abre em 1440p30 | a placa anuncia 2560x1440@30; force o que você quer: `--size 1920x1080 --fps 60`. |
| Cores lavadas ou escuras demais | `--yuv 709` (HD), `--yuv 601` (SD) ou `--yuv jpeg` (faixa cheia). |
| Áudio do microfone em vez da placa | `A` cicla as entradas, ou `--audio-in` com o nome exato do `--list`. |
| `ur` subindo no HUD | `]` para subir o buffer-alvo, ou `--audio-quantum 256`/`512`. |
| Som some depois de trocar de saída | `R` recarrega; se a saída não existir mais, `--reset`. |

## Estrutura

| Arquivo | Conteúdo |
|---|---|
| [src/main.c](src/main.c) | janela, loop de apresentação, teclado/mouse, HUD, CLI |
| [src/video_v4l2.c](src/video_v4l2.c) | captura V4L2, escolha de formato, decode MJPEG |
| [src/audio.h](src/audio.h) | interface de áudio + controlador de drift |
| [src/ring.h](src/ring.h) | ring buffer SPSC lock-free + leitura varispeed |
| [src/audio_pipewire.c](src/audio_pipewire.c) | backend PipeWire (2 streams RT) |
| [src/audio_alsa.c](src/audio_alsa.c) | backend ALSA direto (2 threads) |
| [src/settings.c](src/settings.c) | persistência da última configuração |
| [src/font.c](src/font.c) | fonte bitmap 3x5 embutida (HUD sem SDL_ttf) |
| [src/osd.c](src/osd.c) | barra de controles do mouse (layout, cliques, ícones, autoteste) |
| [src/render.h](src/render.h) | interface dos backends de apresentação |
| [src/render_gl.c](src/render_gl.c) | caminho OpenGL: PBO, conversão de cor, filtros, FSR 1, autoteste |
| [src/render_sdl.c](src/render_sdl.c) | caminho SDL_Renderer (fallback) |
| [src/gl_api.c](src/gl_api.c) | carregamento das funções GL via SDL |
| [src/tearing.c](src/tearing.c) | `wp_tearing_control_v1` direto no compositor Wayland |
| [third_party/](third_party/) | `ffx_a.h` + `ffx_fsr1.h` da AMD (MIT) |
| [packaging/make-appimage.sh](packaging/make-appimage.sh) | monta o AppDir e gera o AppImage |
| [packaging/make-icon.py](packaging/make-icon.py) | gera a logo: PNGs em 5 tamanhos + SVG, sem dependências |

## Licença

MIT — veja [LICENSE](LICENSE).

O FSR 1 em [third_party/](third_party/) é da AMD, também MIT, incluído sem
modificação ([LICENSE-FidelityFX.txt](third_party/LICENSE-FidelityFX.txt)).
