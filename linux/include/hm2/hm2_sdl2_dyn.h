/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_sdl2_dyn.h — Zero-header-dependency dynamic loader for libSDL2-2.0.so.0 on Linux
 *
 * Uses stable SDL2 2.0 ABI structs/constants and dlopen() so the Linux port compiles
 * cleanly with stock GCC/Clang without requiring libsdl2-dev headers.
 */
#ifndef HM2_SDL2_DYN_H
#define HM2_SDL2_DYN_H

#include <stdint.h>
#include <stdbool.h>

/* SDL_Init flags */
#define HM2_SDL_INIT_AUDIO          0x00000010u
#define HM2_SDL_INIT_VIDEO          0x00000020u
#define HM2_SDL_INIT_JOYSTICK       0x00000200u
#define HM2_SDL_INIT_GAMECONTROLLER 0x00002000u
#define HM2_SDL_INIT_EVENTS         0x00004000u

/* SDL_GameControllerAxis */
#define HM2_SDL_CONTROLLER_AXIS_LEFTX        0
#define HM2_SDL_CONTROLLER_AXIS_LEFTY        1
#define HM2_SDL_CONTROLLER_AXIS_RIGHTX       2
#define HM2_SDL_CONTROLLER_AXIS_RIGHTY       3
#define HM2_SDL_CONTROLLER_AXIS_TRIGGERLEFT  4
#define HM2_SDL_CONTROLLER_AXIS_TRIGGERRIGHT 5

/* SDL_GameControllerButton */
#define HM2_SDL_CONTROLLER_BUTTON_A             0
#define HM2_SDL_CONTROLLER_BUTTON_B             1
#define HM2_SDL_CONTROLLER_BUTTON_X             2
#define HM2_SDL_CONTROLLER_BUTTON_Y             3
#define HM2_SDL_CONTROLLER_BUTTON_BACK          4
#define HM2_SDL_CONTROLLER_BUTTON_GUIDE         5
#define HM2_SDL_CONTROLLER_BUTTON_START         6
#define HM2_SDL_CONTROLLER_BUTTON_LEFTSTICK     7
#define HM2_SDL_CONTROLLER_BUTTON_RIGHTSTICK    8
#define HM2_SDL_CONTROLLER_BUTTON_LEFTSHOULDER  9
#define HM2_SDL_CONTROLLER_BUTTON_RIGHTSHOULDER 10
#define HM2_SDL_CONTROLLER_BUTTON_DPAD_UP       11
#define HM2_SDL_CONTROLLER_BUTTON_DPAD_DOWN     12
#define HM2_SDL_CONTROLLER_BUTTON_DPAD_LEFT     13
#define HM2_SDL_CONTROLLER_BUTTON_DPAD_RIGHT    14

/* SDL_WindowFlags */
#define HM2_SDL_WINDOW_FULLSCREEN         0x00000001u
#define HM2_SDL_WINDOW_OPENGL             0x00000002u
#define HM2_SDL_WINDOW_SHOWN              0x00000004u
#define HM2_SDL_WINDOW_BORDERLESS         0x00000010u
#define HM2_SDL_WINDOW_RESIZABLE          0x00000020u
#define HM2_SDL_WINDOW_FULLSCREEN_DESKTOP 0x00001001u
#define HM2_SDL_WINDOWPOS_CENTERED        0x2FFF0000

/* SDL_GLattr */
#define HM2_SDL_GL_RED_SIZE              0
#define HM2_SDL_GL_GREEN_SIZE            1
#define HM2_SDL_GL_BLUE_SIZE             2
#define HM2_SDL_GL_ALPHA_SIZE            3
#define HM2_SDL_GL_DOUBLEBUFFER          5
#define HM2_SDL_GL_DEPTH_SIZE            6
#define HM2_SDL_GL_STENCIL_SIZE          7
#define HM2_SDL_GL_CONTEXT_MAJOR_VERSION 17
#define HM2_SDL_GL_CONTEXT_MINOR_VERSION 18
#define HM2_SDL_GL_CONTEXT_PROFILE_MASK  21
#define HM2_SDL_GL_CONTEXT_PROFILE_COMPATIBILITY 0x0002

/* SDL_EventType */
#define HM2_SDL_QUIT            0x100u
#define HM2_SDL_WINDOWEVENT     0x200u
#define HM2_SDL_KEYDOWN         0x300u
#define HM2_SDL_KEYUP           0x301u
#define HM2_SDL_MOUSEMOTION     0x400u
#define HM2_SDL_MOUSEBUTTONDOWN 0x401u
#define HM2_SDL_MOUSEBUTTONUP   0x402u
#define HM2_SDL_MOUSEWHEEL      0x403u

/* SDL_WindowEventID */
#define HM2_SDL_WINDOWEVENT_RESIZED      5u
#define HM2_SDL_WINDOWEVENT_SIZE_CHANGED 6u
#define HM2_SDL_WINDOWEVENT_FOCUS_LOST   13u

/* SDL_AudioFormat */
#define HM2_AUDIO_S16LSB 0x8010u
#define HM2_AUDIO_F32LSB 0x8120u

typedef struct Hm2SdlWindowEvent {
    uint32_t type;
    uint32_t timestamp;
    uint32_t windowID;
    uint8_t  event;
    uint8_t  padding1, padding2, padding3;
    int32_t  data1;
    int32_t  data2;
} Hm2SdlWindowEvent;

