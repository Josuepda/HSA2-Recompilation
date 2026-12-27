/* SPDX-License-Identifier: GPL-3.0-or-later */
package pt.josue.hm2recomp;

import android.content.Context;
import android.content.SharedPreferences;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;

import org.json.JSONObject;

/**
 * Unified Physical Gamepad Controller Adapter for Hitman 2: Silent Assassin (ARM64 Android).
 *
 * Adapted from:
 *  - SDL_GameControllerDB (Gabriel Jacobo / gabomdq & contributors, zlib license):
 *    Android platform axis/button normalization for Xbox, PlayStation DualShock 4/DualSense,
 *    and Generic HID/Bluetooth controllers.
 *  - Google AGDK Game Controller / Paddleboat (Google / AOSP, Apache 2.0):
 *    Vendor/Product ID profiling, InputManager hot-plug detection, radial deadzone filtering,
 *    and continuous 60 Hz right-stick camera look integration.
 *
 * See Port Android C/CREDITS_GAMEPAD_LIBS.md for full library credits and licenses.
 */
public final class GamepadControllerAdapter implements InputManager.InputDeviceListener {

    public enum ControllerProfile {
        NONE("Nenhum controle conectado"),
        XBOX("Xbox"),
        PLAYSTATION("PlayStation"),
        GENERIC("Genérico HID");

        public final String displayName;
        ControllerProfile(String name) { this.displayName = name; }
    }

    public interface StatusListener {
        void onControllerStatusChanged(String statusText, ControllerProfile profile);
    }

    private static final int VENDOR_MICROSOFT = 0x045E;
    private static final int VENDOR_SONY      = 0x054C;
    private static final String PREFS_GP      = "hm2_gamepad_cfg";
    private static final String KEY_GP_JSON   = "gamepad_config_v1";

    /* Remappable physical gamepad buttons (16 slots covering Xbox / PlayStation / Generic) */
    public static final int BTN_A          = 0;
    public static final int BTN_B          = 1;
    public static final int BTN_X          = 2;
    public static final int BTN_Y          = 3;
    public static final int BTN_L1         = 4;
    public static final int BTN_R1         = 5;
    public static final int BTN_L2         = 6;
    public static final int BTN_R2         = 7;
    public static final int BTN_L3         = 8;
    public static final int BTN_R3         = 9;
    public static final int BTN_START      = 10;
    public static final int BTN_SELECT     = 11;
    public static final int BTN_DPAD_UP    = 12;
    public static final int BTN_DPAD_DOWN  = 13;
    public static final int BTN_DPAD_LEFT  = 14;
    public static final int BTN_DPAD_RIGHT = 15;
    public static final int BTN_COUNT      = 16;

    public static final String[] BUTTON_LABELS = new String[] {
        "Botão A (Xbox) / ✕ (PS)",
        "Botão B (Xbox) / ○ (PS)",
        "Botão X (Xbox) / □ (PS)",
        "Botão Y (Xbox) / △ (PS)",
        "Botão LB / L1 (Zoom- na Mira)",
        "Botão RB / R1 (Zoom+ na Mira)",
        "Gatilho LT / L2",
        "Gatilho RT / R2",
        "Clique Analógico Esq. (L3)",
        "Clique Analógico Dir. (R3)",
        "Start / Options",
        "Select / Back / Share",
        "D-Pad Cima (▲)",
        "D-Pad Baixo (▼)",
        "D-Pad Esquerda (◀)",
        "D-Pad Direita (▶)"
    };

    public static final class GamepadConfig {
        public float sensitivity = 15.5f;   /* 4.0 .. 32.0 */
        public float deadzone    = 0.18f;   /* 0.05 .. 0.35 */
        public boolean invertY   = false;
        public final int[] bindDik   = new int[BTN_COUNT];
        public final int[] bindMouse = new int[BTN_COUNT];

        public GamepadConfig() {
            resetDefaults();
        }

