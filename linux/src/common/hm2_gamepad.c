/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_gamepad.c — Cross-Platform Physical Gamepad Engine (Linux & Windows)
 *
 * Supports:
 *  - Xbox (Xbox 360, Xbox One, Xbox Series X|S) via XInput (Windows) / SDL2 GameController (Linux)
 *  - PlayStation (DualShock 3, DualShock 4, DualSense, DualSense Edge) via SDL2 GameControllerDB & WinMM HID
 *  - Generic USB / Bluetooth HID controllers (8BitDo, Logitech, Gamesir, Ipega, Razer, Generic USB)
 *
 * Open-source libraries integrated:
 *  - SDL_GameControllerDB (Gabriel Jacobo / gabomdq & contributors, zlib license)
 *  - SDL2 GameController / Joystick ABI (Sam Lantinga & SDL contributors, zlib license)
 */

#include "hm2/hm2_gamepad.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
#include "hm2/hm2_sdl2_dyn.h"
#endif

/* DirectInput DIK scancode constants used by Hitman 2 */
#define HM2_DIK_ESCAPE   0x01
#define HM2_DIK_Q        0x10
#define HM2_DIK_W        0x11
#define HM2_DIK_E        0x12
#define HM2_DIK_R        0x13
#define HM2_DIK_I        0x17
#define HM2_DIK_LBRACKET 0x1A
#define HM2_DIK_RBRACKET 0x1B
#define HM2_DIK_RETURN   0x1C
#define HM2_DIK_LCONTROL 0x1D
#define HM2_DIK_A        0x1E
#define HM2_DIK_S        0x1F
#define HM2_DIK_D        0x20
#define HM2_DIK_G        0x22
#define HM2_DIK_LSHIFT   0x2A
#define HM2_DIK_Z        0x2C
#define HM2_DIK_B        0x30
#define HM2_DIK_M        0x32
#define HM2_DIK_SPACE    0x39
#define HM2_DIK_F1       0x3B
#define HM2_DIK_UP       0xC8
#define HM2_DIK_LEFT     0xCB
#define HM2_DIK_RIGHT    0xCD
#define HM2_DIK_DOWN     0xD0

static const char *k_slot_labels[HM2_GP_BTN_COUNT] = {
    "A (Xbox) / Cross (PS)",
    "B (Xbox) / Circle (PS)",
    "X (Xbox) / Square (PS)",
    "Y (Xbox) / Triangle (PS)",
    "LB / L1 (Zoom-)",
    "RB / R1 (Zoom+)",
    "LT / L2 (Trigger Left)",
    "RT / R2 (Trigger Right)",
    "L3 (Left Stick Click)",
    "R3 (Right Stick Click)",
    "Start / Options",
    "Select / Back / Share",
    "D-Pad Up",
    "D-Pad Down",
    "D-Pad Left",
    "D-Pad Right"
};

static const Hm2GamepadActionOption k_action_options[] = {
    { "Usar / Interagir (E)",        HM2_DIK_E,        -1 },
    { "Atirar / Atacar (Mouse Esq)", 0,                 0 },
    { "Mirar / Zoom (Mouse Dir)",    0,                 1 },
    { "Agachar / Furtivo (LCtrl)",   HM2_DIK_LCONTROL, -1 },
    { "Recarregar Arma (R)",         HM2_DIK_R,        -1 },
    { "Inventário (I)",              HM2_DIK_I,        -1 },
    { "Correr / Sprint (LShift)",    HM2_DIK_LSHIFT,   -1 },
    { "Câmera 1ª/3ª Pessoa (F1)",    HM2_DIK_F1,       -1 },
    { "Arma Anterior / Zoom- ([)",   HM2_DIK_LBRACKET, -1 },
    { "Próxima Arma / Zoom+ (])",    HM2_DIK_RBRACKET, -1 },
    { "Menu / Pausa (ESC)",          HM2_DIK_ESCAPE,   -1 },
    { "Mapa (M)",                    HM2_DIK_M,        -1 },
    { "Binóculos (B)",               HM2_DIK_B,        -1 },
    { "Largar Item (G)",             HM2_DIK_G,        -1 },
    { "Inclinar Esquerda (Q)",       HM2_DIK_Q,        -1 },
    { "Inclinar Direita (Z)",        HM2_DIK_Z,        -1 },
    { "Confirmar (Enter)",           HM2_DIK_RETURN,   -1 },
    { "Ação / Espaço (Space)",       HM2_DIK_SPACE,    -1 },
    { "Botão Meio Mouse (MMB)",      0,                 2 },
    { "Desativado (Nenhum)",         0,                -1 }
};

static int gp_stricmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

