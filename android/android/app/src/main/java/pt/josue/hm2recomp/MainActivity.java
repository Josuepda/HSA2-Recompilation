/* SPDX-License-Identifier: GPL-3.0-or-later */
package pt.josue.hm2recomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.RectF;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.util.SparseArray;
import android.util.SparseIntArray;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;
import androidx.documentfile.provider.DocumentFile;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Hitman 2: Silent Assassin — Native C11 Android Launcher, Layout Editor & Game Surface Activity.
 *
 * Features:
 *  - Direct Touchscreen Mouse Replacement (TOUCH: MOUSE direct cursor + tap/two-finger-right-click,
 *    or TOUCH: CÂMERA smooth 3D look — toggleable in launcher and live on HUD!).
 *  - Working multi-touch AnalogStickView (real moving knob + WASD + Arrow keys simultaneously!).
 *  - D-Pad Arrow Keys option (▲ ▼ ◄ ►) selectable in Launcher & Layout Editor!
 *  - Interactive Visual Layout Editor: drag, add/remove buttons, resize width & length/height.
 *  - Exact physical-screen aspect-matched resolution + ARM64 static recompilation.
 */
public class MainActivity extends Activity implements SurfaceHolder.Callback {

    private static final int REQ_PICK_FOLDER   = 1001;
    private static final int REQ_PICK_ZIP      = 1002;
    private static final int REQ_EXPORT_LAYOUT = 1003;
    private static final int REQ_IMPORT_LAYOUT = 1004;
    private static final String PREFS_CFG      = "hm2_native_cfg";

    private File hm2RootDir;
    private File gameFilesDir;
    private File localesDir;
    private File crashLogsDir;

    private GamepadControllerAdapter gamepadAdapter;
    private TextView txtGamepadStatus;

    private FrameLayout rootFrame;
    private View launcherView;
    private FrameLayout editorStage;
    private FrameLayout editorCanvas;
    private TextView txtEditorSel;
    private FrameLayout gameStage;
    private MultiTouchGameOverlay multiTouchOverlay;
    private SurfaceView gameSurface;
    private TextView txtStatus;
    private TextView txtHud;
    private TextView btnTouchModeHud;
    private Button btnPlay;
    private CheckBox chkShowTelemetry;
    private Spinner spApi, spRes, spGfx, spAspect, spDirMode, spTouchMode, spFps, spLang;

    private List<TouchLayoutManager.ControlItem> layoutItems = new ArrayList<>();
    private TouchLayoutManager.ControlItem selectedEditorItem = null;
    private View selectedEditorView = null;

    private int activeGameW = 1200;
    private int activeGameH = 540;
    private int screenPhysW = 1920;
    private int screenPhysH = 1080;
    private boolean gameStarted = false;
    private boolean surfaceReady = false;
    private boolean controlsVisible = true;
    private boolean showTelemetryOverlay = true;
    private boolean directTouchMouseMode = true; /* true = Touchscreen direto como Mouse, false = Câmera 3D */

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private final Runnable hudTick = new Runnable() {
        @Override
        public void run() {
            if (gameStarted) {
                if (txtHud != null && showTelemetryOverlay) {
                    txtHud.setText(NativeBridge.nativeGetTelemetry());
                }
                uiHandler.postDelayed(this, 1000);
            }
        }
    };
    private final Runnable scopeTick = new Runnable() {
        @Override
        public void run() {
            if (gameStarted && multiTouchOverlay != null) {
                boolean active = NativeBridge.nativeIsScopeActive();
                multiTouchOverlay.setScopeZoomActive(active);
                uiHandler.postDelayed(this, 160);
            }
        }
    };

    private int dp(int v) {
        return Math.max(1, Math.round(v * getResources().getDisplayMetrics().density));
    }

    private void refreshPhysicalLandscapeSize() {
        DisplayMetrics dm = new DisplayMetrics();
        getWindowManager().getDefaultDisplay().getRealMetrics(dm);
        screenPhysW = Math.max(dm.widthPixels, dm.heightPixels);
        screenPhysH = Math.min(dm.widthPixels, dm.heightPixels);
        if (screenPhysW < 320) screenPhysW = 1280;
        if (screenPhysH < 200) screenPhysH = 720;
    }

    /* =========================================================================
     * Custom Multi-Touch Virtual Analog Stick View (with real moving knob!)
     * Sends BOTH WASD and Arrow keys so it moves Agent 47 in gameplay & menus!
     * ========================================================================= */
    private static final class AnalogStickView extends View {
        private final Paint basePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint ringPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint knobPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private int activePointerId = -1;
        private float knobDx = 0f;
        private float knobDy = 0f;
        private final boolean[] held = new boolean[4]; /* W/UP, A/LEFT, S/DOWN, D/RIGHT */
        private static final int[] PRIMARY_DIK   = {
                TouchLayoutManager.DIK_W, TouchLayoutManager.DIK_A,
                TouchLayoutManager.DIK_S, TouchLayoutManager.DIK_D
        };
        private static final int[] SECONDARY_DIK = {
                TouchLayoutManager.DIK_UP, TouchLayoutManager.DIK_LEFT,
                TouchLayoutManager.DIK_DOWN, TouchLayoutManager.DIK_RIGHT
        };

        AnalogStickView(Context ctx, float alpha) {
            super(ctx);
            setAlpha(alpha);
            basePaint.setColor(Color.argb(85, 22, 26, 34));
            basePaint.setStyle(Paint.Style.FILL);
            ringPaint.setColor(Color.argb(185, 229, 57, 53));
            ringPaint.setStyle(Paint.Style.STROKE);
            ringPaint.setStrokeWidth(4f);
            knobPaint.setColor(Color.argb(215, 229, 57, 53));
            knobPaint.setStyle(Paint.Style.FILL);
            textPaint.setColor(Color.argb(180, 255, 255, 255));
            textPaint.setTextAlign(Paint.Align.CENTER);
            textPaint.setTextSize(22f);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float cx = getWidth() * 0.5f;
            float cy = getHeight() * 0.5f;
            float r  = Math.min(cx, cy) - 6f;
            if (r <= 4f) return;
            canvas.drawCircle(cx, cy, r, basePaint);
            canvas.drawCircle(cx, cy, r, ringPaint);
            canvas.drawText("▲", cx, cy - r * 0.62f + 8f, textPaint);
            canvas.drawText("▼", cx, cy + r * 0.72f + 8f, textPaint);
            canvas.drawText("◀", cx - r * 0.68f, cy + 8f, textPaint);
            canvas.drawText("▶", cx + r * 0.68f, cy + 8f, textPaint);
            float kr = r * 0.38f;
            canvas.drawCircle(cx + knobDx, cy + knobDy, kr, knobPaint);
        }

        private void emitState(boolean w, boolean a, boolean s, boolean d) {
            boolean[] nxt = { w, a, s, d };
            for (int i = 0; i < 4; ++i) {
                if (nxt[i] != held[i]) {
                    held[i] = nxt[i];
                    NativeBridge.nativeKeyEvent(PRIMARY_DIK[i], nxt[i]);
                    NativeBridge.nativeKeyEvent(SECONDARY_DIK[i], nxt[i]);
                }
            }
        }

        void updateFromLocalXY(float x, float y) {
            float cx = getWidth() * 0.5f;
            float cy = getHeight() * 0.5f;
            float maxR = Math.max(12f, Math.min(cx, cy) * 0.62f);
            float dx = x - cx;
            float dy = y - cy;
            float dist = (float) Math.hypot(dx, dy);
            if (dist > maxR) {
                dx = (dx / dist) * maxR;
                dy = (dy / dist) * maxR;
            }
            knobDx = dx;
            knobDy = dy;
            float nx = dx / maxR;
            float ny = dy / maxR;
            float dead = 0.18f;
            emitState(ny < -dead, nx < -dead, ny > dead, nx > dead);
            invalidate();
        }

        void resetStick() {
            activePointerId = -1;
            knobDx = 0f;
            knobDy = 0f;
            emitState(false, false, false, false);
            invalidate();
        }
    }

    /* =========================================================================
     * Conditional Sniper / Binoculars Zoom Slider (Rectangle + Draggable Ball)
     *  - Ball at the bottom (0%) = Sem Zoom (padrão)
     *  - Drag ball upward inside the rectangle (0% -> 100%) = Aumenta o Zoom
     *  - Appears in-game ONLY when aiming with sniper/binoculars!
     *  - Fully customizable (position, width, length, name) in the Layout Editor!
     * ========================================================================= */
    private final class ScopeZoomScrollView extends View {
        private static final int MAX_ZOOM_STEPS = 12;
        private final Paint bgPaint     = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint brdPaint    = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint trackPaint  = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint fillPaint   = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint ballPaint   = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint ballRing    = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint txtPaint    = new Paint(Paint.ANTI_ALIAS_FLAG);

        int activePointerId = -1;
        private String label = "ZOOM";
        private boolean selectedStyle = false;
        private float zoomNorm = 0.0f; /* 0.0 = bottom (sem zoom), 1.0 = top (zoom máximo) */
        private int currentStep = 0;

        ScopeZoomScrollView(Context ctx, String label, float alpha, boolean selected) {
            super(ctx);
            setWillNotDraw(false);
            this.label = (label != null && !label.isEmpty()) ? label : "ZOOM";
            this.selectedStyle = selected;
            setAlpha(selected ? 1.0f : alpha);
            bgPaint.setColor(Color.argb(165, 16, 22, 30));
            bgPaint.setStyle(Paint.Style.FILL);
            brdPaint.setColor(selected ? Color.parseColor("#FFD54F") : Color.argb(225, 229, 57, 53));
            brdPaint.setStyle(Paint.Style.STROKE);
            brdPaint.setStrokeWidth(dp(selected ? 2 : 1));
            trackPaint.setColor(Color.argb(135, 255, 255, 255));
            trackPaint.setStyle(Paint.Style.FILL);
            fillPaint.setColor(Color.argb(215, 229, 57, 53));
            fillPaint.setStyle(Paint.Style.FILL);
            ballPaint.setColor(Color.argb(255, 255, 224, 96));
            ballPaint.setStyle(Paint.Style.FILL);
            ballRing.setColor(Color.argb(255, 229, 57, 53));
            ballRing.setStyle(Paint.Style.STROKE);
            ballRing.setStrokeWidth(dp(2));
            txtPaint.setColor(Color.WHITE);
            txtPaint.setTextAlign(Paint.Align.CENTER);
            txtPaint.setTextSize(dp(10));
        }

