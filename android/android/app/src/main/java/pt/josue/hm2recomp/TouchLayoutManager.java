/* SPDX-License-Identifier: GPL-3.0-or-later */
package pt.josue.hm2recomp;

import android.content.Context;
import android.content.SharedPreferences;
import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.List;

/**
 * Manages customizable touch control layout:
 *  - Position, width, length/height, opacity
 *  - Analog stick & D-Pad arrows
 *  - Custom button names (renaming)
 *  - Dual-key / combo buttons (2 simultaneous DIK keys and/or mouse buttons!)
 *  - Button Libraries ("Biblioteca de Botões" — expandable folders holding secondary buttons)
 * Persisted in SharedPreferences as JSON.
 */
public final class TouchLayoutManager {

    private static final String PREFS_NAME = "hm2_native_prefs";
    private static final String KEY_LAYOUT = "touch_layout_json_v2";

    /* Button visual shapes */
    public static final int SHAPE_ROUNDED = 0; /* Retângulo Arredondado (Padrão) */
    public static final int SHAPE_CIRCLE  = 1; /* Círculo */
    public static final int SHAPE_SQUARE  = 2; /* Quadrado */

    /* DirectInput8 DIK scancodes */
    public static final int DIK_ESCAPE = 0x01;
    public static final int DIK_1      = 0x02;
    public static final int DIK_2      = 0x03;
    public static final int DIK_3      = 0x04;
    public static final int DIK_4      = 0x05;
    public static final int DIK_TAB    = 0x0F;
    public static final int DIK_Q      = 0x10;
    public static final int DIK_W      = 0x11;
    public static final int DIK_E      = 0x12;
    public static final int DIK_R      = 0x13;
    public static final int DIK_I      = 0x17;
    public static final int DIK_LBRKT  = 0x1A;
    public static final int DIK_RBRKT  = 0x1B;
    public static final int DIK_RETURN = 0x1C;
    public static final int DIK_LCTRL  = 0x1D;
    public static final int DIK_A      = 0x1E;
    public static final int DIK_S      = 0x1F;
    public static final int DIK_D      = 0x20;
    public static final int DIK_G      = 0x22;
    public static final int DIK_LSHIFT = 0x2A;
    public static final int DIK_Z      = 0x2C;
    public static final int DIK_C      = 0x2E;
    public static final int DIK_B      = 0x30;
    public static final int DIK_N      = 0x31;
    public static final int DIK_M      = 0x32;
    public static final int DIK_SPACE  = 0x39;
    public static final int DIK_F1     = 0x3B;
    public static final int DIK_F5     = 0x3F;
    public static final int DIK_F9     = 0x43;
    public static final int DIK_UP     = 0xC8;
    public static final int DIK_LEFT   = 0xCB;
    public static final int DIK_RIGHT  = 0xCD;
    public static final int DIK_DOWN   = 0xD0;

    public static final class KeyOption {
        public final String name;
        public final int dikCode;
        public final int mouseBtn;

        public KeyOption(String name, int dikCode, int mouseBtn) {
            this.name = name;
            this.dikCode = dikCode;
            this.mouseBtn = mouseBtn;
        }
    }

