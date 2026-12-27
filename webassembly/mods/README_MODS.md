# Ecossistema de Mods Independentes — Hitman 2: Silent Assassin Recomp (x64)

Todo mod neste projeto é **100% independente** de `hm2_recomp.exe` e **nunca modifica `game_files/`**.
Basta criar uma pasta dentro de `mods/<id_do_mod>/` contendo:

1. `mod.ini` — metadados e nome da DLL do plugin (opcional se o mod for apenas overlay de arquivos/traduções).
2. `<id_do_mod>.dll` — plugin nativo Windows x64 compilado contra `include/hm2/hm2_mod_api.h`.
3. *(Opcional)* Subpastas de overlay (`Scenes/`, `locales/<lang>.json`, fontes `.ttf`, etc.) que sobrescrevem `game_files/` em memória pela ordem de prioridade do Launcher.

---

## 1. Estrutura de Pastas de um Mod

```text
mods/
  meu_mod/
    mod.ini
    meu_mod.dll
    src/
      meu_mod.c
```

### Exemplo de `mods/meu_mod/mod.ini`

```ini
name = Meu Mod Exemplo
author = Seu Nome
version = 1.0
description = Exibe coordenadas do Agente 47 na tela via HUD overlay.
plugin = meu_mod.dll
```

---

## 2. Template Mínimo de Plugin `.dll` (C11 x64)

Salve o código abaixo em `mods/meu_mod/src/meu_mod.c`. Ele funciona **sem recompilar `hm2_recomp.exe`**:

```c
/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hm2/hm2_mod_api.h"
#include <stdio.h>

static Hm2ModHostApi g_api;
static float         g_pos[3] = { 0.0f, 0.0f, 0.0f };
static bool          g_show_hud = true;

static bool my_on_window_msg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *out_res) {
    (void)hwnd; (void)lp;
    /* Tecla F9 alterna a exibição do HUD */
    if (msg == WM_KEYDOWN && wp == VK_F9) {
        g_show_hud = !g_show_hud;
        *out_res = 0;
        return true;
    }
    return false;
}

static void my_on_player_update(void *cpu, uint32_t zplayer_va) {
    if (g_api.host_struct_size >= sizeof(Hm2ModHostApi) && g_api.get_player_pos) {
        g_api.get_player_pos(cpu, zplayer_va, g_pos);
    }
}

static void my_on_frame_present(void *cpu, int fb_w, int fb_h) {
    (void)cpu; (void)fb_w; (void)fb_h;
    if (!g_show_hud) return;
    if (g_api.host_struct_size < sizeof(Hm2ModHostApi) || !g_api.hud_draw_text) return;

    char buf[128];
    snprintf(buf, sizeof(buf), "47 POS | X: %.1f  Y: %.1f  Z: %.1f", g_pos[0], g_pos[1], g_pos[2]);
    g_api.hud_draw_rect(14.0f, 52.0f, 340.0f, 28.0f, 0xB8101418u);
    g_api.hud_draw_text(24.0f, 57.0f, 15.0f, 0xFF66E0FFu, buf);
}

static void my_on_shutdown(void) {
    /* Libere aqui qualquer recurso alocado pelo seu mod */
}

__declspec(dllexport) bool hm2_mod_init(const Hm2ModHostApi *api, Hm2ModCallbacks *out_cb) {
    if (!api || !out_cb || api->api_version != HM2_MOD_API_VERSION) return false;
    g_api = *api;
    out_cb->on_window_msg    = my_on_window_msg;
    out_cb->on_player_update = my_on_player_update;
    out_cb->on_frame_present = my_on_frame_present;
    out_cb->on_shutdown      = my_on_shutdown;
    return true;
}
```

---

## 3. Como Compilar o Mod (Sem Recompilar `hm2_recomp.exe`)

Na raiz do projeto, usando a toolchain incluída em `.toolchain/w64devkit/bin/` (ou qualquer MinGW-w64 / Clang x64):