        void setSelectedStyle(boolean selected, float normalAlpha) {
            this.selectedStyle = selected;
            brdPaint.setColor(selected ? Color.parseColor("#FFD54F") : Color.argb(215, 229, 57, 53));
            brdPaint.setStrokeWidth(dp(selected ? 2 : 1));
            setAlpha(selected ? 1.0f : normalAlpha);
            invalidate();
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth();
            float h = getHeight();
            if (w <= 4f || h <= 4f) return;

            /* Outer rounded rectangle */
            RectF rect = new RectF(dp(2), dp(2), w - dp(2), h - dp(2));
            canvas.drawRoundRect(rect, dp(10), dp(10), bgPaint);
            canvas.drawRoundRect(rect, dp(10), dp(10), brdPaint);

            /* Labels: + ZOOM on top, 0x at bottom */
            canvas.drawText("+", w * 0.5f, dp(14), txtPaint);
            canvas.drawText(label, w * 0.5f, dp(25), txtPaint);
            canvas.drawText("0x", w * 0.5f, h - dp(6), txtPaint);

            /* Vertical track inside rectangle */
            float ballR = Math.max(dp(7), Math.min(Math.min(w * 0.38f, h * 0.22f), dp(16)));
            float topY  = Math.min(h * 0.35f, dp(28) + ballR);
            float botY  = Math.max(h * 0.65f, h - dp(16) - ballR);
            if (botY <= topY) { topY = h * 0.25f; botY = h * 0.75f; }
            float cx = w * 0.5f;
            float trackW = Math.max(dp(4), Math.min(w * 0.16f, dp(8)));

            RectF tr = new RectF(cx - trackW * 0.5f, topY, cx + trackW * 0.5f, botY);
            canvas.drawRoundRect(tr, trackW * 0.5f, trackW * 0.5f, trackPaint);

            /* Ball position: bottom = 0.0 (no zoom), top = 1.0 (max zoom) */
            float ballY = botY - zoomNorm * (botY - topY);
            if (zoomNorm > 0.01f) {
                RectF fr = new RectF(cx - trackW * 0.5f, ballY, cx + trackW * 0.5f, botY);
                canvas.drawRoundRect(fr, trackW * 0.5f, trackW * 0.5f, fillPaint);
            }

            /* Draggable circular ball inside the rectangle */
            canvas.drawCircle(cx, ballY, ballR, ballPaint);
            canvas.drawCircle(cx, ballY, ballR, ballRing);
        }

        void updateFromLocalY(float localY) {
            float w = getWidth();
            float h = getHeight();
            float ballR = Math.max(dp(9), Math.min(w * 0.36f, dp(16)));
            float topY  = dp(30) + ballR;
            float botY  = h - dp(18) - ballR;
            if (botY <= topY) return;

            float norm = (botY - localY) / (botY - topY);
            zoomNorm = TouchLayoutManager.clampFloat(norm, 0.0f, 1.0f);
            int targetStep = Math.round(zoomNorm * MAX_ZOOM_STEPS);
            while (currentStep < targetStep) {
                NativeBridge.nativeMouseWheel(120); /* Slide UP -> Zoom In */
                currentStep++;
            }
            while (currentStep > targetStep) {
                NativeBridge.nativeMouseWheel(-120); /* Slide DOWN -> Zoom Out */
                currentStep--;
            }
            invalidate();
        }

        void resetZoom() {
            activePointerId = -1;
            zoomNorm = 0.0f;
            currentStep = 0;
            invalidate();
        }
    }

    /* =========================================================================
     * Unified Unlimited Multi-Touch Overlay (handles 1..16+ simultaneous fingers!)
     * Every finger is tracked independently by pointerId:
     *   - Analog Stick(s) + Zoom Slider + multiple buttons + D-Pad + Dual-Key Combos +
     *     Button Libraries ("Biblioteca de Botões") + Touchscreen Mouse/Camera
     *     all work at the EXACT same time with zero touch stealing!
     * ========================================================================= */
    private final class MultiTouchGameOverlay extends FrameLayout {
        private static final int KIND_SCREEN = 0;
        private static final int KIND_STICK  = 1;
        private static final int KIND_BUTTON = 2;
        private static final int KIND_FOLDER = 3;
        private static final int KIND_ZOOM   = 4;

        private final class ControlEntry {
            TouchLayoutManager.ControlItem item;
            View view;
            AnalogStickView stick;
            ScopeZoomScrollView zoomSlider;
            final RectF bounds = new RectF();
            int pressCount = 0;
            boolean isDrawerChild = false;
        }

        private final class PointerSlot {
            int kind;
            ControlEntry ctrl;
            float startX, startY;
            float lastX, lastY;
            long downTimeMs;
            boolean secondaryScreenTap;
        }

        private final List<ControlEntry> entries = new ArrayList<>();
        private final SparseArray<PointerSlot> pointers = new SparseArray<>();
        private final SparseIntArray keyRefCounts = new SparseIntArray();
        private final SparseIntArray mouseRefCounts = new SparseIntArray();
        private final RectF surfaceRect = new RectF();
        private int primaryScreenPid = -1;
        private String openFolderId = null;
        private boolean scopeZoomActive = false;
        private int lastCw = 1280, lastCh = 720;

        MultiTouchGameOverlay(Context ctx) {
            super(ctx);
            setMotionEventSplittingEnabled(true);
        }

        void setSurfaceRect(float left, float top, float right, float bottom) {
            surfaceRect.set(left, top, right, bottom);
        }

        void setControlsVisible(boolean visible) {
            if (!visible) openFolderId = null;
            for (ControlEntry e : entries) {
                if (e.zoomSlider != null) {
                    e.view.setVisibility((visible && scopeZoomActive) ? View.VISIBLE : View.GONE);
                } else {
                    e.view.setVisibility(visible ? View.VISIBLE : View.GONE);
                }
            }
            if (!visible) releaseAllPointers();
        }

        void setScopeZoomActive(boolean active) {
            if (this.scopeZoomActive == active) return;
            this.scopeZoomActive = active;
            for (ControlEntry e : entries) {
                if (e.zoomSlider != null) {
                    if (!active) e.zoomSlider.resetZoom();
                    e.view.setVisibility((active && controlsVisible) ? View.VISIBLE : View.GONE);
                }
            }
        }

        private void toggleFolder(String folderId) {
            if (folderId == null) return;
            openFolderId = folderId.equals(openFolderId) ? null : folderId;
            rebuild(lastCw, lastCh);
        }

        void rebuild(int cw, int ch) {
            lastCw = cw;
            lastCh = ch;
            releaseAllPointers();
            removeAllViews();
            entries.clear();

            ControlEntry openFolderEntry = null;

            /* 1. Place all top-level (non-folder-child) controls */
            for (final TouchLayoutManager.ControlItem item : layoutItems) {
                if (item.isInsideFolder()) continue;
                int wPx = dp(item.widthDp);
                int hPx = dp(item.heightDp);
                int left = TouchLayoutManager.clampInt(Math.round(item.xPct * cw - wPx * 0.5f), 0, Math.max(0, cw - wPx));
                int top  = TouchLayoutManager.clampInt(Math.round(item.yPct * ch - hPx * 0.5f), 0, Math.max(0, ch - hPx));

                FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(wPx, hPx);
                lp.leftMargin = left;
                lp.topMargin  = top;

                ControlEntry ce = new ControlEntry();
                ce.item = item;
                ce.bounds.set(left, top, left + wPx, top + hPx);

                if (item.isStick) {
                    AnalogStickView sv = new AnalogStickView(MainActivity.this, item.alpha);
                    sv.setLayoutParams(lp);
                    sv.setVisibility(controlsVisible ? View.VISIBLE : View.GONE);
                    ce.view = sv;
                    ce.stick = sv;
                    addView(sv);
                } else if (item.isZoomSlider) {
                    ScopeZoomScrollView zv = new ScopeZoomScrollView(MainActivity.this, item.label, item.alpha, false);
                    zv.setLayoutParams(lp);
                    zv.setVisibility((controlsVisible && scopeZoomActive) ? View.VISIBLE : View.GONE);
                    ce.view = zv;
                    ce.zoomSlider = zv;
                    addView(zv);
                } else {
                    TextView tv = new TextView(MainActivity.this);
                    boolean isOpen = item.isFolder && item.id.equals(openFolderId);
                    tv.setText(item.isFolder ? ((isOpen ? "▾ " : "▸ ") + item.label) : item.label);
                    tv.setTextColor(Color.WHITE);
                    tv.setTextSize(item.label.length() <= 2 && !item.isFolder ? 17f : 11f);
                    tv.setGravity(Gravity.CENTER);
                    applyControlStyle(tv, item, isOpen);
                    tv.setLayoutParams(lp);
                    tv.setVisibility(controlsVisible ? View.VISIBLE : View.GONE);
                    ce.view = tv;
                    addView(tv);
                    if (isOpen) openFolderEntry = ce;
                }
                entries.add(ce);
            }

            /* 2. If a Button Library ("Biblioteca de Botões") is open, render its child drawer neatly beside it */
            if (openFolderEntry != null && controlsVisible) {
                List<TouchLayoutManager.ControlItem> children = new ArrayList<>();
                for (TouchLayoutManager.ControlItem it : layoutItems) {
                    if (openFolderId.equals(it.folderId) && !it.isFolder && !it.isStick) {
                        children.add(it);
                    }
                }
                int gap = dp(6);
                int curX = Math.round(openFolderEntry.bounds.left);
                int curY = Math.round(openFolderEntry.bounds.bottom + gap);
                /* If near bottom of screen, open upward instead */
                if (curY + dp(48) > ch) {
                    curY = Math.max(dp(4), Math.round(openFolderEntry.bounds.top - dp(46) - gap));
                }
                for (TouchLayoutManager.ControlItem child : children) {
                    int wPx = dp(child.widthDp);
                    int hPx = dp(child.heightDp);
                    if (curX + wPx > cw - dp(4)) {
                        curX = Math.max(dp(4), Math.round(openFolderEntry.bounds.left));
                        curY += hPx + gap;
                        if (curY + hPx > ch - dp(4)) curY = Math.max(dp(4), ch - hPx - dp(4));
                    }
                    int left = TouchLayoutManager.clampInt(curX, 0, Math.max(0, cw - wPx));
                    int top  = TouchLayoutManager.clampInt(curY, 0, Math.max(0, ch - hPx));

                    FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(wPx, hPx);
                    lp.leftMargin = left;
                    lp.topMargin  = top;

                    TextView tv = new TextView(MainActivity.this);
                    tv.setText(child.label);
                    tv.setTextColor(Color.WHITE);
                    tv.setTextSize(child.label.length() <= 2 ? 16f : 11f);
                    tv.setGravity(Gravity.CENTER);
                    applyControlStyle(tv, child, false);
                    tv.setLayoutParams(lp);
                    addView(tv);

                    ControlEntry ce = new ControlEntry();
                    ce.item = child;
                    ce.view = tv;
                    ce.isDrawerChild = true;
                    ce.bounds.set(left, top, left + wPx, top + hPx);
                    entries.add(ce);

                    curX = left + wPx + gap;
                }
            }
        }

        private void refKey(int dik, boolean down) {
            if (dik <= 0) return;
            int prev = keyRefCounts.get(dik, 0);
            if (down) {
                keyRefCounts.put(dik, prev + 1);
                if (prev == 0) NativeBridge.nativeKeyEvent(dik, true);
            } else if (prev > 0) {
                int next = prev - 1;
                if (next == 0) {
                    keyRefCounts.delete(dik);
                    NativeBridge.nativeKeyEvent(dik, false);
                } else {
                    keyRefCounts.put(dik, next);
                }
            }
        }

