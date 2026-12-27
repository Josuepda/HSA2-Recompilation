# Hitman 2: Silent Assassin Recomp (C11 x64) — Roadmap de Fases

> **Objetivo:** Levar a recompilação nativa C11 x64 da engine Glacier 1 (*Hitman 2: Silent Assassin*) ao estado **100% jogável, estável e fluido (60+ FPS mínimos)** no Windows x64, mantendo `game_files/` intocado e mods 100% independentes por plugin `.dll`.

---

## Estado Atual Verificado (Base Pronta)

- **Toolchain & Build:** C11 x64 (`x86_64-w64-mingw32` via `.toolchain/w64devkit/`), compilação automatizada em `build.ps1` gerando `hm2_recomp.exe`, `hm2_launcher.exe` e plugins `mods/<id>/<id>.dll`.
- **Traduções:** 2.307 chaves completas nos 6 idiomas latinos (`en`, `pt`, `es`, `fr`, `de`, `it`) com acentuação latina, tabela hash O(1) SoA em `src/i18n/hm2_i18n.c`, *patching* multi-raiz de `.LOC` e guia de expansão para idiomas não-romanos em `locales/README_IDIOMAS_NAO_ROMANOS.md`.
- **Áudio:** `IDirectSoundNotify` (fim de repetição de falas), `IDirectSound3DBuffer` + `IDirectSound3DListener` com `DSBCAPS_MUTE3DATMAXDISTANCE` (atenuação 3D do barco em *Kirov Park*) e *refcounting* sem vazamentos em `src/bridge/hm2_win32_gl_dx.c`.
- **Carregamento & Gráficos:** Compressão S3TC/DXT por hardware, `WGL_NV_DX_interop2` *zero-copy* no D3D11, barra vermelha de carregamento restaurada, *shadowing* de estados OpenGL e *fast-paths* nativos de CPU em `src/recomp/hm2_x86_core.c` (`~37,4 FPS` estáveis em *Kirov Park Meeting*, RAM `~205 MB`).
- **Mods Independentes:** SDK em `include/hm2/hm2_mod_api.h`, carregador genérico de DLLs em `src/bridge/hm2_win32_gl_dx.c` e primeiro mod independente funcional em `mods/noclip_alt/noclip_alt.dll`.

---

## Regras Permanentes do Projeto

1. **Nunca modificar ou redistribuir arquivos de `game_files/`** (somente leitura via VFS).
2. **Não executar `git init` nem criar commits** sem autorização explícita do usuário.
3. **Não adicionar visualizador de texturas/assets ao `hm2_launcher.exe`**.
4. **Manter o projeto em C11 nativo x64** (sem migração para Rust) e **mods 100% independentes** via `include/hm2/hm2_mod_api.h` (`mods/<id>/<id>.dll`).
5. **Sempre perfilar antes de otimizar** e manter arquitetura orientada a dados (SoA, pools pré-alocados, zero `malloc`/`free` no *game loop*).

---

## Fases de Execução (Para a Próxima Sessão)