void hm2_gamepad_config_defaults(Hm2GamepadConfig *gp) {
    if (!gp) return;
    memset(gp, 0, sizeof(*gp));
    gp->enabled     = true;
    gp->profile     = HM2_GP_PROFILE_AUTO;
    gp->sensitivity = 15.5f;
    gp->deadzone    = 0.18f;
    gp->invert_y    = false;

    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        gp->bind_dik[i]   = 0;
        gp->bind_mouse[i] = -1;
    }

    gp->bind_dik[HM2_GP_BTN_A]          = HM2_DIK_E;
    gp->bind_dik[HM2_GP_BTN_B]          = HM2_DIK_LCONTROL;
    gp->bind_dik[HM2_GP_BTN_X]          = HM2_DIK_R;
    gp->bind_dik[HM2_GP_BTN_Y]          = HM2_DIK_I;
    gp->bind_dik[HM2_GP_BTN_L1]         = HM2_DIK_LBRACKET;
    gp->bind_dik[HM2_GP_BTN_R1]         = HM2_DIK_RBRACKET;
    gp->bind_mouse[HM2_GP_BTN_L2]       = 1; /* RMB Aim */
    gp->bind_mouse[HM2_GP_BTN_R2]       = 0; /* LMB Fire */
    gp->bind_dik[HM2_GP_BTN_L3]         = HM2_DIK_LSHIFT;
    gp->bind_dik[HM2_GP_BTN_R3]         = HM2_DIK_F1;
    gp->bind_dik[HM2_GP_BTN_START]      = HM2_DIK_ESCAPE;
    gp->bind_dik[HM2_GP_BTN_SELECT]     = HM2_DIK_M;
    gp->bind_dik[HM2_GP_BTN_DPAD_UP]    = HM2_DIK_B;
    gp->bind_dik[HM2_GP_BTN_DPAD_DOWN]  = HM2_DIK_G;
    gp->bind_dik[HM2_GP_BTN_DPAD_LEFT]  = HM2_DIK_Q;
    gp->bind_dik[HM2_GP_BTN_DPAD_RIGHT] = HM2_DIK_Z;
}

const char *hm2_gamepad_profile_code(Hm2GamepadProfile p) {
    switch (p) {
        case HM2_GP_PROFILE_XBOX:        return "xbox";
        case HM2_GP_PROFILE_PLAYSTATION: return "playstation";
        case HM2_GP_PROFILE_GENERIC:     return "generic";
        default:                         return "auto";
    }
}

Hm2GamepadProfile hm2_gamepad_profile_from_code(const char *code) {
    if (!code) return HM2_GP_PROFILE_AUTO;
    if (gp_stricmp(code, "xbox") == 0) return HM2_GP_PROFILE_XBOX;
    if (gp_stricmp(code, "playstation") == 0 || gp_stricmp(code, "ps") == 0) return HM2_GP_PROFILE_PLAYSTATION;
    if (gp_stricmp(code, "generic") == 0 || gp_stricmp(code, "hid") == 0) return HM2_GP_PROFILE_GENERIC;
    return HM2_GP_PROFILE_AUTO;
}

const char *hm2_gamepad_slot_label(int slot) {
    if (slot < 0 || slot >= HM2_GP_BTN_COUNT) return "Unknown";
    return k_slot_labels[slot];
}

const Hm2GamepadActionOption *hm2_gamepad_action_options(int *out_count) {
    int count = (int)(sizeof(k_action_options) / sizeof(k_action_options[0]));
    if (out_count) *out_count = count;
    return k_action_options;
}

int hm2_gamepad_find_action_index(uint8_t dik, int8_t mouse_btn) {
    int count = (int)(sizeof(k_action_options) / sizeof(k_action_options[0]));
    for (int i = 0; i < count; ++i) {
        if (k_action_options[i].dik == dik && k_action_options[i].mouse_btn == mouse_btn) {
            return i;
        }
    }
    return count - 1; /* None */
}

void hm2_gamepad_format_binding(uint8_t dik, int8_t mouse_btn, char *out_buf, size_t out_sz) {
    if (!out_buf || out_sz == 0) return;
    if (mouse_btn >= 0) {
        snprintf(out_buf, out_sz, "mouse:%d", (int)mouse_btn);
    } else if (dik != 0) {
        snprintf(out_buf, out_sz, "dik:0x%02X", (unsigned)dik);
    } else {
        snprintf(out_buf, out_sz, "none");
    }
}

bool hm2_gamepad_parse_binding(const char *str, uint8_t *out_dik, int8_t *out_mouse) {
    if (!str || !out_dik || !out_mouse) return false;
    if (gp_stricmp(str, "none") == 0) {
        *out_dik = 0;
        *out_mouse = -1;
        return true;
    }
    if (strncmp(str, "mouse:", 6) == 0 || strncmp(str, "MOUSE:", 6) == 0) {
        int m = atoi(str + 6);
        if (m >= 0 && m <= 2) {
            *out_dik = 0;
            *out_mouse = (int8_t)m;
            return true;
        }
    }
    if (strncmp(str, "dik:", 4) == 0 || strncmp(str, "DIK:", 4) == 0) {
        unsigned long v = strtoul(str + 4, NULL, 0);
        *out_dik = (uint8_t)(v & 0xFFu);
        *out_mouse = -1;
        return true;
    }
    return false;
}

/* ============================================================================
 * Runtime State & Common Input Normalization
 * ============================================================================ */
typedef struct Hm2GamepadRawState {
    bool  connected;
    float lx, ly;       /* Left stick  -1.0 .. +1.0 */
    float rx, ry;       /* Right stick -1.0 .. +1.0 */
    float lt, rt;       /* Triggers     0.0 .. +1.0 */
    bool  btn[HM2_GP_BTN_COUNT];
} Hm2GamepadRawState;