        private void refMouse(int btn, boolean down) {
            if (btn < 0) return;
            int prev = mouseRefCounts.get(btn, 0);
            if (down) {
                mouseRefCounts.put(btn, prev + 1);
                if (prev == 0) NativeBridge.nativeMouseButton(btn, true);
            } else if (prev > 0) {
                int next = prev - 1;
                if (next == 0) {
                    mouseRefCounts.delete(btn);
                    NativeBridge.nativeMouseButton(btn, false);
                } else {
                    mouseRefCounts.put(btn, next);
                }
            }
        }

        private void pressControl(ControlEntry ce) {
            ce.pressCount++;
            ce.view.setAlpha(1.0f);
            /* Support Dual-Key / Combo: primary + secondary DIK keys AND/OR mouse buttons simultaneously! */
            if (ce.item.mouseBtn >= 0) refMouse(ce.item.mouseBtn, true);
            if (ce.item.mouseBtn2 >= 0) refMouse(ce.item.mouseBtn2, true);
            if (ce.item.dikCode > 0) refKey(ce.item.dikCode, true);
            if (ce.item.dikCode2 > 0) refKey(ce.item.dikCode2, true);
        }

        private void releaseControl(ControlEntry ce) {
            if (ce.pressCount > 0) ce.pressCount--;
            if (ce.pressCount == 0) ce.view.setAlpha(ce.item.alpha);
            if (ce.item.mouseBtn >= 0) refMouse(ce.item.mouseBtn, false);
            if (ce.item.mouseBtn2 >= 0) refMouse(ce.item.mouseBtn2, false);
            if (ce.item.dikCode > 0) refKey(ce.item.dikCode, false);
            if (ce.item.dikCode2 > 0) refKey(ce.item.dikCode2, false);
        }

        private ControlEntry hitTestControl(float x, float y) {
            if (!controlsVisible) return null;
            /* Check top-most (last added) controls first so overlapping buttons match visual order */
            for (int i = entries.size() - 1; i >= 0; --i) {
                ControlEntry ce = entries.get(i);
                if (ce.view.getVisibility() == View.VISIBLE && ce.bounds.contains(x, y)) return ce;
            }
            return null;
        }

        private boolean isDpadControl(ControlEntry ce) {
            if (ce == null || ce.item == null || ce.item.id == null) return false;
            return ce.item.id.startsWith("dpad_");
        }

        private int mapToGameX(float x) {
            float l = (surfaceRect.width() > 1f) ? surfaceRect.left : 0f;
            float w = (surfaceRect.width() > 1f) ? surfaceRect.width() : Math.max(1f, getWidth());
            int gx = Math.round(((x - l) / w) * activeGameW);
            return TouchLayoutManager.clampInt(gx, 0, Math.max(0, activeGameW - 1));
        }

        private int mapToGameY(float y) {
            float t = (surfaceRect.height() > 1f) ? surfaceRect.top : 0f;
            float h = (surfaceRect.height() > 1f) ? surfaceRect.height() : Math.max(1f, getHeight());
            int gy = Math.round(((y - t) / h) * activeGameH);
            return TouchLayoutManager.clampInt(gy, 0, Math.max(0, activeGameH - 1));
        }

        private void releasePointer(int pid, float upX, float upY, boolean isCancel) {
            PointerSlot slot = pointers.get(pid);
            if (slot == null) return;
            pointers.remove(pid);

            if (slot.kind == KIND_STICK && slot.ctrl != null && slot.ctrl.stick != null) {
                if (slot.ctrl.stick.activePointerId == pid) {
                    slot.ctrl.stick.resetStick();
                }
            } else if (slot.kind == KIND_ZOOM && slot.ctrl != null && slot.ctrl.zoomSlider != null) {
                if (slot.ctrl.zoomSlider.activePointerId == pid) {
                    slot.ctrl.zoomSlider.activePointerId = -1;
                }
            } else if (slot.kind == KIND_BUTTON && slot.ctrl != null) {
                releaseControl(slot.ctrl);
            } else if (slot.kind == KIND_SCREEN) {
                if (pid == primaryScreenPid) {
                    if (!isCancel && !slot.secondaryScreenTap) {
                        float moved = (float) Math.hypot(upX - slot.startX, upY - slot.startY);
                        long heldMs = System.currentTimeMillis() - slot.downTimeMs;
                        if (heldMs < 240 && moved < dp(18)) {
                            int gx = mapToGameX(upX);
                            int gy = mapToGameY(upY);
                            if (directTouchMouseMode) NativeBridge.nativeTouchMouse(gx, gy);
                            else NativeBridge.nativeMouseAbs(gx, gy);
                            NativeBridge.nativeMouseButton(0, true);
                            uiHandler.postDelayed(() -> NativeBridge.nativeMouseButton(0, false), 65);
                        }
                    }
                    primaryScreenPid = -1;
                    /* Promote any other active screen finger to primary seamlessly */
                    for (int i = 0; i < pointers.size(); ++i) {
                        PointerSlot other = pointers.valueAt(i);
                        if (other.kind == KIND_SCREEN) {
                            primaryScreenPid = pointers.keyAt(i);
                            break;
                        }
                    }
                }
            }
        }

        void releaseAllPointers() {
            while (pointers.size() > 0) {
                int pid = pointers.keyAt(0);
                PointerSlot s = pointers.valueAt(0);
                releasePointer(pid, s.lastX, s.lastY, true);
            }
            for (ControlEntry ce : entries) {
                if (ce.stick != null) ce.stick.resetStick();
                ce.pressCount = 0;
                ce.view.setAlpha(ce.item.alpha);
            }
            primaryScreenPid = -1;
        }

        @Override
        public boolean onInterceptTouchEvent(MotionEvent ev) {
            return true; /* Always handle every pointer centrally for unlimited multi-touch! */
        }

        @Override
        public boolean onTouchEvent(MotionEvent ev) {
            int act = ev.getActionMasked();
            int idx = ev.getActionIndex();

            switch (act) {
                case MotionEvent.ACTION_DOWN:
                case MotionEvent.ACTION_POINTER_DOWN: {
                    int pid = ev.getPointerId(idx);
                    float x = ev.getX(idx);
                    float y = ev.getY(idx);

                    PointerSlot slot = new PointerSlot();
                    slot.startX = slot.lastX = x;
                    slot.startY = slot.lastY = y;
                    slot.downTimeMs = System.currentTimeMillis();

                    ControlEntry hit = hitTestControl(x, y);
                    if (hit != null && hit.item.isFolder) {
                        slot.kind = KIND_FOLDER;
                        slot.ctrl = hit;
                        pointers.put(pid, slot);
                        toggleFolder(hit.item.id);
                        return true;
                    } else if (hit != null && hit.zoomSlider != null && hit.zoomSlider.activePointerId == -1) {
                        slot.kind = KIND_ZOOM;
                        slot.ctrl = hit;
                        hit.zoomSlider.activePointerId = pid;
                        hit.zoomSlider.updateFromLocalY(y - hit.bounds.top);
                    } else if (hit != null && hit.stick != null && hit.stick.activePointerId == -1) {
                        slot.kind = KIND_STICK;
                        slot.ctrl = hit;
                        hit.stick.activePointerId = pid;
                        hit.stick.updateFromLocalXY(x - hit.bounds.left, y - hit.bounds.top);
                    } else if (hit != null && hit.stick == null) {
                        slot.kind = KIND_BUTTON;
                        slot.ctrl = hit;
                        pressControl(hit);
                    } else {
                        slot.kind = KIND_SCREEN;
                        if (primaryScreenPid == -1) {
                            primaryScreenPid = pid;
                            int gx = mapToGameX(x);
                            int gy = mapToGameY(y);
                            if (directTouchMouseMode) NativeBridge.nativeTouchMouse(gx, gy);
                            else NativeBridge.nativeMouseAbs(gx, gy);
                        } else if (directTouchMouseMode) {
                            /* 2nd finger on screen while 1st finger is on screen -> Right Click! */
                            PointerSlot primary = pointers.get(primaryScreenPid);
                            if (primary != null) primary.secondaryScreenTap = true;
                            slot.secondaryScreenTap = true;
                            NativeBridge.nativeMouseButton(1, true);
                            uiHandler.postDelayed(() -> NativeBridge.nativeMouseButton(1, false), 70);
                        }
                    }
                    pointers.put(pid, slot);
                    return true;
                }

                case MotionEvent.ACTION_MOVE: {
                    int count = ev.getPointerCount();
                    for (int i = 0; i < count; ++i) {
                        int pid = ev.getPointerId(i);
                        PointerSlot slot = pointers.get(pid);
                        if (slot == null) continue;
                        float x = ev.getX(i);
                        float y = ev.getY(i);

                        if (slot.kind == KIND_STICK && slot.ctrl != null && slot.ctrl.stick != null) {
                            slot.ctrl.stick.updateFromLocalXY(x - slot.ctrl.bounds.left, y - slot.ctrl.bounds.top);
                        } else if (slot.kind == KIND_ZOOM && slot.ctrl != null && slot.ctrl.zoomSlider != null) {
                            slot.ctrl.zoomSlider.updateFromLocalY(y - slot.ctrl.bounds.top);
                        } else if (slot.kind == KIND_BUTTON && isDpadControl(slot.ctrl)) {
                            /* Allow smooth thumb sliding across D-Pad arrows ▲ ▼ ◄ ►! */
                            ControlEntry over = hitTestControl(x, y);
                            if (over != slot.ctrl && isDpadControl(over)) {
                                releaseControl(slot.ctrl);
                                slot.ctrl = over;
                                pressControl(over);
                            }
                        } else if (slot.kind == KIND_SCREEN && pid == primaryScreenPid) {
                            if (directTouchMouseMode) {
                                NativeBridge.nativeTouchMouse(mapToGameX(x), mapToGameY(y));
                            } else {
                                int dx = Math.round((x - slot.lastX) * 1.45f);
                                int dy = Math.round((y - slot.lastY) * 1.45f);
                                if (dx != 0 || dy != 0) NativeBridge.nativeMouseDelta(dx, dy);
                            }
                        }
                        slot.lastX = x;
                        slot.lastY = y;
                    }
                    return true;
                }

                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_POINTER_UP: {
                    int pid = ev.getPointerId(idx);
                    releasePointer(pid, ev.getX(idx), ev.getY(idx), false);
                    return true;
                }

                case MotionEvent.ACTION_CANCEL:
                    releaseAllPointers();
                    return true;

                default:
                    return true;
            }
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        enableImmersiveFullscreen();
        refreshPhysicalLandscapeSize();

        hm2RootDir   = new File(getExternalFilesDir(null), "hm2_root");
        gameFilesDir = new File(hm2RootDir, "game_files");
        localesDir   = new File(hm2RootDir, "locales");
        crashLogsDir = new File(hm2RootDir, "hm2_crash_logs");
        gameFilesDir.mkdirs();
        localesDir.mkdirs();
        crashLogsDir.mkdirs();
        installJavaCrashLogger();
        copyBundledLocalesOnce();

        SharedPreferences prefs = getSharedPreferences(PREFS_CFG, MODE_PRIVATE);
        int savedDirMode = prefs.getInt("dir_mode", 0);
        directTouchMouseMode = (prefs.getInt("touch_mode", 0) == 0);
        showTelemetryOverlay = prefs.getBoolean("show_telemetry", true);
        layoutItems = TouchLayoutManager.loadLayout(this, savedDirMode);

        rootFrame = new FrameLayout(this);
        rootFrame.setMotionEventSplittingEnabled(true);
        rootFrame.setBackgroundColor(Color.parseColor("#0B0C10"));
        setContentView(rootFrame);

        buildLauncherUi();
        buildLayoutEditorUi();
        buildGameStageUi();
        refreshGameFilesStatus();

        gamepadAdapter = new GamepadControllerAdapter(this);
        gamepadAdapter.startListening((msg, profile) -> uiHandler.post(() -> {
            if (txtGamepadStatus != null) {
                txtGamepadStatus.setText(msg);
                txtGamepadStatus.setTextColor(profile == GamepadControllerAdapter.ControllerProfile.NONE
                        ? Color.parseColor("#90A4AE")
                        : Color.parseColor("#69F0AE"));
            }
        }));
    }

