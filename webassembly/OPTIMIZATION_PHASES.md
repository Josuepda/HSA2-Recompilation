# Plano de Fases de Otimização — Hitman 2: Silent Assassin (WebAssembly / WebGL2)

Este documento organiza as fases incrementais de otimização do port WebAssembly (`web/`), com foco em **FPS estável (30–60 FPS)**, **zero stuttering**, **prevenção de swapping** e **detecção precoce de memory leaks**, mantendo o pacote compacto e 100% compatível com BYOG (sem redistribuir `game_files/`).

---

## Diagnóstico do Gargalo Atual

No port WebAssembly atual, o tempo de quadro (*frame time*) é dominado por 4 fatores em ordem de impacto:

1. **Execução x86 interpretada em WASM (~65–75% do frame time):** o build WASM usa `hm2_recomp_stub_registry.c` (0 funções levantadas estaticamente para C11), executando todas as instruções de `hitman2.exe` e `RenderOpenGL.dll` no interpretador `hm2_x86_run_to_ret` com instrumentação `ASYNCIFY`.
2. **Overhead de chamadas WebGL2 + packing de vértices na CPU (~15–20%):** centenas de *draw calls* por quadro fazendo desindexação de vértices e uploads de VBO/uniforms através da fronteira WASM &rarr; JS &rarr; ANGLE.
3. **Pressão de memória no navegador (~490 MB MEMFS + 320 MB Arena):** o carregamento completo dos arquivos originais na RAM JS somado à arena WASM pode disparar *garbage collection* (GC pauses) ou *swapping* em máquinas com 4–8 GB de RAM.
4. **Custo do Asyncify no loop x86:** a instrumentação de *unwind/rewind* no loop principal do interpretador adiciona ramificações em cada bloco básico.

---

## Fase O1 — Estabilidade, Baseline e Telemetria de Performance & Leaks (CONCLUÍDA)
**Objetivo:** garantir execução sem crashes e medir exatamente onde está o tempo de quadro antes de cada otimização.

- [x] Telemetria ao vivo na barra superior (`FPS | MB | tex`).
- [x] Watchdog de pressão de memória e detecção precoce de leaks (`heap_live`, `handles`, `ds_slots`, `gl_tex`).
- [x] Sincronização sob demanda do IDBFS (fim das pausas periódicas de 5s).
- [x] **Micro-profiler de frame por subsistema (C11):** mede separadamente com amostragem de baixo custo (1 a cada 8 quadros no GL):
  - Tempo em CPU x86 (`ms_x86`)
  - Tempo em WebGL2 (`ms_gl`)
  - Tempo em WebAudio (`ms_audio`)
  - Tempo em worker threads cooperativas (`ms_coop`)
  - Tempo em yield (`ms_yield`)
  - Contagem de *draw calls* e vértices por quadro.
- **Critério de conclusão:** linha `[HM2 PROF]` a cada 5s no Log mostrando a divisão exata em milissegundos de cada subsistema. ✅

---

## Fase O2 — Eliminação do Overhead do Asyncify no Hot Path (CONCLUÍDA)
**Objetivo:** retirar a instrumentação `ASYNCIFY` do loop quente do interpretador x86 sem risco de corrupção de pilha.

- [x] **Separar o loop puro de instruções x86 (`hm2_x86_exec_burst`)** em `src/recomp/hm2_x86_core.c`: marcado com `EMSCRIPTEN_KEEPALIVE` + `__attribute__((noinline))` para impedir inlining do Clang e do Binaryen `wasm-opt`, removendo `snprintf` e todas as chamadas indiretas/thunks/`emscripten_sleep` do loop interno (executa rajadas de até 16.384 instruções puras em WASM nativo e só retorna ao dispatcher `hm2_x86_run_to_ret` ao encontrar thunk `>= HM2_THUNK_BASE`, função recompilada ou fim de rajada).
- [x] **Verificação via `wasm-dis`:** o analisador estático do próprio Binaryen excluiu automaticamente `hm2_x86_exec_burst` da instrumentação Asyncify (**0 checagens de estado Asyncify**, **0 `call_indirect`** nos 30.923 comandos WAT do loop x86), sem precisar de flags perigosas (`-sASYNCIFY_REMOVE`/`-sASYNCIFY_IGNORE_INDIRECT`) que quebravam `doRewind`.
- [x] **Redução do binário:** `hm2_recomp.wasm` caiu de **329,8 KB &rarr; 305,4 KB** (-24,4 KB) e o tempo de link caiu de 49s para 27s.
- **Critério de conclusão:** `hm2_recomp.wasm` menor, zero instrumentação Asyncify no loop x86 e zero risco de corrupção em `doRewind`. ✅