    /* Selectable keys for Dual-Key / Combo configuration in the Layout Editor */
    public static final KeyOption[] KEY_OPTIONS = new KeyOption[] {
        new KeyOption("Nenhuma (Desativado)",      0,          -1),
        new KeyOption("Mouse Esquerdo (Atirar)",   0,           0),
        new KeyOption("Mouse Direito (Mirar)",     0,           1),
        new KeyOption("Mouse Meio",                0,           2),
        new KeyOption("Tecla W (Frente)",          DIK_W,      -1),
        new KeyOption("Tecla S (Trás)",            DIK_S,      -1),
        new KeyOption("Tecla A (Esquerda)",        DIK_A,      -1),
        new KeyOption("Tecla D (Direita)",         DIK_D,      -1),
        new KeyOption("Tecla E (Usar / Ação)",     DIK_E,      -1),
        new KeyOption("Tecla Ctrl (Agachar / Furtivo)", DIK_LCTRL, -1),
        new KeyOption("Tecla C",                   DIK_C,      -1),
        new KeyOption("Tecla R (Recarregar)",      DIK_R,      -1),
        new KeyOption("Tecla Shift (Correr)",      DIK_LSHIFT, -1),
        new KeyOption("Tecla Espaço (Ação)",       DIK_SPACE,  -1),
        new KeyOption("Tecla M (Mapa)",            DIK_M,      -1),
        new KeyOption("Tecla I (Inventário)",      DIK_I,      -1),
        new KeyOption("Tecla G (Largar Item)",     DIK_G,      -1),
        new KeyOption("Tecla B (Binóculos)",       DIK_B,      -1),
        new KeyOption("Tecla N (Visão Noturna)",   DIK_N,      -1),
        new KeyOption("Tecla F1 (1ª / 3ª Pessoa)", DIK_F1,     -1),
        new KeyOption("Tecla Q (Inclinar Esq)",    DIK_Q,      -1),
        new KeyOption("Tecla Z (Inclinar Dir)",    DIK_Z,      -1),
        new KeyOption("Tecla [ (Arma Anterior)",   DIK_LBRKT,  -1),
        new KeyOption("Tecla ] (Próxima Arma)",    DIK_RBRKT,  -1),
        new KeyOption("Tecla ESC (Menu)",          DIK_ESCAPE, -1),
        new KeyOption("Tecla ENTER (Confirmar)",   DIK_RETURN, -1),
        new KeyOption("Tecla TAB (Objetivos)",     DIK_TAB,    -1),
        new KeyOption("Tecla F5 (Salvar Rápido)",  DIK_F5,     -1),
        new KeyOption("Tecla F9 (Carregar Rápido)",DIK_F9,     -1),
        new KeyOption("Tecla 1",                   DIK_1,      -1),
        new KeyOption("Tecla 2",                   DIK_2,      -1),
        new KeyOption("Tecla 3",                   DIK_3,      -1),
        new KeyOption("Tecla 4",                   DIK_4,      -1),
        new KeyOption("Seta Cima",                 DIK_UP,     -1),
        new KeyOption("Seta Baixo",                DIK_DOWN,   -1),
        new KeyOption("Seta Esquerda",             DIK_LEFT,   -1),
        new KeyOption("Seta Direita",              DIK_RIGHT,  -1),
    };

    public static int findKeyOptionIndex(int dikCode, int mouseBtn) {
        for (int i = 0; i < KEY_OPTIONS.length; ++i) {
            if (KEY_OPTIONS[i].dikCode == dikCode && KEY_OPTIONS[i].mouseBtn == mouseBtn) {
                return i;
            }
        }
        return 0;
    }

    public static final class ControlItem {
        public String id;
        public String label;
        public boolean isStick;
        public boolean isFolder;     /* true = Biblioteca de Botões (gaveta expansível) */
        public boolean isZoomSlider; /* true = Slider de Zoom Sniper/Binóculos (retângulo + bola) */
        public String folderId;      /* "" = solto na tela; "<id>" = guardado dentro dessa biblioteca */
        public int dikCode;      /* primary DIK_* */
        public int dikCode2;     /* secondary DIK_* (dual-key combo!) */
        public int mouseBtn;     /* primary mouse button (0=LMB, 1=RMB, 2=MMB), else -1 */
        public int mouseBtn2;    /* secondary mouse button (dual-key combo!), else -1 */
        public float xPct;       /* 0.0 .. 1.0 (center X fraction of screen width) */
        public float yPct;       /* 0.0 .. 1.0 (center Y fraction of screen height) */
        public int widthDp;      /* Largura in dp (34 .. 260) */
        public int heightDp;     /* Comprimento/Altura in dp (30 .. 260) */
        public float alpha;      /* 0.20 .. 1.00 */
        public int shape;        /* 0 = Retângulo Arredondado, 1 = Círculo, 2 = Quadrado */