    private void enableImmersiveFullscreen() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    private void copyBundledLocalesOnce() {
        try {
            String[] assets = getAssets().list("");
            if (assets == null) return;
            for (String name : assets) {
                if (!name.endsWith(".json")) continue;
                File dst = new File(localesDir, name);
                if (dst.exists()) continue;
                try (InputStream in = getAssets().open(name);
                     FileOutputStream out = new FileOutputStream(dst)) {
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                }
            }
        } catch (Exception ignored) {}
    }

    private int[] computeTargetResolution(int resIdx, int aspectIdx) {
        refreshPhysicalLandscapeSize();
        double screenAspect = (double) screenPhysW / (double) screenPhysH;
        double targetAspect = screenAspect;
        if (aspectIdx == 1) targetAspect = 16.0 / 9.0;
        else if (aspectIdx == 2) targetAspect = 21.0 / 9.0;
        else if (aspectIdx == 3) targetAspect = 4.0 / 3.0;

        int h;
        switch (resIdx) {
            case 0: h = 540; break;
            case 1: h = 480; break;
            case 2: h = 720; break;
            case 3: h = Math.min(screenPhysH, 1080); break;
            default: h = 540; break;
        }
        int w = (int) Math.round(h * targetAspect);
        w = (w + 7) & ~7;
        h = (h + 7) & ~7;
        if (w < 320) w = 320;
        if (h < 240) h = 240;
        return new int[] { w, h };
    }

    /* =========================================================================
     * 1. LAUNCHER UI
     * ========================================================================= */
    private void buildLauncherUi() {
        ScrollView scroll = new ScrollView(this);
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(20), dp(12), dp(20), dp(18));

        TextView title = new TextView(this);
        title.setText("HITMAN 2: SILENT ASSASSIN — Native C11 ARM64");
        title.setTextColor(Color.parseColor("#E53935"));
        title.setTextSize(18.5f);
        col.addView(title);

        String aspectStr = String.format("%.2f:1 (%dx%d)", (float) screenPhysW / screenPhysH, screenPhysW, screenPhysH);
        TextView sub = new TextView(this);
        sub.setText("ARM64 Recomp | MediaTek MT6833P + Mali-G57 | Tela: " + aspectStr);
        sub.setTextColor(Color.parseColor("#B0BEC5"));
        sub.setTextSize(11.5f);
        sub.setPadding(0, dp(2), 0, dp(8));
        col.addView(sub);

        txtStatus = new TextView(this);
        txtStatus.setTextColor(Color.WHITE);
        txtStatus.setTextSize(12.5f);
        txtStatus.setPadding(0, 0, 0, dp(4));
        col.addView(txtStatus);

        txtGamepadStatus = new TextView(this);
        txtGamepadStatus.setText("Controle Físico: Verificando...");
        txtGamepadStatus.setTextColor(Color.parseColor("#90A4AE"));
        txtGamepadStatus.setTextSize(11.5f);
        txtGamepadStatus.setPadding(0, 0, 0, dp(6));
        col.addView(txtGamepadStatus);

