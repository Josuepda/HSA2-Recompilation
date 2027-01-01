# Hitman 2: Silent Assassin — Port Nativo Android em C11 (OpenGL ES 3.2 & Vulkan 1.1+)

Este diretório (`Port Android C/`) refaz do zero o port móvel que antes usava WebAssembly/WebView, substituindo-o por um **port nativo puro em C11 (Android NDK `arm64-v8a`)** otimizado especificamente para:
- **RAM livre limitada (~1,3 GB livres / 4 GB totais, Android 13)**
- **CPU MediaTek MT6833P** (Dimensity 700 / 6020 — 2× Cortex-A76 big + 6× Cortex-A55 LITTLE)
- **GPU ARM Mali-G57 MC2** (arquitetura Valhall Tile-Based Rendering)

> **⚠️ WARNING — Steam Version NOT Supported:** This Android port **does NOT support the Steam version** because its `hitman2.exe` uses **SteamStub DRM** (PE `.bind` section). For legal compliance, this project does not remove or bypass DRM. Please use a **DRM-Free** edition (such as **GOG** or **Retail DRM-Free**).

---

## Principais Melhorias vs. Port WebAssembly

1. **Zero MEMFS — Jogo Dividido por Partes / Cenas em Streaming Direto do Armazenamento:**
   - No WASM, os ~490 MB de `game_files/` ficavam duplicados na RAM JS/MEMFS.
   - No port nativo C11:
     - **0 MB** de arquivos do jogo mantidos permanentemente na RAM (`hm2_vfs.c` lê apenas o índice Central Directory do `.ZIP`, poucos KB, e faz streaming sob demanda via `fseek`/`fread`).
     - Patch de tradução `.LOC` / mods faz streaming em blocos de 64 KB diretamente para `user_data/scene_patch_cache.zip` (**pico < 128 KB de RAM** em vez de 80–100 MB!).
     - **Gestor de Memória Particionado (`hm2_mobile_mem.c`):** divide o orçamento em 4 partições (`Engine Core`, `Active Scene`, `Audio Stream`, `GPU Textures`). A cada transição de cena/missão (`MainMenu` ↔ `C1-1` ↔ `C2-1`...), purga automaticamente caches antigos e devolve todas as páginas físicas livres da Arena ao kernel Android via **`madvise(MADV_DONTNEED)`**!
     - Hook direto no **`Activity.onTrimMemory()`** do Android 13 para prevenir encerramento pelo LMK (*Low Memory Killer*).

2. **Backend Gráfico Duplo Nativo para ARM Mali-G57 MC2 (`hm2_gl1_mobile.c`):**
   - **OpenGL ES 3.2 (`hm2_gl1_gles32.c`):**
     - 4 shaders `#version 320 es` especializados (Opaque vs AlphaTest separados para preservar **Early-Z / HSR** da Valhall + `mediump`/FP16 nos fragmentos).
     - `glInvalidateFramebuffer(GL_DEPTH, GL_STENCIL)` antes de cada `eglSwapBuffers()` para zerar writeback de depth para LPDDR4X.
     - Conversão automática de texturas opacas (DXT1/RGB888) para **`GL_RGB565`** (**-50% de VRAM e largura de banda**).
     - Escalonamento dinâmico de resolução em FBO dedicado se o SoC aquecer.
   - **Vulkan 1.1+ (`hm2_gl1_vulkan_android.c`):**
     - Pipeline gráfico Vulkan real com shaders SPIR-V 1.0 validados (`include/hm2/hm2_vk_shaders_spv.h` + fontes GLSL 450 em `shaders/`).
     - **Depth transiente preguiçoso (`VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT` + `VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT` + `STORE_OP_DONT_CARE`)**: 0 bytes de DRAM física para o Z-buffer na Mali-G57!
     - **Pré-rotação de Swapchain** (`surfaceCaps.currentTransform`) aplicada na matriz MVP para scanout zero-copy no DPU MediaTek.
     - **`VkPipelineCache` persistente** em disco (`user_data/mali_vk_pipeline.cache`) e 2 frames em voo com ring buffers mapeados persistentemente.
     - Fallback automático e transparente para OpenGL ES 3.2 se algum driver Vulkan falhar.

3. **Otimizações MediaTek MT6833P (`hm2_mediatek_opt.c`) & Áudio Nativo (`hm2_dsound_android.c`):**
   - Descoberta automática da topologia big.LITTLE (`/sys/devices/system/cpu/cpu*/cpufreq/cpuinfo_max_freq`).
   - Thread principal do jogo/render fixada nos **2 núcleos big (Cortex-A76)** via `sched_setaffinity()`.
   - Mixer de áudio **Android AAudio** (`libaaudio.so`, baixa latência) e threads auxiliares fixados nos **6 núcleos LITTLE (Cortex-A55)**.
   - Rotinas SIMD **ARM64 NEON** (`mat4_mul`, `BGRA->RGBA`, `RGBA->RGB565`, soft-clip de áudio).
   - Monitor térmico (`/sys/class/thermal`) que ajusta suavemente escala de renderização antes do thermal throttling.
   - Suporte opcional a **Recompilação Estática C11 (`-DHM2_ENABLE_STATIC_RECOMP=ON`)** usando os 20 arquivos em `../Port WebAssembly/HSA2 1.0 - Open Source/src/recomp/gen/` para 5×–15× mais desempenho de CPU no Cortex-A76!

---

## Como Compilar o APK (Android Studio / NDK)

1. Instale o **Android SDK (API 34)** e o **Android NDK r26+** + **CMake 3.22.1**.
2. Abra a pasta `Port Android C/android` no Android Studio (ou rode via terminal):
   ```bash
   cd "Port Android C/android"
   ./gradlew assembleRelease
   ```
3. Para ativar a recompilação estática C11 (recomendado para Hitman 2 EU 1.02), altere em `android/app/build.gradle`:
   ```groovy
   arguments "-DHM2_ENABLE_STATIC_RECOMP=ON"
   ```
4. No celular Android 13, instale o APK e selecione a pasta original do jogo (ou `.zip`) apenas 1 vez — os arquivos ficam no armazenamento interno do app e são lidos por cena em streaming.