```powershell
$env:PATH = "$PWD\.toolchain\w64devkit\bin;$env:PATH"
gcc -std=c11 -O2 -shared -m64 -Wall -Wextra -Wno-unused-parameter `
    -Iinclude mods\meu_mod\src\meu_mod.c -o mods\meu_mod\meu_mod.dll -luser32
```

> **Dica:** `.\build.ps1` também compila automaticamente qualquer pasta em `mods/<id>/src/*.c` para `mods/<id>/<id>.dll`.

---

## 4. Referência Rápida da SDK (`include/hm2/hm2_mod_api.h`)

`HM2_MOD_API_VERSION` é mantido em `1u` para compatibilidade binária total.

### Funções fornecidas pelo Host (`Hm2ModHostApi`)
| Campo | Descrição |
|---|---|
| `mem_base` | Base da Arena virtual de 4 GB da Glacier 1 (`uint8_t *`). |
| `arena_alloc(cpu, size)` | Aloca memória temporária/persistente na Arena 32-bit guest. |
| `invoke_thiscall(cpu, fn_va, this_va, argc, args)` | Invoca um método `__thiscall` nativo da engine Glacier 1. |
| `invoke_stdcall(cpu, fn_va, argc, args)` | Invoca uma função `__stdcall` na engine. |
| `get_hwnd()` / `set_window_title(utf8)` | Obtém o `HWND` da janela e atualiza o título. |
| `hud_draw_rect(x, y, w, h, rgba)` | Desenha retângulo 2D no HUD (D3D11, Vulkan e OpenGL). |
| `hud_draw_text(x, y, px, rgba, utf8)` | Desenha texto UTF-8 na tela (D3D11 e Vulkan via atlas Unicode). |
| `get_framebuffer_size(&w, &h)` | Dimensão atual da janela de apresentação. |
| `get_camera_pose(cpu, pos, fwd, right)` | Lê posição e vetores de direção da câmera ativa. |
| `get_player_pos(cpu, zplayer, pos)` | Lê a posição mundial `(X, Y, Z)` do Agente 47. |
| `teleport_player(cpu, zplayer, pos, mat3_opt)` | Teleporta o Agente 47 com orientação opcional. |
| `get_mouse_delta(&dx, &dy, &dz)` | Lê deltas de Raw Input do mouse (ideal para câmera livre). |
| `get_sys_interface_va()` / `get_last_player_va()` / `get_frame_dt()` | Ponteiro global `SysInterface`, último `ZPlayer` ativo e `dt` do frame. |

### Callbacks opcionais do Plugin (`Hm2ModCallbacks`)
- `on_player_update(cpu, zplayer_va)` — chamado a cada frame no epílogo de `ZPlayer::Update`.
- `on_frame_present(cpu, fb_w, fb_h)` — chamado antes de apresentar o frame (desenhe HUD/texto aqui).
- `on_camera_update(cpu, zplayer_va, dt)` — hook dedicado a câmera livre.
- `on_inventory_update(cpu, zplayer_va)` — hook dedicado a inventário e munição.
- `on_physics_update(cpu, zplayer_va, dt)` — hook dedicado a física e gravidade customizada.
- `on_window_msg(hwnd, msg, wp, lp, out_res)` — intercepta mensagens Win32 (`WM_KEYDOWN`, etc.).
- `should_suppress_dik(dik)` — suprime *scancodes* DirectInput8 (`DIK_*`) de chegar ao jogo.
- `on_shutdown()` — limpeza ao encerrar o jogo.

---

## 5. Ativar, Desativar e Ordenar Mods

- Abra o `hm2_launcher.exe`, vá ao bloco **3. Idiomas & Mods**, clique em **Atualizar**, selecione o mod e use **Ativar/Off** e **▲ / ▼** para definir a prioridade.
- As escolhas ficam salvas em `user_data/hm2_config.ini` no formato `mod = <id>:1` (ativo) ou `mod = <id>:0` (desativado).
- Desativar um mod impede o carregamento da sua `.dll` e de seus arquivos de overlay — isolamento total.