static Hm2GamepadConfig g_gp_cfg;
static bool             g_gp_inited = false;
static bool             g_prev_btn[HM2_GP_BTN_COUNT];
static bool             g_prev_ls[4]; /* W, A, S, D */
static float            g_look_accum_x = 0.0f;
static float            g_look_accum_y = 0.0f;

static Hm2GamepadProfile classify_vendor_and_name(uint16_t vid, const char *name) {
    if (vid == 0x045Eu) return HM2_GP_PROFILE_XBOX;
    if (vid == 0x054Cu) return HM2_GP_PROFILE_PLAYSTATION;
    if (name && name[0]) {
        char low[128];
        size_t i = 0;
        for (; i < sizeof(low) - 1 && name[i]; ++i) {
            low[i] = (char)tolower((unsigned char)name[i]);
        }
        low[i] = '\0';
        if (strstr(low, "xbox") || strstr(low, "xinput") || strstr(low, "x-box")) {
            return HM2_GP_PROFILE_XBOX;
        }
        if (strstr(low, "playstation") || strstr(low, "dualshock") ||
            strstr(low, "dualsense") || strstr(low, "sony") || strstr(low, "ps4") || strstr(low, "ps5")) {
            return HM2_GP_PROFILE_PLAYSTATION;
        }
    }
    return HM2_GP_PROFILE_GENERIC;
}

static void emit_slot(const Hm2GamepadSink *sink, int slot, bool down) {
    if (!sink || slot < 0 || slot >= HM2_GP_BTN_COUNT) return;
    int8_t  m = g_gp_cfg.bind_mouse[slot];
    uint8_t d = g_gp_cfg.bind_dik[slot];
    if (m >= 0 && sink->inject_mouse_btn) {
        sink->inject_mouse_btn((int)m, down);
    }
    if (d != 0 && sink->inject_key) {
        sink->inject_key(d, down);
    }
    /* Pair Enter with A/Cross when bound to Use (E) for smooth menu confirmation */
    if (slot == HM2_GP_BTN_A && d == HM2_DIK_E && sink->inject_key) {
        sink->inject_key(HM2_DIK_RETURN, down);
    }
}

static void release_all_inputs(const Hm2GamepadSink *sink) {
    if (!sink) return;
    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        if (g_prev_btn[i]) {
            emit_slot(sink, i, false);
            g_prev_btn[i] = false;
        }
    }
    static const uint8_t ls_diks[4] = { HM2_DIK_W, HM2_DIK_A, HM2_DIK_S, HM2_DIK_D };
    static const uint8_t arr_diks[4] = { HM2_DIK_UP, HM2_DIK_LEFT, HM2_DIK_DOWN, HM2_DIK_RIGHT };
    for (int i = 0; i < 4; ++i) {
        if (g_prev_ls[i] && sink->inject_key) {
            sink->inject_key(ls_diks[i], false);
            sink->inject_key(arr_diks[i], false);
            g_prev_ls[i] = false;
        }
    }
}

/* ============================================================================
 * Platform Backend: WINDOWS (Dynamic XInput + WinMM HID / PlayStation / Generic)
 * ============================================================================ */
#if defined(_WIN32)

typedef struct Hm2XInputGamepad {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
} Hm2XInputGamepad;

typedef struct Hm2XInputState {
    DWORD            dwPacketNumber;
    Hm2XInputGamepad Gamepad;
} Hm2XInputState;

typedef DWORD (WINAPI *PFN_XInputGetState)(DWORD dwUserIndex, Hm2XInputState *pState);

static HMODULE            g_xinput_dll = NULL;
static PFN_XInputGetState g_xinput_get_state = NULL;
static bool               g_win_backend_ready = false;

static void win_backend_init(const char *base_root) {
    (void)base_root;
    if (g_win_backend_ready) return;
    g_win_backend_ready = true;

    const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (int i = 0; i < 3; ++i) {
        g_xinput_dll = LoadLibraryA(dlls[i]);
        if (g_xinput_dll) {
            g_xinput_get_state = (PFN_XInputGetState)(void *)GetProcAddress(g_xinput_dll, "XInputGetState");
            if (g_xinput_get_state) {
                fprintf(stderr, "[HM2 GAMEPAD] Loaded %s (Xbox / XInput)\n", dlls[i]);
                break;
            }
            FreeLibrary(g_xinput_dll);
            g_xinput_dll = NULL;
        }
    }
}

static void win_backend_shutdown(void) {
    if (g_xinput_dll) {
        FreeLibrary(g_xinput_dll);
        g_xinput_dll = NULL;
    }
    g_xinput_get_state = NULL;
    g_win_backend_ready = false;
}

static float norm_s16(SHORT v) {
    float f = (v < 0) ? ((float)v / 32768.0f) : ((float)v / 32767.0f);
    if (f < -1.0f) f = -1.0f;
    if (f > 1.0f)  f = 1.0f;
    return f;
}

static float norm_u16_axis(DWORD v, DWORD mn, DWORD mx) {
    if (mx <= mn) return 0.0f;
    float f = ((float)(v - mn) / (float)(mx - mn)) * 2.0f - 1.0f;
    if (f < -1.0f) f = -1.0f;
    if (f > 1.0f)  f = 1.0f;
    return f;
}

