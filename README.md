<p align="center">
  <img src="assets/logo.png" alt="HSA2 Recompilation Logo" width="180" />
</p>

<h1 align="center">Hitman 2: Silent Assassin — Open-Source C11 Recompilation (Multi-Platform)</h1>

<p align="center">
  <a href="https://github.com/Josuepda/HSA2-RECOMPILATION/releases"><b>⬇ Download Releases (Android APK + Windows / Linux / WebAssembly ZIP)</b></a>
</p>

Static recompilation and **100% open-source (GPL-3.0-or-later)** runtime for *Hitman 2: Silent Assassin* targeting **Windows**, **Linux**, **WebAssembly**, and **Android (ARM64)**, with full support for physical **Xbox**, **PlayStation (DualShock / DualSense)**, and **Generic USB / Bluetooth HID** controllers across all platforms.

> **⚠️ WARNING — Steam Version NOT Supported:** This project **does NOT support the Steam version** of *Hitman 2: Silent Assassin* because its `hitman2.exe` uses **SteamStub DRM** (PE `.bind` section). Even with a legally purchased copy, the Steam executable cannot be launched through this runtime. For legal compliance, this project does not remove, unpack, or bypass DRM. Please use a **DRM-Free** edition (such as **GOG** or **Retail DRM-Free**). On desktop Linux, Steam owners can run their copy directly through the official Steam client with **Proton**.

> **AI-Assisted Development:** This project was developed with the assistance of **Google Antigravity** using **Artificial Intelligence**, with the **Neon**, **Argon**, and **Carbon** models.

> **Legal Notice (BYOG — Bring Your Own Game):** This repository contains **open-source code only**. No proprietary files from the original game (`hitman2.exe`, original DLLs, `streams.wav`, `.ZIP` scenes, textures, or audio) are distributed here. You must provide your own legally obtained DRM-Free copy of the original game inside the `game_files/` folder.

---

## Repository Structure

| Folder | Description |
|---|---|
| [`windows/`](windows/) | Native Windows x64 C11 source code (Direct3D 11 / Vulkan / OpenGL) + Win32 Launcher with controller configuration |
| [`linux/`](linux/) | Native Linux x86_64 C11 source code (OpenGL + dynamic SDL2) + GTK3 Launcher with controller configuration |
| [`webassembly/`](webassembly/) | Emscripten / WebGL 2.0 port + Web Launcher with controller support (W3C Gamepad API) |
| [`android/`](android/) | Native Android C11 port (ARM64 / NDK / Vulkan 1.1+ & GLES 3.2) + Android Launcher with controller support |
| [`packages/`](packages/) | Ready-to-use per-platform packages (direct Android APK + `.zip` archives for Windows, Linux, and WebAssembly) |
| [`CREDITS_GAMEPAD_LIBS.md`](CREDITS_GAMEPAD_LIBS.md) | Full credits and licenses for all open-source gamepad libraries used |

---

## Available Packages (`packages/`)

- **Android v1.0.1 (Direct APK):** [`packages/android/HSA2-Android-ARM64-release.apk`](packages/android/HSA2-Android-ARM64-release.apk)
- **Linux (ZIP):** [`packages/linux/HSA2_Linux_OpenSource.zip`](packages/linux/HSA2_Linux_OpenSource.zip)
- **Windows (ZIP):** [`packages/windows/HSA2_Windows_OpenSource.zip`](packages/windows/HSA2_Windows_OpenSource.zip)
- **WebAssembly (ZIP):** [`packages/webassembly/HSA2_WebAssembly_OpenSource.zip`](packages/webassembly/HSA2_WebAssembly_OpenSource.zip)

---

## Update — Android v1.0.1 (Rebuilt Vulkan 1.1+ Support)

The native **Vulkan 1.1+** backend for the Android port (`arm64-v8a`) has been rebuilt and stabilized for mobile GPUs (such as ARM Mali-G57 MC2):

- **Winding and culling fix (`VK_FRONT_FACE_COUNTER_CLOCKWISE`):** fixed inverted backface culling under DPU pre-rotation, restoring terrain/ground, skybox, 2D menus/HUD, interior walls, and character faces.
- **Transitions and loading screens:** added support for `glClear`-only frames (eliminating frozen white screens between cutscenes and levels) and culling state protection in `glDrawPixels`.
- **Immutable descriptors and deferred texture retirement:** shared dynamic UBO (up to 16,384 draws/frame), immutable `VkDescriptorSet` per sampler combination without mid-frame `vkDeviceWaitIdle`, and a `VkFence`-synchronized disposal queue.
- **Swapchain and Android lifecycle:** clean `surfaceDestroyed`/`surfaceCreated` handling, proper `VK_SUBOPTIMAL_KHR` handling without illegal semaphore reuse, per-swapchain-image semaphores, and enlarged ring buffers (`262,144` vertices / `524,288` indices) without corrupted fallback on indexed draws.

---

## Controller (Gamepad) Support

All platforms support **Xbox**, **PlayStation**, and **Generic HID Controllers** with:
- Automatic profile detection and hot-plugging
- Camera sensitivity adjustment, radial deadzone, and Y-axis inversion
- Full 16-button remapping directly inside each Launcher's settings

See [`CREDITS_GAMEPAD_LIBS.md`](CREDITS_GAMEPAD_LIBS.md) and [`android/CREDITS_GAMEPAD_LIBS.md`](android/CREDITS_GAMEPAD_LIBS.md) for credits to the open-source libraries used (`SDL_GameControllerDB`, `SDL2`, `Linux Kernel Input`, `W3C Gamepad API`, `Android AGDK`, and others).

---

## Languages and Translation Credits (`locales/`)

All ports (**Windows**, **Linux**, **WebAssembly**, and **Android**) include multi-language support (`pt`, `en`, `es`, `fr`, `de`, `it`):

- **Language Packs (`de`, `en`, `es`, `fr`, `it`):** sourced from [PCGamingWiki — Hitman 2: Silent Assassin Language Packs](https://community.pcgamingwiki.com/files/file/3696-hitman-2-silent-assasin-language-packs/).
- **Portuguese Translation (`pt.json`):** based on the work of the **GameVicio** team/developer, with Portuguese Latin characters adapted for compatibility with the game font and engine.

---

## License

Distributed under the **GNU General Public License v3.0 (GPLv3)** — see [`LICENSE`](LICENSE).