        LinearLayout importRow = new LinearLayout(this);
        importRow.setOrientation(LinearLayout.HORIZONTAL);
        Button btnFolder = makeActionBtn("Selecionar Pasta", "#263238");
        btnFolder.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            startActivityForResult(i, REQ_PICK_FOLDER);
        });
        Button btnZip = makeActionBtn("Importar ZIP", "#37474F");
        btnZip.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            i.addCategory(Intent.CATEGORY_OPENABLE);
            i.setType("application/zip");
            startActivityForResult(i, REQ_PICK_ZIP);
        });
        Button btnLayout = makeActionBtn("Configurar Layout dos Botões", "#1565C0");
        btnLayout.setOnClickListener(v -> openLayoutEditor());
        Button btnGamepad = makeActionBtn("Configurar Controle", "#00695C");
        btnGamepad.setOnClickListener(v -> showGamepadConfigDialog());
        Button btnLogs = makeActionBtn("Logs de Travamento", "#4E342E");
        btnLogs.setOnClickListener(v -> showCrashLogsDialog());
        importRow.addView(btnFolder);
        importRow.addView(btnZip);
        importRow.addView(btnLayout);
        importRow.addView(btnGamepad);
        importRow.addView(btnLogs);
        HorizontalScrollView importScroll = new HorizontalScrollView(this);
        importScroll.setHorizontalScrollBarEnabled(false);
        importScroll.addView(importRow);
        col.addView(importScroll);

        SharedPreferences prefs = getSharedPreferences(PREFS_CFG, MODE_PRIVATE);

        int[] r540 = computeTargetResolution(0, 0);
        int[] r480 = computeTargetResolution(1, 0);
        int[] r720 = computeTargetResolution(2, 0);

        spApi = addOptionRow(col, "GPU Backend (Mali-G57):", new String[]{
                "OpenGL ES 3.2 (Mais Rápido / Estável)",
                "Vulkan 1.1 (Lazy Depth Mali)"
        }, prefs.getInt("api", 0));

        spRes = addOptionRow(col, "Resolução (Adaptada):", new String[]{
                "540p Adaptado (" + r540[0] + "x" + r540[1] + " - Recomendado)",
                "480p Ultra FPS (" + r480[0] + "x" + r480[1] + ")",
                "720p Nítido (" + r720[0] + "x" + r720[1] + ")",
                "Nativo (" + screenPhysW + "x" + screenPhysH + ")"
        }, prefs.getInt("res", 0));

        spGfx = addOptionRow(col, "Qualidade Gráfica:", new String[]{
                "Baixo — Máximo FPS (Sombras Off, Recomendado)",
                "Médio (Sombras Simples)",
                "Alto (Sombras Completas + Clima)"
        }, prefs.getInt("gfx", 0));

        spAspect = addOptionRow(col, "Proporção da Tela:", new String[]{
                "Tela Cheia Adaptada (Hor+ Sem Distorção)",
                "16:9 Widescreen (Centralizado)",
                "21:9 Ultrawide",
                "4:3 Clássico (Pillarbox)",
                "Esticar (Preencher Tudo)"
        }, prefs.getInt("aspect", 0));

        spDirMode = addOptionRow(col, "Controle de Movimento:", new String[]{
                "Analógico Virtual (WASD + Setas)",
                "Setinhas (D-Pad ▲ ▼ ◀ ▶)",
                "Ambos (Analógico + Setinhas)"
        }, prefs.getInt("dir_mode", 0));

        final boolean[] dirSpinnerInit = { true };
        spDirMode.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> parent, View view, int pos, long id) {
                if (dirSpinnerInit[0]) { dirSpinnerInit[0] = false; return; }
                applyDirectionalModeToLayout(pos);
                TouchLayoutManager.saveLayout(MainActivity.this, layoutItems);
            }
            @Override
            public void onNothingSelected(AdapterView<?> parent) {}
        });

        spTouchMode = addOptionRow(col, "Touchscreen (Mouse):", new String[]{
                "Touch Direto (Substitui Mouse nos Menus + Toque = Clique)",
                "Câmera 3D (Arrastar Gira Câmera + Toque = Clique)"
        }, prefs.getInt("touch_mode", 0));

        spFps = addOptionRow(col, "Limite de FPS:", new String[]{"60", "45", "30"}, prefs.getInt("fps", 0));
        spLang = addOptionRow(col, "Idioma:", new String[]{"pt", "en", "es", "fr", "de", "it"}, prefs.getInt("lang", 0));

        chkShowTelemetry = new CheckBox(this);
        chkShowTelemetry.setText("Mostrar informações em tempo real no topo (FPS / RAM / Temp)");
        chkShowTelemetry.setTextColor(Color.parseColor("#CFD8DC"));
        chkShowTelemetry.setTextSize(12.5f);
        chkShowTelemetry.setChecked(showTelemetryOverlay);
        chkShowTelemetry.setPadding(0, dp(4), 0, dp(4));
        col.addView(chkShowTelemetry);

        btnPlay = makeActionBtn("INICIAR JOGO (NATIVO ARM64)", "#C62828");
        btnPlay.setEnabled(false);
        btnPlay.setOnClickListener(v -> startNativeGame());
        col.addView(btnPlay);

        scroll.addView(col);
        launcherView = scroll;
        rootFrame.addView(launcherView);
    }

    private void applyDirectionalModeToLayout(int dirMode) {
        /* Remove existing directional stick/dpad items while preserving all other user-customized buttons */
        List<TouchLayoutManager.ControlItem> kept = new ArrayList<>();
        for (TouchLayoutManager.ControlItem it : layoutItems) {
            if (it.isStick || "dpad_up".equals(it.id) || "dpad_down".equals(it.id)
                    || "dpad_left".equals(it.id) || "dpad_right".equals(it.id)) {
                continue;
            }
            kept.add(it);
        }
        if (dirMode == 0 || dirMode == 2) {
            kept.add(0, new TouchLayoutManager.ControlItem("stick", "WASD", true, 0, 0, -1, 0.13f, 0.74f, 132, 132, 0.76f));
        }
        if (dirMode == 1 || dirMode == 2) {
            float cx = (dirMode == 2) ? 0.31f : 0.14f;
            float cy = 0.74f;
            kept.add(new TouchLayoutManager.ControlItem("dpad_up",    "▲", false, TouchLayoutManager.DIK_W, TouchLayoutManager.DIK_UP,    -1, cx,         cy - 0.14f, 56, 50, 0.78f));
            kept.add(new TouchLayoutManager.ControlItem("dpad_down",  "▼", false, TouchLayoutManager.DIK_S, TouchLayoutManager.DIK_DOWN,  -1, cx,         cy + 0.14f, 56, 50, 0.78f));
            kept.add(new TouchLayoutManager.ControlItem("dpad_left",  "◀", false, TouchLayoutManager.DIK_A, TouchLayoutManager.DIK_LEFT,  -1, cx - 0.08f, cy,         56, 50, 0.78f));
            kept.add(new TouchLayoutManager.ControlItem("dpad_right", "▶", false, TouchLayoutManager.DIK_D, TouchLayoutManager.DIK_RIGHT, -1, cx + 0.08f, cy,         56, 50, 0.78f));
        }
        layoutItems = kept;
    }

    private Spinner addOptionRow(LinearLayout parent, String label, String[] items, int savedIdx) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(3), 0, dp(3));
        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextColor(Color.parseColor("#CFD8DC"));
        tv.setTextSize(12.5f);
        tv.setMinWidth(dp(175));
        Spinner sp = new Spinner(this);
        ArrayAdapter<String> ad = new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, items);
        sp.setAdapter(ad);
        if (savedIdx >= 0 && savedIdx < items.length) sp.setSelection(savedIdx);
        row.addView(tv);
        row.addView(sp);
        parent.addView(row);
        return sp;
    }

    private Button makeActionBtn(String text, String hexColor) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setTextSize(11.5f);
        b.setBackgroundColor(Color.parseColor(hexColor));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, dp(3), dp(8), dp(3));
        b.setLayoutParams(lp);
        return b;
    }

    /* =========================================================================
     * 2. INTERACTIVE VISUAL LAYOUT EDITOR (Add/Remove, Drag, Width & Length!)
     * ========================================================================= */
    private void buildLayoutEditorUi() {
        editorStage = new FrameLayout(this);
        editorStage.setBackgroundColor(Color.parseColor("#11161D"));
        editorStage.setVisibility(View.GONE);

        editorCanvas = new FrameLayout(this);
        editorStage.addView(editorCanvas, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(Color.argb(215, 18, 22, 30));
        bar.setPadding(dp(8), dp(4), dp(8), dp(4));

        txtEditorSel = new TextView(this);
        txtEditorSel.setText("Toque num botão para editar / arraste para mover");
        txtEditorSel.setTextColor(Color.parseColor("#FFD54F"));
        txtEditorSel.setTextSize(11f);
        txtEditorSel.setPadding(0, 0, dp(8), 0);
        bar.addView(txtEditorSel);

        bar.addView(makeEditorBtn("+ Botão",      "#2E7D32", v -> showAddButtonDialog(null)));
        bar.addView(makeEditorBtn("+ Biblioteca", "#00695C", v -> addNewFolderButton()));
        bar.addView(makeEditorBtn("Editar",       "#E65100", v -> showEditSelectedDialog()));
        bar.addView(makeEditorBtn("Larg -",       "#37474F", v -> resizeSelected(-10, 0)));
        bar.addView(makeEditorBtn("Larg +",       "#455A64", v -> resizeSelected(+10, 0)));
        bar.addView(makeEditorBtn("Comp -",       "#37474F", v -> resizeSelected(0, -10)));
        bar.addView(makeEditorBtn("Comp +",       "#455A64", v -> resizeSelected(0, +10)));
        bar.addView(makeEditorBtn("Remover",      "#B71C1C", v -> removeSelectedButton()));
        bar.addView(makeEditorBtn("Exportar",     "#283593", v -> startExportLayout()));
        bar.addView(makeEditorBtn("Importar",     "#00838F", v -> startImportLayout()));
        bar.addView(makeEditorBtn("Padrão",       "#5D4037", v -> {
            layoutItems = TouchLayoutManager.createDefaultLayout(spDirMode.getSelectedItemPosition());
            selectedEditorItem = null;
            selectedEditorView = null;
            rebuildEditorCanvas();
        }));
        bar.addView(makeEditorBtn("Salvar",       "#1565C0", v -> {
            TouchLayoutManager.saveLayout(this, layoutItems);
            closeLayoutEditor();
        }));

        HorizontalScrollView barScroll = new HorizontalScrollView(this);
        barScroll.setHorizontalScrollBarEnabled(false);
        barScroll.setBackgroundColor(Color.argb(215, 18, 22, 30));
        barScroll.addView(bar);

        FrameLayout.LayoutParams blp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP);
        editorStage.addView(barScroll, blp);

        rootFrame.addView(editorStage);
    }

    private Button makeEditorBtn(String text, String colorHex, View.OnClickListener onClick) {
        Button b = new Button(this);
        b.setText(text);
        b.setTextColor(Color.WHITE);
        b.setTextSize(10.5f);
        b.setAllCaps(false);
        b.setPadding(dp(7), dp(2), dp(7), dp(2));
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(dp(32));
        b.setMinimumHeight(dp(32));
        b.setBackgroundColor(Color.parseColor(colorHex));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.setMargins(dp(3), 0, dp(3), 0);
        b.setLayoutParams(lp);
        b.setOnClickListener(onClick);
        return b;
    }

    private void openLayoutEditor() {
        refreshPhysicalLandscapeSize();
        if (gamepadAdapter != null) gamepadAdapter.setActiveInGame(false);
        launcherView.setVisibility(View.GONE);
        editorStage.setVisibility(View.VISIBLE);
        enableImmersiveFullscreen();
        selectedEditorItem = null;
        selectedEditorView = null;
        editorCanvas.post(this::rebuildEditorCanvas);
    }

    private void closeLayoutEditor() {
        editorStage.setVisibility(View.GONE);
        if (gameStarted) {
            gameStage.setVisibility(View.VISIBLE);
            rebuildGameControlsLayer();
            if (gamepadAdapter != null) gamepadAdapter.setActiveInGame(true);
        } else {
            launcherView.setVisibility(View.VISIBLE);
        }
        enableImmersiveFullscreen();
    }

    private void startExportLayout() {
        Intent i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("application/json");
        i.putExtra(Intent.EXTRA_TITLE, "hitman2_layout.json");
        startActivityForResult(i, REQ_EXPORT_LAYOUT);
    }

    private void startImportLayout() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        startActivityForResult(i, REQ_IMPORT_LAYOUT);
    }

    private void installJavaCrashLogger() {
        final Thread.UncaughtExceptionHandler prev = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, ex) -> {
            try {
                if (crashLogsDir != null) {
                    crashLogsDir.mkdirs();
                    String ts = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
                    File out = new File(crashLogsDir, "java_crash_" + ts + ".log");
                    StringWriter sw = new StringWriter();
                    ex.printStackTrace(new PrintWriter(sw));
                    String body = "=== HITMAN 2 ANDROID ARM64 — JAVA CRASH REPORT ===\n"
                            + "Thread: " + thread.getName() + "\n"
                            + "Timestamp: " + ts + "\n\n"
                            + sw.toString();
                    try (FileOutputStream fos = new FileOutputStream(out)) {
                        fos.write(body.getBytes("UTF-8"));
                    }
                }
            } catch (Exception ignored) {}
            if (prev != null) prev.uncaughtException(thread, ex);
        });
    }

    private void showGamepadConfigDialog() {
        final GamepadControllerAdapter.GamepadConfig cfg =
                (gamepadAdapter != null) ? gamepadAdapter.getConfig() : GamepadControllerAdapter.loadConfig(this);

        ScrollView sv = new ScrollView(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(16), dp(10), dp(16), dp(10));

        /* 1. Camera Sensitivity Slider (4 .. 32) */
        final TextView lblSens = new TextView(this);
        lblSens.setText(String.format(Locale.US, "Sensibilidade da Câmera (Analógico Dir.): %.0f", cfg.sensitivity));
        box.addView(lblSens);
        final SeekBar sbSens = new SeekBar(this);
        sbSens.setMax(28); /* 0..28 => 4..32 */
        sbSens.setProgress(TouchLayoutManager.clampInt(Math.round(cfg.sensitivity) - 4, 0, 28));
        sbSens.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int p, boolean u) {
                lblSens.setText(String.format(Locale.US, "Sensibilidade da Câmera (Analógico Dir.): %d", p + 4));
            }
            @Override public void onStartTrackingTouch(SeekBar s) {}
            @Override public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(sbSens);

        /* 2. Analog Deadzone Slider (5% .. 35%) */
        final TextView lblDead = new TextView(this);
        int deadPct = Math.round(cfg.deadzone * 100f);
        lblDead.setText("Zona Morta dos Analógicos (Deadzone): " + deadPct + "%");
        lblDead.setPadding(0, dp(8), 0, 0);
        box.addView(lblDead);
        final SeekBar sbDead = new SeekBar(this);
        sbDead.setMax(30); /* 0..30 => 5..35% */
        sbDead.setProgress(TouchLayoutManager.clampInt(deadPct - 5, 0, 30));
        sbDead.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int p, boolean u) {
                lblDead.setText("Zona Morta dos Analógicos (Deadzone): " + (p + 5) + "%");
            }
            @Override public void onStartTrackingTouch(SeekBar s) {}
            @Override public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(sbDead);

        /* 3. Invert Y Checkbox */
        final CheckBox cbInvY = new CheckBox(this);
        cbInvY.setText("Inverter Eixo Vertical (Y) da Câmera");
        cbInvY.setChecked(cfg.invertY);
        cbInvY.setPadding(0, dp(6), 0, dp(8));
        box.addView(cbInvY);

        /* 4. Per-Button Remapping Spinners (all 16 Xbox / PlayStation / Generic buttons) */
        TextView lblMap = new TextView(this);
        lblMap.setText("Remapeamento de Botões (Xbox / PlayStation / Genérico):");
        lblMap.setPadding(0, dp(4), 0, dp(4));
        box.addView(lblMap);

        String[] keyNames = new String[TouchLayoutManager.KEY_OPTIONS.length];
        for (int i = 0; i < TouchLayoutManager.KEY_OPTIONS.length; ++i) {
            keyNames[i] = TouchLayoutManager.KEY_OPTIONS[i].name;
        }
        final Spinner[] btnSpinners = new Spinner[GamepadControllerAdapter.BTN_COUNT];
        for (int i = 0; i < GamepadControllerAdapter.BTN_COUNT; ++i) {
            TextView tv = new TextView(this);
            tv.setText(GamepadControllerAdapter.BUTTON_LABELS[i] + ":");
            tv.setPadding(0, dp(4), 0, 0);
            box.addView(tv);
            Spinner sp = new Spinner(this);
            sp.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, keyNames));
            sp.setSelection(TouchLayoutManager.findKeyOptionIndex(cfg.bindDik[i], cfg.bindMouse[i]));
            box.addView(sp);
            btnSpinners[i] = sp;
        }

        sv.addView(box);
        new AlertDialog.Builder(this)
                .setTitle("Configurar Controle Físico")
                .setView(sv)
                .setPositiveButton("Salvar", (d, w) -> {
                    cfg.sensitivity = sbSens.getProgress() + 4;
                    cfg.deadzone    = (sbDead.getProgress() + 5) / 100.0f;
                    cfg.invertY     = cbInvY.isChecked();
                    for (int i = 0; i < GamepadControllerAdapter.BTN_COUNT; ++i) {
                        TouchLayoutManager.KeyOption ko = TouchLayoutManager.KEY_OPTIONS[btnSpinners[i].getSelectedItemPosition()];
                        cfg.bindDik[i]   = ko.dikCode;
                        cfg.bindMouse[i] = ko.mouseBtn;
                    }
                    if (gamepadAdapter != null) gamepadAdapter.applyAndSaveConfig(cfg);
                    else GamepadControllerAdapter.saveConfig(this, cfg);
                })
                .setNeutralButton("Restaurar Padrão", (d, w) -> {
                    cfg.resetDefaults();
                    if (gamepadAdapter != null) gamepadAdapter.applyAndSaveConfig(cfg);
                    else GamepadControllerAdapter.saveConfig(this, cfg);
                })
                .setNegativeButton("Cancelar", null)
                .show();
    }

    private void showCrashLogsDialog() {
        File[] files = (crashLogsDir != null) ? crashLogsDir.listFiles((d, n) -> n.endsWith(".log")) : null;
        if (files == null || files.length == 0) {
            new AlertDialog.Builder(this)
                    .setTitle("Logs de Travamento")
                    .setMessage("Nenhum travamento ou crash registrado até agora!\n\nPasta de logs:\n"
                            + (crashLogsDir != null ? crashLogsDir.getAbsolutePath() : ""))
                    .setPositiveButton("OK", null)
                    .show();
            return;
        }
        Arrays.sort(files, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
        String[] names = new String[files.length];
        for (int i = 0; i < files.length; ++i) {
            names[i] = files[i].getName() + " (" + Math.max(1, files[i].length() / 1024) + " KB)";
        }
        new AlertDialog.Builder(this)
                .setTitle("Logs de Travamento (" + files.length + ")")
                .setItems(names, (d, which) -> showSingleCrashLog(files[which]))
                .setNeutralButton("Limpar Todos", (d, w) -> {
                    for (File f : files) f.delete();
                })
                .setNegativeButton("Fechar", null)
                .show();
    }

    private void showSingleCrashLog(File logFile) {
        StringBuilder sb = new StringBuilder();
        sb.append("Arquivo: ").append(logFile.getAbsolutePath()).append("\n\n");
        try (BufferedReader br = new BufferedReader(new InputStreamReader(new FileInputStream(logFile), "UTF-8"))) {
            String line;
            int lines = 0;
            while ((line = br.readLine()) != null && lines < 180) {
                sb.append(line).append('\n');
                lines++;
            }
        } catch (Exception e) {
            sb.append("Erro ao ler log: ").append(e.getMessage());
        }
        new AlertDialog.Builder(this)
                .setTitle(logFile.getName())
                .setMessage(sb.toString())
                .setPositiveButton("OK", null)
                .show();
    }

    private void addNewFolderButton() {
        TouchLayoutManager.ControlItem folder = new TouchLayoutManager.ControlItem(
                "lib_" + System.currentTimeMillis(),
                "EXTRAS", false, true, "",
                0, 0, -1, -1,
                0.50f, 0.25f, 68, 38, 0.80f);
        layoutItems.add(folder);
        selectedEditorItem = folder;
        rebuildEditorCanvas();
        showEditSelectedDialog();
    }

    private void showAddButtonDialog(final String targetFolderId) {
        String[] labels = new String[TouchLayoutManager.CATALOG.length];
        for (int i = 0; i < TouchLayoutManager.CATALOG.length; ++i) {
            TouchLayoutManager.ButtonPreset p = TouchLayoutManager.CATALOG[i];
            labels[i] = p.label + " — " + p.desc;
        }
        new AlertDialog.Builder(this)
                .setTitle(targetFolderId != null ? "Adicionar Botão na Biblioteca" : "Adicionar Botão ao Layout")
                .setItems(labels, (dlg, which) -> {
                    TouchLayoutManager.ButtonPreset p = TouchLayoutManager.CATALOG[which];
                    boolean isFolder = (targetFolderId == null) && p.isFolder;
                    boolean isZoom   = p.isZoomSlider;
                    String fid = (targetFolderId != null && !p.isStick && !p.isFolder && !p.isZoomSlider) ? targetFolderId : "";
                    TouchLayoutManager.ControlItem item = new TouchLayoutManager.ControlItem(
                            "custom_" + System.currentTimeMillis(),
                            p.label, p.isStick && targetFolderId == null, isFolder, isZoom, fid,
                            p.dikCode, p.dikCode2, p.mouseBtn, -1,
                            0.50f, 0.52f, p.defaultW, p.defaultH, 0.85f, TouchLayoutManager.SHAPE_ROUNDED);
                    layoutItems.add(item);
                    if (targetFolderId == null || isZoom) selectedEditorItem = item;
                    rebuildEditorCanvas();
                })
                .setNegativeButton("Cancelar", null)
                .show();
    }

    private int countFolderChildren(String folderId) {
        int c = 0;
        for (TouchLayoutManager.ControlItem it : layoutItems) {
            if (folderId.equals(it.folderId) && !it.isFolder && !it.isStick) c++;
        }
        return c;
    }

    private void showEditSelectedDialog() {
        if (selectedEditorItem == null) {
            new AlertDialog.Builder(this)
                    .setTitle("Editar Botão")
                    .setMessage("Toque primeiro em um botão na tela para selecioná-lo, depois toque em Editar.")
                    .setPositiveButton("OK", null)
                    .show();
            return;
        }
        final TouchLayoutManager.ControlItem item = selectedEditorItem;
        ScrollView sv = new ScrollView(this);
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(18), dp(12), dp(18), dp(10));

        TextView lblName = new TextView(this);
        lblName.setText("Nome do Botão:");
        box.addView(lblName);
        final EditText etName = new EditText(this);
        etName.setText(item.label);
        etName.setSingleLine(true);
        box.addView(etName);

        if (item.isFolder) {
            TextView lblShapeF = new TextView(this);
            lblShapeF.setText("\nFormato do Botão:");
            box.addView(lblShapeF);
            final Spinner spShapeF = new Spinner(this);
            spShapeF.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item,
                    new String[]{"Retângulo Arredondado", "Círculo", "Quadrado"}));
            spShapeF.setSelection(item.shape);
            box.addView(spShapeF);

            TextView lblHint = new TextView(this);
            lblHint.setText("\nBotões guardados dentro desta Biblioteca:");
            box.addView(lblHint);

            final List<TouchLayoutManager.ControlItem> candidates = new ArrayList<>();
            final List<CheckBox> checks = new ArrayList<>();
            for (TouchLayoutManager.ControlItem other : layoutItems) {
                if (other.isFolder || other.isStick || other.isZoomSlider || other == item) continue;
                candidates.add(other);
                CheckBox cb = new CheckBox(this);
                cb.setText(other.label + (other.isInsideFolder() && !item.id.equals(other.folderId) ? " (em outra biblioteca)" : ""));
                cb.setChecked(item.id.equals(other.folderId));
                box.addView(cb);
                checks.add(cb);
            }
            sv.addView(box);
            new AlertDialog.Builder(this)
                    .setTitle("Editar Biblioteca de Botões")
                    .setView(sv)
                    .setPositiveButton("Aplicar", (d, w) -> {
                        String n = etName.getText().toString().trim();
                        if (!n.isEmpty()) item.label = n;
                        item.shape = spShapeF.getSelectedItemPosition();
                        if (item.shape == TouchLayoutManager.SHAPE_CIRCLE || item.shape == TouchLayoutManager.SHAPE_SQUARE) {
                            int sz = Math.max(item.widthDp, item.heightDp);
                            item.widthDp = sz; item.heightDp = sz;
                        }
                        for (int i = 0; i < candidates.size(); ++i) {
                            TouchLayoutManager.ControlItem c = candidates.get(i);
                            if (checks.get(i).isChecked()) c.folderId = item.id;
                            else if (item.id.equals(c.folderId)) c.folderId = "";
                        }
                        rebuildEditorCanvas();
                    })
                    .setNeutralButton("+ Novo Botão Aqui", (d, w) -> {
                        String n = etName.getText().toString().trim();
                        if (!n.isEmpty()) item.label = n;
                        showAddButtonDialog(item.id);
                    })
                    .setNegativeButton("Cancelar", null)
                    .show();
            return;
        }

        if (item.isStick || item.isZoomSlider) {
            sv.addView(box);
            new AlertDialog.Builder(this)
                    .setTitle(item.isZoomSlider ? "Renomear Slider de Zoom (Sniper/Binóculos)" : "Renomear Analógico")
                    .setView(sv)
                    .setPositiveButton("Aplicar", (d, w) -> {
                        String n = etName.getText().toString().trim();
                        if (!n.isEmpty()) item.label = n;
                        rebuildEditorCanvas();
                    })
                    .setNegativeButton("Cancelar", null)
                    .show();
            return;
        }

        /* Normal button: Rename + Dual-Key Combo (Tecla 1 + Tecla 2) + Folder assignment */
        String[] keyNames = new String[TouchLayoutManager.KEY_OPTIONS.length];
        for (int i = 0; i < TouchLayoutManager.KEY_OPTIONS.length; ++i) {
            keyNames[i] = TouchLayoutManager.KEY_OPTIONS[i].name;
        }

        TextView lblK1 = new TextView(this);
        lblK1.setText("\n1ª Tecla (Principal):");
        box.addView(lblK1);
        final Spinner spK1 = new Spinner(this);
        spK1.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, keyNames));
        spK1.setSelection(TouchLayoutManager.findKeyOptionIndex(item.dikCode, item.mouseBtn));
        box.addView(spK1);

        TextView lblK2 = new TextView(this);
        lblK2.setText("\n2ª Tecla Simultânea (Combo / Opcional):");
        box.addView(lblK2);
        final Spinner spK2 = new Spinner(this);
        spK2.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, keyNames));
        spK2.setSelection(TouchLayoutManager.findKeyOptionIndex(item.dikCode2, item.mouseBtn2));
        box.addView(spK2);

        final List<String> folderIds = new ArrayList<>();
        final List<String> folderNames = new ArrayList<>();
        folderIds.add("");
        folderNames.add("Na tela (solto)");
        int curFolderIdx = 0;
        for (TouchLayoutManager.ControlItem f : layoutItems) {
            if (f.isFolder) {
                folderIds.add(f.id);
                folderNames.add("Biblioteca: " + f.label);
                if (f.id.equals(item.folderId)) curFolderIdx = folderIds.size() - 1;
            }
        }
        TextView lblFolder = new TextView(this);
        lblFolder.setText("\nGuardar na Biblioteca:");
        box.addView(lblFolder);
        final Spinner spFolder = new Spinner(this);
        spFolder.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item, folderNames));
        spFolder.setSelection(curFolderIdx);
        box.addView(spFolder);

        TextView lblShape = new TextView(this);
        lblShape.setText("\nFormato do Botão:");
        box.addView(lblShape);
        final Spinner spShape = new Spinner(this);
        spShape.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_spinner_dropdown_item,
                new String[]{"Retângulo Arredondado", "Círculo", "Quadrado"}));
        spShape.setSelection(item.shape);
        box.addView(spShape);

        sv.addView(box);
        new AlertDialog.Builder(this)
                .setTitle("Editar Botão (Nome / 2 Teclas / Formato)")
                .setView(sv)
                .setPositiveButton("Aplicar", (d, w) -> {
                    String n = etName.getText().toString().trim();
                    if (!n.isEmpty()) item.label = n;
                    TouchLayoutManager.KeyOption k1 = TouchLayoutManager.KEY_OPTIONS[spK1.getSelectedItemPosition()];
                    TouchLayoutManager.KeyOption k2 = TouchLayoutManager.KEY_OPTIONS[spK2.getSelectedItemPosition()];
                    item.dikCode   = k1.dikCode;
                    item.mouseBtn  = k1.mouseBtn;
                    item.dikCode2  = k2.dikCode;
                    item.mouseBtn2 = k2.mouseBtn;
                    item.folderId  = folderIds.get(spFolder.getSelectedItemPosition());
                    item.shape     = spShape.getSelectedItemPosition();
                    if (item.shape == TouchLayoutManager.SHAPE_CIRCLE || item.shape == TouchLayoutManager.SHAPE_SQUARE) {
                        int sz = Math.max(item.widthDp, item.heightDp);
                        item.widthDp = sz;
                        item.heightDp = sz;
                    }
                    if (item.isInsideFolder()) selectedEditorItem = null;
                    rebuildEditorCanvas();
                })
                .setNegativeButton("Cancelar", null)
                .show();
    }

    private void resizeSelected(int dwDp, int dhDp) {
        if (selectedEditorItem == null) return;
        selectedEditorItem.widthDp  = TouchLayoutManager.clampInt(selectedEditorItem.widthDp + dwDp, 34, 260);
        selectedEditorItem.heightDp = TouchLayoutManager.clampInt(selectedEditorItem.heightDp + dhDp, 30, 260);
        if (selectedEditorItem.isStick
                || selectedEditorItem.shape == TouchLayoutManager.SHAPE_CIRCLE
                || selectedEditorItem.shape == TouchLayoutManager.SHAPE_SQUARE) {
            int sz = (dwDp != 0) ? selectedEditorItem.widthDp : selectedEditorItem.heightDp;
            selectedEditorItem.widthDp  = sz;
            selectedEditorItem.heightDp = sz;
        }
        updateEditorSelectionLabel();
        rebuildEditorCanvas();
    }

    private void removeSelectedButton() {
        if (selectedEditorItem == null) return;
        if (selectedEditorItem.isFolder) {
            /* Release children back to the screen if their library is removed */
            for (TouchLayoutManager.ControlItem it : layoutItems) {
                if (selectedEditorItem.id.equals(it.folderId)) it.folderId = "";
            }
        }
        layoutItems.remove(selectedEditorItem);
        selectedEditorItem = null;
        selectedEditorView = null;
        updateEditorSelectionLabel();
        rebuildEditorCanvas();
    }

    private void updateEditorSelectionLabel() {
        if (selectedEditorItem == null) {
            txtEditorSel.setText("Toque num botão para editar / arraste para mover");
        } else {
            txtEditorSel.setText(selectedEditorItem.label
                    + " (" + selectedEditorItem.widthDp + "x" + selectedEditorItem.heightDp + "dp)");
        }
    }

    private void rebuildEditorCanvas() {
        editorCanvas.removeAllViews();
        final int cw = Math.max(editorCanvas.getWidth(), screenPhysW);
        final int ch = Math.max(editorCanvas.getHeight(), screenPhysH);
        selectedEditorView = null;

        for (final TouchLayoutManager.ControlItem item : layoutItems) {
            if (item.isInsideFolder()) continue;
            final boolean isSel = (item == selectedEditorItem);
            final View ctrlView;
            if (item.isZoomSlider) {
                ctrlView = new ScopeZoomScrollView(this, item.label, item.alpha, isSel);
            } else {
                TextView tv = new TextView(this);
                tv.setText(item.isFolder ? ("▸ " + item.label + " (" + countFolderChildren(item.id) + ")") : item.label);
                tv.setTextColor(Color.WHITE);
                tv.setTextSize(item.label.length() <= 2 && !item.isFolder ? 16f : 11f);
                tv.setGravity(Gravity.CENTER);
                applyControlStyle(tv, item, isSel);
                ctrlView = tv;
            }
            if (isSel) selectedEditorView = ctrlView;

            int wPx = dp(item.widthDp);
            int hPx = dp(item.heightDp);
            int left = TouchLayoutManager.clampInt(Math.round(item.xPct * cw - wPx * 0.5f), 0, Math.max(0, cw - wPx));
            int top  = TouchLayoutManager.clampInt(Math.round(item.yPct * ch - hPx * 0.5f), dp(40), Math.max(dp(40), ch - hPx));

            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(wPx, hPx);
            lp.leftMargin = left;
            lp.topMargin  = top;
            ctrlView.setLayoutParams(lp);

            final float[] drag = new float[4];
            ctrlView.setOnTouchListener((v, ev) -> {
                int act = ev.getActionMasked();
                FrameLayout.LayoutParams clp = (FrameLayout.LayoutParams) v.getLayoutParams();
                if (act == MotionEvent.ACTION_DOWN) {
                    if (selectedEditorView != null && selectedEditorItem != null && selectedEditorItem != item) {
                        if (selectedEditorView instanceof ScopeZoomScrollView) {
                            ((ScopeZoomScrollView) selectedEditorView).setSelectedStyle(false, selectedEditorItem.alpha);
                        } else {
                            applyControlStyle(selectedEditorView, selectedEditorItem, false);
                        }
                    }
                    selectedEditorItem = item;
                    selectedEditorView = v;
                    if (v instanceof ScopeZoomScrollView) {
                        ((ScopeZoomScrollView) v).setSelectedStyle(true, item.alpha);
                    } else {
                        applyControlStyle(v, item, true);
                    }
                    updateEditorSelectionLabel();
                    drag[0] = ev.getRawX();
                    drag[1] = ev.getRawY();
                    drag[2] = clp.leftMargin;
                    drag[3] = clp.topMargin;
                    return true;
                } else if (act == MotionEvent.ACTION_MOVE) {
                    int nl = Math.round(drag[2] + (ev.getRawX() - drag[0]));
                    int nt = Math.round(drag[3] + (ev.getRawY() - drag[1]));
                    nl = TouchLayoutManager.clampInt(nl, 0, Math.max(0, cw - clp.width));
                    nt = TouchLayoutManager.clampInt(nt, dp(40), Math.max(dp(40), ch - clp.height));
                    clp.leftMargin = nl;
                    clp.topMargin  = nt;
                    v.setLayoutParams(clp);
                    item.xPct = (nl + clp.width * 0.5f) / (float) cw;
                    item.yPct = (nt + clp.height * 0.5f) / (float) ch;
                    return true;
                }
                return true;
            });

            editorCanvas.addView(ctrlView);
        }
        updateEditorSelectionLabel();
    }

    private void applyControlStyle(View v, TouchLayoutManager.ControlItem item, boolean selected) {
        GradientDrawable bg = new GradientDrawable();
        if (item.isStick) {
            bg.setShape(GradientDrawable.OVAL);
            bg.setColor(Color.argb(selected ? 110 : 65, 255, 255, 255));
        } else {
            if (item.shape == TouchLayoutManager.SHAPE_CIRCLE) {
                bg.setShape(GradientDrawable.OVAL);
            } else if (item.shape == TouchLayoutManager.SHAPE_SQUARE) {
                bg.setShape(GradientDrawable.RECTANGLE);
                bg.setCornerRadius(dp(2));
            } else {
                bg.setShape(GradientDrawable.RECTANGLE);
                bg.setCornerRadius(dp(item.isFolder ? 10 : 8));
            }
            if (item.isFolder) {
                bg.setColor(Color.argb(selected ? 210 : 155, 0, 77, 64));
            } else {
                bg.setColor(Color.argb(selected ? 175 : 115, 28, 34, 44));
            }
        }
        int strokeCol = selected ? Color.parseColor("#FFD54F")
                : (item.isFolder ? Color.parseColor("#4DB6AC") : Color.argb(175, 229, 57, 53));
        bg.setStroke(dp(selected ? 2 : 1), strokeCol);
        v.setBackground(bg);
        v.setAlpha(selected ? 1.0f : item.alpha);
    }

    /* =========================================================================
     * 3. GAME STAGE + TOUCHSCREEN MOUSE REPLACEMENT + MULTI-TOUCH CONTROLS
     * ========================================================================= */
    private void updateTouchModeHudButton() {
        if (btnTouchModeHud == null) return;
        btnTouchModeHud.setText(directTouchMouseMode ? " TOUCH: MOUSE " : " TOUCH: CÂMERA ");
        btnTouchModeHud.setBackgroundColor(directTouchMouseMode
                ? Color.argb(185, 46, 125, 50)
                : Color.argb(185, 198, 40, 40));
    }

    private void buildGameStageUi() {
        gameStage = new FrameLayout(this);
        gameStage.setMotionEventSplittingEnabled(true);
        gameStage.setBackgroundColor(Color.BLACK);
        gameStage.setVisibility(View.GONE);

        gameSurface = new SurfaceView(this);
        gameSurface.getHolder().setFormat(PixelFormat.RGBX_8888); /* Opaque surface: zero foliage alpha cutouts! */
        gameSurface.getHolder().addCallback(this);
        gameStage.addView(gameSurface, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT, Gravity.CENTER));

        /* Unified Unlimited Multi-Touch Overlay (stick + Zoom Slider + buttons + D-Pad + Libraries + screen mouse/camera!) */
        multiTouchOverlay = new MultiTouchGameOverlay(this);
        gameStage.addView(multiTouchOverlay, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        /* Top-Center Live Telemetry Bar + Touchscreen Mode Toggle + Layout Editor */
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);

        txtHud = new TextView(this);
        txtHud.setTextColor(Color.parseColor("#80CBC4"));
        txtHud.setBackgroundColor(Color.argb(145, 0, 0, 0));
        txtHud.setTextSize(10f);
        txtHud.setPadding(dp(7), dp(3), dp(7), dp(3));
        topBar.addView(txtHud);

        btnTouchModeHud = new TextView(this);
        btnTouchModeHud.setTextColor(Color.WHITE);
        btnTouchModeHud.setTextSize(10f);
        btnTouchModeHud.setPadding(dp(6), dp(3), dp(6), dp(3));
        updateTouchModeHudButton();
        btnTouchModeHud.setOnClickListener(v -> {
            directTouchMouseMode = !directTouchMouseMode;
            updateTouchModeHudButton();
        });
        topBar.addView(btnTouchModeHud);

        TextView btnEditInGame = new TextView(this);
        btnEditInGame.setText(" LAYOUT ");
        btnEditInGame.setTextColor(Color.WHITE);
        btnEditInGame.setTextSize(10f);
        btnEditInGame.setBackgroundColor(Color.argb(170, 21, 101, 192));
        btnEditInGame.setPadding(dp(6), dp(3), dp(6), dp(3));
        btnEditInGame.setOnClickListener(v -> {
            multiTouchOverlay.releaseAllPointers();
            gameStage.setVisibility(View.GONE);
            openLayoutEditor();
        });
        topBar.addView(btnEditInGame);

        TextView btnToggleHud = new TextView(this);
        btnToggleHud.setText(" HUD ");
        btnToggleHud.setTextColor(Color.WHITE);
        btnToggleHud.setTextSize(10f);
        btnToggleHud.setBackgroundColor(Color.argb(170, 55, 71, 79));
        btnToggleHud.setPadding(dp(6), dp(3), dp(6), dp(3));
        btnToggleHud.setOnClickListener(v -> {
            controlsVisible = !controlsVisible;
            multiTouchOverlay.setControlsVisible(controlsVisible);
        });
        topBar.addView(btnToggleHud);

        FrameLayout.LayoutParams hlp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        hlp.setMargins(0, dp(5), 0, 0);
        gameStage.addView(topBar, hlp);

        rootFrame.addView(gameStage);
    }

    private void rebuildGameControlsLayer() {
        final int cw = Math.max(gameStage.getWidth(), screenPhysW);
        final int ch = Math.max(gameStage.getHeight(), screenPhysH);
        multiTouchOverlay.rebuild(cw, ch);
    }

    private void fitSurfaceViewToAspect(int gameW, int gameH, int aspectIdx) {
        refreshPhysicalLandscapeSize();
        int surfW = screenPhysW;
        int surfH = screenPhysH;
        if (aspectIdx != 4) {
            double gameAsp = (double) gameW / (double) gameH;
            double scrAsp  = (double) screenPhysW / (double) screenPhysH;
            if (Math.abs(gameAsp - scrAsp) > 0.02) {
                if (gameAsp > scrAsp) {
                    surfW = screenPhysW;
                    surfH = (int) Math.round(screenPhysW / gameAsp);
                } else {
                    surfH = screenPhysH;
                    surfW = (int) Math.round(screenPhysH * gameAsp);
                }
            }
        }
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(surfW, surfH, Gravity.CENTER);
        gameSurface.setLayoutParams(lp);
        float left = (screenPhysW - surfW) * 0.5f;
        float top  = (screenPhysH - surfH) * 0.5f;
        multiTouchOverlay.setSurfaceRect(left, top, left + surfW, top + surfH);
        gameSurface.getHolder().setFixedSize(gameW, gameH);
    }

    /* =========================================================================
     * 4. BYOG FLASH STORAGE IMPORT (0 MB MEMFS)
     * ========================================================================= */
    private File findCaseInsensitive(File dir, String target) {
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.getName().equalsIgnoreCase(target)) return f;
        }
        return null;
    }

    private void refreshGameFilesStatus() {
        File exe = findCaseInsensitive(gameFilesDir, "hitman2.exe");
        File gl  = findCaseInsensitive(gameFilesDir, "RenderOpenGL.dll");
        File d3d = findCaseInsensitive(gameFilesDir, "RenderD3D.dll");
        if (exe != null && (gl != null || d3d != null)) {
            txtStatus.setText("Jogo pronto em flash (streaming direto, 0 MB em MEMFS) — pronto para iniciar!");
            btnPlay.setEnabled(true);
        } else {
            txtStatus.setText("Importe a pasta original do Hitman 2 ou um ZIP (apenas 1 vez — streaming direto do armazenamento).");
            btnPlay.setEnabled(false);
        }
    }

    @Override
    protected void onActivityResult(int reqCode, int resCode, Intent data) {
        super.onActivityResult(reqCode, resCode, data);
        if (resCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (reqCode == REQ_EXPORT_LAYOUT) {
            try (OutputStream os = getContentResolver().openOutputStream(uri)) {
                if (os != null) {
                    String json = TouchLayoutManager.exportLayoutToJson(layoutItems);
                    os.write(json.getBytes("UTF-8"));
                    os.flush();
                    new AlertDialog.Builder(this)
                            .setTitle("Layout Exportado")
                            .setMessage("Layout salvo com sucesso (" + layoutItems.size() + " controles).")
                            .setPositiveButton("OK", null)
                            .show();
                }
            } catch (Exception e) {
                new AlertDialog.Builder(this)
                        .setTitle("Erro ao Exportar")
                        .setMessage(e.getMessage())
                        .setPositiveButton("OK", null)
                        .show();
            }
            return;
        }
        if (reqCode == REQ_IMPORT_LAYOUT) {
            try (InputStream is = getContentResolver().openInputStream(uri)) {
                if (is != null) {
                    StringBuilder sb = new StringBuilder();
                    try (BufferedReader br = new BufferedReader(new InputStreamReader(is, "UTF-8"))) {
                        String line;
                        while ((line = br.readLine()) != null) sb.append(line).append('\n');
                    }
                    List<TouchLayoutManager.ControlItem> imported = TouchLayoutManager.importLayoutFromJson(sb.toString());
                    if (imported != null && !imported.isEmpty()) {
                        layoutItems = imported;
                        TouchLayoutManager.saveLayout(this, layoutItems);
                        selectedEditorItem = null;
                        selectedEditorView = null;
                        rebuildEditorCanvas();
                        new AlertDialog.Builder(this)
                                .setTitle("Layout Importado")
                                .setMessage("Layout carregado com sucesso (" + layoutItems.size() + " controles)!")
                                .setPositiveButton("OK", null)
                                .show();
                    } else {
                        new AlertDialog.Builder(this)
                                .setTitle("Arquivo Inválido")
                                .setMessage("O arquivo selecionado não é um layout JSON válido do Hitman 2.")
                                .setPositiveButton("OK", null)
                                .show();
                    }
                }
            } catch (Exception e) {
                new AlertDialog.Builder(this)
                        .setTitle("Erro ao Importar")
                        .setMessage(e.getMessage())
                        .setPositiveButton("OK", null)
                        .show();
            }
            return;
        }
        txtStatus.setText("Importando arquivos para o armazenamento flash (baixo uso de RAM)...");
        btnPlay.setEnabled(false);
        new Thread(() -> {
            try {
                if (reqCode == REQ_PICK_FOLDER) {
                    DocumentFile tree = DocumentFile.fromTreeUri(this, uri);
                    if (tree != null) copyDocTreeStreaming(tree, gameFilesDir);
                } else if (reqCode == REQ_PICK_ZIP) {
                    extractZipStreaming(uri, gameFilesDir);
                }
            } catch (Exception e) {
                uiHandler.post(() -> txtStatus.setText("Erro ao importar: " + e.getMessage()));
                return;
            }
            uiHandler.post(this::refreshGameFilesStatus);
        }).start();
    }

    private void copyDocTreeStreaming(DocumentFile srcDir, File dstDir) throws Exception {
        dstDir.mkdirs();
        byte[] buf = new byte[65536];
        for (DocumentFile f : srcDir.listFiles()) {
            String name = f.getName();
            if (name == null) continue;
            if (f.isDirectory()) {
                copyDocTreeStreaming(f, new File(dstDir, name));
            } else {
                File outFile = new File(dstDir, name);
                try (InputStream in = getContentResolver().openInputStream(f.getUri());
                     FileOutputStream out = new FileOutputStream(outFile)) {
                    if (in == null) continue;
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                }
            }
        }
    }

    private void extractZipStreaming(Uri zipUri, File dstDir) throws Exception {
        byte[] buf = new byte[65536];
        try (InputStream in = getContentResolver().openInputStream(zipUri);
             ZipInputStream zis = new ZipInputStream(in)) {
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                String name = ze.getName().replace('\\', '/');
                if (name.contains("..")) continue;
                File out = new File(dstDir, name);
                if (ze.isDirectory()) {
                    out.mkdirs();
                } else {
                    if (out.getParentFile() != null) out.getParentFile().mkdirs();
                    try (FileOutputStream fos = new FileOutputStream(out)) {
                        int n;
                        while ((n = zis.read(buf)) > 0) fos.write(buf, 0, n);
                    }
                }
                zis.closeEntry();
            }
        }
    }

    private void startNativeGame() {
        int apiIdx    = spApi.getSelectedItemPosition();
        int resIdx    = spRes.getSelectedItemPosition();
        int gfxIdx    = spGfx.getSelectedItemPosition();
        int aspectIdx = spAspect.getSelectedItemPosition();
        int dirIdx    = spDirMode.getSelectedItemPosition();
        int touchIdx  = spTouchMode.getSelectedItemPosition();
        int fpsIdx    = spFps.getSelectedItemPosition();
        int langIdx   = spLang.getSelectedItemPosition();

        directTouchMouseMode = (touchIdx == 0);
        showTelemetryOverlay = (chkShowTelemetry == null) || chkShowTelemetry.isChecked();
        if (txtHud != null) txtHud.setVisibility(showTelemetryOverlay ? View.VISIBLE : View.GONE);
        updateTouchModeHudButton();

        getSharedPreferences(PREFS_CFG, MODE_PRIVATE).edit()
                .putInt("api", apiIdx).putInt("res", resIdx).putInt("gfx", gfxIdx)
                .putInt("aspect", aspectIdx).putInt("dir_mode", dirIdx)
                .putInt("touch_mode", touchIdx).putInt("fps", fpsIdx).putInt("lang", langIdx)
                .putBoolean("show_telemetry", showTelemetryOverlay)
                .apply();

        int[] wh = computeTargetResolution(resIdx, aspectIdx);
        activeGameW = wh[0];
        activeGameH = wh[1];

        fitSurfaceViewToAspect(activeGameW, activeGameH, aspectIdx);
        launcherView.setVisibility(View.GONE);
        editorStage.setVisibility(View.GONE);
        gameStage.setVisibility(View.VISIBLE);
        enableImmersiveFullscreen();
        gameStage.post(this::rebuildGameControlsLayer);

        if (surfaceReady && !gameStarted) {
            launchNativeOnSurface();
        }
    }

    private void launchNativeOnSurface() {
        if (gameStarted) return;
        String apiChoice = spApi.getSelectedItemPosition() == 1 ? "vulkan" : "gles32";
        int aspectMode   = spAspect.getSelectedItemPosition();
        int gfxQuality   = spGfx.getSelectedItemPosition();
        int fps          = Integer.parseInt((String) spFps.getSelectedItem());
        String lang      = (String) spLang.getSelectedItem();

        gameStarted = NativeBridge.nativeStart(
                gameSurface.getHolder().getSurface(),
                hm2RootDir.getAbsolutePath(),
                apiChoice, lang, activeGameW, activeGameH, 85, fps, aspectMode, gfxQuality);
        if (gameStarted) {
            uiHandler.post(hudTick);
            uiHandler.post(scopeTick);
            if (gamepadAdapter != null) gamepadAdapter.setActiveInGame(true);
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (gameStarted && gamepadAdapter != null && gamepadAdapter.handleKeyEvent(event)) {
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent ev) {
        if (gameStarted && gamepadAdapter != null && gamepadAdapter.handleGenericMotionEvent(ev)) {
            return true;
        }
        return super.dispatchGenericMotionEvent(ev);
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        surfaceReady = true;
        if (gameStage.getVisibility() == View.VISIBLE && !gameStarted) {
            launchNativeOnSurface();
        } else if (gameStarted) {
            /* APP_CMD_INIT_WINDOW equivalent: recreate VkSurfaceKHR + VkSwapchainKHR cleanly! */
            NativeBridge.nativeSurfaceCreated(holder.getSurface(), activeGameW, activeGameH);
        }
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (gameStarted) NativeBridge.nativeResize(width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        surfaceReady = false;
        if (gameStarted) {
            /* APP_CMD_TERM_WINDOW equivalent: cleanly tear down VkSwapchainKHR + VkSurfaceKHR! */
            NativeBridge.nativeSurfaceDestroyed();
        }
    }

    @Override
    public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        NativeBridge.nativeOnTrimMemory(level);
    }

    @Override
    protected void onDestroy() {
        uiHandler.removeCallbacks(hudTick);
        uiHandler.removeCallbacks(scopeTick);
        if (gamepadAdapter != null) gamepadAdapter.stopListening();
        if (gameStarted) {
            NativeBridge.nativeStop();
            gameStarted = false;
        }
        super.onDestroy();
    }
}