typedef struct Hm2SdlKeysym {
    int32_t  scancode;
    int32_t  sym;
    uint16_t mod;
    uint32_t unused;
} Hm2SdlKeysym;

typedef struct Hm2SdlKeyboardEvent {
    uint32_t     type;
    uint32_t     timestamp;
    uint32_t     windowID;
    uint8_t      state;
    uint8_t      repeat;
    uint8_t      padding2, padding3;
    Hm2SdlKeysym keysym;
} Hm2SdlKeyboardEvent;

typedef struct Hm2SdlMouseMotionEvent {
    uint32_t type;
    uint32_t timestamp;
    uint32_t windowID;
    uint32_t which;
    uint32_t state;
    int32_t  x;
    int32_t  y;
    int32_t  xrel;
    int32_t  yrel;
} Hm2SdlMouseMotionEvent;

typedef struct Hm2SdlMouseButtonEvent {
    uint32_t type;
    uint32_t timestamp;
    uint32_t windowID;
    uint32_t which;
    uint8_t  button;
    uint8_t  state;
    uint8_t  clicks;
    uint8_t  padding1;
    int32_t  x;
    int32_t  y;
} Hm2SdlMouseButtonEvent;

typedef struct Hm2SdlMouseWheelEvent {
    uint32_t type;
    uint32_t timestamp;
    uint32_t windowID;
    uint32_t which;
    int32_t  x;
    int32_t  y;
    uint32_t direction;
} Hm2SdlMouseWheelEvent;

typedef union Hm2SdlEvent {
    uint32_t               type;
    Hm2SdlWindowEvent      window;
    Hm2SdlKeyboardEvent    key;
    Hm2SdlMouseMotionEvent motion;
    Hm2SdlMouseButtonEvent button;
    Hm2SdlMouseWheelEvent  wheel;
    uint8_t                padding[56];
} Hm2SdlEvent;

typedef struct Hm2SdlAudioSpec {
    int      freq;
    uint16_t format;
    uint8_t  channels;
    uint8_t  silence;
    uint16_t samples;
    uint16_t padding;
    uint32_t size;
    void   (*callback)(void *userdata, uint8_t *stream, int len);
    void    *userdata;
} Hm2SdlAudioSpec;

typedef struct Hm2SdlApi {
    void *lib_handle;
    int         (*Init)(uint32_t flags);
    int         (*InitSubSystem)(uint32_t flags);
    void        (*Quit)(void);
    const char *(*GetError)(void);
    void       *(*CreateWindow)(const char *title, int x, int y, int w, int h, uint32_t flags);
    void        (*DestroyWindow)(void *win);
    void        (*SetWindowTitle)(void *win, const char *title);
    void        (*GetWindowSize)(void *win, int *w, int *h);
    int         (*GL_SetAttribute)(int attr, int value);
    void       *(*GL_CreateContext)(void *win);
    void        (*GL_DeleteContext)(void *ctx);
    int         (*GL_MakeCurrent)(void *win, void *ctx);
    int         (*GL_SetSwapInterval)(int interval);
    void        (*GL_SwapWindow)(void *win);
    void       *(*GL_GetProcAddress)(const char *proc);
    int         (*PollEvent)(Hm2SdlEvent *ev);
    int         (*SetRelativeMouseMode)(int enabled);
    int         (*GetRelativeMouseMode)(void);
    int         (*ShowCursor)(int toggle);
    uint32_t    (*OpenAudioDevice)(const char *device, int iscapture,
                                   const Hm2SdlAudioSpec *desired,
                                   Hm2SdlAudioSpec *obtained, int allowed_changes);
    void        (*PauseAudioDevice)(uint32_t dev, int pause_on);
    void        (*CloseAudioDevice)(uint32_t dev);
    void        (*LockAudioDevice)(uint32_t dev);
    void        (*UnlockAudioDevice)(uint32_t dev);

    /* Optional SDL2 GameController & Joystick API (Xbox / PlayStation / Generic HID) */
    int         (*NumJoysticks)(void);
    int         (*IsGameController)(int joystick_index);
    void       *(*GameControllerOpen)(int joystick_index);
    void        (*GameControllerClose)(void *controller);
    int         (*GameControllerGetAttached)(void *controller);
    const char *(*GameControllerName)(void *controller);
    uint16_t    (*GameControllerGetVendor)(void *controller);
    int16_t     (*GameControllerGetAxis)(void *controller, int axis);
    uint8_t     (*GameControllerGetButton)(void *controller, int button);
    void        (*GameControllerUpdate)(void);
    int         (*GameControllerAddMapping)(const char *mappingString);
    void       *(*JoystickOpen)(int device_index);
    void        (*JoystickClose)(void *joystick);
    int         (*JoystickGetAttached)(void *joystick);
    const char *(*JoystickName)(void *joystick);
    int16_t     (*JoystickGetAxis)(void *joystick, int axis);
    uint8_t     (*JoystickGetButton)(void *joystick, int button);
    uint8_t     (*JoystickGetHat)(void *joystick, int hat);
    void        (*JoystickUpdate)(void);
} Hm2SdlApi;

extern Hm2SdlApi g_hm2_sdl;

bool  hm2_sdl_load(void);
void  hm2_sdl_unload(void);
void *hm2_linux_get_sdl_window(void);

#endif /* HM2_SDL2_DYN_H */