### Fase 1 — Despacho Nativo Real (60–120+ FPS em todas as fases) — Concluída
- **Problema anterior:** `hm2_rt_run_full_game` (`src/bridge/hm2_arena_rt.c`) executava o jogo pelo interpretador x86 (`src/recomp/hm2_x86_core.c`), embora os 20 módulos estáticos em `src/recomp/gen/` já existissem.
- **Tarefas:**
  - [x] Auditar e corrigir o gerador `tools/recompiler/hm2_recomp_gen.py` para garantir semântica exata de flags, x87, `switch`/*jump tables*, chamadas indiretas e retorno seguro ao interpretador (*fallback*).
  - [x] Criar tabela hash O(1) `VA -> Hm2RecompFn` a partir de `g_hm2_recomp_table[]` em `src/bridge/hm2_arena_rt.c`.
  - [x] Habilitar despacho direto para funções C11 compiladas em `src/recomp/hm2_x86_core.c` (com *fallback* automático para o interpretador), priorizando as funções mais quentes identificadas no *profiler* pós-carregamento (`0x00430A50`, `0x10006DE0`, `0x00415D60`, `0x00422920`, `0x004490B0`, `0x1002AD50`, etc.) até cobertura completa.
- **Critério de conclusão:** `C2-2/C2-2__MAIN.gms` (*Kirov Park Meeting*) rodando acima de **60 FPS estáveis** sem VSync (**144,73 FPS** em OpenGL / **154,43 FPS** em D3D11 pós-carregamento, pico ~185–209 MB RAM, `ExitCode=0`).

### Fase 2 — Estabilidade Completa das 20+ Missões e Memória — Concluída
- **Tarefas:**
  - [x] Testar inicialização e carga de todas as fases (`C0-1` até `C8-1`, *Intro*, `MainMenu`, `InventoryMenu`) e *cutscenes* (`*_CUT*.ZIP`) — **39/39 cenas aprovadas** (`5/5` Menus/Intro, `22/22` missões `__MAIN` entre `139,99–638,45 FPS` em 600M instruções, `12/12` *cutscenes* após correção + `C5-1_Briefing` em `588,55 FPS`).
  - [x] Implementar operações reais de *Save/Load* em `user_data/` (`DeleteFileA`, `RemoveDirectoryA`, `MoveFileA`, `CopyFileA`, `GetFileAttributesA`, `SetFileAttributesA`, `FindFirstFileA`, `CreateDirectoryA` com sanitização contra *path traversal*) e validar em teste estendido/estresse `C0-1` (*The Gontranno Sanctuary*, `452,79 FPS` em 2B e `454,38 FPS` com entrada `W+Shift`/`Esc`), `C1-1` (*Anathema*, `112,89 FPS` em 2B e `118,47 FPS` com `W+Shift`/`Esc`), `C5-2` (`168,10 FPS`), `C8-1` (`214,52 FPS`) e `--boot-test` 3B (`2.397,47 FPS`, `109.075` frames).
  - [x] Corrigir Arena de 4 GB (reciclagem até `bin < 28`, *free-list* para blocos `>= 256 MB`, `realloc` *in-place*, `LocalFree`/`VirtualFree`, telemetria `hm2_rt_arena_get_stats`), pool isolado de 48 *worker threads* em `0x68000000` (eliminando colisão de pilha com o heap), proteção COM, `HM2_CS_CAP=4096` e guarda contra `NULL` em `String::SetText` (`0x005DE520`) usada por `C5-1_CUT_ChapterBriefing.gms`.
- **Critério de conclusão:** Todas as fases testadas rodaram com `ExitCode=0`, `user_data/crash_diag.txt` e `recomp_unhandled_thunk.log` ausentes, `game_files/` intocado e memória da Arena estável entre 600M e 2B instruções (`Arena Bump` ~72–78 MB, `Arena Live` ~56–62 MB nas missões).

### Fase 3 — Áudio 3D, Vozes e Streaming — Concluída
- **Tarefas:**
  - [x] Proteger `IDirectSoundNotify` + buffer circular contra corridas multi-thread (`acquire_host_ds_*` com `AddRef`/`Release`, *shadow buffer* próprio em `DuplicateSoundBuffer` e recuperação `DSERR_BUFFERLOST` em `Lock`/`Play` — *testes automatizados em `C2-2`/`C1-1`/`C0-1` validaram `59/59`, `8/8` e `4/4` pares `Lock/Unlock` sem falhas; confirmação auditiva ao vivo de falas longas de guardas recomendada ao jogar*).
  - [x] Validar atenuação 3D por distância (`DSBCAPS_CTRL3D | DSBCAPS_MUTE3DATMAXDISTANCE`, atualização contínua de `DS3DB_SetAllParameters`/`DS3DL_CommitDeferredSettings` e *fallback* software 3D para buffers estéreo): validado via `HM2_AUDIO_TRACE=1` em *Kirov Park* (`C2-2`: `159` fontes 3D, `1.279` `SetAllParameters`, `957` `CommitDeferredSettings`, `147,76 FPS`), *Anathema* (`C1-1`: `135` fontes 3D, `594`/`328`, `115,98 FPS`) e *Gontranno* (`C0-1`: `131` fontes 3D, `970`/`486`, `486,59 FPS`).
  - [x] Garantir sincronia exata entre o controle de volume do Launcher (`master_volume` `0..100` via novo slider em `hm2_launcher.exe` e clamp em `hm2_config.c`) e o ganho DirectSound8 (`-10000..0` mB via `2000 * log10(v/100)` em todos os buffers, evitando dupla atenuação no `Hitman2.ini`): verificado `0% -> -10000 mB`, `50% -> -602 mB`, `85% -> -141 mB` e `100% -> 0 mB`.
- **Critério de conclusão:** Subsistema DirectSound8 thread-safe, áudio posicional 3D ativo nas cenas internas/externas e sincronia exata de `master_volume` do Launcher (`ExitCode=0`, sem crashes nem thunks ausentes).

### Fase 4 — Renderização (D3D11 / OpenGL / Vulkan), Widescreen e Mouse — Concluída
- **Tarefas:**
  - [x] Validar paridade visual e de desempenho nos 3 *backends* (`src/render/hm2_gfx_d3d11.c`, `hm2_gfx_opengl.c`, `hm2_gfx_vulkan.c`): otimizado o backend Vulkan (`vk_update_rgba` sem `malloc`/`free` por frame, *lazy clear* de color/depth, *fast-path* SIMD SSSE3 RGBA→BGRA, seleção dinâmica `IMMEDIATE`/`MAILBOX`/`FIFO` por VSync, recuperação `VK_ERROR_OUT_OF_DATE_KHR` e compilação `-O3 -msse4.2`), elevando Vulkan de **43,27 FPS** para **135,45 FPS** (`3,13×`) em `C2-2/C2-2__MAIN.gms`, ao lado de **D3D11 (`148,26 FPS`, `WGL_NV_DX_interop2` *zero-copy*)** e **OpenGL (`141,50 FPS`)** com paridade visual validada (`boot_frame_350`: média RGB idêntica dentro de `0,04/255`).
  - [x] Confirmar barra vermelha de carregamento visível em todas as transições de fase e nos 3 *backends*: validado pixel a pixel em `C1-1/C1-1__MAIN.gms` (`boot_frame_15`: `2.508` pixels vermelhos, `boot_frame_60`: `2.937` pixels vermelhos) e `C2-2/C2-2__MAIN.gms` de forma idêntica em **OpenGL**, **D3D11** e **Vulkan** (`ExitCode=0`).
  - [x] Revisar Widescreen Hor+ (16:9 / 21:9 / 4:3 Pillar), escala do HUD, sincronia do cursor do mouse em modo janela/sem bordas/tela cheia e consumo de VRAM com S3TC/DXT: unificados `compute_target_aspect()` (`Auto`, `16:9`, `21:9`, `4:3 Pillar`) em `glLoadMatrixf`/`glFrustum`, `compute_present_rect()` com *pillarbox* real em `4:3`, handlers `WM_SIZE`/`WM_MOVE` com `hm2_gfx_resize()` e atualização de `ClipCursor` em redimensionamento/`F11`, e mapeamento unificado `win_to_fb_point()`/`fb_to_win_point()` para cursor e cliques (`Arena Live ~62,14 MB` nos 3 backends com S3TC/DXT por hardware).
- **Critério de conclusão:** Imagem fiel, barra vermelha idêntica, cursor sincronizado e **135–148 FPS** em D3D11, OpenGL e Vulkan (`ExitCode=0`).

### Fase 5 — Revisão Final das Traduções e Acentuação (6 Idiomas Latinos) — Concluída
- **Tarefas:**
  - [x] Retirar os idiomas não-romanos (`ru`, `zh`, `ja`) de `locales/`, `include/hm2/hm2_types.h` (`HM2_LANG_COUNT = 6`) e `src/common/hm2_config.c`, adicionando o guia completo em `locales/README_IDIOMAS_NAO_ROMANOS.md` explicando como integrar idiomas cirílicos, CJK ou RTL (catálogo UTF-8, substituição de fonte `.ttf` via `mods/` sem alterar `game_files/` e registro em `Hm2LangId`/`hm2_config.c`).
  - [x] Auditar e completar 100% das chaves nos 6 idiomas latinos (`en`, `pt`, `es`, `fr`, `de`, `it`), preenchendo as chaves faltantes em `locales/es.json` (8), `locales/fr.json` (1) e `locales/it.json` (4) para paridade total (`2.307/2.307` chaves, zero valores vazios, zero *mojibake*, variáveis `$Briefing`/`$Map`/`%s` preservadas e acentuação latina completa `ç, á, ã, ô, ê, ú` injetada em `AllLevels/ExtraCharacters/ExtraCharacters`).
  - [x] Validar compilação x64 e execução *in-game* nos 6 idiomas em `C1-1/C1-1__MAIN.gms` (`PT`: `134,01 FPS`, `ES`: `135,07 FPS`, `FR`: `135,82 FPS`, `DE`: `133,68 FPS`, `IT`: `140,74 FPS`, `EN`: `141,64 FPS`, todos `ExitCode=0`, com `ExtraCharacters` acentuado confirmado na RAM viva).
- **Critério de conclusão:** 100% dos textos e legendas legíveis e completos nos 6 idiomas latinos, com guia documentado em `locales/` para adição futura de idiomas não-romanos.

### Fase 6 — Ecossistema de Mods 100% Independentes (`.dll` + Overlay) — Concluída
- **Tarefas:**
  - [x] Validar em jogo real o mod independente `mods/noclip_alt/noclip_alt.dll` (`Alt`, `WASD`, `Espaço/Ctrl`, `Shift`, rotação livre do mouse + novo badge HUD on-screen): validado em `C0-1/C0-1__MAIN.gms` com `mod = noclip_alt:1` (`DLL` carregada, alternância `Alt` ON/OFF ao vivo e badge HUD funcional) e com `mod = noclip_alt:0` (`noclip_alt.dll` não carregada no processo, isolamento 100%).
  - [x] Expandir `include/hm2/hm2_mod_api.h` com *hooks* adicionais preservando `HM2_MOD_API_VERSION = 1u` (`host_struct_size`, `hud_draw_rect`, `hud_draw_text`, `get_framebuffer_size`, `get_camera_pose`, `get_player_pos`, `teleport_player`, `get_mouse_delta`, `get_sys_interface_va`, `get_last_player_va`, `get_frame_dt` e callbacks `on_frame_present`, `on_camera_update`, `on_inventory_update`, `on_physics_update`) com implementação *zero-allocation* em `src/bridge/hm2_win32_gl_dx.c` nos 3 *backends*.
  - [x] Criar template mínimo de mod `.dll` documentado em `mods/README_MODS.md` com estrutura de pastas, exemplo `mod.ini`, código C11 pronto e comando `gcc` para compilar novos mods sem recompilar `hm2_recomp.exe`.
- **Critério de conclusão:** Mods podem ser ativados, desativados e adicionados de forma 100% isolada e binariamente compatível com `HM2_MOD_API_VERSION = 1u`.

### Fase 7 — Compatibilidade Multi-Versão (Retail 1.0/1.01/1.02, Steam, GOG) e Release — Concluída
- **Tarefas:**
  - [x] Substituir endereços fixos específicos da edição EU 1.02 por busca por assinatura de bytes (*pattern scanning*) em `src/bridge/hm2_arena_rt.c` (`hm2_rt_scan_bytes`, `String::SetText`, `g_pSysInterface`, `EngineDB::GetGeomByRef` e ativação condicional da tabela de despacho estático), `src/recomp/hm2_x86_core.c` (todos os 11 *hotspots* de `hitman2.exe` e `RenderOpenGL.dll` resolvidos via `.text` *scan* com saltos por *offset* relativo e `stricmp_locale_flag` extraído do *callee*), `src/bridge/hm2_win32_gl_dx.c` e `mods/noclip_alt/src/noclip_alt.c` (100% independente de endereços fixos via `g_api.get_camera_pose`).
  - [x] Atualizar o validador em `src/common/hm2_config.c` para inspecionar cabeçalhos `PE32 x86`, detectar e rejeitar apenas binários criptografados por DRM (`SecuROM`, `SafeDisc`, `SteamStub`) ou corrompidos, e identificar claramente edições legais `Retail 1.00 DRM-Free`, `Retail 1.01 Build 275`, `Retail EU 1.02 Build 277`, `Steam` e `GOG`.
  - [x] Limpar arquivos temporários de diagnóstico em `user_data/`, atualizar `README.md` e validar a build final x64 (`hm2_recomp.exe`, `hm2_launcher.exe`, `mods/noclip_alt/noclip_alt.dll`): `hm2_launcher.exe --verify-cli` retornou `STATUS=0` (`Retail EU v1.02`, `83` pacotes `.ZIP`) e `hm2_recomp.exe --boot-scene C2-2/C2-2__MAIN.gms --steps 400000000` executou a **154,39 FPS** (`ExitCode=0`).
- **Critério de conclusão:** Executável x64 compatível com múltiplas edições legais e pasta do projeto limpa.

### Fase 8 *(Opcional — Pós-1.0)* — Port para WebAssembly / Outras Plataformas
- **Pré-requisito:** Fases 1 a 7 100% concluídas e validadas no Windows x64.
- **Tarefas:** Isolar camada de plataforma (Win32/DirectSound/D3D11) atrás de interfaces portáveis para permitir compilação futura via Emscripten/WebGL2/WebAudio.
