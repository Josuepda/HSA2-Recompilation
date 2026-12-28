/* SPDX-License-Identifier: GPL-3.0-or-later */
package pt.josue.hm2recomp;

import android.view.Surface;

/**
 * Thin JNI wrapper connecting Android SurfaceView, Multi-Touch Virtual Controls,
 * and onTrimMemory() directly to libhm2_native.so (Pure C11 + GLES 3.2 / Vulkan 1.1).
 */
public final class NativeBridge {
    static {
        System.loadLibrary("hm2_native");
    }

    private NativeBridge() {}

    public static native boolean nativeStart(
            Surface surface,
            String rootDir,
            String apiCode,
            String langCode,
            int width,
            int height,
            int volume,
            int fpsLimit,
            int aspectMode,
            int gfxQuality);

    public static native void nativeStop();
    public static native void nativeResize(int width, int height);
    public static native void nativeSurfaceDestroyed();
    public static native void nativeSurfaceCreated(Surface surface, int width, int height);
    public static native void nativeOnTrimMemory(int level);

    /* DirectInput8 DIK scancodes + Mouse/Touchscreen injection */
    public static native void nativeKeyEvent(int dikCode, boolean down);
    public static native void nativeMouseDelta(int dx, int dy);
    public static native void nativeMouseAbs(int x, int y);
    public static native void nativeTouchMouse(int x, int y);
    public static native void nativeMouseButton(int buttonIdx, boolean down);
    public static native void nativeMouseWheel(int dz);

    public static native String nativeGetTelemetry();
    public static native boolean nativeIsScopeActive();
}
