/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gamepad.h — Unified Physical Gamepad Support (Xbox, PlayStation, Generic HID)
 *
 * Open-source libraries and standards integrated:
 *  - SDL_GameControllerDB (Gabriel Jacobo / gabomdq & contributors, zlib license)
 *  - SDL2 GameController & Joystick ABI (Sam Lantinga & SDL contributors, zlib license)
 *  - Windows XInput / WinMM Joystick HID normalization
 *
 * See CREDITS_GAMEPAD_LIBS.md for full attribution and licenses.
 */
#ifndef HM2_GAMEPAD_H
#define HM2_GAMEPAD_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 16 remappable physical controller button slots (matching Android & WebAssembly ports) */
typedef enum Hm2GamepadSlot {
    HM2_GP_BTN_A          = 0,  /* Xbox A / PlayStation Cross / Generic 1 */
    HM2_GP_BTN_B          = 1,  /* Xbox B / PlayStation Circle / Generic 2 */
    HM2_GP_BTN_X          = 2,  /* Xbox X / PlayStation Square / Generic 3 */
    HM2_GP_BTN_Y          = 3,  /* Xbox Y / PlayStation Triangle / Generic 4 */
    HM2_GP_BTN_L1         = 4,  /* LB / L1 */
    HM2_GP_BTN_R1         = 5,  /* RB / R1 */
    HM2_GP_BTN_L2         = 6,  /* LT / L2 */
    HM2_GP_BTN_R2         = 7,  /* RT / R2 */
    HM2_GP_BTN_L3         = 8,  /* Left Stick Click (L3) */
    HM2_GP_BTN_R3         = 9,  /* Right Stick Click (R3) */
    HM2_GP_BTN_START      = 10, /* Start / Menu / Options */
    HM2_GP_BTN_SELECT     = 11, /* Back / View / Share / Create */
    HM2_GP_BTN_DPAD_UP    = 12, /* D-Pad Up */
    HM2_GP_BTN_DPAD_DOWN  = 13, /* D-Pad Down */
    HM2_GP_BTN_DPAD_LEFT  = 14, /* D-Pad Left */
    HM2_GP_BTN_DPAD_RIGHT = 15, /* D-Pad Right */
    HM2_GP_BTN_COUNT      = 16
} Hm2GamepadSlot;

typedef enum Hm2GamepadProfile {
    HM2_GP_PROFILE_AUTO        = 0,
    HM2_GP_PROFILE_XBOX        = 1,
    HM2_GP_PROFILE_PLAYSTATION = 2,
    HM2_GP_PROFILE_GENERIC     = 3
} Hm2GamepadProfile;

typedef struct Hm2GamepadConfig {
    bool              enabled;
    Hm2GamepadProfile profile;
    float             sensitivity;               /* 4.0f .. 32.0f (default 15.5f) */
    float             deadzone;                  /* 0.05f .. 0.35f (default 0.18f) */
    bool              invert_y;                  /* Invert right-stick vertical look */
    uint8_t           bind_dik[HM2_GP_BTN_COUNT];/* DirectInput DIK scancode (0 = none) */
    int8_t            bind_mouse[HM2_GP_BTN_COUNT]; /* -1 = none, 0 = LMB, 1 = RMB, 2 = MMB */
} Hm2GamepadConfig;

typedef struct Hm2GamepadActionOption {
    const char *label;
    uint8_t     dik;
    int8_t      mouse_btn; /* -1 = key, 0 = LMB, 1 = RMB, 2 = MMB */
} Hm2GamepadActionOption;

/* Input sink callbacks provided by the active platform bridge (Win32 or Linux) */
typedef struct Hm2GamepadSink {
    void (*inject_key)(uint8_t dik, bool down);
    void (*inject_mouse_btn)(int button, bool down); /* 0=LMB, 1=RMB, 2=MMB */
    void (*inject_mouse_delta)(int32_t dx, int32_t dy);
} Hm2GamepadSink;

/* Configuration helpers */
void        hm2_gamepad_config_defaults(Hm2GamepadConfig *gp);
const char *hm2_gamepad_profile_code(Hm2GamepadProfile p);
Hm2GamepadProfile hm2_gamepad_profile_from_code(const char *code);
const char *hm2_gamepad_slot_label(int slot);
const Hm2GamepadActionOption *hm2_gamepad_action_options(int *out_count);
int         hm2_gamepad_find_action_index(uint8_t dik, int8_t mouse_btn);
void        hm2_gamepad_format_binding(uint8_t dik, int8_t mouse_btn, char *out_buf, size_t out_sz);
bool        hm2_gamepad_parse_binding(const char *str, uint8_t *out_dik, int8_t *out_mouse);

/* Runtime gamepad lifecycle & polling (called by platform bridge at frame/pump rate) */
void        hm2_gamepad_init(const Hm2GamepadConfig *cfg, const char *base_root);
void        hm2_gamepad_update_config(const Hm2GamepadConfig *cfg);
void        hm2_gamepad_shutdown(void);
void        hm2_gamepad_poll(const Hm2GamepadSink *sink, float dt_seconds);

/* Live controller detection summary for launchers & HUD */
bool        hm2_gamepad_detect_connected(char *out_name, size_t name_sz, Hm2GamepadProfile *out_profile);

#ifdef __cplusplus
}
#endif

#endif /* HM2_GAMEPAD_H */