---

## Fase O3 — Aceleração de Hotspots & Dispatch x86 O(1) (CONCLUÍDA)
**Objetivo:** acelerar drasticamente as funções mais quentes da Glacier 1 e do CRT/RenderOpenGL mantendo o pacote 100% BYOG-clean (sem código proprietário de `hitman2.exe` no `.wasm`).

- [x] **Corrigido teto de VA para DLLs na Arena WASM de 512 MB:** `native_fast_call` tinha limite `0x13000000`, ignorando todos os fast-paths C11 dentro de `RenderOpenGL.dll` (carregada em `0x1E000000` no WASM); agora todos os 16 fast-paths (`ftol`, `fsqrt`, `vec3_*`, `point_l2w`, `dir_l2w`, `dir_w2l`, `pixconv`, `inflate_fast`, `stricmp`/`memicmp`/`strnicmp`/`strchr`) são escaneados e ativados em todos os módulos PE carregados.
- [x] **Tabela hash O(1) pré-escaneada de fast-calls (`g_fastcall_va[2048]`):** `scan_module_fastcalls` varre `.text` uma única vez no carregamento de cada módulo PE, eliminando a chamada `noinline` + 15 checagens de bytes a cada instrução `CALL` (`0xE8`/`0xFF /2`) — agora ~95% dos `CALL`s fazem apenas 1 consulta inline em cache L1.
- [x] **Eliminação de chamadas `hm2_rt_lookup_recomp` no modo BYOG puro:** quando `g_hm2_recomp_count == 0`, os `CALL`/`JMP` pulam completamente a chamada externa para o registro de recompilação estática.
- [x] **Fast-paths nativos C11 para `REPNE SCASB` (`0xAE`, usado por `strlen`/`strchr`) e `REP STOSD` (`0xAB`):** `memchr` nativo com limites de arena e `memset`/loop compacto para preenchimento de dwords.
- [x] **Verificação via `wasm-dis`:** `hm2_x86_exec_burst` mantém **0 checagens Asyncify** e **0 `call_indirect`** (`hm2_recomp.wasm` = **306,2 KB**).
- **Critério de conclusão:** aceleração de hotspots 100% BYOG-clean, zero regressão de Asyncify e `.wasm` leve (~306 KB). ✅

---

## Fase O4 — Pipeline WebGL 2.0 de Alta Eficiência (CONCLUÍDA)
**Objetivo:** eliminar trabalho redundante de CPU/GPU na tradução OpenGL 1.x &rarr; WebGL 2.0.

- [x] Ring-buffer VBO com *buffer orphaning* (`GL_STREAM_DRAW`), IBO estático para quads, cache de estado GL e `uNrmMat` na CPU.
- [x] **Draw-call indexado nativo (`glDrawElements` real):** implementado `dyn_ibo` (ring-buffer streaming IBO com *orphaning*) em `hm2_gl1_draw_elements` — para malhas 3D com `GL_UNSIGNED_SHORT` e vértices compartilhados (`span < count`), empacota e envia apenas os `span` vértices únicos (`[min_idx..max_idx]`) sem duplicação na CPU, reduzindo empacotamento e banda de VBO em 2×–4×.
- [x] **Shader duplo (Unlit Fast Shader + Lit Shader):** criado `progs[0]` (`g_gl1_vs_unlit`, sem `uNrmMat`, sem loop de 8 luzes e sem uniforms de material/luz) e `progs[1]` (`g_gl1_vs`), com máscaras *dirty* por programa (`dirty_*_mask`) para menus, HUD, fontes, céu, partículas e lightmaps.
- [x] **Batching automático de `glBegin/glEnd` consecutivos:** acumula primitivas `GL_QUADS`, `GL_TRIANGLES`, `GL_LINES` e `GL_POINTS` com o mesmo estado GL (só faz flush quando um estado realmente muda ou antes de `glDrawElements`/`SwapBuffers`), reduzindo dezenas/centenas de draw calls de UI/texto para poucos draw calls.
- **Critério de conclusão:** queda drástica de `ms_gl`, vértices enviados e draw calls por quadro. ✅