        public ControlItem(String id, String label, boolean isStick, int dikCode, int dikCode2, int mouseBtn,
                           float xPct, float yPct, int widthDp, int heightDp, float alpha) {
            this(id, label, isStick, false, false, "", dikCode, dikCode2, mouseBtn, -1, xPct, yPct, widthDp, heightDp, alpha, SHAPE_ROUNDED);
        }

        public ControlItem(String id, String label, boolean isStick, boolean isFolder, String folderId,
                           int dikCode, int dikCode2, int mouseBtn, int mouseBtn2,
                           float xPct, float yPct, int widthDp, int heightDp, float alpha) {
            this(id, label, isStick, isFolder, false, folderId, dikCode, dikCode2, mouseBtn, mouseBtn2, xPct, yPct, widthDp, heightDp, alpha, SHAPE_ROUNDED);
        }

        public ControlItem(String id, String label, boolean isStick, boolean isFolder, String folderId,
                           int dikCode, int dikCode2, int mouseBtn, int mouseBtn2,
                           float xPct, float yPct, int widthDp, int heightDp, float alpha, int shape) {
            this(id, label, isStick, isFolder, false, folderId, dikCode, dikCode2, mouseBtn, mouseBtn2, xPct, yPct, widthDp, heightDp, alpha, shape);
        }

        public ControlItem(String id, String label, boolean isStick, boolean isFolder, boolean isZoomSlider, String folderId,
                           int dikCode, int dikCode2, int mouseBtn, int mouseBtn2,
                           float xPct, float yPct, int widthDp, int heightDp, float alpha, int shape) {
            this.id = id;
            this.label = label;
            this.isStick = isStick;
            this.isFolder = isFolder;
            this.isZoomSlider = isZoomSlider;
            this.folderId = (folderId != null) ? folderId : "";
            this.dikCode = dikCode;
            this.dikCode2 = dikCode2;
            this.mouseBtn = mouseBtn;
            this.mouseBtn2 = mouseBtn2;
            this.xPct = xPct;
            this.yPct = yPct;
            this.widthDp = widthDp;
            this.heightDp = heightDp;
            this.alpha = alpha;
            this.shape = clampInt(shape, SHAPE_ROUNDED, SHAPE_SQUARE);
        }

        public boolean isInsideFolder() {
            return !isFolder && !isStick && !isZoomSlider && folderId != null && !folderId.isEmpty();
        }
    }

    public static final class ButtonPreset {
        public final String label;
        public final String desc;
        public final boolean isStick;
        public final boolean isFolder;
        public final boolean isZoomSlider;
        public final int dikCode;
        public final int dikCode2;
        public final int mouseBtn;
        public final int defaultW;
        public final int defaultH;

        public ButtonPreset(String label, String desc, boolean isStick, boolean isFolder,
                            int dikCode, int dikCode2, int mouseBtn, int w, int h) {
            this(label, desc, isStick, isFolder, false, dikCode, dikCode2, mouseBtn, w, h);
        }

        public ButtonPreset(String label, String desc, boolean isStick, boolean isFolder, boolean isZoomSlider,
                            int dikCode, int dikCode2, int mouseBtn, int w, int h) {
            this.label = label;
            this.desc = desc;
            this.isStick = isStick;
            this.isFolder = isFolder;
            this.isZoomSlider = isZoomSlider;
            this.dikCode = dikCode;
            this.dikCode2 = dikCode2;
            this.mouseBtn = mouseBtn;
            this.defaultW = w;
            this.defaultH = h;
        }
    }

