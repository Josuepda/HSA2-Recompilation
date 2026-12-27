# Créditos e Bibliotecas Open-Source — Suporte a Controles (Gamepad)

Este documento lista todas as bibliotecas, APIs, bases de dados e padrões **open-source** integrados e adaptados para oferecer compatibilidade com controles **Xbox** (360 / One / Series X|S), **PlayStation** (DualShock 3 / DualShock 4 / DualSense / DualSense Edge) e **Controles Genéricos USB / Bluetooth HID** nos launchers e runtimes de **Windows**, **Linux** e **WebAssembly** do projeto **Hitman 2: Silent Assassin — Recompilação C11**.

> **Nota:** O suporte de controles do port **Android** está documentado separadamente em [`Port Android C/CREDITS_GAMEPAD_LIBS.md`](Port%20Android%20C/CREDITS_GAMEPAD_LIBS.md).

---

## 1. SDL_GameControllerDB
- **Autor / Mantenedor:** Gabriel Jacobo (`gabomdq`) e contribuidores da comunidade
- **Repositório Oficial:** https://github.com/mdqinc/SDL_GameControllerDB (anteriormente `gabomdq/SDL_GameControllerDB`)
- **Licença:** `zlib/libpng License` (open-source permissiva)
- **Plataformas utilizadas:** Windows, Linux e WebAssembly
- **Como foi integrada / adaptada:**
  - **Linux (`src/common/hm2_gamepad.c`):** Carregada em tempo de execução via `SDL_GameControllerAddMapping()` (além da base interna do SDL2) a partir de `third_party/sdl_gamecontrollerdb/gamecontrollerdb.txt` quando presente, oferecendo suporte imediato a controles Xbox, DualShock 3/4, DualSense, 8BitDo, Logitech, Nintendo Switch Pro e HID genéricos.
  - **Windows (`src/common/hm2_gamepad.c`):** Regras de identificação de `Vendor ID` (`0x045E` Microsoft Xbox, `0x054C` Sony PlayStation) e normalização de layout de botões/eixos de controles DualShock 4, DualSense e DirectInput/HID genéricos quando não estão em modo XInput.
  - **WebAssembly (`web/hm2_gamepad.js` e `web_mobile/hm2_gamepad.js`):** Tabelas de detecção por Vendor ID / nome e normalização de eixos/botões para controles que não expõem `mapping: "standard"` no navegador.

---

## 2. Simple DirectMedia Layer 2 (SDL2 — `GameController` e `Joystick` API)
- **Autores:** Sam Lantinga (`slouken`) e contribuidores do projeto SDL
- **Repositório Oficial:** https://github.com/libsdl-org/SDL
- **Licença:** `zlib License` (open-source permissiva)
- **Plataforma utilizada:** Linux (`include/hm2/hm2_sdl2_dyn.h`, `src/platform/hm2_sdl2_dyn.c`, `src/common/hm2_gamepad.c`)
- **Como foi integrada:**
  - Carregamento dinâmico via `dlopen("libSDL2-2.0.so.0")` sem dependência de headers de desenvolvimento (`libsdl2-dev`), inicializando `SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER`.
  - Leitura unificada via `SDL_GameControllerOpen`, `SDL_GameControllerGetAxis` e `SDL_GameControllerGetButton`, com fallback automático para `SDL_JoystickOpen` / `SDL_JoystickGetHat` para controles genéricos não mapeados.

---

## 3. Linux Kernel Input Subsystem (`joydev` / `sysfs`)
- **Autores:** Vojtech Pavlik e contribuidores do Kernel Linux
- **Repositório Oficial:** https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git
- **Licença:** `GPL-2.0` (Linux UAPI / sysfs interface)
- **Plataforma utilizada:** Launcher Linux GTK3 (`tools/hm2_launcher_ui.py`)
- **Como foi integrada:**
  - Leitura direta de `/sys/class/input/js*/device/name` e `/sys/class/input/js*/device/id/vendor` no diálogo de configuração de controles do Launcher Linux, permitindo detecção em tempo real de controles Xbox, PlayStation e Genéricos sem dependências Python extras.

---