static void win_backend_read(Hm2GamepadRawState *out) {
    memset(out, 0, sizeof(*out));

    /* 1. Try XInput first (Xbox 360 / One / Series X|S & XInput-mode controllers) */
    if (g_xinput_get_state) {
        for (DWORD idx = 0; idx < 4; ++idx) {
            Hm2XInputState st;
            memset(&st, 0, sizeof(st));
            if (g_xinput_get_state(idx, &st) == ERROR_SUCCESS) {
                WORD b = st.Gamepad.wButtons;
                out->connected = true;
                out->lx = norm_s16(st.Gamepad.sThumbLX);
                out->ly = -norm_s16(st.Gamepad.sThumbLY); /* Up = -1 */
                out->rx = norm_s16(st.Gamepad.sThumbRX);
                out->ry = -norm_s16(st.Gamepad.sThumbRY);
                out->lt = (float)st.Gamepad.bLeftTrigger / 255.0f;
                out->rt = (float)st.Gamepad.bRightTrigger / 255.0f;

                out->btn[HM2_GP_BTN_A]          = (b & 0x1000u) != 0;
                out->btn[HM2_GP_BTN_B]          = (b & 0x2000u) != 0;
                out->btn[HM2_GP_BTN_X]          = (b & 0x4000u) != 0;
                out->btn[HM2_GP_BTN_Y]          = (b & 0x8000u) != 0;
                out->btn[HM2_GP_BTN_L1]         = (b & 0x0100u) != 0;
                out->btn[HM2_GP_BTN_R1]         = (b & 0x0200u) != 0;
                out->btn[HM2_GP_BTN_L2]         = (out->lt > 0.35f);
                out->btn[HM2_GP_BTN_R2]         = (out->rt > 0.35f);
                out->btn[HM2_GP_BTN_L3]         = (b & 0x0040u) != 0;
                out->btn[HM2_GP_BTN_R3]         = (b & 0x0080u) != 0;
                out->btn[HM2_GP_BTN_START]      = (b & 0x0010u) != 0;
                out->btn[HM2_GP_BTN_SELECT]     = (b & 0x0020u) != 0;
                out->btn[HM2_GP_BTN_DPAD_UP]    = (b & 0x0001u) != 0;
                out->btn[HM2_GP_BTN_DPAD_DOWN]  = (b & 0x0002u) != 0;
                out->btn[HM2_GP_BTN_DPAD_LEFT]  = (b & 0x0004u) != 0;
                out->btn[HM2_GP_BTN_DPAD_RIGHT] = (b & 0x0008u) != 0;
                return;
            }
        }
    }

    /* 2. Fallback: WinMM Joystick API (PlayStation DS4/DualSense & Generic DirectInput/HID) */
    UINT num_devs = joyGetNumDevs();
    if (num_devs > 16) num_devs = 16;
    for (UINT id = 0; id < num_devs; ++id) {
        JOYINFOEX ji;
        memset(&ji, 0, sizeof(ji));
        ji.dwSize  = sizeof(ji);
        ji.dwFlags = JOY_RETURNALL;
        if (joyGetPosEx(id, &ji) != JOYERR_NOERROR) continue;

        JOYCAPSA caps;
        memset(&caps, 0, sizeof(caps));
        joyGetDevCapsA(id, &caps, sizeof(caps));

        Hm2GamepadProfile prof = g_gp_cfg.profile;
        if (prof == HM2_GP_PROFILE_AUTO) {
            prof = classify_vendor_and_name((uint16_t)caps.wMid, caps.szPname);
        }

        out->connected = true;
        out->lx = norm_u16_axis(ji.dwXpos, caps.wXmin, caps.wXmax);
        out->ly = norm_u16_axis(ji.dwYpos, caps.wYmin, caps.wYmax);

        /* Right stick normalization: Sony DS4/DualSense use Z/R; Generic HID uses Z/R or U/V */
        if (prof == HM2_GP_PROFILE_PLAYSTATION) {
            out->rx = norm_u16_axis(ji.dwZpos, caps.wZmin, caps.wZmax);
            out->ry = norm_u16_axis(ji.dwRpos, caps.wRmin, caps.wRmax);
            out->lt = (norm_u16_axis(ji.dwUpos, caps.wUmin, caps.wUmax) + 1.0f) * 0.5f;
            out->rt = (norm_u16_axis(ji.dwVpos, caps.wVmin, caps.wVmax) + 1.0f) * 0.5f;

            /* Sony HID button layout (SDL_GameControllerDB standard for DS4/DualSense on Windows) */
            DWORD b = ji.dwButtons;
            out->btn[HM2_GP_BTN_X]      = (b & (1u << 0)) != 0; /* Square */
            out->btn[HM2_GP_BTN_A]      = (b & (1u << 1)) != 0; /* Cross */
            out->btn[HM2_GP_BTN_B]      = (b & (1u << 2)) != 0; /* Circle */
            out->btn[HM2_GP_BTN_Y]      = (b & (1u << 3)) != 0; /* Triangle */
            out->btn[HM2_GP_BTN_L1]     = (b & (1u << 4)) != 0;
            out->btn[HM2_GP_BTN_R1]     = (b & (1u << 5)) != 0;
            out->btn[HM2_GP_BTN_L2]     = ((b & (1u << 6)) != 0) || (out->lt > 0.35f);
            out->btn[HM2_GP_BTN_R2]     = ((b & (1u << 7)) != 0) || (out->rt > 0.35f);
            out->btn[HM2_GP_BTN_SELECT] = (b & (1u << 8)) != 0; /* Share / Create */
            out->btn[HM2_GP_BTN_START]  = (b & (1u << 9)) != 0; /* Options */
            out->btn[HM2_GP_BTN_L3]     = (b & (1u << 10)) != 0;
            out->btn[HM2_GP_BTN_R3]     = (b & (1u << 11)) != 0;
        } else {
            /* Generic USB / DirectInput HID layout */
            if (caps.wCaps & JOYCAPS_HASR) {
                out->rx = norm_u16_axis(ji.dwZpos, caps.wZmin, caps.wZmax);
                out->ry = norm_u16_axis(ji.dwRpos, caps.wRmin, caps.wRmax);
            } else if (caps.wCaps & JOYCAPS_HASU) {
                out->rx = norm_u16_axis(ji.dwUpos, caps.wUmin, caps.wUmax);
                out->ry = norm_u16_axis(ji.dwVpos, caps.wVmin, caps.wVmax);
            }
            DWORD b = ji.dwButtons;
            out->btn[HM2_GP_BTN_A]      = (b & (1u << 0)) != 0;
            out->btn[HM2_GP_BTN_B]      = (b & (1u << 1)) != 0;
            out->btn[HM2_GP_BTN_X]      = (b & (1u << 2)) != 0;
            out->btn[HM2_GP_BTN_Y]      = (b & (1u << 3)) != 0;
            out->btn[HM2_GP_BTN_L1]     = (b & (1u << 4)) != 0;
            out->btn[HM2_GP_BTN_R1]     = (b & (1u << 5)) != 0;
            out->btn[HM2_GP_BTN_L2]     = (b & (1u << 6)) != 0;
            out->btn[HM2_GP_BTN_R2]     = (b & (1u << 7)) != 0;
            out->btn[HM2_GP_BTN_SELECT] = (b & (1u << 8)) != 0;
            out->btn[HM2_GP_BTN_START]  = (b & (1u << 9)) != 0;
            out->btn[HM2_GP_BTN_L3]     = (b & (1u << 10)) != 0;
            out->btn[HM2_GP_BTN_R3]     = (b & (1u << 11)) != 0;
        }

        /* POV Hat -> D-Pad */
        if (ji.dwPOV != 0xFFFFu && ji.dwPOV < 36000u) {
            DWORD pov = ji.dwPOV;
            if (pov >= 31500u || pov <= 4500u)  out->btn[HM2_GP_BTN_DPAD_UP]    = true;
            if (pov >= 4500u  && pov <= 13500u) out->btn[HM2_GP_BTN_DPAD_RIGHT] = true;
            if (pov >= 13500u && pov <= 22500u) out->btn[HM2_GP_BTN_DPAD_DOWN]  = true;
            if (pov >= 22500u && pov <= 31500u) out->btn[HM2_GP_BTN_DPAD_LEFT]  = true;
        }
        return;
    }
}