---

## Fase O5 — Gestão de Memória, Coalescência da Arena e Prevenção de Swapping (CONCLUÍDA)
**Objetivo:** reduzir a fragmentação interna da Arena, evitar crescimento monotônico de memória em trocas de fase e aliviar a pressão de RAM/GC no navegador.

- [x] **Alocador da Arena com coalescência, *splitting* e recuperação de topo de *bump*** (`src/bridge/hm2_arena_rt.c`):
  - Reduzido o teto de bins potência-de-2 para `512 KB` (`HEAP_SMALL_BIN_LIMIT = 20`); alocações `> 512 KB` passam a usar capacidade exata alinhada a **4 KB** (eliminando desperdício de até 50%, ex: 17 MB não arredonda mais para 32 MB).
  - Coalescência automática de blocos livres adjacentes à esquerda e à direita (`large_free_insert_and_coalesce`, pool ampliado para 256 entradas).
  - Recuperação imediata de `g_heap_bump` (`reclaim_bump_tail`) quando blocos no topo da heap são liberados, impedindo crescimento contínuo em múltiplas trocas Missão &harr; Menu.
  - *Splitting* de blocos grandes reutilizados quando o excedente for &ge; 4 KB.
- [x] **Redução do cache de ZIPs e limpeza antecipada** (`src/bridge/hm2_wasm_bridge.c`): `ZIP_CACHE_SLOTS` reduzido de `4` para `2` (economia de até ~24 MB de heap WASM) e `flush_zip_cache()` acionado a partir de 256 MB de uso vivo.
- [x] **Liberação incremental de `File` handles no carregamento** (`web/hm2_web.js`): `selectedFiles[i] = null` imediatamente após cada `FS.writeFile(..., { canOwn: true })` e filtro de arquivos não-jogo (`.pdb`, `.dmp`, `.bak`, `thumbs.db`, `.ds_store`).
- [x] **Telemetria `live/bump` no `[HM2 PROF]`:** agora exibe `heap=live/bumpMB` a cada 5s para auditar recuperação de memória entre fases.
- **Critério de conclusão:** redução de 30–50% na fragmentação da Arena, recuperação de `g_heap_bump` ao sair de fases e menor pressão de GC no navegador. ✅

---

## Fase O6 — Polimento Final de Frame Pacing e Áudio (CONCLUÍDA)
**Objetivo:** suavidade visual (zero *judder*) e latência mínima constante de áudio.

- [x] **Frame pacing adaptativo (`hm2_js_adaptive_frame_yield`):** em `src/bridge/hm2_wasm_bridge.c`, usa `requestAnimationFrame` quando o tempo útil do quadro é `< 14 ms` (travando suavemente a 60 FPS sem *judder*) e `MessageChannel` (yield imediato de ~0,05 ms, eliminando o *clamp* de 4 ms do `setTimeout(0)`) quando o quadro é `>= 14 ms` — com fallback seguro de 16 ms quando a aba estiver oculta (`document.hidden`).
- [x] **Otimização final do mixer WebAudio (`hm2_webaudio_mix_interleaved`):** em `src/audio/hm2_dsound_webaudio.c`, adicionados 3 caminhos especializados:
  - *Silent-skip* O(1) para vozes 3D distantes/silenciosas (avança o cursor de uma vez sem rodar o loop de 512 amostras).
  - Caminho especializado **PCM 16-bit Mono** e **PCM 16-bit Estéreo** sem ramificações internas, com ganho pré-escalado (`1/32768`) e cursor em registrador local.
- [x] **Verificação final do pacote `web/`:** 12 arquivos, **1,5 MB total** (`hm2_recomp.wasm` = **310,6 KB**, `hm2_x86_exec_burst` com **0 checagens Asyncify** e **0 `call_indirect`**), 100% BYOG-clean (sem `game_files/`). ✅