        public void resetDefaults() {
            sensitivity = 15.5f;
            deadzone    = 0.18f;
            invertY     = false;
            for (int i = 0; i < BTN_COUNT; ++i) { bindDik[i] = 0; bindMouse[i] = -1; }
            bindDik[BTN_A]          = TouchLayoutManager.DIK_E;
            bindDik[BTN_B]          = TouchLayoutManager.DIK_LCTRL;
            bindDik[BTN_X]          = TouchLayoutManager.DIK_R;
            bindDik[BTN_Y]          = TouchLayoutManager.DIK_I;
            bindDik[BTN_L1]         = TouchLayoutManager.DIK_LBRKT;
            bindDik[BTN_R1]         = TouchLayoutManager.DIK_RBRKT;
            bindMouse[BTN_L2]       = 1; /* RMB Aim */
            bindMouse[BTN_R2]       = 0; /* LMB Fire */
            bindDik[BTN_L3]         = TouchLayoutManager.DIK_LSHIFT;
            bindDik[BTN_R3]         = TouchLayoutManager.DIK_F1;
            bindDik[BTN_START]      = TouchLayoutManager.DIK_ESCAPE;
            bindDik[BTN_SELECT]     = TouchLayoutManager.DIK_M;
            bindDik[BTN_DPAD_UP]    = TouchLayoutManager.DIK_B;
            bindDik[BTN_DPAD_DOWN]  = TouchLayoutManager.DIK_G;
            bindDik[BTN_DPAD_LEFT]  = TouchLayoutManager.DIK_Q;
            bindDik[BTN_DPAD_RIGHT] = TouchLayoutManager.DIK_Z;
        }
    }

    public static GamepadConfig loadConfig(Context ctx) {
        GamepadConfig cfg = new GamepadConfig();
        SharedPreferences sp = ctx.getSharedPreferences(PREFS_GP, Context.MODE_PRIVATE);
        String raw = sp.getString(KEY_GP_JSON, null);
        if (raw == null || raw.isEmpty()) return cfg;
        try {
            JSONObject o = new JSONObject(raw);
            cfg.sensitivity = TouchLayoutManager.clampFloat((float) o.optDouble("sensitivity", 15.5), 4.0f, 32.0f);
            cfg.deadzone    = TouchLayoutManager.clampFloat((float) o.optDouble("deadzone", 0.18), 0.05f, 0.35f);
            cfg.invertY     = o.optBoolean("invertY", false);
            for (int i = 0; i < BTN_COUNT; ++i) {
                if (o.has("d_" + i)) cfg.bindDik[i]   = o.optInt("d_" + i, cfg.bindDik[i]);
                if (o.has("m_" + i)) cfg.bindMouse[i] = o.optInt("m_" + i, cfg.bindMouse[i]);
            }
        } catch (Exception ignored) {}
        return cfg;
    }

    public static void saveConfig(Context ctx, GamepadConfig cfg) {
        try {
            JSONObject o = new JSONObject();
            o.put("sensitivity", cfg.sensitivity);
            o.put("deadzone", cfg.deadzone);
            o.put("invertY", cfg.invertY);
            for (int i = 0; i < BTN_COUNT; ++i) {
                o.put("d_" + i, cfg.bindDik[i]);
                o.put("m_" + i, cfg.bindMouse[i]);
            }
            ctx.getSharedPreferences(PREFS_GP, Context.MODE_PRIVATE)
                    .edit()
                    .putString(KEY_GP_JSON, o.toString())
                    .apply();
        } catch (Exception ignored) {}
    }

    private final Context appCtx;
    private final InputManager inputManager;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private StatusListener statusListener;
    private GamepadConfig config;

    private boolean activeInGame = false;
    private ControllerProfile activeProfile = ControllerProfile.NONE;
    private String activeDeviceName = "";

    /* Left stick digital movement state (W/A/S/D + Arrows) */
    private final boolean[] lsHeld = new boolean[4]; /* W, A, S, D */
    private final boolean[] dpadHeld = new boolean[4]; /* UP, DOWN, LEFT, RIGHT */

    /* Right stick smooth camera look state (pumped at 60 Hz) */
    private float rsX = 0f;
    private float rsY = 0f;

    /* Analog trigger hysteresis state */
    private boolean ltHeld = false;
    private boolean rtHeld = false;