bool hm2_gamepad_detect_connected(char *out_name, size_t name_sz, Hm2GamepadProfile *out_profile) {
    win_backend_init(NULL);
    if (g_xinput_get_state) {
        for (DWORD idx = 0; idx < 4; ++idx) {
            Hm2XInputState st;
            if (g_xinput_get_state(idx, &st) == ERROR_SUCCESS) {
                if (out_name && name_sz > 0) snprintf(out_name, name_sz, "Xbox / XInput Controller #%u", (unsigned)(idx + 1));
                if (out_profile) *out_profile = HM2_GP_PROFILE_XBOX;
                return true;
            }
        }
    }
    UINT num_devs = joyGetNumDevs();
    if (num_devs > 16) num_devs = 16;
    for (UINT id = 0; id < num_devs; ++id) {
        JOYINFOEX ji;
        memset(&ji, 0, sizeof(ji));
        ji.dwSize = sizeof(ji);
        ji.dwFlags = JOY_RETURNBUTTONS;
        if (joyGetPosEx(id, &ji) == JOYERR_NOERROR) {
            JOYCAPSA caps;
            memset(&caps, 0, sizeof(caps));
            joyGetDevCapsA(id, &caps, sizeof(caps));
            if (out_name && name_sz > 0) {
                snprintf(out_name, name_sz, "%s", caps.szPname[0] ? caps.szPname : "Generic HID Controller");
            }
            if (out_profile) *out_profile = classify_vendor_and_name((uint16_t)caps.wMid, caps.szPname);
            return true;
        }
    }
    if (out_name && name_sz > 0) out_name[0] = '\0';
    if (out_profile) *out_profile = HM2_GP_PROFILE_AUTO;
    return false;
}

/* ============================================================================
 * Platform Backend: LINUX (Dynamic SDL2 GameController + SDL_GameControllerDB + Joystick Fallback)
 * ============================================================================ */
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)

static void *g_sdl_ctrl = NULL;
static void *g_sdl_joy  = NULL;
static bool  g_linux_subsys_inited = false;
static char  g_linux_ctrl_name[128] = {0};
static Hm2GamepadProfile g_linux_ctrl_profile = HM2_GP_PROFILE_GENERIC;

