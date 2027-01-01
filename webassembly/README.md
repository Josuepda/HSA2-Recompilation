# Hitman 2: Silent Assassin — Open x64 Static Recompilation

Projeto de código aberto (**GNU GPLv3**) que realiza a recompilação estática em linguagem **C11** e modernização para **Windows x64 (64 bits)** de *Hitman 2: Silent Assassin* (IO Interactive, 2002 — **Glacier 1 Engine**).

> **AVISO LEGAL (BYOG — Bring Your Own Game):** Este repositório **NÃO inclui, NÃO empacota e NÃO redistribui** executáveis, modelos, texturas, áudios ou quaisquer dados proprietários do jogo original. O utilizador deve possuir uma cópia legítima de *Hitman 2: Silent Assassin* e copiar manualmente os arquivos originais para a subpasta `game_files/`.

> **⚠️ WARNING — Steam Version NOT Supported:** This project **does NOT support the Steam version** due to **SteamStub DRM** (PE `.bind` section). Use a **DRM-Free** edition (e.g., **GOG** or **Retail DRM-Free**).

---

## Principais Funcionalidades Entregues

1. **Recompilação Estática em C11 Exposta e Auditável (`src/recomp/`):**
   - Gerador estático `tools/recompiler/hm2_recomp_gen.py` baseado em `iced-x86` que analisa `hitman2.exe` e `RenderOpenGL.dll`, recupera **5.922 funções**, demangla os **679 símbolos C++ exportados**, mapeia as **336 classes `Z*_ClassInfo`** e emite código C11 auditável em `src/recomp/gen/`, com despacho nativo a **135–148+ FPS** em todas as 39 cenas da campanha.
2. **Binários Nativos Windows x64 (`PE32+` 64-bit) e Compatibilidade Multi-Versão:**
   - `hm2_launcher.exe` e `hm2_recomp.exe` compilados nativamente para `x86_64` com Arena Virtual de 4 GB (`VirtualAlloc`) preservando compatibilidade binária com ponteiros de 32 bits internos da Glacier 1.
   - **Pattern Scanning dinâmico** de assinaturas de bytes nos cabeçalhos/seções `.text` de `hitman2.exe` e `RenderOpenGL.dll` e validador multi-versão para edições **DRM-Free** (`Retail 1.00 DRM-Free`, `Retail 1.01 Build 275`, `Retail 1.02 Build 277` e `GOG`), rejeitando binários protegidos por DRM (`SecuROM`, `SafeDisc`, `SteamStub`) ou corrompidos.
3. **Três Backends Gráficos Modernos Selecionáveis no Launcher:**
   - **Direct3D 11** (`src/render/hm2_gfx_d3d11.c` — ~148 FPS)
   - **OpenGL 3.3+** (`src/render/hm2_gfx_opengl.c` — ~141 FPS)
   - **Vulkan 1.x** (`src/render/hm2_gfx_vulkan.c` — carregamento dinâmico `vulkan-1.dll`, zero dependência de SDK externo — ~135 FPS)
4. **Suporte Nativo a 1920x1080+, Widescreen Hor+, Resize em Tempo Real e Áudio 3D Limpo:**
   - Resoluções Full HD (`1920x1080`), 2K, 4K e Ultrawide `21:9`, modos *Borderless Fullscreen*, *Windowed* e *Fullscreen* (`F11`), cálculo automático de FOV **Hor+** (`Auto` / `16:9` / `21:9` / `4:3 Pillar`) e multiplicador configurável de **Escala de HUD** (`75%` a `200%` ou teclas `F6`/`F7`).
   - Áudio 3D DirectSound8/WASAPI com sincronização de volume de música/SFX e decodificação Ogg Vorbis limpa (`0%` clipping).
5. **Launcher Multilíngue (6 Idiomas) e Localização Externa UTF-8 do Jogo:**
   - **Launcher (`hm2_launcher.exe`):** interface traduzida em **6 idiomas** (`English`, `Português`, `Français`, `Español`, `Italiano`, `Deutsch`) com seletor automático na primeira execução e troca ao vivo nas configurações (persistido em `user_data/hm2_config.ini`).
   - **Jogo (`locales/`):** **Inglês Original (`en`)** + 5 traduções latinas externas com 100% de paridade (`2.307` chaves cada): `pt.json`, `es.json`, `fr.json`, `de.json` e `it.json`. Para adicionar idiomas não-romanos, consulte `locales/README_IDIOMAS_NAO_ROMANOS.md`.