    public static final ButtonPreset[] CATALOG = new ButtonPreset[] {
        new ButtonPreset("EXTRAS", "Biblioteca de Botões (Guarda botões secundários)", false, true,  false, 0, 0, -1, 66, 40),
        new ButtonPreset("ZOOM",   "Slider de Zoom Sniper / Binóculos (Retângulo + Bola)", false, false, true, 0, 0, -1, 46, 172),
        new ButtonPreset("▲",      "Seta Cima / Frente (W + Seta Cima)",       false, false, DIK_W, DIK_UP,    -1, 56, 52),
        new ButtonPreset("▼",      "Seta Baixo / Trás (S + Seta Baixo)",       false, false, DIK_S, DIK_DOWN,  -1, 56, 52),
        new ButtonPreset("◀",      "Seta Esquerda (A + Seta Esquerda)",        false, false, DIK_A, DIK_LEFT,  -1, 56, 52),
        new ButtonPreset("▶",      "Seta Direita (D + Seta Direita)",          false, false, DIK_D, DIK_RIGHT, -1, 56, 52),
        new ButtonPreset("WASD",   "Analógico Virtual (WASD + Setas)",         true,  false, 0,     0,         -1, 132, 132),
        new ButtonPreset("ATIRAR", "Botão Esquerdo do Mouse (Atirar / Atacar)", false, false, 0,    0,          0, 78, 54),
        new ButtonPreset("MIRAR",  "Botão Direito do Mouse (Mirar / Zoom)",    false, false, 0,     0,          1, 68, 48),
        new ButtonPreset("USAR",   "Tecla E (Interagir / Abrir Portas)",       false, false, DIK_E, 0,         -1, 64, 44),
        new ButtonPreset("AGACH",  "Tecla Ctrl (Agachar / Furtivo)",           false, false, DIK_LCTRL, 0,     -1, 64, 44),
        new ButtonPreset("RECAR",  "Tecla R (Recarregar Arma)",                false, false, DIK_R, 0,         -1, 62, 42),
        new ButtonPreset("CORRER", "Tecla Shift (Correr / Andar)",             false, false, DIK_LSHIFT, 0,    -1, 66, 44),
        new ButtonPreset("ESPAÇO", "Tecla Espaço (Ação / Contexto)",           false, false, DIK_SPACE, 0,     -1, 70, 44),
        new ButtonPreset("MAPA",   "Tecla M (Abrir Mapa)",                     false, false, DIK_M, 0,         -1, 56, 38),
        new ButtonPreset("INVENT", "Tecla I (Inventário / Armas)",             false, false, DIK_I, 0,         -1, 62, 40),
        new ButtonPreset("LARGAR", "Tecla G (Largar Item / Arma)",             false, false, DIK_G, 0,         -1, 62, 40),
        new ButtonPreset("BINOC",  "Tecla B (Binóculos)",                      false, false, DIK_B, 0,         -1, 60, 40),
        new ButtonPreset("NOITE",  "Tecla N (Visão Noturna)",                  false, false, DIK_N, 0,         -1, 60, 40),
        new ButtonPreset("CÂMERA", "Tecla F1 (1ª / 3ª Pessoa)",                false, false, DIK_F1, 0,        -1, 64, 40),
        new ButtonPreset("ESQ Q",  "Tecla Q (Inclinar Esquerda)",              false, false, DIK_Q, 0,         -1, 54, 40),
        new ButtonPreset("DIR Z",  "Tecla Z (Inclinar Direita)",               false, false, DIK_Z, 0,         -1, 54, 40),
        new ButtonPreset("ARMA -", "Tecla [ (Arma Anterior)",                  false, false, DIK_LBRKT, 0,     -1, 58, 38),
        new ButtonPreset("ARMA +", "Tecla ] (Próxima Arma)",                   false, false, DIK_RBRKT, 0,     -1, 58, 38),
        new ButtonPreset("ESC",    "Tecla ESC (Menu / Pausa)",                 false, false, DIK_ESCAPE, 0,    -1, 54, 38),
        new ButtonPreset("OK",     "Tecla ENTER (Confirmar Menu)",             false, false, DIK_RETURN, 0,    -1, 54, 38),
        new ButtonPreset("SALVAR", "Tecla F5 (Salvar Rápido)",                 false, false, DIK_F5, 0,        -1, 62, 38),
        new ButtonPreset("CARREG", "Tecla F9 (Carregar Rápido)",               false, false, DIK_F9, 0,        -1, 64, 38),
    };