static float norm_sdl_axis(int16_t v) {
    float f = (v < 0) ? ((float)v / 32768.0f) : ((float)v / 32767.0f);
    if (f < -1.0f) f = -1.0f;
    if (f > 1.0f)  f = 1.0f;
    return f;
}

static void linux_load_gamecontrollerdb(const char *base_root) {
    if (!g_hm2_sdl.GameControllerAddMapping) return;
    char path[512];
    const char *root = (base_root && base_root[0]) ? base_root : ".";
    snprintf(path, sizeof(path), "%s/third_party/sdl_gamecontrollerdb/gamecontrollerdb.txt", root);

    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    int added = 0;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0' || *p == '#' || *p == '\r' || *p == '\n') continue;
        size_t len = strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n')) p[--len] = '\0';
        if (g_hm2_sdl.GameControllerAddMapping(p) > 0) added++;
    }
    fclose(fp);
    if (added > 0) {
        fprintf(stderr, "[HM2 GAMEPAD] Loaded %d SDL_GameControllerDB mappings from %s\n", added, path);
    }
}

static void linux_try_open_controller(void) {
    if (!g_hm2_sdl.NumJoysticks) return;
    if (g_sdl_ctrl && g_hm2_sdl.GameControllerGetAttached && g_hm2_sdl.GameControllerGetAttached(g_sdl_ctrl)) {
        return;
    }
    if (g_sdl_ctrl && g_hm2_sdl.GameControllerClose) {
        g_hm2_sdl.GameControllerClose(g_sdl_ctrl);
        g_sdl_ctrl = NULL;
    }
    if (g_sdl_joy && g_hm2_sdl.JoystickGetAttached && g_hm2_sdl.JoystickGetAttached(g_sdl_joy)) {
        return;
    }
    if (g_sdl_joy && g_hm2_sdl.JoystickClose) {
        g_hm2_sdl.JoystickClose(g_sdl_joy);
        g_sdl_joy = NULL;
    }

    int n = g_hm2_sdl.NumJoysticks();
    for (int i = 0; i < n; ++i) {
        if (g_hm2_sdl.IsGameController && g_hm2_sdl.IsGameController(i) && g_hm2_sdl.GameControllerOpen) {
            g_sdl_ctrl = g_hm2_sdl.GameControllerOpen(i);
            if (g_sdl_ctrl) {
                const char *nm = g_hm2_sdl.GameControllerName ? g_hm2_sdl.GameControllerName(g_sdl_ctrl) : "SDL2 GameController";
                uint16_t vid = g_hm2_sdl.GameControllerGetVendor ? g_hm2_sdl.GameControllerGetVendor(g_sdl_ctrl) : 0;
                snprintf(g_linux_ctrl_name, sizeof(g_linux_ctrl_name), "%s", nm ? nm : "SDL2 GameController");
                g_linux_ctrl_profile = classify_vendor_and_name(vid, g_linux_ctrl_name);
                fprintf(stderr, "[HM2 GAMEPAD] Connected (SDL2 GameController): %s (VID=0x%04X, profile=%s)\n",
                        g_linux_ctrl_name, (unsigned)vid, hm2_gamepad_profile_code(g_linux_ctrl_profile));
                return;
            }
        }
    }
    /* Fallback to raw SDL_Joystick for unmapped generic USB/Bluetooth gamepads */
    for (int i = 0; i < n; ++i) {
        if (g_hm2_sdl.JoystickOpen) {
            g_sdl_joy = g_hm2_sdl.JoystickOpen(i);
            if (g_sdl_joy) {
                const char *nm = g_hm2_sdl.JoystickName ? g_hm2_sdl.JoystickName(g_sdl_joy) : "Generic Joystick";
                snprintf(g_linux_ctrl_name, sizeof(g_linux_ctrl_name), "%s", nm ? nm : "Generic Joystick");
                g_linux_ctrl_profile = classify_vendor_and_name(0, g_linux_ctrl_name);
                fprintf(stderr, "[HM2 GAMEPAD] Connected (Generic Joystick Fallback): %s\n", g_linux_ctrl_name);
                return;
            }
        }
    }
}

static void linux_backend_init(const char *base_root) {
    if (!g_hm2_sdl.lib_handle) hm2_sdl_load();
    if (!g_hm2_sdl.InitSubSystem) return;
    if (!g_linux_subsys_inited) {
        g_hm2_sdl.InitSubSystem(HM2_SDL_INIT_JOYSTICK | HM2_SDL_INIT_GAMECONTROLLER);
        g_linux_subsys_inited = true;
    }
    linux_load_gamecontrollerdb(base_root);
    linux_try_open_controller();
}

static void linux_backend_shutdown(void) {
    if (g_sdl_ctrl && g_hm2_sdl.GameControllerClose) {
        g_hm2_sdl.GameControllerClose(g_sdl_ctrl);
        g_sdl_ctrl = NULL;
    }
    if (g_sdl_joy && g_hm2_sdl.JoystickClose) {
        g_hm2_sdl.JoystickClose(g_sdl_joy);
        g_sdl_joy = NULL;
    }
}