6. **Arquitetura de Mods Independentes em `.dll` + Overlay VFS (`mods/`):**
   - API pública versionada em `include/hm2/hm2_mod_api.h` (`HM2_MOD_API_VERSION = 1`), com hooks de frame, jogador, câmera, inventário, física e desenho de HUD, além de guia e template em `mods/README_MODS.md`.
   - Mods ficam 100% isolados em `mods/<nome>/` e só carregam quando ativados no Launcher (exemplo incluído: `mods/noclip_alt/noclip_alt.dll`).
   - O Virtual File System (`src/vfs/hm2_vfs.c`) prioriza arquivos em `mods/<nome>/` com *fallback* para `game_files/`, **sem jamais alterar os arquivos originais do jogo**.
7. **Extração de Texturas Exclusiva por Arquivos (`tools/extract_textures_to_files.py`):**
   - O Launcher **não** possui visualizador interno de mapas/texturas (dedicado exclusivamente a configurar e iniciar o jogo real). Para inspecionar texturas fora do jogo, utilize `python tools/extract_textures_to_files.py`, que exporta os pacotes `.TEX` para `.png` em `user_data/textures_files/`.

---

## Como Compilar e Executar (Windows 10 / 11 x64)

```powershell
# 1. Copie manualmente os arquivos originais do seu Hitman 2 para:
#    .\game_files\

# 2. Compile todo o projeto C11 x64 (Launcher + Recompilação + 3 Backends + Mods):
powershell -ExecutionPolicy Bypass -File .\build.ps1

# 3. Abra o Launcher x64 para validar os arquivos, escolher idioma, API gráfica e mods:
.\hm2_launcher.exe
```

---

## Estrutura de Diretórios

```text
├── LICENSE                        # Licença GNU GPLv3
├── .gitignore                     # Mantém game_files/ vazia e bloqueia binários proprietários
├── CMakeLists.txt                 # Definição CMake padrão (x64)
├── build.ps1                      # Script de compilação paralela Windows x64
├── ROADMAP.md                     # Plano de execução e métricas verificadas (Fases 1–7)
├── game_files/                    # VAZIA na distribuição: o usuário coloca o jogo original aqui
├── mods/                          # Mods independentes (.dll + overlay VFS) + README_MODS.md
├── locales/                       # Traduções externas UTF-8 (pt, es, fr, de, it) + guia não-romano
├── include/hm2/                   # Cabeçalhos públicos C11 (incluindo hm2_mod_api.h)
├── src/
│   ├── common/                    # SHA-256, validador multi-versão/DRM e configuração
│   ├── vfs/                       # Descompressor DEFLATE/PKZIP e VFS com prioridade de mods
│   ├── formats/                   # Parsers Glacier 1 (.TEX, .PRM, .LOC, .WHD, .ZGF, .GMS)
│   ├── i18n/                      # Motor de localização UTF-8 externo
│   ├── render/                    # HAL gráfica + Direct3D 11, Vulkan 1.x e OpenGL 3.3+
│   ├── audio/                     # Reprodutor de áudio 3D DirectSound8 / bancos .WHD/.WAV
│   ├── bridge/                    # Arena Virtual 4 GB em x64, Pattern Scanner, SEH e Thunks Win32
│   ├── recomp/                    # Núcleo x86 + hotspots dinâmicos + módulos C11 em src/recomp/gen/
│   ├── app/                       # Executável principal hm2_recomp.exe
│   └── launcher/                  # Executável hm2_launcher.exe (GUI Win32 Unicode x64 em 6 idiomas)
├── tools/
│   ├── analyze_glacier.py         # Analisador estático Fase 0 (PE, exports, classes e containers)
│   └── recompiler/hm2_recomp_gen.py # Transpilador estático x86 -> C11
└── docs/                          # Documentação arquitetural e relatórios de análise
```