    /* dirMode: 0 = Analógico, 1 = Setinhas (D-Pad), 2 = Ambos */
    public static List<ControlItem> createDefaultLayout(int dirMode) {
        List<ControlItem> list = new ArrayList<>();
        if (dirMode == 0 || dirMode == 2) {
            list.add(new ControlItem("stick", "WASD", true, 0, 0, -1, 0.13f, 0.74f, 132, 132, 0.76f));
        }
        if (dirMode == 1 || dirMode == 2) {
            float cx = (dirMode == 2) ? 0.31f : 0.14f;
            float cy = 0.74f;
            list.add(new ControlItem("dpad_up",    "▲", false, DIK_W, DIK_UP,    -1, cx,        cy - 0.14f, 56, 50, 0.78f));
            list.add(new ControlItem("dpad_down",  "▼", false, DIK_S, DIK_DOWN,  -1, cx,        cy + 0.14f, 56, 50, 0.78f));
            list.add(new ControlItem("dpad_left",  "◀", false, DIK_A, DIK_LEFT,  -1, cx - 0.08f, cy,        56, 50, 0.78f));
            list.add(new ControlItem("dpad_right", "▶", false, DIK_D, DIK_RIGHT, -1, cx + 0.08f, cy,        56, 50, 0.78f));
        }
        list.add(new ControlItem("fire",   "ATIRAR", false, 0,          0,  0, 0.90f, 0.62f, 78, 54, 0.78f));
        list.add(new ControlItem("aim",    "MIRAR",  false, 0,          0,  1, 0.78f, 0.62f, 68, 48, 0.75f));
        list.add(new ControlItem("use",    "USAR",   false, DIK_E,      0, -1, 0.90f, 0.84f, 66, 44, 0.75f));
        list.add(new ControlItem("crouch", "AGACH",  false, DIK_LCTRL,  0, -1, 0.78f, 0.84f, 64, 44, 0.75f));
        list.add(new ControlItem("reload", "RECAR",  false, DIK_R,      0, -1, 0.66f, 0.84f, 62, 42, 0.72f));
        list.add(new ControlItem("cam",    "CÂMERA", false, DIK_F1,     0, -1, 0.90f, 0.42f, 62, 38, 0.70f));
        list.add(new ControlItem("esc",    "ESC",    false, DIK_ESCAPE, 0, -1, 0.16f, 0.09f, 54, 34, 0.72f));
        list.add(new ControlItem("map",    "MAPA",   false, DIK_M,      0, -1, 0.24f, 0.09f, 54, 34, 0.72f));
        list.add(new ControlItem("ok",     "OK",     false, DIK_RETURN, 0, -1, 0.94f, 0.10f, 56, 36, 0.72f));
        /* Default secondary Button Library ("Biblioteca de Botões") keeping screen clean! */
        list.add(new ControlItem("lib_extras", "EXTRAS", false, true, "", 0, 0, -1, -1, 0.34f, 0.09f, 64, 34, 0.78f));
        list.add(new ControlItem("binoc",  "BINOC",  false, false, "lib_extras", DIK_B,      0, -1, -1, 0.50f, 0.50f, 58, 38, 0.82f));
        list.add(new ControlItem("invent", "INVENT", false, false, "lib_extras", DIK_I,      0, -1, -1, 0.50f, 0.50f, 62, 38, 0.82f));
        list.add(new ControlItem("night",  "NOITE",  false, false, "lib_extras", DIK_N,      0, -1, -1, 0.50f, 0.50f, 58, 38, 0.82f));
        list.add(new ControlItem("drop",   "LARGAR", false, false, "lib_extras", DIK_G,      0, -1, -1, 0.50f, 0.50f, 62, 38, 0.82f));
        /* Conditional Sniper / Binoculars Zoom Slider (Rectangle + Ball: bottom=0% no zoom, slide up=zoom!) */
        list.add(new ControlItem("zoom_slider", "ZOOM", false, false, true, "", 0, 0, -1, -1, 0.94f, 0.50f, 46, 172, 0.85f, SHAPE_ROUNDED));
        return list;
    }