static void linux_backend_read(Hm2GamepadRawState *out) {
    memset(out, 0, sizeof(*out));
    if (!g_hm2_sdl.lib_handle) return;
    if (g_hm2_sdl.GameControllerUpdate) g_hm2_sdl.GameControllerUpdate();
    if (g_hm2_sdl.JoystickUpdate)       g_hm2_sdl.JoystickUpdate();

    linux_try_open_controller();

    if (g_sdl_ctrl && g_hm2_sdl.GameControllerGetAxis && g_hm2_sdl.GameControllerGetButton) {
        out->connected = true;
        out->lx = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_LEFTX));
        out->ly = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_LEFTY));
        out->rx = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_RIGHTX));
        out->ry = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_RIGHTY));
        out->lt = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_TRIGGERLEFT));
        out->rt = norm_sdl_axis(g_hm2_sdl.GameControllerGetAxis(g_sdl_ctrl, HM2_SDL_CONTROLLER_AXIS_TRIGGERRIGHT));

        out->btn[HM2_GP_BTN_A]          = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_A) != 0;
        out->btn[HM2_GP_BTN_B]          = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_B) != 0;
        out->btn[HM2_GP_BTN_X]          = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_X) != 0;
        out->btn[HM2_GP_BTN_Y]          = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_Y) != 0;
        out->btn[HM2_GP_BTN_L1]         = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
        out->btn[HM2_GP_BTN_R1]         = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
        out->btn[HM2_GP_BTN_L2]         = (out->lt > 0.35f);
        out->btn[HM2_GP_BTN_R2]         = (out->rt > 0.35f);
        out->btn[HM2_GP_BTN_L3]         = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_LEFTSTICK) != 0;
        out->btn[HM2_GP_BTN_R3]         = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_RIGHTSTICK) != 0;
        out->btn[HM2_GP_BTN_START]      = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_START) != 0;
        out->btn[HM2_GP_BTN_SELECT]     = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_BACK) != 0;
        out->btn[HM2_GP_BTN_DPAD_UP]    = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_DPAD_UP) != 0;
        out->btn[HM2_GP_BTN_DPAD_DOWN]  = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0;
        out->btn[HM2_GP_BTN_DPAD_LEFT]  = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0;
        out->btn[HM2_GP_BTN_DPAD_RIGHT] = g_hm2_sdl.GameControllerGetButton(g_sdl_ctrl, HM2_SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0;
        return;
    }

    if (g_sdl_joy && g_hm2_sdl.JoystickGetAxis && g_hm2_sdl.JoystickGetButton) {
        out->connected = true;
        out->lx = norm_sdl_axis(g_hm2_sdl.JoystickGetAxis(g_sdl_joy, 0));
        out->ly = norm_sdl_axis(g_hm2_sdl.JoystickGetAxis(g_sdl_joy, 1));
        out->rx = norm_sdl_axis(g_hm2_sdl.JoystickGetAxis(g_sdl_joy, 2));
        out->ry = norm_sdl_axis(g_hm2_sdl.JoystickGetAxis(g_sdl_joy, 3));

        out->btn[HM2_GP_BTN_A]      = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 0) != 0;
        out->btn[HM2_GP_BTN_B]      = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 1) != 0;
        out->btn[HM2_GP_BTN_X]      = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 2) != 0;
        out->btn[HM2_GP_BTN_Y]      = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 3) != 0;
        out->btn[HM2_GP_BTN_L1]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 4) != 0;
        out->btn[HM2_GP_BTN_R1]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 5) != 0;
        out->btn[HM2_GP_BTN_L2]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 6) != 0;
        out->btn[HM2_GP_BTN_R2]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 7) != 0;
        out->btn[HM2_GP_BTN_SELECT] = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 8) != 0;
        out->btn[HM2_GP_BTN_START]  = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 9) != 0;
        out->btn[HM2_GP_BTN_L3]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 10) != 0;
        out->btn[HM2_GP_BTN_R3]     = g_hm2_sdl.JoystickGetButton(g_sdl_joy, 11) != 0;

        if (g_hm2_sdl.JoystickGetHat) {
            uint8_t hat = g_hm2_sdl.JoystickGetHat(g_sdl_joy, 0);
            out->btn[HM2_GP_BTN_DPAD_UP]    = (hat & 0x01u) != 0;
            out->btn[HM2_GP_BTN_DPAD_RIGHT] = (hat & 0x02u) != 0;
            out->btn[HM2_GP_BTN_DPAD_DOWN]  = (hat & 0x04u) != 0;
            out->btn[HM2_GP_BTN_DPAD_LEFT]  = (hat & 0x08u) != 0;
        }
    }
}

bool hm2_gamepad_detect_connected(char *out_name, size_t name_sz, Hm2GamepadProfile *out_profile) {
    linux_try_open_controller();
    if (g_sdl_ctrl || g_sdl_joy) {
        if (out_name && name_sz > 0) snprintf(out_name, name_sz, "%s", g_linux_ctrl_name);
        if (out_profile) *out_profile = g_linux_ctrl_profile;
        return true;
    }
    if (out_name && name_sz > 0) out_name[0] = '\0';
    if (out_profile) *out_profile = HM2_GP_PROFILE_AUTO;
    return false;
}