## 4. W3C Gamepad API
- **Autores / Editores da Especificação:** Ted Mielczarek, Scott Graham, Steve Agoston, Matt Reynolds (W3C Web Applications Working Group)
- **Especificação Oficial:** https://w3c.github.io/gamepad/
- **Licença:** `W3C Software and Document Notice and License`
- **Plataforma utilizada:** WebAssembly (`web/hm2_gamepad.js` e `web_mobile/hm2_gamepad.js`)
- **Como foi integrada:**
  - Monitoramento de hot-plug (`gamepadconnected` / `gamepaddisconnected`) e leitura contínua a 60 Hz (`navigator.getGamepads()`), traduzindo analógicos, gatilhos e os 16 botões remapeáveis em eventos de teclado e mouse diretamente para o runtime WebAssembly.

---

## 5. Padrões de Normalização inspirados em `gamecontroller.js` e `joypad.js`
- **Autores:**
  - **gamecontroller.js:** Alvaro Montoro (`alvaromontoro`) — https://github.com/alvaromontoro/gamecontroller.js (`MIT License`)
  - **joypad.js:** Arshdeep Singh (`Arshdeep`) — https://github.com/Arshdeep/joypad.js (`MIT License`)
- **Plataforma utilizada:** WebAssembly (`web/hm2_gamepad.js` e `web_mobile/hm2_gamepad.js`)
- **Como foram adaptados:**
  - Padrões de normalização de *deadzone* radial, curva quadrática de aceleração para mira de câmera no analógico direito, histerese de gatilhos analógicos (`LT`/`RT` / `L2`/`R2`) e persistência de remapeamento em `localStorage`.

---

## 6. APIs Nativas de Controle no Windows (`XInput` + `WinMM Joystick HID`)
- **Autor:** Microsoft (DLLs padrão do sistema operacional Windows: `xinput1_4.dll`, `xinput1_3.dll`, `xinput9_1_0.dll`, `winmm.dll`)
- **Plataforma utilizada:** Windows (`src/common/hm2_gamepad.c`, `src/bridge/hm2_win32_gl_dx.c`, `src/launcher/hm2_launcher_main.c`)
- **Como foi integrada:**
  - Carregamento dinâmico via `LoadLibraryA` de `XInputGetState` para controles Xbox e compatíveis XInput, com fallback automático para `joyGetPosEx` / `joyGetDevCapsA` (`winmm.dll`) e normalização de layout para DualShock 4, DualSense e controles USB/Bluetooth genéricos.

---

## Mapeamento Padrão Unificado (Windows, Linux e WebAssembly)

Todas as 16 ações abaixo podem ser remapeadas livremente nas opções de controle de cada launcher (e salvas em `user_data/hm2_config.ini` no Windows/Linux ou `localStorage` no WebAssembly):

| Ação no Hitman 2 | Xbox | PlayStation | Genérico HID |
|---|---|---|---|
| Mover Agente 47 | Analógico Esquerdo | Analógico Esquerdo | Analógico Esquerdo |
| Girar Câmera / Mirar | Analógico Direito | Analógico Direito | Analógico Direito |
| Atirar / Atacar (`LMB`) | `RT` | `R2` | `R2` / `RT` |
| Mirar / Zoom (`RMB`) | `LT` | `L2` | `L2` / `LT` |
| Próxima Arma / Zoom+ (`]`) | `RB` | `R1` | `R1` / `RB` |
| Arma Anterior / Zoom- (`[`) | `LB` | `L1` | `L1` / `LB` |
| Usar / Interagir / Confirmar (`E` + `Enter`) | `A` | `✕` (Cruz) | Botão 1 |
| Agachar / Furtivo (`LCtrl`) | `B` | `○` (Bola) | Botão 2 |
| Recarregar Arma (`R`) | `X` | `□` (Quadrado) | Botão 3 |
| Inventário (`I`) | `Y` | `△` (Triângulo) | Botão 4 |
| Correr / Sprint (`LShift`) | `L3` | `L3` | `L3` |
| Câmera 1ª / 3ª Pessoa (`F1`) | `R3` | `R3` | `R3` |
| Menu / Pausa (`ESC`) | `Start` / `Menu` | `Options` | `Start` |
| Mapa (`M`) | `Back` / `View` | `Share` / `Create` | `Select` |
| Binóculos (`B`) / Largar (`G`) / Inclinar (`Q`/`Z`) | D-Pad (`▲` `▼` `◀` `▶`) | D-Pad (`▲` `▼` `◀` `▶`) | D-Pad (`▲` `▼` `◀` `▶`) |