    /* Right-stick 60 Hz camera pump */
    private final Runnable cameraPump = new Runnable() {
        @Override
        public void run() {
            if (!activeInGame) return;
            float dead = (config != null) ? config.deadzone : 0.18f;
            float mag = (float) Math.hypot(rsX, rsY);
            if (mag > dead) {
                /* Smooth quadratic acceleration curve for precise aiming + fast turning */
                float norm = (mag - dead) / Math.max(0.05f, 1.0f - dead);
                float curved = norm * norm;
                float speed = (config != null) ? config.sensitivity : 15.5f;
                float ySign = (config != null && config.invertY) ? -1.0f : 1.0f;
                int dx = Math.round((rsX / mag) * curved * speed);
                int dy = Math.round((rsY / mag) * curved * speed * ySign);
                if (dx != 0 || dy != 0) {
                    NativeBridge.nativeMouseDelta(dx, dy);
                }
            }
            handler.postDelayed(this, 16);
        }
    };

    public GamepadControllerAdapter(Context ctx) {
        this.appCtx = ctx.getApplicationContext();
        this.inputManager = (InputManager) ctx.getSystemService(Context.INPUT_SERVICE);
        this.config = loadConfig(this.appCtx);
    }

    public GamepadConfig getConfig() {
        return config;
    }

    public void applyAndSaveConfig(GamepadConfig newCfg) {
        this.config = newCfg;
        saveConfig(appCtx, newCfg);
    }

    private void emitBinding(int slot, boolean down) {
        if (config == null || slot < 0 || slot >= BTN_COUNT) return;
        int m = config.bindMouse[slot];
        int d = config.bindDik[slot];
        if (m >= 0) NativeBridge.nativeMouseButton(m, down);
        if (d > 0)  NativeBridge.nativeKeyEvent(d, down);
        /* Keep Enter confirm paired with A/Cross for smooth menu navigation */
        if (slot == BTN_A && d == TouchLayoutManager.DIK_E) {
            NativeBridge.nativeKeyEvent(TouchLayoutManager.DIK_RETURN, down);
        }
    }

