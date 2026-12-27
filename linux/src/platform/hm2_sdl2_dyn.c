/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_sdl2_dyn.c — Dynamic loader for libSDL2-2.0.so.0 on Linux
 */
#if defined(__linux__) && !defined(__EMSCRIPTEN__)

#include "hm2/hm2_sdl2_dyn.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

Hm2SdlApi g_hm2_sdl;

static bool load_sym(void *h, const char *name, void **out_fn) {
    *out_fn = dlsym(h, name);
    if (!*out_fn) {
        fprintf(stderr, "[HM2 LINUX] Missing SDL2 symbol: %s\n", name);
        return false;
    }
    return true;
}

bool hm2_sdl_load(void) {
    if (g_hm2_sdl.lib_handle) return true;
    memset(&g_hm2_sdl, 0, sizeof(g_hm2_sdl));

    void *h = dlopen("libSDL2-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!h) h = dlopen("libSDL2.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "[HM2 LINUX] Failed to load libSDL2-2.0.so.0: %s\n", dlerror());
        fprintf(stderr, "[HM2 LINUX] Install SDL2 runtime (e.g. sudo apt install libsdl2-2.0-0)\n");
        return false;
    }

    bool ok = true;
    ok &= load_sym(h, "SDL_Init", (void **)&g_hm2_sdl.Init);
    ok &= load_sym(h, "SDL_InitSubSystem", (void **)&g_hm2_sdl.InitSubSystem);
    ok &= load_sym(h, "SDL_Quit", (void **)&g_hm2_sdl.Quit);
    ok &= load_sym(h, "SDL_GetError", (void **)&g_hm2_sdl.GetError);
    ok &= load_sym(h, "SDL_CreateWindow", (void **)&g_hm2_sdl.CreateWindow);
    ok &= load_sym(h, "SDL_DestroyWindow", (void **)&g_hm2_sdl.DestroyWindow);
    ok &= load_sym(h, "SDL_SetWindowTitle", (void **)&g_hm2_sdl.SetWindowTitle);
    ok &= load_sym(h, "SDL_GetWindowSize", (void **)&g_hm2_sdl.GetWindowSize);
    ok &= load_sym(h, "SDL_GL_SetAttribute", (void **)&g_hm2_sdl.GL_SetAttribute);
    ok &= load_sym(h, "SDL_GL_CreateContext", (void **)&g_hm2_sdl.GL_CreateContext);
    ok &= load_sym(h, "SDL_GL_DeleteContext", (void **)&g_hm2_sdl.GL_DeleteContext);
    ok &= load_sym(h, "SDL_GL_MakeCurrent", (void **)&g_hm2_sdl.GL_MakeCurrent);
    ok &= load_sym(h, "SDL_GL_SetSwapInterval", (void **)&g_hm2_sdl.GL_SetSwapInterval);
    ok &= load_sym(h, "SDL_GL_SwapWindow", (void **)&g_hm2_sdl.GL_SwapWindow);
    ok &= load_sym(h, "SDL_GL_GetProcAddress", (void **)&g_hm2_sdl.GL_GetProcAddress);
    ok &= load_sym(h, "SDL_PollEvent", (void **)&g_hm2_sdl.PollEvent);
    ok &= load_sym(h, "SDL_SetRelativeMouseMode", (void **)&g_hm2_sdl.SetRelativeMouseMode);
    ok &= load_sym(h, "SDL_GetRelativeMouseMode", (void **)&g_hm2_sdl.GetRelativeMouseMode);
    ok &= load_sym(h, "SDL_ShowCursor", (void **)&g_hm2_sdl.ShowCursor);
    ok &= load_sym(h, "SDL_OpenAudioDevice", (void **)&g_hm2_sdl.OpenAudioDevice);
    ok &= load_sym(h, "SDL_PauseAudioDevice", (void **)&g_hm2_sdl.PauseAudioDevice);
    ok &= load_sym(h, "SDL_CloseAudioDevice", (void **)&g_hm2_sdl.CloseAudioDevice);
    ok &= load_sym(h, "SDL_LockAudioDevice", (void **)&g_hm2_sdl.LockAudioDevice);
    ok &= load_sym(h, "SDL_UnlockAudioDevice", (void **)&g_hm2_sdl.UnlockAudioDevice);

    /* Optional SDL2 GameController & Joystick symbols (soft-loaded) */
    g_hm2_sdl.NumJoysticks              = dlsym(h, "SDL_NumJoysticks");
    g_hm2_sdl.IsGameController          = dlsym(h, "SDL_IsGameController");
    g_hm2_sdl.GameControllerOpen        = dlsym(h, "SDL_GameControllerOpen");
    g_hm2_sdl.GameControllerClose       = dlsym(h, "SDL_GameControllerClose");
    g_hm2_sdl.GameControllerGetAttached = dlsym(h, "SDL_GameControllerGetAttached");
    g_hm2_sdl.GameControllerName        = dlsym(h, "SDL_GameControllerName");
    g_hm2_sdl.GameControllerGetVendor   = dlsym(h, "SDL_GameControllerGetVendor");
    g_hm2_sdl.GameControllerGetAxis     = dlsym(h, "SDL_GameControllerGetAxis");
    g_hm2_sdl.GameControllerGetButton   = dlsym(h, "SDL_GameControllerGetButton");
    g_hm2_sdl.GameControllerUpdate      = dlsym(h, "SDL_GameControllerUpdate");
    g_hm2_sdl.GameControllerAddMapping  = dlsym(h, "SDL_GameControllerAddMapping");
    g_hm2_sdl.JoystickOpen              = dlsym(h, "SDL_JoystickOpen");
    g_hm2_sdl.JoystickClose             = dlsym(h, "SDL_JoystickClose");
    g_hm2_sdl.JoystickGetAttached       = dlsym(h, "SDL_JoystickGetAttached");
    g_hm2_sdl.JoystickName              = dlsym(h, "SDL_JoystickName");
    g_hm2_sdl.JoystickGetAxis           = dlsym(h, "SDL_JoystickGetAxis");
    g_hm2_sdl.JoystickGetButton         = dlsym(h, "SDL_JoystickGetButton");
    g_hm2_sdl.JoystickGetHat            = dlsym(h, "SDL_JoystickGetHat");
    g_hm2_sdl.JoystickUpdate            = dlsym(h, "SDL_JoystickUpdate");

    if (!ok) {
        dlclose(h);
        memset(&g_hm2_sdl, 0, sizeof(g_hm2_sdl));
        return false;
    }

    g_hm2_sdl.lib_handle = h;
    return true;
}

void hm2_sdl_unload(void) {
    if (g_hm2_sdl.lib_handle) {
        dlclose(g_hm2_sdl.lib_handle);
        memset(&g_hm2_sdl, 0, sizeof(g_hm2_sdl));
    }
}

#endif /* __linux__ && !__EMSCRIPTEN__ */
