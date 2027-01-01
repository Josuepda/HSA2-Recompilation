# Hitman 2: Silent Assassin — Port Nativo Linux (x86_64)

Versão adaptada nativamente para **Linux x86_64** a partir da base POSIX/C11 do projeto.

> **⚠️ WARNING — Steam Version NOT Supported:** This Linux port **does NOT support the Steam version** because its `hitman2.exe` uses **SteamStub DRM** (PE `.bind` section). Please use a **DRM-Free** edition (such as **GOG** or **Retail DRM-Free**). On desktop Linux, Steam owners can run their copy through the official Steam client with **Proton**.

## Arquitetura do Port Linux

- **Camada POSIX (`src/platform/hm2_platform_posix.c`)**: Arena virtual de 4 GB via `mmap`/`mprotect` com demand-paging por `SIGSEGV` (`src/bridge/hm2_arena_rt.c`), resolução de caminhos *case-insensitive*, `pthread` e `clock_gettime(CLOCK_MONOTONIC)`.
- **Janela & Input (`src/platform/hm2_sdl2_dyn.c`, `src/bridge/hm2_linux_bridge.c`)**: Carregamento dinâmico de `libSDL2-2.0.so.0` via `dlopen` (sem precisar de pacotes `-dev`), mapeamento de scancodes USB HID -> DirectInput (`DIK_*`), mouse relativo (`F9` alterna captura do mouse) e idioma em tempo real (`F8`).
- **Gráficos (`src/render/hm2_gl1_linux.c`)**: OpenGL 1.x Compatibility Profile nativo via `SDL_GL_CreateContext` + `libGL.so.1`, enviando as chamadas do Glacier Engine direto para a GPU com suporte a Widescreen Hor+.
- **Áudio (`src/audio/hm2_dsound_linux.c`)**: Mixer de software C11 para DirectSound8 / 3D / Notify sobre SDL2 Audio (compatível com PipeWire, PulseAudio e ALSA), com fallback silencioso se não houver dispositivo de áudio.

## Como compilar

### Opção 1 — Script direto (GCC, sem dependências `-dev`)
```bash
./build_linux.sh
```

### Opção 2 — CMake
```bash
cmake -B build_cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build_cmake -j$(nproc)
```

## Como executar

1. Copie os arquivos originais do jogo (`hitman2.exe`, `RenderOpenGL.dll`, `Scenes/`, etc.) para a pasta `game_files/`.
2. Abra o **Launcher gráfico** para configurar resolução, modo de janela, limite de FPS (60 FPS recomendado), VSync, volume, idioma e mods:
```bash
./hm2_launcher
```
Ou execute o jogo diretamente com as configurações salvas em `user_data/hm2_config.ini`:
```bash
./hm2_recomp
```

### Opções de linha de comando úteis
- `./hm2_recomp --root /caminho/para/pasta` — define um diretório raiz alternativo contendo `game_files/`.
- `./hm2_recomp --boot-test` — executa um teste automatizado de boot e gera `user_data/boot_trace_report.txt`.

## Atalhos
- **F9**: Ativar / liberar captura do mouse na janela.
- **F8**: Alternar idioma da interface.
