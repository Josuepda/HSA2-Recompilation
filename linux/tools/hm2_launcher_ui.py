#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""
hm2_launcher — Native Linux GTK3 Launcher, SHA-256 Validator, Mod Manager & Configurator
for Hitman 2: Silent Assassin (Open x64 Recompilation — Linux Port).
"""

import hashlib
import os
import subprocess
import sys

import gi
gi.require_version("Gdk", "3.0")
gi.require_version("Gtk", "3.0")
from gi.repository import Gdk, Gtk

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
USERDATA_DIR = os.path.join(ROOT_DIR, "user_data")
CONFIG_PATH = os.path.join(USERDATA_DIR, "hm2_config.ini")
DEFAULT_GAME_DIR = os.path.join(ROOT_DIR, "game_files")
MODS_DIR = os.path.join(ROOT_DIR, "mods")
LOCALES_DIR = os.path.join(ROOT_DIR, "locales")
RECOMP_BIN = os.path.join(ROOT_DIR, "hm2_recomp")

# Known Hitman 2 SHA-256 hashes (from src/common/hm2_config.c)
KNOWN_EU102_SHA256 = "83b336cb15c9659727c4effd50000991a91df754b6e43dad787fd97eeced6197"

RES_PRESETS = [
    ("1920x1080", 1920, 1080),
    ("1280x720", 1280, 720),
    ("1600x900", 1600, 900),
    ("2560x1440", 2560, 1440),
    ("3840x2160", 3840, 2160),
    ("1024x768 (4:3)", 1024, 768),
    ("800x600 (4:3)", 800, 600),
]

HUD_SCALES = [
    ("75%", 0.75),
    ("100% (Padrão)", 1.00),
    ("125%", 1.25),
    ("150%", 1.50),
    ("175%", 1.75),
    ("200%", 2.00),
]

FPS_OPTIONS = [
    ("30 FPS", 30),
    ("60 FPS (Recomendado)", 60),
    ("75 FPS", 75),
    ("90 FPS", 90),
    ("120 FPS", 120),
    ("144 FPS", 144),
    ("Ilimitado (0)", 0),
]

GAME_LANGS = [
    ("en", "English (Original - EN)"),
    ("pt", "Português (PT)"),
    ("es", "Español (ES)"),
    ("fr", "Français (FR)"),
    ("de", "Deutsch (DE)"),
    ("it", "Italiano (IT)"),
]

LAUNCHER_LANGS = [
    ("pt", "Português"),
    ("en", "English"),
    ("es", "Español"),
    ("fr", "Français"),
    ("it", "Italiano"),
    ("de", "Deutsch"),
]

UI_STRINGS = {
    "pt": {
        "title": "Hitman 2: Silent Assassin — Launcher Linux x64",
        "banner_title": "HITMAN 2: SILENT ASSASSIN — LINUX x64 RECOMPILATION",
        "banner_sub": "Launcher Open-Source (GPLv3)  •  OpenGL Nativo + SDL2 Audio  •  Sem arquivos proprietários",
        "sec1": "1. Integridade dos Arquivos Originais (game_files/)",
        "btn_verify": "Verificar Arquivos (SHA-256)",
        "btn_open_game": "Abrir game_files/",
        "sec2": "2. Vídeo, Resolução, Áudio & Limite de FPS",
        "lbl_api": "API Gráfica (Linux):",
        "api_gl": "OpenGL 3.3+ / Compatibility (Nativo Linux)",
        "lbl_preset": "Preset de Tela:",
        "lbl_res": "Resolução (LxA):",
        "lbl_winmode": "Modo de Exibição:",
        "winmodes": ["Tela Cheia sem Bordas (Borderless)", "Janela Redimensionável (Windowed)", "Tela Cheia Exclusiva (Fullscreen)"],
        "lbl_aspect": "Proporção / FOV:",
        "aspects": ["Automático (Hor+ Widescreen)", "16:9 Widescreen", "21:9 Ultrawide", "4:3 Clássico (Pillarbox)", "Esticar (Stretch)"],
        "lbl_hud": "Escala do HUD:",
        "lbl_fps": "Limite de FPS:",
        "chk_vsync": "VSync Ativo (evita tearing)",
        "lbl_vol": "Volume Master:",
        "sec3": "3. Idiomas & Gerenciador de Mods (mods/)",
        "lbl_ui_lang": "Idioma do Launcher:",
        "lbl_game_lang": "Idioma do Jogo:",
        "btn_locales": "Abrir locales/",
        "btn_mod_toggle": "Ativar / Desativar",
        "btn_mod_up": "▲ Subir",
        "btn_mod_down": "▼ Descer",
        "btn_mod_refresh": "Atualizar",
        "btn_mods_dir": "Abrir mods/",
        "btn_gamepad": "🎮 Configurar Controle",
        "btn_save": "Salvar Configurações",
        "btn_play": "▶  JOGAR HITMAN 2: SILENT ASSASSIN (Linux x64)",
        "saved_msg": "Configurações salvas em user_data/hm2_config.ini!",
        "err_no_bin": "Executável 'hm2_recomp' não encontrado. Execute ./build_linux.sh primeiro.",
        "mod_on": "ATIVO",
        "mod_off": "OFF",
    },
    "en": {
        "title": "Hitman 2: Silent Assassin — Linux x64 Launcher",
        "banner_title": "HITMAN 2: SILENT ASSASSIN — LINUX x64 RECOMPILATION",
        "banner_sub": "Open-Source Launcher (GPLv3)  •  Native OpenGL + SDL2 Audio  •  No Proprietary Assets",
        "sec1": "1. Original Game Files Integrity Check (game_files/)",
        "btn_verify": "Verify Files (SHA-256)",
        "btn_open_game": "Open game_files/",
        "sec2": "2. Video, Resolution, Master Audio & FPS Limit",
        "lbl_api": "Graphics API (Linux):",
        "api_gl": "OpenGL 3.3+ / Compatibility (Native Linux)",
        "lbl_preset": "Screen Preset:",
        "lbl_res": "Resolution (WxH):",
        "lbl_winmode": "Display Mode:",
        "winmodes": ["Borderless Fullscreen", "Resizable Window (Windowed)", "Exclusive Fullscreen"],
        "lbl_aspect": "Aspect Ratio / FOV:",
        "aspects": ["Auto (Hor+ Widescreen)", "16:9 Widescreen", "21:9 Ultrawide", "4:3 Classic (Pillarbox)", "Stretch"],
        "lbl_hud": "HUD Scale:",
        "lbl_fps": "FPS Limit:",
        "chk_vsync": "VSync On",
        "lbl_vol": "Master Volume:",
        "sec3": "3. Languages & Mod Manager (mods/)",
        "lbl_ui_lang": "Launcher Language:",
        "lbl_game_lang": "Game Language:",
        "btn_locales": "Open locales/",
        "btn_mod_toggle": "Toggle On / Off",
        "btn_mod_up": "▲ Up",
        "btn_mod_down": "▼ Down",
        "btn_mod_refresh": "Refresh",
        "btn_mods_dir": "Open mods/",
        "btn_gamepad": "🎮 Controller Settings",
        "btn_save": "Save Settings",
        "btn_play": "▶  PLAY HITMAN 2: SILENT ASSASSIN (Linux x64)",
        "saved_msg": "Settings saved to user_data/hm2_config.ini!",
        "err_no_bin": "Executable 'hm2_recomp' not found. Run ./build_linux.sh first.",
        "mod_on": "ON",
        "mod_off": "OFF",
    },
}


def get_ui(lang_code):
    return UI_STRINGS.get(lang_code, UI_STRINGS["en"])


def find_file_ci(directory, filename):
    if not os.path.isdir(directory):
        return None
    target = filename.lower()
    for entry in os.listdir(directory):
        if entry.lower() == target:
            return os.path.join(directory, entry)
    return None


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def validate_game_files(game_dir):
    if not os.path.isdir(game_dir) or not os.listdir(game_dir):
        return False, f"AVISO: A pasta '{game_dir}' está vazia! Copie hitman2.exe, RenderOpenGL.dll e Scenes/ para dentro dela."
    exe = find_file_ci(game_dir, "hitman2.exe")
    rgl = find_file_ci(game_dir, "RenderOpenGL.dll")
    scenes_dir = find_file_ci(game_dir, "Scenes")
    scene_count = 0
    if scenes_dir and os.path.isdir(scenes_dir):
        for root, _, files in os.walk(scenes_dir):
            for fn in files:
                if fn.lower().endswith(".zip"):
                    scene_count += 1
    if not exe or not rgl:
        missing = []
        if not exe:
            missing.append("hitman2.exe")
        if not rgl:
            missing.append("RenderOpenGL.dll")
        return False, f"Arquivos ausentes em game_files/: {', '.join(missing)}"
    digest = sha256_file(exe).lower()
    is_gog = any(fn.lower().startswith("goggame-") or fn.lower() == "gog.ico" for fn in os.listdir(game_dir))
    is_steam = any(fn.lower() in ("steam_appid.txt", "installscript.vdf") for fn in os.listdir(game_dir))
    if digest == KNOWN_EU102_SHA256:
        if is_gog:
            edition = "GOG DRM-Free v1.02 (Build 277 — SHA-256 Verificado)"
        elif is_steam:
            edition = "Steam v1.02 (Build 277 — SHA-256 Verificado)"
        else:
            edition = "Retail EU v1.02 (Build 277 — SHA-256 Verificado)"
    else:
        edition = "Edição compatível detectada (Multi-Versão)"
    return True, f"OK — {edition} | SHA-256: {digest[:16]}... | Cenas: {scene_count} arquivos .ZIP"


GAMEPAD_PROFILES = [
    ("auto", "Automático (Xbox / PlayStation / Genérico)"),
    ("xbox", "Xbox (360 / One / Series X|S)"),
    ("playstation", "PlayStation (DualShock 3 / 4 / DualSense)"),
    ("generic", "Genérico HID / USB / Bluetooth"),
]

GAMEPAD_SLOT_LABELS = [
    "Botão A (Xbox) / ✕ Cruz (PS)",
    "Botão B (Xbox) / ○ Bola (PS)",
    "Botão X (Xbox) / □ Quadrado (PS)",
    "Botão Y (Xbox) / △ Triângulo (PS)",
    "Botão LB / L1 (Zoom-)",
    "Botão RB / R1 (Zoom+)",
    "Gatilho LT / L2",
    "Gatilho RT / R2",
    "Clique Analógico Esq. (L3)",
    "Clique Analógico Dir. (R3)",
    "Start / Options",
    "Select / Back / Share",
    "D-Pad Cima (▲)",
    "D-Pad Baixo (▼)",
    "D-Pad Esquerda (◀)",
    "D-Pad Direita (▶)",
]

GAMEPAD_ACTION_OPTIONS = [
    ("Usar / Interagir (E)", "dik:0x12"),
    ("Atirar / Atacar (Mouse Esq)", "mouse:0"),
    ("Mirar / Zoom (Mouse Dir)", "mouse:1"),
    ("Agachar / Furtivo (LCtrl)", "dik:0x1D"),
    ("Recarregar Arma (R)", "dik:0x13"),
    ("Inventário (I)", "dik:0x17"),
    ("Correr / Sprint (LShift)", "dik:0x2A"),
    ("Câmera 1ª/3ª Pessoa (F1)", "dik:0x3B"),
    ("Arma Anterior / Zoom- ([)", "dik:0x1A"),
    ("Próxima Arma / Zoom+ (])", "dik:0x1B"),
    ("Menu / Pausa (ESC)", "dik:0x01"),
    ("Mapa (M)", "dik:0x32"),
    ("Binóculos (B)", "dik:0x30"),
    ("Largar Item (G)", "dik:0x22"),
    ("Inclinar Esquerda (Q)", "dik:0x10"),
    ("Inclinar Direita (Z)", "dik:0x2C"),
    ("Confirmar (Enter)", "dik:0x1C"),
    ("Ação / Espaço (Space)", "dik:0x39"),
    ("Botão Meio Mouse (MMB)", "mouse:2"),
    ("Desativado (Nenhum)", "none"),
]

GAMEPAD_DEFAULT_BINDS = [
    "dik:0x12", "dik:0x1D", "dik:0x13", "dik:0x17",
    "dik:0x1A", "dik:0x1B", "mouse:1", "mouse:0",
    "dik:0x2A", "dik:0x3B", "dik:0x01", "dik:0x32",
    "dik:0x30", "dik:0x22", "dik:0x10", "dik:0x2C",
]


def detect_linux_gamepads():
    """Detect connected Xbox / PlayStation / Generic controllers via Linux Kernel sysfs (/sys/class/input/js*)."""
    found = []
    sys_input = "/sys/class/input"
    if not os.path.isdir(sys_input):
        return found
    for entry in sorted(os.listdir(sys_input)):
        if not entry.startswith("js"):
            continue
        dev_dir = os.path.join(sys_input, entry, "device")
        name_path = os.path.join(dev_dir, "name")
        vid_path = os.path.join(dev_dir, "id", "vendor")
        name = entry
        vid = ""
        try:
            if os.path.isfile(name_path):
                with open(name_path, "r", encoding="utf-8", errors="replace") as f:
                    name = f.read().strip()
            if os.path.isfile(vid_path):
                with open(vid_path, "r", encoding="utf-8", errors="replace") as f:
                    vid = f.read().strip().lower()
        except OSError:
            pass
        low = name.lower()
        if vid == "045e" or "xbox" in low or "x-box" in low:
            prof = "Xbox"
        elif vid == "054c" or "sony" in low or "playstation" in low or "dualshock" in low or "dualsense" in low:
            prof = "PlayStation"
        else:
            prof = "Genérico HID"
        found.append((name, prof))
    return found


def load_config():
    cfg = {
        "width": 1920,
        "height": 1080,
        "window_mode": 1,  # Windowed default on Linux desktop (easy to alt-tab), user can change
        "aspect_mode": 0,
        "hud_scale": 1.00,
        "fov_degrees": 65.0,
        "render_api": "opengl",
        "vsync": 1,
        "fps_limit": 60,
        "language": "pt",
        "launcher_language": "pt",
        "master_volume": 85,
        "game_dir": "",
        "mods": [],  # list of (id, enabled)
        "gamepad_enabled": 1,
        "gamepad_profile": "auto",
        "gamepad_sensitivity": 15.5,
        "gamepad_deadzone": 0.18,
        "gamepad_invert_y": 0,
        "gamepad_binds": list(GAMEPAD_DEFAULT_BINDS),
    }
    if not os.path.isfile(CONFIG_PATH):
        return cfg
    with open(CONFIG_PATH, "r", encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith("#") or line.startswith(";") or line.startswith("["):
                continue
            if "=" not in line:
                continue
            k, v = [x.strip() for x in line.split("=", 1)]
            if k in ("width", "height", "window_mode", "aspect_mode", "vsync", "fps_limit", "master_volume"):
                try:
                    cfg[k] = int(v)
                except ValueError:
                    pass
            elif k in ("hud_scale", "fov_degrees"):
                try:
                    cfg[k] = float(v)
                except ValueError:
                    pass
            elif k in ("render_api", "language", "launcher_language"):
                cfg[k] = v.lower()
            elif k == "game_dir":
                # Ignore stale Windows paths copied from another PC
                if not (len(v) >= 2 and v[1] == ":"):
                    cfg["game_dir"] = v
            elif k == "mod" and ":" in v:
                mid, en = v.rsplit(":", 1)
                cfg["mods"].append((mid.strip(), en.strip() == "1"))
            elif k in ("gamepad_enabled", "gamepad_invert_y"):
                try:
                    cfg[k] = 1 if int(v) != 0 else 0
                except ValueError:
                    pass
            elif k == "gamepad_profile":
                cfg["gamepad_profile"] = v.lower()
            elif k in ("gamepad_sensitivity", "gamepad_deadzone"):
                try:
                    cfg[k] = float(v)
                except ValueError:
                    pass
            elif k.startswith("gamepad_bind_"):
                try:
                    slot = int(k[len("gamepad_bind_"):])
                    if 0 <= slot < len(cfg["gamepad_binds"]):
                        cfg["gamepad_binds"][slot] = v
                except ValueError:
                    pass
    return cfg


def scan_mods(saved_mods):
    saved_map = {mid: en for mid, en in saved_mods}
    order = [mid for mid, _ in saved_mods]
    found = {}
    if os.path.isdir(MODS_DIR):
        for entry in sorted(os.listdir(MODS_DIR)):
            full = os.path.join(MODS_DIR, entry)
            if not os.path.isdir(full):
                continue
            name = entry
            author = ""
            ver = ""
            ini_path = os.path.join(full, "mod.ini")
            if os.path.isfile(ini_path):
                with open(ini_path, "r", encoding="utf-8", errors="replace") as f:
                    for raw in f:
                        line = raw.strip()
                        if "=" in line and not line.startswith("#"):
                            k, v = [x.strip() for x in line.split("=", 1)]
                            kl = k.lower()
                            if kl == "name" and v:
                                name = v
                            elif kl == "author":
                                author = v
                            elif kl == "version":
                                ver = v
            found[entry] = {
                "id": entry,
                "name": name,
                "author": author,
                "version": ver,
                "enabled": saved_map.get(entry, False),
            }
    result = []
    for mid in order:
        if mid in found:
            result.append(found.pop(mid))
    for mid in sorted(found.keys()):
        result.append(found[mid])
    return result


def save_config(cfg, mods):
    os.makedirs(USERDATA_DIR, exist_ok=True)
    lines = [
        "# Hitman 2: Silent Assassin Recomp — Configuracao Linux x64",
        "[display]",
        f"width = {cfg['width']}",
        f"height = {cfg['height']}",
        f"window_mode = {cfg['window_mode']}",
        f"aspect_mode = {cfg['aspect_mode']}",
        f"hud_scale = {cfg['hud_scale']:.2f}",
        f"fov_degrees = {cfg['fov_degrees']:.1f}",
        "render_api = opengl",
        f"vsync = {1 if cfg['vsync'] else 0}",
        f"fps_limit = {cfg['fps_limit']}",
        "",
        "[localization_and_audio]",
        f"language = {cfg['language']}",
        f"launcher_language = {cfg['launcher_language']}",
        f"master_volume = {cfg['master_volume']}",
        "",
        "[paths]",
    ]
    if cfg.get("game_dir"):
        lines.append(f"game_dir = {cfg['game_dir']}")
    else:
        lines.append("# Deixe comentado para usar automaticamente ./game_files")
    lines.append("")
    lines.append("[mods]")
    for m in mods:
        lines.append(f"mod = {m['id']}:{1 if m['enabled'] else 0}")
    lines.append("")
    lines.append("[gamepad]")
    lines.append(f"gamepad_enabled = {1 if cfg.get('gamepad_enabled', 1) else 0}")
    lines.append(f"gamepad_profile = {cfg.get('gamepad_profile', 'auto')}")
    lines.append(f"gamepad_sensitivity = {cfg.get('gamepad_sensitivity', 15.5):.2f}")
    lines.append(f"gamepad_deadzone = {cfg.get('gamepad_deadzone', 0.18):.2f}")
    lines.append(f"gamepad_invert_y = {1 if cfg.get('gamepad_invert_y', 0) else 0}")
    binds = cfg.get("gamepad_binds", GAMEPAD_DEFAULT_BINDS)
    for idx, bval in enumerate(binds[:16]):
        lines.append(f"gamepad_bind_{idx} = {bval}")
    lines.append("")
    with open(CONFIG_PATH, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


CSS = b"""
window {
    background-color: #16181d;
    color: #e6e8ec;
}
.hm2-banner {
    background-image: linear-gradient(135deg, #5a0b12, #1b0c10);
    border-bottom: 2px solid #b51824;
    padding: 14px 18px;
}
.hm2-banner-title {
    color: #ffffff;
    font-size: 17px;
    font-weight: 800;
    letter-spacing: 1px;
}
.hm2-banner-sub {
    color: #d8c3c6;
    font-size: 11px;
}
frame > border {
    border-color: #2e333f;
    border-radius: 6px;
}
frame > label {
    color: #e0525e;
    font-weight: 700;
    padding: 0 6px;
}
.hm2-status-ok {
    color: #6ee79c;
    font-weight: 600;
}
.hm2-status-warn {
    color: #ff8e8e;
    font-weight: 600;
}
button.hm2-play {
    background-image: linear-gradient(180deg, #b81d29, #88111b);
    color: #ffffff;
    font-weight: 800;
    font-size: 14px;
    padding: 10px 20px;
    border-radius: 6px;
    border: 1px solid #df3b47;
}
button.hm2-play:hover {
    background-image: linear-gradient(180deg, #d12331, #9c1520);
}
"""


class Hm2LauncherWindow(Gtk.Window):
    def __init__(self):
        super().__init__()
        self.cfg = load_config()
        self.mods = scan_mods(self.cfg["mods"])
        self.ui = get_ui(self.cfg["launcher_language"])

        self.set_default_size(780, 680)
        self.set_position(Gtk.WindowPosition.CENTER)
        self.set_resizable(True)

        provider = Gtk.CssProvider()
        provider.load_from_data(CSS)
        Gtk.StyleContext.add_provider_for_screen(
            Gdk.Screen.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )

        root_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        self.add(root_box)

        # Banner
        banner = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
        banner.get_style_context().add_class("hm2-banner")
        self.lbl_banner_title = Gtk.Label(xalign=0)
        self.lbl_banner_title.get_style_context().add_class("hm2-banner-title")
        self.lbl_banner_sub = Gtk.Label(xalign=0)
        self.lbl_banner_sub.get_style_context().add_class("hm2-banner-sub")
        banner.pack_start(self.lbl_banner_title, False, False, 0)
        banner.pack_start(self.lbl_banner_sub, False, False, 0)
        root_box.pack_start(banner, False, False, 0)

        # Main content
        content = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        content.set_margin_top(12)
        content.set_margin_bottom(12)
        content.set_margin_start(14)
        content.set_margin_end(14)
        root_box.pack_start(content, True, True, 0)

        # Section 1: Integrity
        self.frm_sec1 = Gtk.Frame()
        s1_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        s1_box.set_margin_top(8)
        s1_box.set_margin_bottom(8)
        s1_box.set_margin_start(10)
        s1_box.set_margin_end(10)
        self.frm_sec1.add(s1_box)

        self.lbl_status = Gtk.Label(xalign=0)
        self.lbl_status.set_line_wrap(True)
        s1_box.pack_start(self.lbl_status, False, False, 0)

        s1_btns = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.btn_verify = Gtk.Button()
        self.btn_verify.connect("clicked", lambda *_: self.run_verify())
        self.btn_open_game = Gtk.Button()
        self.btn_open_game.connect("clicked", lambda *_: self.open_folder(self.active_game_dir()))
        s1_btns.pack_start(self.btn_verify, False, False, 0)
        s1_btns.pack_start(self.btn_open_game, False, False, 0)
        s1_box.pack_start(s1_btns, False, False, 0)
        content.pack_start(self.frm_sec1, False, False, 0)

        # Section 2: Video, Resolution, Audio & FPS
        self.frm_sec2 = Gtk.Frame()
        grid = Gtk.Grid(column_spacing=12, row_spacing=8)
        grid.set_margin_top(8)
        grid.set_margin_bottom(8)
        grid.set_margin_start(10)
        grid.set_margin_end(10)
        self.frm_sec2.add(grid)

        # Row 0: Graphics API & FPS Limit
        self.lbl_api = Gtk.Label(xalign=0)
        self.cmb_api = Gtk.ComboBoxText()
        self.lbl_fps = Gtk.Label(xalign=0)
        self.cmb_fps = Gtk.ComboBoxText()
        for label, _ in FPS_OPTIONS:
            self.cmb_fps.append_text(label)
        grid.attach(self.lbl_api, 0, 0, 1, 1)
        grid.attach(self.cmb_api, 1, 0, 1, 1)
        grid.attach(self.lbl_fps, 2, 0, 1, 1)
        grid.attach(self.cmb_fps, 3, 0, 1, 1)

        # Row 1: Preset & Custom WxH
        self.lbl_preset = Gtk.Label(xalign=0)
        self.cmb_preset = Gtk.ComboBoxText()
        for label, _, _ in RES_PRESETS:
            self.cmb_preset.append_text(label)
        self.cmb_preset.connect("changed", self.on_preset_changed)

        self.lbl_res = Gtk.Label(xalign=0)
        res_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=4)
        self.spn_w = Gtk.SpinButton.new_with_range(640, 7680, 1)
        self.spn_h = Gtk.SpinButton.new_with_range(480, 4320, 1)
        res_box.pack_start(self.spn_w, True, True, 0)
        res_box.pack_start(Gtk.Label(label="×"), False, False, 2)
        res_box.pack_start(self.spn_h, True, True, 0)

        grid.attach(self.lbl_preset, 0, 1, 1, 1)
        grid.attach(self.cmb_preset, 1, 1, 1, 1)
        grid.attach(self.lbl_res, 2, 1, 1, 1)
        grid.attach(res_box, 3, 1, 1, 1)

        # Row 2: Window Mode & Aspect Ratio
        self.lbl_winmode = Gtk.Label(xalign=0)
        self.cmb_winmode = Gtk.ComboBoxText()
        self.lbl_aspect = Gtk.Label(xalign=0)
        self.cmb_aspect = Gtk.ComboBoxText()
        grid.attach(self.lbl_winmode, 0, 2, 1, 1)
        grid.attach(self.cmb_winmode, 1, 2, 1, 1)
        grid.attach(self.lbl_aspect, 2, 2, 1, 1)
        grid.attach(self.cmb_aspect, 3, 2, 1, 1)

        # Row 3: HUD Scale & VSync
        self.lbl_hud = Gtk.Label(xalign=0)
        self.cmb_hud = Gtk.ComboBoxText()
        for label, _ in HUD_SCALES:
            self.cmb_hud.append_text(label)
        self.chk_vsync = Gtk.CheckButton()
        grid.attach(self.lbl_hud, 0, 3, 1, 1)
        grid.attach(self.cmb_hud, 1, 3, 1, 1)
        grid.attach(self.chk_vsync, 2, 3, 2, 1)

        # Row 4: Master Volume
        self.lbl_vol = Gtk.Label(xalign=0)
        vol_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.scl_vol = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
        self.scl_vol.set_draw_value(False)
        self.lbl_vol_val = Gtk.Label(label="85%")
        self.lbl_vol_val.set_width_chars(5)
        self.scl_vol.connect("value-changed", lambda s: self.lbl_vol_val.set_text(f"{int(s.get_value())}%"))
        vol_box.pack_start(self.scl_vol, True, True, 0)
        vol_box.pack_start(self.lbl_vol_val, False, False, 0)
        grid.attach(self.lbl_vol, 0, 4, 1, 1)
        grid.attach(vol_box, 1, 4, 3, 1)

        for col in (1, 3):
            grid.get_child_at(col, 0).set_hexpand(True)
        content.pack_start(self.frm_sec2, False, False, 0)

        # Section 3: Languages & Mods
        self.frm_sec3 = Gtk.Frame()
        s3_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        s3_box.set_margin_top(8)
        s3_box.set_margin_bottom(8)
        s3_box.set_margin_start(10)
        s3_box.set_margin_end(10)
        self.frm_sec3.add(s3_box)

        lang_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.lbl_ui_lang = Gtk.Label(xalign=0)
        self.cmb_ui_lang = Gtk.ComboBoxText()
        for _, label in LAUNCHER_LANGS:
            self.cmb_ui_lang.append_text(label)
        self.cmb_ui_lang.connect("changed", self.on_ui_lang_changed)

        self.lbl_game_lang = Gtk.Label(xalign=0)
        self.cmb_game_lang = Gtk.ComboBoxText()
        for _, label in GAME_LANGS:
            self.cmb_game_lang.append_text(label)
        self.btn_locales = Gtk.Button()
        self.btn_locales.connect("clicked", lambda *_: self.open_folder(LOCALES_DIR))

        lang_row.pack_start(self.lbl_ui_lang, False, False, 0)
        lang_row.pack_start(self.cmb_ui_lang, False, False, 0)
        lang_row.pack_start(self.lbl_game_lang, False, False, 8)
        lang_row.pack_start(self.cmb_game_lang, True, True, 0)
        lang_row.pack_start(self.btn_locales, False, False, 0)
        s3_box.pack_start(lang_row, False, False, 0)

        # Mods list + controls
        mods_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        scroll = Gtk.ScrolledWindow()
        scroll.set_min_content_height(120)
        scroll.set_policy(Gtk.PolicyType.AUTOMATIC, Gtk.PolicyType.AUTOMATIC)
        self.mod_store = Gtk.ListStore(bool, str, str, str)
        self.mod_view = Gtk.TreeView(model=self.mod_store)

        ren_tog = Gtk.CellRendererToggle()
        ren_tog.connect("toggled", self.on_mod_cell_toggled)
        col_tog = Gtk.TreeViewColumn("Ativo", ren_tog, active=0)
        self.mod_view.append_column(col_tog)
        self.mod_view.append_column(Gtk.TreeViewColumn("Mod", Gtk.CellRendererText(), text=1))
        self.mod_view.append_column(Gtk.TreeViewColumn("Versão", Gtk.CellRendererText(), text=2))
        self.mod_view.append_column(Gtk.TreeViewColumn("Autor", Gtk.CellRendererText(), text=3))
        scroll.add(self.mod_view)
        mods_row.pack_start(scroll, True, True, 0)

        mod_btns = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=5)
        self.btn_mod_toggle = Gtk.Button()
        self.btn_mod_toggle.connect("clicked", self.on_mod_toggle_btn)
        self.btn_mod_up = Gtk.Button()
        self.btn_mod_up.connect("clicked", lambda *_: self.move_mod(-1))
        self.btn_mod_down = Gtk.Button()
        self.btn_mod_down.connect("clicked", lambda *_: self.move_mod(1))
        self.btn_mod_refresh = Gtk.Button()
        self.btn_mod_refresh.connect("clicked", self.on_mod_refresh)
        self.btn_mods_dir = Gtk.Button()
        self.btn_mods_dir.connect("clicked", lambda *_: self.open_folder(MODS_DIR))
        for b in (self.btn_mod_toggle, self.btn_mod_up, self.btn_mod_down, self.btn_mod_refresh, self.btn_mods_dir):
            mod_btns.pack_start(b, False, False, 0)
        mods_row.pack_start(mod_btns, False, False, 0)
        s3_box.pack_start(mods_row, True, True, 0)

        content.pack_start(self.frm_sec3, True, True, 0)

        # Bottom action bar
        footer = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        self.btn_gamepad = Gtk.Button()
        self.btn_gamepad.connect("clicked", self.on_gamepad_clicked)
        self.btn_save = Gtk.Button()
        self.btn_save.connect("clicked", self.on_save_clicked)
        self.btn_play = Gtk.Button()
        self.btn_play.get_style_context().add_class("hm2-play")
        self.btn_play.connect("clicked", self.on_play_clicked)
        footer.pack_start(self.btn_gamepad, False, False, 0)
        footer.pack_start(self.btn_save, False, False, 0)
        footer.pack_end(self.btn_play, True, True, 0)
        content.pack_start(footer, False, False, 0)

        self._updating_ui = False
        self.apply_ui_strings()
        self.populate_from_config()
        self.refresh_mod_list()
        self.run_verify()

    def active_game_dir(self):
        return self.cfg["game_dir"] if self.cfg.get("game_dir") else DEFAULT_GAME_DIR

    def open_folder(self, path):
        os.makedirs(path, exist_ok=True)
        subprocess.Popen(["xdg-open", path])

    def apply_ui_strings(self):
        self._updating_ui = True
        u = self.ui
        self.set_title(u["title"])
        self.lbl_banner_title.set_text(u["banner_title"])
        self.lbl_banner_sub.set_text(u["banner_sub"])
        self.frm_sec1.set_label(f" {u['sec1']} ")
        self.btn_verify.set_label(u["btn_verify"])
        self.btn_open_game.set_label(u["btn_open_game"])

        self.frm_sec2.set_label(f" {u['sec2']} ")
        self.lbl_api.set_text(u["lbl_api"])
        self.cmb_api.remove_all()
        self.cmb_api.append_text(u["api_gl"])
        self.cmb_api.set_active(0)

        self.lbl_preset.set_text(u["lbl_preset"])
        self.lbl_res.set_text(u["lbl_res"])
        self.lbl_winmode.set_text(u["lbl_winmode"])
        wm_idx = self.cmb_winmode.get_active()
        self.cmb_winmode.remove_all()
        for s in u["winmodes"]:
            self.cmb_winmode.append_text(s)
        self.cmb_winmode.set_active(wm_idx if wm_idx >= 0 else self.cfg["window_mode"])

        self.lbl_aspect.set_text(u["lbl_aspect"])
        asp_idx = self.cmb_aspect.get_active()
        self.cmb_aspect.remove_all()
        for s in u["aspects"]:
            self.cmb_aspect.append_text(s)
        self.cmb_aspect.set_active(asp_idx if asp_idx >= 0 else self.cfg["aspect_mode"])

        self.lbl_hud.set_text(u["lbl_hud"])
        self.lbl_fps.set_text(u["lbl_fps"])
        self.chk_vsync.set_label(u["chk_vsync"])
        self.lbl_vol.set_text(u["lbl_vol"])

        self.frm_sec3.set_label(f" {u['sec3']} ")
        self.lbl_ui_lang.set_text(u["lbl_ui_lang"])
        self.lbl_game_lang.set_text(u["lbl_game_lang"])
        self.btn_locales.set_label(u["btn_locales"])
        self.btn_mod_toggle.set_label(u["btn_mod_toggle"])
        self.btn_mod_up.set_label(u["btn_mod_up"])
        self.btn_mod_down.set_label(u["btn_mod_down"])
        self.btn_mod_refresh.set_label(u["btn_mod_refresh"])
        self.btn_mods_dir.set_label(u["btn_mods_dir"])
        self.btn_gamepad.set_label(u["btn_gamepad"])
        self.btn_save.set_label(u["btn_save"])
        self.btn_play.set_label(u["btn_play"])
        self._updating_ui = False

    def populate_from_config(self):
        self._updating_ui = True
        self.spn_w.set_value(self.cfg["width"])
        self.spn_h.set_value(self.cfg["height"])

        preset_idx = 0
        for i, (_, pw, ph) in enumerate(RES_PRESETS):
            if pw == self.cfg["width"] and ph == self.cfg["height"]:
                preset_idx = i
                break
        self.cmb_preset.set_active(preset_idx)

        self.cmb_winmode.set_active(max(0, min(2, self.cfg["window_mode"])))
        self.cmb_aspect.set_active(max(0, min(4, self.cfg["aspect_mode"])))

        hud_idx = 1
        for i, (_, sc) in enumerate(HUD_SCALES):
            if abs(sc - self.cfg["hud_scale"]) < 0.05:
                hud_idx = i
                break
        self.cmb_hud.set_active(hud_idx)

        fps_idx = 1  # 60 FPS default
        for i, (_, fv) in enumerate(FPS_OPTIONS):
            if fv == self.cfg["fps_limit"]:
                fps_idx = i
                break
        self.cmb_fps.set_active(fps_idx)

        self.chk_vsync.set_active(bool(self.cfg["vsync"]))
        self.scl_vol.set_value(self.cfg["master_volume"])
        self.lbl_vol_val.set_text(f"{self.cfg['master_volume']}%")

        ui_idx = 0
        for i, (code, _) in enumerate(LAUNCHER_LANGS):
            if code == self.cfg["launcher_language"]:
                ui_idx = i
                break
        self.cmb_ui_lang.set_active(ui_idx)

        gl_idx = 1
        for i, (code, _) in enumerate(GAME_LANGS):
            if code == self.cfg["language"]:
                gl_idx = i
                break
        self.cmb_game_lang.set_active(gl_idx)
        self._updating_ui = False

    def collect_to_config(self):
        self.cfg["width"] = int(self.spn_w.get_value())
        self.cfg["height"] = int(self.spn_h.get_value())
        self.cfg["window_mode"] = max(0, self.cmb_winmode.get_active())
        self.cfg["aspect_mode"] = max(0, self.cmb_aspect.get_active())
        h_idx = max(0, self.cmb_hud.get_active())
        self.cfg["hud_scale"] = HUD_SCALES[h_idx][1]
        f_idx = max(0, self.cmb_fps.get_active())
        self.cfg["fps_limit"] = FPS_OPTIONS[f_idx][1]
        self.cfg["vsync"] = 1 if self.chk_vsync.get_active() else 0
        self.cfg["master_volume"] = int(self.scl_vol.get_value())
        self.cfg["launcher_language"] = LAUNCHER_LANGS[max(0, self.cmb_ui_lang.get_active())][0]
        self.cfg["language"] = GAME_LANGS[max(0, self.cmb_game_lang.get_active())][0]

    def on_preset_changed(self, combo):
        if self._updating_ui:
            return
        idx = combo.get_active()
        if 0 <= idx < len(RES_PRESETS):
            _, pw, ph = RES_PRESETS[idx]
            self.spn_w.set_value(pw)
            self.spn_h.set_value(ph)

    def on_ui_lang_changed(self, combo):
        if self._updating_ui:
            return
        idx = combo.get_active()
        if 0 <= idx < len(LAUNCHER_LANGS):
            code = LAUNCHER_LANGS[idx][0]
            self.cfg["launcher_language"] = code
            self.ui = get_ui(code)
            self.apply_ui_strings()

    def refresh_mod_list(self):
        self.mod_store.clear()
        for m in self.mods:
            self.mod_store.append([m["enabled"], m["name"], m["version"], m["author"]])

    def on_mod_cell_toggled(self, _, path_str):
        idx = int(path_str)
        if 0 <= idx < len(self.mods):
            self.mods[idx]["enabled"] = not self.mods[idx]["enabled"]
            self.mod_store[idx][0] = self.mods[idx]["enabled"]

    def selected_mod_index(self):
        sel = self.mod_view.get_selection()
        _, tree_iter = sel.get_selected()
        if tree_iter is None:
            return -1
        return self.mod_store.get_path(tree_iter).get_indices()[0]

    def on_mod_toggle_btn(self, _):
        idx = self.selected_mod_index()
        if 0 <= idx < len(self.mods):
            self.mods[idx]["enabled"] = not self.mods[idx]["enabled"]
            self.mod_store[idx][0] = self.mods[idx]["enabled"]

    def move_mod(self, delta):
        idx = self.selected_mod_index()
        nxt = idx + delta
        if 0 <= idx < len(self.mods) and 0 <= nxt < len(self.mods):
            self.mods[idx], self.mods[nxt] = self.mods[nxt], self.mods[idx]
            self.refresh_mod_list()
            self.mod_view.set_cursor(Gtk.TreePath(nxt))

    def on_mod_refresh(self, _):
        saved = [(m["id"], m["enabled"]) for m in self.mods]
        self.mods = scan_mods(saved)
        self.refresh_mod_list()

    def run_verify(self):
        ok, msg = validate_game_files(self.active_game_dir())
        ctx = self.lbl_status.get_style_context()
        ctx.remove_class("hm2-status-ok")
        ctx.remove_class("hm2-status-warn")
        ctx.add_class("hm2-status-ok" if ok else "hm2-status-warn")
        self.lbl_status.set_text(msg)
        self.btn_play.set_sensitive(ok)
        return ok

    def show_info(self, text, is_error=False):
        dlg = Gtk.MessageDialog(
            transient_for=self,
            flags=0,
            message_type=Gtk.MessageType.ERROR if is_error else Gtk.MessageType.INFO,
            buttons=Gtk.ButtonsType.OK,
            text=text,
        )
        dlg.run()
        dlg.destroy()

    def on_gamepad_clicked(self, _):
        dlg = Gtk.Dialog(
            title="Configuração de Controles (Xbox / PlayStation / Genérico)",
            transient_for=self,
            flags=Gtk.DialogFlags.MODAL,
        )
        dlg.set_default_size(640, 560)
        dlg.add_button("Restaurar Padrão", Gtk.ResponseType.APPLY)
        dlg.add_button("Cancelar", Gtk.ResponseType.CANCEL)
        dlg.add_button("Salvar", Gtk.ResponseType.OK)

        box = dlg.get_content_area()
        box.set_spacing(10)
        box.set_margin_top(12)
        box.set_margin_bottom(12)
        box.set_margin_start(14)
        box.set_margin_end(14)

        # Live controller detection row
        det_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        lbl_det = Gtk.Label()
        lbl_det.set_xalign(0.0)
        btn_redetect = Gtk.Button(label="Detectar Controles")

        def refresh_det(*_):
            ctrls = detect_linux_gamepads()
            if ctrls:
                desc = "  •  ".join(f"{n} [{p}]" for n, p in ctrls)
                lbl_det.set_markup(f"<b>Conectado:</b> <span foreground='#6ee79c'>{desc}</span>")
            else:
                lbl_det.set_markup("<b>Status:</b> <span foreground='#ffb86c'>Nenhum controle USB/Bluetooth detectado (conecte a qualquer momento)</span>")

        btn_redetect.connect("clicked", refresh_det)
        refresh_det()
        det_row.pack_start(lbl_det, True, True, 0)
        det_row.pack_end(btn_redetect, False, False, 0)
        box.pack_start(det_row, False, False, 0)

        # General gamepad options grid
        grid = Gtk.Grid(column_spacing=12, row_spacing=8)
        chk_en = Gtk.CheckButton(label="Ativar suporte a controles físicos (Xbox / PlayStation / Genérico)")
        chk_en.set_active(bool(self.cfg.get("gamepad_enabled", 1)))
        grid.attach(chk_en, 0, 0, 2, 1)

        grid.attach(Gtk.Label(label="Perfil do Controle:", xalign=0.0), 0, 1, 1, 1)
        cmb_prof = Gtk.ComboBoxText()
        prof_idx = 0
        cur_prof = self.cfg.get("gamepad_profile", "auto")
        for i, (code, label) in enumerate(GAMEPAD_PROFILES):
            cmb_prof.append_text(label)
            if code == cur_prof:
                prof_idx = i
        cmb_prof.set_active(prof_idx)
        grid.attach(cmb_prof, 1, 1, 1, 1)

        grid.attach(Gtk.Label(label="Sensibilidade da Câmera (Analógico Dir.):", xalign=0.0), 0, 2, 1, 1)
        scl_sens = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 4.0, 32.0, 0.5)
        scl_sens.set_value(float(self.cfg.get("gamepad_sensitivity", 15.5)))
        scl_sens.set_hexpand(True)
        grid.attach(scl_sens, 1, 2, 1, 1)

        grid.attach(Gtk.Label(label="Zona Morta / Deadzone:", xalign=0.0), 0, 3, 1, 1)
        scl_dead = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0.05, 0.35, 0.01)
        scl_dead.set_digits(2)
        scl_dead.set_value(float(self.cfg.get("gamepad_deadzone", 0.18)))
        scl_dead.set_hexpand(True)
        grid.attach(scl_dead, 1, 3, 1, 1)

        chk_invy = Gtk.CheckButton(label="Inverter Eixo Y da Câmera")
        chk_invy.set_active(bool(self.cfg.get("gamepad_invert_y", 0)))
        grid.attach(chk_invy, 0, 4, 2, 1)
        box.pack_start(grid, False, False, 0)

        # Scrollable 16-button mapping list
        scr = Gtk.ScrolledWindow()
        scr.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scr.set_vexpand(True)
        map_grid = Gtk.Grid(column_spacing=12, row_spacing=6)
        map_grid.set_margin_top(6)
        map_grid.set_margin_bottom(6)

        bind_combos = []
        cur_binds = self.cfg.get("gamepad_binds", list(GAMEPAD_DEFAULT_BINDS))
        for idx, slot_lbl in enumerate(GAMEPAD_SLOT_LABELS):
            map_grid.attach(Gtk.Label(label=slot_lbl, xalign=0.0), 0, idx, 1, 1)
            cmb = Gtk.ComboBoxText()
            cmb.set_hexpand(True)
            sel = len(GAMEPAD_ACTION_OPTIONS) - 1
            val = cur_binds[idx] if idx < len(cur_binds) else GAMEPAD_DEFAULT_BINDS[idx]
            for j, (act_lbl, act_code) in enumerate(GAMEPAD_ACTION_OPTIONS):
                cmb.append_text(act_lbl)
                if act_code.lower() == val.lower():
                    sel = j
            cmb.set_active(sel)
            map_grid.attach(cmb, 1, idx, 1, 1)
            bind_combos.append(cmb)

        scr.add(map_grid)
        box.pack_start(scr, True, True, 0)
        dlg.show_all()

        while True:
            resp = dlg.run()
            if resp == Gtk.ResponseType.APPLY:
                chk_en.set_active(True)
                cmb_prof.set_active(0)
                scl_sens.set_value(15.5)
                scl_dead.set_value(0.18)
                chk_invy.set_active(False)
                for idx, cmb in enumerate(bind_combos):
                    def_val = GAMEPAD_DEFAULT_BINDS[idx]
                    for j, (_, act_code) in enumerate(GAMEPAD_ACTION_OPTIONS):
                        if act_code.lower() == def_val.lower():
                            cmb.set_active(j)
                            break
                continue
            if resp == Gtk.ResponseType.OK:
                self.cfg["gamepad_enabled"] = 1 if chk_en.get_active() else 0
                self.cfg["gamepad_profile"] = GAMEPAD_PROFILES[max(0, cmb_prof.get_active())][0]
                self.cfg["gamepad_sensitivity"] = round(float(scl_sens.get_value()), 2)
                self.cfg["gamepad_deadzone"] = round(float(scl_dead.get_value()), 2)
                self.cfg["gamepad_invert_y"] = 1 if chk_invy.get_active() else 0
                self.cfg["gamepad_binds"] = [
                    GAMEPAD_ACTION_OPTIONS[max(0, c.get_active())][1] for c in bind_combos
                ]
                self.collect_to_config()
                save_config(self.cfg, self.mods)
            break
        dlg.destroy()

    def on_save_clicked(self, _):
        self.collect_to_config()
        save_config(self.cfg, self.mods)
        self.show_info(self.ui["saved_msg"])

    def on_play_clicked(self, _):
        self.collect_to_config()
        save_config(self.cfg, self.mods)
        if not os.path.isfile(RECOMP_BIN):
            self.show_info(self.ui["err_no_bin"], is_error=True)
            return
        subprocess.Popen([RECOMP_BIN, "--from-launcher"], cwd=ROOT_DIR)
        Gtk.main_quit()


def main():
    win = Hm2LauncherWindow()
    win.connect("destroy", Gtk.main_quit)
    win.show_all()
    Gtk.main()


if __name__ == "__main__":
    main()
