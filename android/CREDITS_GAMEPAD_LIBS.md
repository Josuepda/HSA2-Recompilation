# Créditos e Bibliotecas Adaptadas — Suporte a Controles (Gamepad)

Este documento registra todas as bibliotecas, bases de dados e referências open-source utilizadas e adaptadas para o suporte a controles físicos **Xbox**, **PlayStation (DualShock 4 / DualSense)** e **Controles Genéricos (HID / Bluetooth / USB)** no **Hitman 2: Silent Assassin — Port Android C11 (ARM64)**.

---

## 1. SDL_GameControllerDB
- **Autor / Mantenedor:** Gabriel Jacobo (`gabomdq`) e contribuidores da comunidade
- **Repositório Oficial:** https://github.com/mdqinc/SDL_GameControllerDB (anteriormente `gabomdq/SDL_GameControllerDB`)
- **Licença:** `zlib/libpng License` (open-source permissiva)
- **Como foi adaptado no projeto:**
  - As tabelas de mapeamento e regras de normalização da plataforma `platform:Android` do `gamecontrollerdb.txt` foram adaptadas em [`GamepadControllerAdapter.java`](android/app/src/main/java/pt/josue/hm2recomp/GamepadControllerAdapter.java) para tratar diferenças de eixos e botões entre:
    - Controles **Xbox** (`VID 0x045E` — Xbox 360, Xbox One S/X, Xbox Series X|S)
    - Controles **PlayStation** (`VID 0x054C` — DualShock 3, DualShock 4, DualSense, DualSense Edge)
    - Controles **Genéricos HID / Bluetooth / USB** (Ipega, Mocute, Gamesir, 8BitDo, Logitech, Razer, etc.), incluindo fallback entre `AXIS_Z`/`AXIS_RZ` e `AXIS_RX`/`AXIS_RY` para o analógico direito e `AXIS_LTRIGGER`/`AXIS_RTRIGGER` vs `AXIS_BRAKE`/`AXIS_GAS` para gatilhos analógicos.

---

## 2. Android Game Development Kit (AGDK) — Game Controller (`Paddleboat`)
- **Autor:** Google / Android Open Source Project (AOSP)
- **Repositório Oficial:** https://android.googlesource.com/platform/frameworks/opt/gamesdk/ (módulo `games-controller` / `androidx.games:games-controller`)
- **Documentação Oficial:** https://developer.android.com/jetpack/androidx/releases/games
- **Licença:** `Apache License 2.0`
- **Como foi adaptado no projeto:**
  - Arquitetura de detecção automática de controles por `InputDevice.getVendorId()` / `getProductId()` e `SOURCE_GAMEPAD` / `SOURCE_JOYSTICK`.
  - Gerenciamento de conexão/desconexão em tempo real (*hot-plugging* Bluetooth/USB) via `InputManager.InputDeviceListener`.
  - Curva de resposta com *deadzone* radial suave (evitando *drift* nos analógicos esquerdo e direito) e leitura contínua a 60 Hz para rotação de câmera 3D.

---

## 3. Android Input Framework (`android.view.InputDevice`, `KeyEvent`, `MotionEvent`)
- **Autor:** Google / Android Open Source Project (AOSP)
- **Licença:** `Apache License 2.0`
- **Uso no projeto:**
  - Interceptação nativa de `dispatchKeyEvent()` e `dispatchGenericMotionEvent()` na `MainActivity` sem adicionar overhead de memória (ideal para o alvo de 1,3 GB de RAM livre em dispositivos ARM64).

---

## Mapeamento Padrão em Jogo (Xbox / PlayStation / Genérico)

| Ação no Hitman 2 | Xbox | PlayStation | Genérico |
|---|---|---|---|
| Mover Agente 47 | Analógico Esquerdo | Analógico Esquerdo | Analógico Esquerdo |
| Girar Câmera / Mirar | Analógico Direito | Analógico Direito | Analógico Direito |
| Atirar / Atacar | `RT` (Gatilho Dir.) | `R2` | `R2` / `RT` |
| Mirar / Zoom | `LT` (Gatilho Esq.) | `L2` | `L2` / `LT` |
| Próxima Arma / Zoom + (Sniper/Binóc.) | `RB` | `R1` | `R1` / `RB` |
| Arma Anterior / Zoom - (Sniper/Binóc.) | `LB` | `L1` | `L1` / `LB` |
| Usar / Interagir / Confirmar Menu | `A` | `✕` (Cruz) | `A` / Botão 1 |
| Agachar / Furtivo | `B` | `○` (Bola) | `B` / Botão 2 |
| Recarregar Arma | `X` | `□` (Quadrado) | `X` / Botão 3 |
| Inventário | `Y` | `△` (Triângulo) | `Y` / Botão 4 |
| Correr (Sprint) | `L3` (Clique Esq.) | `L3` | `L3` |
| Câmera 1ª / 3ª Pessoa | `R3` (Clique Dir.) | `R3` | `R3` |
| Menu / Pausa (`ESC`) | `Start` / `Menu` | `Options` | `Start` |
| Mapa (`M`) | `Back` / `View` | `Share` / `Create` | `Select` |
| Binóculos / Largar / Inclinar | D-Pad (`▲` `▼` `◀` `▶`) | D-Pad (`▲` `▼` `◀` `▶`) | D-Pad (`▲` `▼` `◀` `▶`) |