    public void startListening(StatusListener listener) {
        this.statusListener = listener;
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(this, handler);
        }
        refreshConnectedControllers();
    }

    public void stopListening() {
        setActiveInGame(false);
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(this);
        }
        statusListener = null;
    }

    public void setActiveInGame(boolean active) {
        if (this.activeInGame == active) return;
        this.activeInGame = active;
        handler.removeCallbacks(cameraPump);
        if (active) {
            handler.post(cameraPump);
        } else {
            releaseAllInputs();
        }
    }

    public static boolean isGamepadDevice(InputDevice dev) {
        if (dev == null) return false;
        int src = dev.getSources();
        return ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD)
                || ((src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK);
    }

    public static ControllerProfile detectProfile(InputDevice dev) {
        if (dev == null) return ControllerProfile.NONE;
        int vid = dev.getVendorId();
        String name = (dev.getName() != null) ? dev.getName().toLowerCase() : "";
        if (vid == VENDOR_MICROSOFT || name.contains("xbox") || name.contains("x-box") || name.contains("xinput")) {
            return ControllerProfile.XBOX;
        }
        if (vid == VENDOR_SONY || name.contains("dualshock") || name.contains("dualsense")
                || name.contains("playstation") || name.contains("wireless controller")) {
            return ControllerProfile.PLAYSTATION;
        }
        return ControllerProfile.GENERIC;
    }

    public void refreshConnectedControllers() {
        activeProfile = ControllerProfile.NONE;
        activeDeviceName = "";
        int[] ids = InputDevice.getDeviceIds();
        for (int id : ids) {
            InputDevice dev = InputDevice.getDevice(id);
            if (isGamepadDevice(dev)) {
                activeProfile = detectProfile(dev);
                activeDeviceName = (dev.getName() != null) ? dev.getName() : "Gamepad";
                break;
            }
        }
        if (statusListener != null) {
            String msg = (activeProfile == ControllerProfile.NONE)
                    ? "Controle Físico: Nenhum (conecte Xbox / PlayStation / Genérico via Bluetooth ou USB)"
                    : "Controle Conectado: " + activeDeviceName + " [Perfil: " + activeProfile.displayName + "]";
            statusListener.onControllerStatusChanged(msg, activeProfile);
        }
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        refreshConnectedControllers();
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        releaseAllInputs();
        refreshConnectedControllers();
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        refreshConnectedControllers();
    }

    private void releaseAllInputs() {
        rsX = 0f;
        rsY = 0f;
        updateLeftStick(0f, 0f);
        updateDpad(false, false, false, false);
        if (ltHeld) { ltHeld = false; emitBinding(BTN_L2, false); }
        if (rtHeld) { rtHeld = false; emitBinding(BTN_R2, false); }
    }

    private static float getCenteredAxis(MotionEvent ev, InputDevice dev, int axis) {
        if (dev == null) return 0f;
        InputDevice.MotionRange range = dev.getMotionRange(axis, ev.getSource());
        if (range == null) return 0f;
        float flat = Math.max(range.getFlat(), 0.12f);
        float v = ev.getAxisValue(axis);
        return (Math.abs(v) > flat) ? v : 0f;
    }

    private static float getTriggerAxis(MotionEvent ev, InputDevice dev, int axisPrimary, int axisFallback) {
        if (dev == null) return 0f;
        float v = 0f;
        if (dev.getMotionRange(axisPrimary, ev.getSource()) != null) {
            v = Math.max(v, ev.getAxisValue(axisPrimary));
        }
        if (dev.getMotionRange(axisFallback, ev.getSource()) != null) {
            v = Math.max(v, ev.getAxisValue(axisFallback));
        }
        return v;
    }

    private void updateLeftStick(float x, float y) {
        float dead = Math.max(0.10f, (config != null) ? config.deadzone : 0.22f);
        boolean w = y < -dead;
        boolean s = y > dead;
        boolean a = x < -dead;
        boolean d = x > dead;
        boolean[] nxt = { w, a, s, d };
        int[] dik1 = { TouchLayoutManager.DIK_W, TouchLayoutManager.DIK_A, TouchLayoutManager.DIK_S, TouchLayoutManager.DIK_D };
        int[] dik2 = { TouchLayoutManager.DIK_UP, TouchLayoutManager.DIK_LEFT, TouchLayoutManager.DIK_DOWN, TouchLayoutManager.DIK_RIGHT };
        for (int i = 0; i < 4; ++i) {
            if (nxt[i] != lsHeld[i]) {
                lsHeld[i] = nxt[i];
                NativeBridge.nativeKeyEvent(dik1[i], nxt[i]);
                NativeBridge.nativeKeyEvent(dik2[i], nxt[i]);
            }
        }
    }

    private void updateDpad(boolean up, boolean down, boolean left, boolean right) {
        boolean[] nxt = { up, down, left, right };
        int[] slots   = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT };
        int[] dikArrow = { TouchLayoutManager.DIK_UP, TouchLayoutManager.DIK_DOWN, TouchLayoutManager.DIK_LEFT, TouchLayoutManager.DIK_RIGHT };
        for (int i = 0; i < 4; ++i) {
            if (nxt[i] != dpadHeld[i]) {
                dpadHeld[i] = nxt[i];
                emitBinding(slots[i], nxt[i]);
                NativeBridge.nativeKeyEvent(dikArrow[i], nxt[i]);
            }
        }
    }

    public boolean handleGenericMotionEvent(MotionEvent ev) {
        if (!activeInGame) return false;
        if ((ev.getSource() & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK
                && (ev.getSource() & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD) {
            return false;
        }
        if (ev.getAction() != MotionEvent.ACTION_MOVE) return false;

        InputDevice dev = ev.getDevice();
        if (dev == null) return false;

        /* 1. Left Analog Stick -> WASD + Arrows */
        float lx = getCenteredAxis(ev, dev, MotionEvent.AXIS_X);
        float ly = getCenteredAxis(ev, dev, MotionEvent.AXIS_Y);
        updateLeftStick(lx, ly);

        /* 2. Right Analog Stick -> Smooth 60Hz Camera Look
         * Adapted from SDL_GameControllerDB Android mappings:
         * Xbox/PlayStation modern drivers use AXIS_Z/AXIS_RZ; some generic HID controllers use AXIS_RX/AXIS_RY! */
        float rx = getCenteredAxis(ev, dev, MotionEvent.AXIS_Z);
        float ry = getCenteredAxis(ev, dev, MotionEvent.AXIS_RZ);
        if (rx == 0f && ry == 0f) {
            rx = getCenteredAxis(ev, dev, MotionEvent.AXIS_RX);
            ry = getCenteredAxis(ev, dev, MotionEvent.AXIS_RY);
        }
        rsX = rx;
        rsY = ry;

        /* 3. D-Pad Hat Axes (AXIS_HAT_X / AXIS_HAT_Y) */
        float hx = ev.getAxisValue(MotionEvent.AXIS_HAT_X);
        float hy = ev.getAxisValue(MotionEvent.AXIS_HAT_Y);
        updateDpad(hy < -0.5f, hy > 0.5f, hx < -0.5f, hx > 0.5f);

        /* 4. Analog Triggers (LT/L2 = Aim RMB, RT/R2 = Fire LMB)
         * Adapted from SDL_GameControllerDB: supports LTRIGGER/RTRIGGER AND BRAKE/GAS! */
        float lt = getTriggerAxis(ev, dev, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE);
        float rt = getTriggerAxis(ev, dev, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS);
        boolean wantLt = lt > 0.35f;
        boolean wantRt = rt > 0.35f;
        if (wantLt != ltHeld) {
            ltHeld = wantLt;
            emitBinding(BTN_L2, ltHeld);
        }
        if (wantRt != rtHeld) {
            rtHeld = wantRt;
            emitBinding(BTN_R2, rtHeld);
        }
        return true;
    }

    public boolean handleKeyEvent(KeyEvent ev) {
        if (!activeInGame) return false;
        InputDevice dev = ev.getDevice();
        if (!isGamepadDevice(dev)) return false;

        int act = ev.getAction();
        if (act != KeyEvent.ACTION_DOWN && act != KeyEvent.ACTION_UP) return false;
        if (act == KeyEvent.ACTION_DOWN && ev.getRepeatCount() > 0) return true;
        boolean down = (act == KeyEvent.ACTION_DOWN);
        int kc = ev.getKeyCode();

        switch (kc) {
            case KeyEvent.KEYCODE_BUTTON_A:
                emitBinding(BTN_A, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_B:
                emitBinding(BTN_B, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_X:
                emitBinding(BTN_X, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_Y:
                emitBinding(BTN_Y, down);
                return true;

            /* Shoulder Bumpers (LB/L1 & RB/R1):
             * When zoomed in sniper/binoculars -> Zoom Out / Zoom In (Mouse Wheel)!
             * Otherwise -> user-configured binding! */
            case KeyEvent.KEYCODE_BUTTON_L1:
                if (NativeBridge.nativeIsScopeActive()) {
                    if (down) NativeBridge.nativeMouseWheel(-120);
                } else {
                    emitBinding(BTN_L1, down);
                }
                return true;
            case KeyEvent.KEYCODE_BUTTON_R1:
                if (NativeBridge.nativeIsScopeActive()) {
                    if (down) NativeBridge.nativeMouseWheel(120);
                } else {
                    emitBinding(BTN_R1, down);
                }
                return true;

            /* Digital Triggers (fallback for generic/PS controllers that emit L2/R2 as key events) */
            case KeyEvent.KEYCODE_BUTTON_L2:
                ltHeld = down;
                emitBinding(BTN_L2, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_R2:
                rtHeld = down;
                emitBinding(BTN_R2, down);
                return true;

            case KeyEvent.KEYCODE_BUTTON_THUMBL:
                emitBinding(BTN_L3, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_THUMBR:
                emitBinding(BTN_R3, down);
                return true;

            case KeyEvent.KEYCODE_BUTTON_START:
                emitBinding(BTN_START, down);
                return true;
            case KeyEvent.KEYCODE_BUTTON_SELECT:
            case KeyEvent.KEYCODE_BUTTON_MODE:
                emitBinding(BTN_SELECT, down);
                return true;

            case KeyEvent.KEYCODE_DPAD_UP:
                emitBinding(BTN_DPAD_UP, down);
                NativeBridge.nativeKeyEvent(TouchLayoutManager.DIK_UP, down);
                return true;
            case KeyEvent.KEYCODE_DPAD_DOWN:
                emitBinding(BTN_DPAD_DOWN, down);
                NativeBridge.nativeKeyEvent(TouchLayoutManager.DIK_DOWN, down);
                return true;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                emitBinding(BTN_DPAD_LEFT, down);
                NativeBridge.nativeKeyEvent(TouchLayoutManager.DIK_LEFT, down);
                return true;
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                emitBinding(BTN_DPAD_RIGHT, down);
                NativeBridge.nativeKeyEvent(TouchLayoutManager.DIK_RIGHT, down);
                return true;

            default:
                return false;
        }
    }
}