    public static List<ControlItem> importLayoutFromJson(String raw) {
        if (raw == null || raw.trim().isEmpty()) return null;
        try {
            JSONArray arr = new JSONArray(raw);
            List<ControlItem> out = new ArrayList<>();
            for (int i = 0; i < arr.length(); ++i) {
                JSONObject o = arr.getJSONObject(i);
                out.add(new ControlItem(
                        o.optString("id", "btn_" + i),
                        o.optString("label", "BTN"),
                        o.optBoolean("isStick", false),
                        o.optBoolean("isFolder", false),
                        o.optBoolean("isZoomSlider", false),
                        o.optString("folderId", ""),
                        o.optInt("dikCode", 0),
                        o.optInt("dikCode2", 0),
                        o.optInt("mouseBtn", -1),
                        o.optInt("mouseBtn2", -1),
                        (float) o.optDouble("xPct", 0.5),
                        (float) o.optDouble("yPct", 0.5),
                        clampInt(o.optInt("widthDp", 64), 34, 260),
                        clampInt(o.optInt("heightDp", 44), 30, 260),
                        clampFloat((float) o.optDouble("alpha", 0.75), 0.20f, 1.0f),
                        clampInt(o.optInt("shape", SHAPE_ROUNDED), SHAPE_ROUNDED, SHAPE_SQUARE)
                ));
            }
            return out.isEmpty() ? null : out;
        } catch (Exception e) {
            return null;
        }
    }

    public static String exportLayoutToJson(List<ControlItem> items) {
        try {
            JSONArray arr = new JSONArray();
            for (ControlItem it : items) {
                JSONObject o = new JSONObject();
                o.put("id", it.id);
                o.put("label", it.label);
                o.put("isStick", it.isStick);
                o.put("isFolder", it.isFolder);
                o.put("isZoomSlider", it.isZoomSlider);
                o.put("folderId", it.folderId != null ? it.folderId : "");
                o.put("dikCode", it.dikCode);
                o.put("dikCode2", it.dikCode2);
                o.put("mouseBtn", it.mouseBtn);
                o.put("mouseBtn2", it.mouseBtn2);
                o.put("xPct", clampFloat(it.xPct, 0.02f, 0.98f));
                o.put("yPct", clampFloat(it.yPct, 0.04f, 0.96f));
                o.put("widthDp", clampInt(it.widthDp, 34, 260));
                o.put("heightDp", clampInt(it.heightDp, 30, 260));
                o.put("alpha", clampFloat(it.alpha, 0.20f, 1.0f));
                o.put("shape", clampInt(it.shape, SHAPE_ROUNDED, SHAPE_SQUARE));
                arr.put(o);
            }
            return arr.toString(2);
        } catch (Exception e) {
            return "[]";
        }
    }

    public static List<ControlItem> loadLayout(Context ctx, int fallbackDirMode) {
        SharedPreferences sp = ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
        String raw = sp.getString(KEY_LAYOUT, null);
        List<ControlItem> parsed = importLayoutFromJson(raw);
        if (parsed != null && !parsed.isEmpty()) {
            boolean migrated = false;
            boolean hasZoom = false;
            for (ControlItem it : parsed) {
                if ("crouch".equals(it.id) && it.dikCode == DIK_C) {
                    it.dikCode = DIK_LCTRL;
                    migrated = true;
                }
                if (it.isZoomSlider) hasZoom = true;
            }
            if (!hasZoom) {
                parsed.add(new ControlItem("zoom_slider", "ZOOM", false, false, true, "",
                        0, 0, -1, -1, 0.94f, 0.50f, 46, 172, 0.85f, SHAPE_ROUNDED));
                migrated = true;
            }
            if (migrated) saveLayout(ctx, parsed);
            return parsed;
        }
        return createDefaultLayout(fallbackDirMode);
    }

    public static void saveLayout(Context ctx, List<ControlItem> items) {
        String json = exportLayoutToJson(items);
        ctx.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
                .edit()
                .putString(KEY_LAYOUT, json)
                .apply();
    }

    public static int clampInt(int v, int lo, int hi) {
        return Math.max(lo, Math.min(hi, v));
    }

    public static float clampFloat(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }
}
