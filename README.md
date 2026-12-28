<p align="center">
  <img src="assets/logo.png" alt="HSA2 Recompilation Logo" width="180" />
</p>

<h1 align="center">Hitman 2: Silent Assassin — Open-Source C11 Recompilation (Multi-Platform)</h1>

<p align="center">
  <a href="https://github.com/Josuepda/HSA2-RECOMPILATION/releases"><b>⬇ Baixar Releases (APK Android + ZIP Windows / Linux / WebAssembly)</b></a>
</p>

Recompilação estática e runtime **100% open-source (GPL-3.0-or-later)** de *Hitman 2: Silent Assassin* para **Windows**, **Linux**, **WebAssembly** e **Android (ARM64)**, com suporte completo a controles físicos **Xbox**, **PlayStation (DualShock / DualSense)** e **Genéricos USB / Bluetooth HID** em todas as plataformas.

> **Desenvolvimento assistido por IA:** Este projeto foi desenvolvido com o auxílio do **Google Antigravity** utilizando **Inteligência Artificial**, com os modelos **Neon**, **Argon** e **Carbon**.

> **Aviso Legal (BYOG — Bring Your Own Game):** Este repositório contém **apenas código-fonte open-source**. Nenhum arquivo proprietário do jogo original (`hitman2.exe`, DLLs originais, `streams.wav`, fases `.ZIP`, texturas ou áudios) é distribuído aqui. Você deve fornecer seus próprios arquivos legais do jogo original na pasta `game_files/`.

---

## Estrutura do Repositório

| Pasta | Descrição |
|---|---|
| [`windows/`](windows/) | Código-fonte C11 nativo Windows x64 (Direct3D 11 / Vulkan / OpenGL) + Launcher Win32 com configuração de controles |
| [`linux/`](linux/) | Código-fonte C11 nativo Linux x86_64 (OpenGL + SDL2 dinâmico) + Launcher GTK3 com configuração de controles |
| [`webassembly/`](webassembly/) | Port Emscripten / WebGL 2.0 + Launcher Web com suporte a controles (W3C Gamepad API) |
| [`android/`](android/) | Port nativo Android C11 (ARM64 / NDK / Vulkan 1.1+ & GLES 3.2) + Launcher Android com suporte a controles |
| [`packages/`](packages/) | Pacotes prontos por plataforma (APK Android direto + pacotes `.zip` de Windows, Linux e WebAssembly) |
| [`CREDITS_GAMEPAD_LIBS.md`](CREDITS_GAMEPAD_LIBS.md) | Créditos completos e licenças de todas as bibliotecas open-source de controles utilizadas |

---

## Pacotes Disponíveis (`packages/`)

- **Android v1.0.1 (APK direto):** [`packages/android/HSA2-Android-ARM64-release.apk`](packages/android/HSA2-Android-ARM64-release.apk)
- **Linux (ZIP):** [`packages/linux/HSA2_Linux_OpenSource.zip`](packages/linux/HSA2_Linux_OpenSource.zip)
- **Windows (ZIP):** [`packages/windows/HSA2_Windows_OpenSource.zip`](packages/windows/HSA2_Windows_OpenSource.zip)
- **WebAssembly (ZIP):** [`packages/webassembly/HSA2_WebAssembly_OpenSource.zip`](packages/webassembly/HSA2_WebAssembly_OpenSource.zip)

---

## Atualização — Android v1.0.1 (Suporte a Vulkan 1.1+ Refeito)

O backend **Vulkan 1.1+** nativo do port Android (`arm64-v8a`) foi refeito e estabilizado para GPUs móveis (como ARM Mali-G57 MC2):

- **Correção de winding e culling (`VK_FRONT_FACE_COUNTER_CLOCKWISE`):** corrigida a inversão de backface culling sob pré-rotação DPU, restaurando terreno/chão, skybox, menus 2D/HUD, paredes internas e faces de personagens.
- **Transições e telas de carregamento:** suporte a frames apenas com `glClear` (eliminando telas brancas congeladas entre cutscenes e fases) e proteção de estado de culling em `glDrawPixels`.
- **Descritores imutáveis e aposentadoria diferida de texturas:** UBO dinâmico compartilhado (até 16.384 draws/frame), `VkDescriptorSet` imutáveis por combinação de sampler sem `vkDeviceWaitIdle` mid-frame, e fila de descarte seguro sincronizada por `VkFence`.
- **Swapchain e ciclo de vida Android:** suporte limpo a `surfaceDestroyed`/`surfaceCreated`, tratamento correto de `VK_SUBOPTIMAL_KHR` sem reuso ilegal de semáforos, semáforos por imagem da swapchain e ring buffers ampliados (`262.144` vértices / `524.288` índices) sem fallback corrompido em draws indexados.

---

## Suporte a Controles (Gamepad)

Todas as plataformas suportam **Xbox**, **PlayStation** e **Controles Genéricos HID** com:
- Detecção automática de perfil e *hot-plugging*
- Ajuste de sensibilidade da câmera, *deadzone* radial e inversão do eixo Y
- Remapeamento completo de 16 botões diretamente nas opções de cada Launcher

Consulte [`CREDITS_GAMEPAD_LIBS.md`](CREDITS_GAMEPAD_LIBS.md) e [`android/CREDITS_GAMEPAD_LIBS.md`](android/CREDITS_GAMEPAD_LIBS.md) para os créditos das bibliotecas open-source utilizadas (`SDL_GameControllerDB`, `SDL2`, `Linux Kernel Input`, `W3C Gamepad API`, `Android AGDK`, entre outras).

---

## Idiomas e Créditos das Traduções (`locales/`)

Todos os ports (**Windows**, **Linux**, **WebAssembly** e **Android**) incluem suporte a múltiplos idiomas (`pt`, `en`, `es`, `fr`, `de`, `it`):

- **Pacotes de Idiomas (`de`, `en`, `es`, `fr`, `it`):** obtidos a partir de [PCGamingWiki — Hitman 2: Silent Assassin Language Packs](https://community.pcgamingwiki.com/files/file/3696-hitman-2-silent-assasin-language-packs/).
- **Tradução em Português (`pt.json`):** baseada no trabalho do desenvolvedor/equipe **GameVicio**, com adaptação de caracteres latinos do português para compatibilidade com a fonte e o motor do jogo.

---

## Licença

Distribuído sob a licença **GNU General Public License v3.0 (GPLv3)** — veja [`LICENSE`](LICENSE).