#else
static void stub_backend_init(const char *base_root) { (void)base_root; }
static void stub_backend_shutdown(void) {}
static void stub_backend_read(Hm2GamepadRawState *out) { memset(out, 0, sizeof(*out)); }
bool hm2_gamepad_detect_connected(char *out_name, size_t name_sz, Hm2GamepadProfile *out_profile) {
    if (out_name && name_sz > 0) out_name[0] = '\0';
    if (out_profile) *out_profile = HM2_GP_PROFILE_AUTO;
    return false;
}
#endif

/* ============================================================================
 * Public Lifecycle & Frame Polling
 * ============================================================================ */
void hm2_gamepad_init(const Hm2GamepadConfig *cfg, const char *base_root) {
    if (cfg) {
        g_gp_cfg = *cfg;
    } else {
        hm2_gamepad_config_defaults(&g_gp_cfg);
    }
    memset(g_prev_btn, 0, sizeof(g_prev_btn));
    memset(g_prev_ls, 0, sizeof(g_prev_ls));
    g_look_accum_x = 0.0f;
    g_look_accum_y = 0.0f;
    g_gp_inited = true;

#if defined(_WIN32)
    win_backend_init(base_root);
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    linux_backend_init(base_root);
#else
    stub_backend_init(base_root);
#endif
}

void hm2_gamepad_update_config(const Hm2GamepadConfig *cfg) {
    if (cfg) g_gp_cfg = *cfg;
}

void hm2_gamepad_shutdown(void) {
    if (!g_gp_inited) return;
#if defined(_WIN32)
    win_backend_shutdown();
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    linux_backend_shutdown();
#else
    stub_backend_shutdown();
#endif
    g_gp_inited = false;
}

void hm2_gamepad_poll(const Hm2GamepadSink *sink, float dt_seconds) {
    if (!g_gp_inited || !sink) return;
    if (!g_gp_cfg.enabled) {
        release_all_inputs(sink);
        return;
    }

    Hm2GamepadRawState raw;
#if defined(_WIN32)
    win_backend_read(&raw);
#elif defined(__linux__) && !defined(__EMSCRIPTEN__)
    linux_backend_read(&raw);
#else
    stub_backend_read(&raw);
#endif

    if (!raw.connected) {
        release_all_inputs(sink);
        return;
    }

    /* 1. Digital & trigger buttons */
    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        bool down = raw.btn[i];
        if (down != g_prev_btn[i]) {
            g_prev_btn[i] = down;
            emit_slot(sink, i, down);
        }
    }

    /* 2. Left stick -> WASD + Arrow keys (for menus & movement) */
    float dead = g_gp_cfg.deadzone;
    if (dead < 0.05f) dead = 0.05f;
    if (dead > 0.35f) dead = 0.35f;

    float ls_thr = dead + 0.14f;
    if (ls_thr > 0.50f) ls_thr = 0.50f;

    bool want_ls[4] = {
        (raw.ly < -ls_thr), /* W / Up */
        (raw.lx < -ls_thr), /* A / Left */
        (raw.ly >  ls_thr), /* S / Down */
        (raw.lx >  ls_thr)  /* D / Right */
    };
    static const uint8_t ls_diks[4]  = { HM2_DIK_W, HM2_DIK_A, HM2_DIK_S, HM2_DIK_D };
    static const uint8_t arr_diks[4] = { HM2_DIK_UP, HM2_DIK_LEFT, HM2_DIK_DOWN, HM2_DIK_RIGHT };
    for (int i = 0; i < 4; ++i) {
        if (want_ls[i] != g_prev_ls[i]) {
            g_prev_ls[i] = want_ls[i];
            if (sink->inject_key) {
                sink->inject_key(ls_diks[i], want_ls[i]);
                sink->inject_key(arr_diks[i], want_ls[i]);
            }
        }
    }

    /* 3. Right stick -> smooth quadratic camera look scaled by dt (60 Hz baseline) */
    float mag = sqrtf(raw.rx * raw.rx + raw.ry * raw.ry);
    if (mag > dead && sink->inject_mouse_delta) {
        float dt_scale = (dt_seconds > 0.0f) ? (dt_seconds * 60.0f) : 1.0f;
        if (dt_scale > 3.0f) dt_scale = 3.0f;
        float norm = (mag - dead) / ((1.0f - dead) > 0.05f ? (1.0f - dead) : 0.05f);
        if (norm > 1.0f) norm = 1.0f;
        float curved = norm * norm;
        float sens = g_gp_cfg.sensitivity;
        if (sens < 4.0f)  sens = 4.0f;
        if (sens > 32.0f) sens = 32.0f;
        float y_sign = g_gp_cfg.invert_y ? -1.0f : 1.0f;

        g_look_accum_x += (raw.rx / mag) * curved * sens * dt_scale;
        g_look_accum_y += (raw.ry / mag) * curved * sens * y_sign * dt_scale;

        int32_t dx = (int32_t)g_look_accum_x;
        int32_t dy = (int32_t)g_look_accum_y;
        if (dx != 0 || dy != 0) {
            g_look_accum_x -= (float)dx;
            g_look_accum_y -= (float)dy;
            sink->inject_mouse_delta(dx, dy);
        }
    } else {
        g_look_accum_x = 0.0f;
        g_look_accum_y = 0.0f;
    }
}
