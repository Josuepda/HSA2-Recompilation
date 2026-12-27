/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * hm2_launcher.exe — Native Windows x64 Launcher, SHA-256 Validator, Mod Manager & Configurator
 *
 * - Ships with NO proprietary game files: alerts user if game_files/ is empty or incomplete.
 * - Validates SHA-256 integrity and checks for unsupported SecuROM v1.00 DRM.
 * - Localized Launcher UI in 5 languages (EN, PT, FR, ES, IT) with first-run picker & persistence.
 * - Exposes all 3 Render APIs (Direct3D 11, Vulkan 1.x, OpenGL 3.3+), 1920x1080+ resolution,
 *   Aspect Ratio, Window Mode, HUD Scale, 6 Latin Game Languages, Master Volume, and Mod Overlay.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hm2/hm2_types.h"
#include "hm2/hm2_config.h"

enum LauncherCtrlIds {
    ID_BTN_VERIFY        = 101,
    ID_BTN_OPEN_GAMEDIR  = 102,
    ID_CMB_API           = 103,
    ID_CMB_RES_PRESET    = 104,
    ID_EDT_WIDTH         = 105,
    ID_EDT_HEIGHT        = 106,
    ID_CMB_WINMODE       = 107,
    ID_CMB_ASPECT        = 108,
    ID_CMB_HUDSCALE      = 109,
    ID_CMB_LANG          = 110,
    ID_CHK_VSYNC         = 111,
    ID_CMB_FPS           = 112,
    ID_BTN_OPEN_LOCALES  = 113,
    ID_SLD_VOLUME        = 114,
    ID_LBL_VOLVAL        = 115,
    ID_CMB_LAUNCHER_LANG = 116,
    ID_LST_MODS          = 120,
    ID_BTN_MOD_TOGGLE    = 121,
    ID_BTN_MOD_UP        = 122,
    ID_BTN_MOD_DOWN      = 123,
    ID_BTN_MOD_REFRESH   = 124,
    ID_BTN_OPEN_MODSDIR  = 125,
    ID_BTN_SAVE          = 130,
    ID_BTN_GAMEPAD       = 131,
    ID_BTN_LAUNCH        = 132,
    /* First-run language picker dialog controls */
    ID_PICK_CMB_LANG     = 201,
    ID_PICK_BTN_OK       = 202,
    /* Gamepad configuration dialog controls */
    ID_GP_CHK_ENABLE     = 301,
    ID_GP_CMB_PROFILE    = 302,
    ID_GP_SLD_SENS       = 303,
    ID_GP_SLD_DEAD       = 304,
    ID_GP_CHK_INVY       = 305,
    ID_GP_BTN_DETECT     = 306,
    ID_GP_BTN_RESET      = 307,
    ID_GP_BTN_OK         = 308,
    ID_GP_BTN_CANCEL     = 309,
    ID_GP_CMB_BIND_BASE  = 320
};

/* 6 Launcher UI Languages: English, Português, Français, Español, Italiano, Deutsch */
#define LAUNCHER_UI_LANG_COUNT 6

static const Hm2LangId k_ui_lang_ids[LAUNCHER_UI_LANG_COUNT] = {
    HM2_LANG_EN,
    HM2_LANG_PT,
    HM2_LANG_FR,
    HM2_LANG_ES,
    HM2_LANG_IT,
    HM2_LANG_DE
};

static const wchar_t *k_ui_lang_labels[LAUNCHER_UI_LANG_COUNT] = {
    L"English",
    L"Portugu\x00EAs",
    L"Fran\x00E7" L"ais",
    L"Espa\x00F1ol",
    L"Italiano",
    L"Deutsch"
};

typedef struct LauncherStrings {
    const wchar_t *win_title;
    const wchar_t *banner_title;
    const wchar_t *banner_sub;

    const wchar_t *pick_title;
    const wchar_t *pick_prompt;
    const wchar_t *pick_btn_ok;

    const wchar_t *grp_integrity;
    const wchar_t *lbl_checking;
    const wchar_t *btn_verify;
    const wchar_t *btn_open_gamedir;
    const wchar_t *warn_missing_title;

    const wchar_t *grp_video;
    const wchar_t *lbl_api;
    const wchar_t *api_items[3];
    const wchar_t *lbl_res_preset;
    const wchar_t *res_default_suffix;
    const wchar_t *res_classic_suffix;
    const wchar_t *lbl_res_custom;
    const wchar_t *chk_vsync;
    const wchar_t *lbl_winmode;
    const wchar_t *winmode_items[3];
    const wchar_t *lbl_aspect;
    const wchar_t *aspect_items[5];
    const wchar_t *lbl_hudscale;
    const wchar_t *hud_100_label;
    const wchar_t *lbl_fps;
    const wchar_t *fps_unlimited;
    const wchar_t *lbl_volume;

    const wchar_t *grp_lang_mods;
    const wchar_t *lbl_launcher_lang;
    const wchar_t *lbl_game_lang;
    const wchar_t *btn_open_locales;
    const wchar_t *lbl_mods;
    const char    *mod_tag_on;
    const wchar_t *btn_mod_toggle;
    const wchar_t *btn_mod_refresh;
    const wchar_t *btn_open_modsdir;

    const wchar_t *btn_save;
    const wchar_t *btn_launch;
    const wchar_t *msg_saved;
    const wchar_t *msg_saved_title;
    const wchar_t *err_no_exe;
    const wchar_t *err_launch_fail;
    const wchar_t *err_title;
} LauncherStrings;

static const LauncherStrings k_ui_strings[LAUNCHER_UI_LANG_COUNT] = {
    /* 0: English */
    {
        L"Hitman 2: Silent Assassin \x2014 x64 Launcher & Configurator",
        L"HITMAN 2: SILENT ASSASSIN \x2014 x64 RECOMPILATION",
        L"Open-Source Launcher (GPLv3)  \x2022  Auditable C11 Code  \x2022  No Proprietary Assets Redistributed",
        L"Select Launcher Language",
        L"Choose the language for the Hitman 2 Launcher:",
        L"Continue",
        L" 1. Original Game Files Integrity Check (game_files/) ",
        L"Checking game_files/ folder...",
        L"Verify Files (SHA-256)",
        L"Open game_files/ Folder",
        L"Hitman 2: Silent Assassin Launcher \x2014 Original Files Required",
        L" 2. Video, 1080p+ Resolution, Master Audio & Modern Graphics API ",
        L"Graphics API (x64):",
        {
            L"Direct3D 11 (Native Windows 10/11)",
            L"Vulkan 1.x (Hardware Swapchain)",
            L"OpenGL 3.3+ (Modern WGL)"
        },
        L"Screen Preset:",
        L"Default",
        L"Classic 4:3",
        L"Resolution (WxH):",
        L"VSync On",
        L"Display Mode:",
        {
            L"Borderless Fullscreen",
            L"Resizable Window (Windowed)",
            L"Exclusive Fullscreen"
        },
        L"Aspect Ratio / FOV:",
        {
            L"Automatic (Hor+ Widescreen)",
            L"16:9 Widescreen",
            L"21:9 Ultrawide",
            L"4:3 Classic (Pillarbox)",
            L"Stretch"
        },
        L"HUD Scale:",
        L"100% (Default)",
        L"Frame Pacing:",
        L"Unlimited",
        L"Master Volume:",
        L" 3. Languages & Mods (mods/) ",
        L"Launcher Lang:",
        L"Game Language:",
        L"Open Translation Files (locales/*.json)",
        L"Mods (priority without modifying game_files/):",
        "ON",
        L"On / Off",
        L"Refresh",
        L"mods/ Dir",
        L"Save Settings",
        L"\x25B6  PLAY HITMAN 2: SILENT ASSASSIN (x64)",
        L"Settings saved to user_data\\hm2_config.ini successfully!",
        L"Hitman 2 Launcher",
        L"Executable hm2_recomp.exe not found in project root.",
        L"Failed to start x64 process hm2_recomp.exe.",
        L"Error"
    },
    /* 1: Português */
    {
        L"Hitman 2: Silent Assassin \x2014 Launcher & Configurador x64",
        L"HITMAN 2: SILENT ASSASSIN \x2014 RECOMPILA\x00C7\x00C3O x64",
        L"Launcher Open-Source (GPLv3)  \x2022  C\x00F3" L"digo C11 Audit\x00E1vel  \x2022  Sem Redistribui\x00E7\x00E3o de Assets Propriet\x00E1rios",
        L"Selecionar Idioma do Launcher",
        L"Escolha o idioma em que deseja abrir o Launcher:",
        L"Continuar",
        L" 1. Verifica\x00E7\x00E3o de Integridade dos Arquivos Originais (game_files/) ",
        L"Verificando pasta game_files/...",
        L"Verificar Arquivos (SHA-256)",
        L"Abrir Pasta game_files/",
        L"Hitman 2: Silent Assassin Launcher \x2014 Arquivos Originais Necess\x00E1rios",
        L" 2. V\x00ED" L"deo, Resolu\x00E7\x00E3o 1080p+, \x00C1udio Geral e API Gr\x00E1" L"fica Moderna ",
        L"API Gr\x00E1" L"fica (x64):",
        {
            L"Direct3D 11 (Nativo Windows 10/11)",
            L"Vulkan 1.x (Hardware Swapchain)",
            L"OpenGL 3.3+ (WGL Moderno)"
        },
        L"Predefini\x00E7\x00E3o Tela:",
        L"Padr\x00E3o",
        L"Cl\x00E1ssico 4:3",
        L"Resolu\x00E7\x00E3o (LxA):",
        L"VSync Ativo",
        L"Modo de Exibi\x00E7\x00E3o:",
        {
            L"Janela sem Bordas (Borderless Fullscreen)",
            L"Janela Redimension\x00E1vel (Windowed)",
            L"Tela Cheia Exclusiva (Fullscreen)"
        },
        L"Aspect Ratio / FOV:",
        {
            L"Autom\x00E1tico (Hor+ Widescreen)",
            L"16:9 Widescreen",
            L"21:9 Ultrawide",
            L"4:3 Cl\x00E1ssico (Pillarbox)",
            L"Esticar (Stretch)"
        },
        L"Escala de HUD:",
        L"100% (Padr\x00E3o)",
        L"Frame Pacing:",
        L"Ilimitado",
        L"Volume Geral:",
        L" 3. Idiomas & Mods (mods/) ",
        L"Idioma Launcher:",
        L"Idioma do Jogo:",
        L"Editar Arquivos de Tradu\x00E7\x00E3o (locales/*.json)",
        L"Mods (prioridade sem sobrescrever game_files/):",
        "ATIVO",
        L"Ativar/Off",
        L"Atualizar",
        L"Pasta mods/",
        L"Salvar Configura\x00E7\x00F5" L"es",
        L"\x25B6  JOGAR HITMAN 2: SILENT ASSASSIN (x64)",
        L"Configura\x00E7\x00F5" L"es salvas em user_data\\hm2_config.ini com sucesso!",
        L"Hitman 2 Launcher",
        L"Execut\x00E1vel hm2_recomp.exe n\x00E3o encontrado na raiz do projeto.",
        L"Falha ao iniciar o processo x64 hm2_recomp.exe.",
        L"Erro"
    },
    /* 2: Français */
    {
        L"Hitman 2: Silent Assassin \x2014 Lanceur & Configurateur x64",
        L"HITMAN 2: SILENT ASSASSIN \x2014 RECOMPILATION x64",
        L"Lanceur Open-Source (GPLv3)  \x2022  Code C11 Auditable  \x2022  Sans Redistribution d'Assets Propri\x00E9taires",
        L"Choisir la langue du lanceur",
        L"S\x00E9lectionnez la langue souhait\x00E9" L"e pour le lanceur :",
        L"Continuer",
        L" 1. V\x00E9rification d'int\x00E9grit\x00E9 des fichiers originaux (game_files/) ",
        L"V\x00E9rification du dossier game_files/...",
        L"V\x00E9rifier (SHA-256)",
        L"Ouvrir game_files/",
        L"Hitman 2: Silent Assassin Launcher \x2014 Fichiers originaux requis",
        L" 2. Vid\x00E9o, R\x00E9solution 1080p+, Audio g\x00E9n\x00E9ral et API graphique ",
        L"API Graphique (x64) :",
        {
            L"Direct3D 11 (Natif Windows 10/11)",
            L"Vulkan 1.x (Swapchain mat\x00E9riel)",
            L"OpenGL 3.3+ (WGL Moderne)"
        },
        L"Pr\x00E9r\x00E9glage \x00E9" L"cran :",
        L"Par d\x00E9" L"faut",
        L"Classique 4:3",
        L"R\x00E9solution (LxH) :",
        L"VSync actif",
        L"Mode d'affichage :",
        {
            L"Plein \x00E9" L"cran sans bordures (Borderless)",
            L"Fen\x00EAtr\x00E9 redimensionnable (Windowed)",
            L"Plein \x00E9" L"cran exclusif (Fullscreen)"
        },
        L"Format / FOV :",
        {
            L"Automatique (Hor+ Widescreen)",
            L"16:9 \x00C9" L"cran large",
            L"21:9 Ultrawide",
            L"4:3 Classique (Pillarbox)",
            L"\x00C9tir\x00E9 (Stretch)"
        },
        L"\x00C9" L"chelle HUD :",
        L"100% (D\x00E9" L"faut)",
        L"Limite FPS :",
        L"Illimit\x00E9",
        L"Volume g\x00E9n\x00E9ral :",
        L" 3. Langues & Mods (mods/) ",
        L"Langue lanceur :",
        L"Langue du jeu :",
        L"Ouvrir les traductions (locales/*.json)",
        L"Mods (priorit\x00E9 sans modifier game_files/) :",
        "ACTIF",
        L"Activer/Off",
        L"Actualiser",
        L"Dossier mods/",
        L"Enregistrer les param\x00E8tres",
        L"\x25B6  JOUER \x00C0 HITMAN 2: SILENT ASSASSIN (x64)",
        L"Param\x00E8tres enregistr\x00E9s dans user_data\\hm2_config.ini avec succ\x00E8s !",
        L"Hitman 2 Launcher",
        L"Ex\x00E9" L"cutable hm2_recomp.exe introuvable \x00E0 la racine du projet.",
        L"\x00C9" L"chec du lancement du processus x64 hm2_recomp.exe.",
        L"Erreur"
    },
    /* 3: Español */
    {
        L"Hitman 2: Silent Assassin \x2014 Lanzador y Configurador x64",
        L"HITMAN 2: SILENT ASSASSIN \x2014 RECOMPILACI\x00D3N x64",
        L"Lanzador Open-Source (GPLv3)  \x2022  C\x00F3" L"digo C11 Auditable  \x2022  Sin Redistribuci\x00F3n de Archivos Propietarios",
        L"Seleccionar idioma del lanzador",
        L"Elija el idioma deseado para abrir el lanzador:",
        L"Continuar",
        L" 1. Verificaci\x00F3n de integridad de archivos originales (game_files/) ",
        L"Verificando carpeta game_files/...",
        L"Verificar (SHA-256)",
        L"Abrir game_files/",
        L"Hitman 2: Silent Assassin Launcher \x2014 Archivos originales necesarios",
        L" 2. V\x00ED" L"deo, Resoluci\x00F3n 1080p+, Audio general y API gr\x00E1" L"fica ",
        L"API Gr\x00E1" L"fica (x64):",
        {
            L"Direct3D 11 (Nativo Windows 10/11)",
            L"Vulkan 1.x (Swapchain hardware)",
            L"OpenGL 3.3+ (WGL Moderno)"
        },
        L"Preajuste pantalla:",
        L"Predet.",
        L"Cl\x00E1sico 4:3",
        L"Resoluci\x00F3n (AnxAl):",
        L"VSync activo",
        L"Modo de pantalla:",
        {
            L"Ventana sin bordes (Borderless)",
            L"Ventana redimensionable (Windowed)",
            L"Pantalla completa exclusiva"
        },
        L"Relaci\x00F3n / FOV:",
        {
            L"Autom\x00E1tico (Hor+ Widescreen)",
            L"16:9 Panor\x00E1mico",
            L"21:9 Ultrawide",
            L"4:3 Cl\x00E1sico (Pillarbox)",
            L"Estirar (Stretch)"
        },
        L"Escala de HUD:",
        L"100% (Predet.)",
        L"L\x00EDmite FPS:",
        L"Ilimitado",
        L"Volumen general:",
        L" 3. Idiomas y Mods (mods/) ",
        L"Idioma lanzador:",
        L"Idioma del juego:",
        L"Abrir traducciones (locales/*.json)",
        L"Mods (prioridad sin sobrescribir game_files/):",
        "ACTIVO",
        L"Activar/Off",
        L"Actualizar",
        L"Carpeta mods/",
        L"Guardar configuraci\x00F3n",
        L"\x25B6  JUGAR HITMAN 2: SILENT ASSASSIN (x64)",
        L"\x00A1Configuraci\x00F3n guardada en user_data\\hm2_config.ini correctamente!",
        L"Hitman 2 Launcher",
        L"No se encontr\x00F3 el ejecutable hm2_recomp.exe en la ra\x00EDz del proyecto.",
        L"Error al iniciar el proceso x64 hm2_recomp.exe.",
        L"Error"
    },
    /* 4: Italiano */
    {
        L"Hitman 2: Silent Assassin \x2014 Launcher e Configuratore x64",
        L"HITMAN 2: SILENT ASSASSIN \x2014 RICOMPILAZIONE x64",
        L"Launcher Open-Source (GPLv3)  \x2022  Codice C11 Verificabile  \x2022  Nessun Asset Proprietario Ridistribuito",
        L"Seleziona la lingua del Launcher",
        L"Scegli la lingua desiderata per il Launcher:",
        L"Continua",
        L" 1. Verifica integrit\x00E0 dei file originali (game_files/) ",
        L"Verifica della cartella game_files/...",
        L"Verifica (SHA-256)",
        L"Apri game_files/",
        L"Hitman 2: Silent Assassin Launcher \x2014 File originali necessari",
        L" 2. Video, Risoluzione 1080p+, Audio generale e API grafica ",
        L"API Grafica (x64):",
        {
            L"Direct3D 11 (Nativo Windows 10/11)",
            L"Vulkan 1.x (Swapchain hardware)",
            L"OpenGL 3.3+ (WGL Moderno)"
        },
        L"Preset schermo:",
        L"Predef.",
        L"Classico 4:3",
        L"Risoluzione (LxA):",
        L"VSync attivo",
        L"Modalit\x00E0 schermo:",
        {
            L"Finestra senza bordi (Borderless)",
            L"Finestra ridimensionabile (Windowed)",
            L"Schermo intero esclusivo"
        },
        L"Proporzioni / FOV:",
        {
            L"Automatico (Hor+ Widescreen)",
            L"16:9 Widescreen",
            L"21:9 Ultrawide",
            L"4:3 Classico (Pillarbox)",
            L"Estendi (Stretch)"
        },
        L"Scala HUD:",
        L"100% (Predef.)",
        L"Limite FPS:",
        L"Illimitato",
        L"Volume generale:",
        L" 3. Lingue e Mod (mods/) ",
        L"Lingua launcher:",
        L"Lingua gioco:",
        L"Apri file di traduzione (locales/*.json)",
        L"Mod (priorit\x00E0 senza modificare game_files/):",
        "ATTIVO",
        L"Attiva/Off",
        L"Aggiorna",
        L"Cartella mods/",
        L"Salva impostazioni",
        L"\x25B6  GIOCA A HITMAN 2: SILENT ASSASSIN (x64)",
        L"Impostazioni salvate in user_data\\hm2_config.ini con successo!",
        L"Hitman 2 Launcher",
        L"Eseguibile hm2_recomp.exe non trovato nella cartella principale.",
        L"Impossibile avviare il processo x64 hm2_recomp.exe.",
        L"Errore"
    },
    /* 5: Deutsch */
    {
        L"Hitman 2: Silent Assassin \x2014 x64 Launcher & Konfigurator",
        L"HITMAN 2: SILENT ASSASSIN \x2014 x64 REKOMPILIERUNG",
        L"Open-Source-Launcher (GPLv3)  \x2022  Pr\x00FC" L"fbarer C11-Code  \x2022  Keine propriet\x00E4ren Assets enthalten",
        L"Launcher-Sprache ausw\x00E4hlen",
        L"W\x00E4hlen Sie die gew\x00FCnschte Sprache f\x00FCr den Launcher:",
        L"Weiter",
        L" 1. Integrit\x00E4tspr\x00FC" L"fung der Originaldateien (game_files/) ",
        L"Ordner game_files/ wird gepr\x00FC" L"ft...",
        L"Pr\x00FC" L"fen (SHA-256)",
        L"game_files/ \x00F6" L"ffnen",
        L"Hitman 2: Silent Assassin Launcher \x2014 Originaldateien erforderlich",
        L" 2. Video, 1080p+-Aufl\x00F6sung, Hauptaudio & moderne Grafik-API ",
        L"Grafik-API (x64):",
        {
            L"Direct3D 11 (Nativ Windows 10/11)",
            L"Vulkan 1.x (Hardware-Swapchain)",
            L"OpenGL 3.3+ (Modernes WGL)"
        },
        L"Bildschirm-Preset:",
        L"Standard",
        L"Klassisch 4:3",
        L"Aufl\x00F6sung (BxH):",
        L"VSync aktiv",
        L"Anzeigemodus:",
        {
            L"Randloses Vollbild (Borderless)",
            L"Skalierbares Fenster (Windowed)",
            L"Exklusives Vollbild (Fullscreen)"
        },
        L"Seitenverh. / FOV:",
        {
            L"Automatisch (Hor+ Widescreen)",
            L"16:9 Widescreen",
            L"21:9 Ultrawide",
            L"4:3 Klassisch (Pillarbox)",
            L"Strecken (Stretch)"
        },
        L"HUD-Skalierung:",
        L"100% (Standard)",
        L"FPS-Limit:",
        L"Unbegrenzt",
        L"Hauptlautst\x00E4rke:",
        L" 3. Sprachen & Mods (mods/) ",
        L"Launcher-Sprache:",
        L"Spielsprache:",
        L"\x00DC" L"bersetzungsdateien \x00F6" L"ffnen (locales/*.json)",
        L"Mods (Priorit\x00E4t ohne \x00C4nderung an game_files/):",
        "AKTIV",
        L"Ein / Aus",
        L"Aktual.",
        L"mods/-Ord.",
        L"Einstellungen speichern",
        L"\x25B6  HITMAN 2: SILENT ASSASSIN SPIELEN (x64)",
        L"Einstellungen erfolgreich in user_data\\hm2_config.ini gespeichert!",
        L"Hitman 2 Launcher",
        L"Ausf\x00FChrbare Datei hm2_recomp.exe im Hauptordner nicht gefunden.",
        L"Start des x64-Prozesses hm2_recomp.exe fehlgeschlagen.",
        L"Fehler"
    }
};

static int ui_lang_index_from_id(Hm2LangId id) {
    for (int i = 0; i < LAUNCHER_UI_LANG_COUNT; ++i) {
        if (k_ui_lang_ids[i] == id) return i;
    }
    return 0; /* English fallback */
}

typedef struct LauncherApp {
    HWND                hwnd;
    HFONT               f_title;
    HFONT               f_sub;
    HFONT               f_ui;
    HFONT               f_bold;
    HBRUSH              br_bg;
    HBRUSH              br_banner;

    char                root_dir[HM2_MAX_PATH];
    char                cfg_path[HM2_MAX_PATH];
    Hm2Config           cfg;
    Hm2ValidationReport val;

    /* Group boxes & labels for live language switching */
    HWND                grp_integrity;
    HWND                lbl_status;
    HWND                btn_verify;
    HWND                btn_open_gamedir;

    HWND                grp_video;
    HWND                lbl_api;
    HWND                cmb_api;
    HWND                lbl_res_preset;
    HWND                cmb_res;
    HWND                lbl_res_custom;
    HWND                edt_w;
    HWND                edt_h;
    HWND                chk_vsync;
    HWND                lbl_winmode;
    HWND                cmb_winmode;
    HWND                lbl_aspect;
    HWND                cmb_aspect;
    HWND                lbl_hudscale;
    HWND                cmb_hudscale;
    HWND                lbl_fps;
    HWND                cmb_fps;
    HWND                lbl_volume;
    HWND                sld_volume;
    HWND                lbl_volval;

    HWND                grp_lang_mods;
    HWND                lbl_launcher_lang;
    HWND                cmb_launcher_lang;
    HWND                lbl_game_lang;
    HWND                cmb_lang;
    HWND                btn_open_locales;
    HWND                lbl_mods;
    HWND                lst_mods;
    HWND                btn_mod_toggle;
    HWND                btn_mod_refresh;
    HWND                btn_open_modsdir;

    HWND                btn_gamepad;
    HWND                btn_save;
    HWND                btn_launch;
} LauncherApp;

static LauncherApp g_lapp;

static const struct { int w, h; const wchar_t *base; int kind; } k_res_presets[] = {
    { 1920, 1080, L"1920 x 1080 (Full HD 16:9", 1 },
    { 1280,  720, L"1280 x 720 (HD 16:9)",      0 },
    { 1600,  900, L"1600 x 900 (HD+ 16:9)",     0 },
    { 2560, 1440, L"2560 x 1440 (Quad HD 16:9)",0 },
    { 3840, 2160, L"3840 x 2160 (4K UHD 16:9)", 0 },
    { 2560, 1080, L"2560 x 1080 (Ultrawide 21:9)", 0 },
    { 1024,  768, L"1024 x 768",                2 }
};

static const float k_hud_scales[] = { 0.75f, 1.00f, 1.25f, 1.50f, 1.75f, 2.00f };
static const int   k_fps_limits[] = { 60, 120, 144, 0 };

static const LauncherStrings *cur_str(const LauncherApp *app) {
    return &k_ui_strings[ui_lang_index_from_id(app->cfg.launcher_language)];
}

static void get_root_dir(char out[HM2_MAX_PATH]) {
    char p[HM2_MAX_PATH] = {0};
    GetModuleFileNameA(NULL, p, sizeof(p) - 1);
    char *s = strrchr(p, '\\');
    if (s) *s = '\0';
    snprintf(out, HM2_MAX_PATH, "%s", p);
}

static void set_ctrl_utf8(HWND h, const char *utf8) {
    wchar_t w[1024] = {0};
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 1023);
    SetWindowTextW(h, w);
}

static void refresh_mods_listbox(LauncherApp *app) {
    int prev_sel = (int)SendMessageW(app->lst_mods, LB_GETCURSEL, 0, 0);
    const LauncherStrings *s = cur_str(app);
    SendMessageW(app->lst_mods, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < app->cfg.mod_count; ++i) {
        const Hm2ModEntry *m = &app->cfg.mods[i];
        char line[512];
        snprintf(line, sizeof(line), "[%s] #%d  %s (%s) — %s",
                 m->enabled ? s->mod_tag_on : "OFF", i + 1, m->name, m->id, m->author);
        wchar_t wline[512] = {0};
        MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, 511);
        SendMessageW(app->lst_mods, LB_ADDSTRING, 0, (LPARAM)wline);
    }
    if (app->cfg.mod_count > 0) {
        if (prev_sel < 0 || prev_sel >= app->cfg.mod_count) prev_sel = 0;
        SendMessageW(app->lst_mods, LB_SETCURSEL, prev_sel, 0);
    }
}

static void apply_launcher_language(LauncherApp *app) {
    const LauncherStrings *s = cur_str(app);
    SetWindowTextW(app->hwnd, s->win_title);

    SetWindowTextW(app->grp_integrity,    s->grp_integrity);
    SetWindowTextW(app->btn_verify,       s->btn_verify);
    SetWindowTextW(app->btn_open_gamedir, s->btn_open_gamedir);

    SetWindowTextW(app->grp_video,      s->grp_video);
    SetWindowTextW(app->lbl_api,        s->lbl_api);
    SetWindowTextW(app->lbl_res_preset, s->lbl_res_preset);
    SetWindowTextW(app->lbl_res_custom, s->lbl_res_custom);
    SetWindowTextW(app->chk_vsync,      s->chk_vsync);
    SetWindowTextW(app->lbl_winmode,    s->lbl_winmode);
    SetWindowTextW(app->lbl_aspect,     s->lbl_aspect);
    SetWindowTextW(app->lbl_hudscale,   s->lbl_hudscale);
    SetWindowTextW(app->lbl_fps,        s->lbl_fps);
    SetWindowTextW(app->lbl_volume,     s->lbl_volume);

    SetWindowTextW(app->grp_lang_mods,     s->grp_lang_mods);
    SetWindowTextW(app->lbl_launcher_lang, s->lbl_launcher_lang);
    SetWindowTextW(app->lbl_game_lang,     s->lbl_game_lang);
    SetWindowTextW(app->btn_open_locales,  s->btn_open_locales);
    SetWindowTextW(app->lbl_mods,          s->lbl_mods);
    SetWindowTextW(app->btn_mod_toggle,    s->btn_mod_toggle);
    SetWindowTextW(app->btn_mod_refresh,   s->btn_mod_refresh);
    SetWindowTextW(app->btn_open_modsdir,  s->btn_open_modsdir);

    SetWindowTextW(app->btn_save,   s->btn_save);
    SetWindowTextW(app->btn_launch, s->btn_launch);

    /* Re-populate localized ComboBoxes preserving current selections */
    int sel_api = (int)SendMessageW(app->cmb_api, CB_GETCURSEL, 0, 0);
    if (sel_api < 0 || sel_api >= HM2_RENDER_COUNT) sel_api = (int)app->cfg.render_api;
    SendMessageW(app->cmb_api, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 3; ++i) SendMessageW(app->cmb_api, CB_ADDSTRING, 0, (LPARAM)s->api_items[i]);
    SendMessageW(app->cmb_api, CB_SETCURSEL, sel_api, 0);

    int sel_res = (int)SendMessageW(app->cmb_res, CB_GETCURSEL, 0, 0);
    if (sel_res < 0 || sel_res >= 7) {
        sel_res = 0;
        for (int i = 0; i < 7; ++i) {
            if (k_res_presets[i].w == app->cfg.width && k_res_presets[i].h == app->cfg.height) sel_res = i;
        }
    }
    SendMessageW(app->cmb_res, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 7; ++i) {
        wchar_t lbl[128];
        if (k_res_presets[i].kind == 1) _snwprintf(lbl, 127, L"%ls \x2014 %ls)", k_res_presets[i].base, s->res_default_suffix);
        else if (k_res_presets[i].kind == 2) _snwprintf(lbl, 127, L"%ls (%ls)", k_res_presets[i].base, s->res_classic_suffix);
        else _snwprintf(lbl, 127, L"%ls", k_res_presets[i].base);
        SendMessageW(app->cmb_res, CB_ADDSTRING, 0, (LPARAM)lbl);
    }
    SendMessageW(app->cmb_res, CB_SETCURSEL, sel_res, 0);

    int sel_wm = (int)SendMessageW(app->cmb_winmode, CB_GETCURSEL, 0, 0);
    if (sel_wm < 0 || sel_wm > 2) sel_wm = (int)app->cfg.window_mode;
    SendMessageW(app->cmb_winmode, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 3; ++i) SendMessageW(app->cmb_winmode, CB_ADDSTRING, 0, (LPARAM)s->winmode_items[i]);
    SendMessageW(app->cmb_winmode, CB_SETCURSEL, sel_wm, 0);

    int sel_asp = (int)SendMessageW(app->cmb_aspect, CB_GETCURSEL, 0, 0);
    if (sel_asp < 0 || sel_asp > 4) sel_asp = (int)app->cfg.aspect_mode;
    SendMessageW(app->cmb_aspect, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 5; ++i) SendMessageW(app->cmb_aspect, CB_ADDSTRING, 0, (LPARAM)s->aspect_items[i]);
    SendMessageW(app->cmb_aspect, CB_SETCURSEL, sel_asp, 0);

    int sel_hs = (int)SendMessageW(app->cmb_hudscale, CB_GETCURSEL, 0, 0);
    if (sel_hs < 0 || sel_hs >= 6) {
        sel_hs = 1;
        for (int i = 0; i < 6; ++i) {
            if (app->cfg.hud_scale >= k_hud_scales[i] - 0.05f && app->cfg.hud_scale <= k_hud_scales[i] + 0.05f) sel_hs = i;
        }
    }
    const wchar_t *hs_lbls[6] = { L"75%", s->hud_100_label, L"125%", L"150%", L"175%", L"200%" };
    SendMessageW(app->cmb_hudscale, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 6; ++i) SendMessageW(app->cmb_hudscale, CB_ADDSTRING, 0, (LPARAM)hs_lbls[i]);
    SendMessageW(app->cmb_hudscale, CB_SETCURSEL, sel_hs, 0);

    int sel_fps = (int)SendMessageW(app->cmb_fps, CB_GETCURSEL, 0, 0);
    if (sel_fps < 0 || sel_fps >= 4) {
        sel_fps = 0;
        for (int i = 0; i < 4; ++i) if (app->cfg.fps_limit == k_fps_limits[i]) sel_fps = i;
    }
    const wchar_t *fps_lbls[4] = { L"60 FPS", L"120 FPS", L"144 FPS", s->fps_unlimited };
    SendMessageW(app->cmb_fps, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < 4; ++i) SendMessageW(app->cmb_fps, CB_ADDSTRING, 0, (LPARAM)fps_lbls[i]);
    SendMessageW(app->cmb_fps, CB_SETCURSEL, sel_fps, 0);

    refresh_mods_listbox(app);
    if (app->btn_gamepad) {
        static const wchar_t *k_gp_btn_lbls[LAUNCHER_UI_LANG_COUNT] = {
            L"Controller Settings",
            L"Configurar Controle",
            L"Config. Manette",
            L"Configurar Mando",
            L"Configura Controller",
            L"Controller-Optionen"
        };
        int lidx = ui_lang_index_from_id(app->cfg.launcher_language);
        SetWindowTextW(app->btn_gamepad, k_gp_btn_lbls[lidx]);
    }
    InvalidateRect(app->hwnd, NULL, TRUE);
}

static void run_validation_and_update_ui(LauncherApp *app, bool popup_on_empty) {
    CreateDirectoryA(app->cfg.game_dir, NULL);
    CreateDirectoryA(app->cfg.mods_dir, NULL);
    hm2_validate_game_files(app->cfg.game_dir, &app->val);
    set_ctrl_utf8(app->lbl_status, app->val.summary);

    BOOL ok = (app->val.status == HM2_VAL_OK) ? TRUE : FALSE;
    EnableWindow(app->btn_launch, ok);

    if (popup_on_empty && app->val.status != HM2_VAL_OK) {
        wchar_t wmsg[1024] = {0};
        MultiByteToWideChar(CP_UTF8, 0, app->val.summary, -1, wmsg, 1023);
        MessageBoxW(app->hwnd, wmsg, cur_str(app)->warn_missing_title, MB_ICONWARNING | MB_OK);
    }
}

static void pull_ui_into_config(LauncherApp *app) {
    wchar_t buf[64];
    GetWindowTextW(app->edt_w, buf, 63);
    int w = _wtoi(buf);
    GetWindowTextW(app->edt_h, buf, 63);
    int h = _wtoi(buf);
    if (w >= 640 && w <= 7680) app->cfg.width = w;
    if (h >= 480 && h <= 4320) app->cfg.height = h;

    int api_sel = (int)SendMessageW(app->cmb_api, CB_GETCURSEL, 0, 0);
    if (api_sel >= 0 && api_sel < HM2_RENDER_COUNT) app->cfg.render_api = (Hm2RenderApi)api_sel;

    int wm_sel = (int)SendMessageW(app->cmb_winmode, CB_GETCURSEL, 0, 0);
    if (wm_sel >= 0 && wm_sel <= 2) app->cfg.window_mode = (Hm2WindowMode)wm_sel;

    int asp_sel = (int)SendMessageW(app->cmb_aspect, CB_GETCURSEL, 0, 0);
    if (asp_sel >= 0 && asp_sel <= 4) app->cfg.aspect_mode = (Hm2AspectMode)asp_sel;

    int hs_sel = (int)SendMessageW(app->cmb_hudscale, CB_GETCURSEL, 0, 0);
    if (hs_sel >= 0 && hs_sel < 6) app->cfg.hud_scale = k_hud_scales[hs_sel];

    int lg_sel = (int)SendMessageW(app->cmb_lang, CB_GETCURSEL, 0, 0);
    if (lg_sel >= 0 && lg_sel < HM2_LANG_COUNT) app->cfg.language = (Hm2LangId)lg_sel;

    int llg_sel = (int)SendMessageW(app->cmb_launcher_lang, CB_GETCURSEL, 0, 0);
    if (llg_sel >= 0 && llg_sel < LAUNCHER_UI_LANG_COUNT) {
        app->cfg.launcher_language = k_ui_lang_ids[llg_sel];
        app->cfg.launcher_language_set = true;
    }

    app->cfg.vsync = (SendMessageW(app->chk_vsync, BM_GETCHECK, 0, 0) == BST_CHECKED);

    int fps_sel = (int)SendMessageW(app->cmb_fps, CB_GETCURSEL, 0, 0);
    if (fps_sel >= 0 && fps_sel < 4) app->cfg.fps_limit = k_fps_limits[fps_sel];

    int vol = (int)SendMessageW(app->sld_volume, TBM_GETPOS, 0, 0);
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    app->cfg.master_volume = vol;
}

static void launch_recomp_binary(LauncherApp *app) {
    pull_ui_into_config(app);
    hm2_config_save(&app->cfg, app->cfg_path);

    run_validation_and_update_ui(app, true);
    if (app->val.status != HM2_VAL_OK) return;

    const LauncherStrings *s = cur_str(app);
    char exe_path[HM2_MAX_PATH];
    snprintf(exe_path, sizeof(exe_path), "%s\\hm2_recomp.exe", app->root_dir);
    if (GetFileAttributesA(exe_path) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(app->hwnd, s->err_no_exe, s->err_title, MB_ICONERROR);
        return;
    }

    char cmd[HM2_MAX_PATH + 32];
    snprintf(cmd, sizeof(cmd), "\"%s\"", exe_path);

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof(si));
    memset(&pi, 0, sizeof(pi));
    si.cb = sizeof(si);

    if (CreateProcessA(exe_path, cmd, NULL, NULL, FALSE, 0, NULL, app->root_dir, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(app->hwnd, s->err_launch_fail, s->err_title, MB_ICONERROR);
    }
}

static HWND mk_ctrl(const wchar_t *cls, const wchar_t *txt, DWORD style,
                    int x, int y, int w, int h, HWND parent, int id, HFONT font) {
    HWND hw = CreateWindowExW(0, cls, txt, WS_CHILD | WS_VISIBLE | style,
                              x, y, w, h, parent, (HMENU)(intptr_t)id, GetModuleHandleW(NULL), NULL);
    if (hw && font) SendMessageW(hw, WM_SETFONT, (WPARAM)font, TRUE);
    return hw;
}

static void populate_launcher_controls(LauncherApp *app) {
    HWND hw = app->hwnd;
    HFONT fui = app->f_ui, fb = app->f_bold;

    /* 1. Original Game Integrity Group */
    app->grp_integrity = mk_ctrl(L"BUTTON", L"", BS_GROUPBOX, 18, 78, 844, 108, hw, 0, fb);
    app->lbl_status = mk_ctrl(L"STATIC", cur_str(app)->lbl_checking, SS_LEFT, 32, 102, 620, 72, hw, 0, fui);
    app->btn_verify = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 666, 102, 182, 32, hw, ID_BTN_VERIFY, fb);
    app->btn_open_gamedir = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 666, 140, 182, 30, hw, ID_BTN_OPEN_GAMEDIR, fui);

    /* 2. Display & Graphics API Group */
    app->grp_video = mk_ctrl(L"BUTTON", L"", BS_GROUPBOX, 18, 196, 490, 288, hw, 0, fb);

    app->lbl_api = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 226, 145, 22, hw, 0, fui);
    app->cmb_api = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 185, 222, 305, 200, hw, ID_CMB_API, fui);

    app->lbl_res_preset = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 262, 145, 22, hw, 0, fui);
    app->cmb_res = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 185, 258, 305, 220, hw, ID_CMB_RES_PRESET, fui);

    app->lbl_res_custom = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 298, 145, 22, hw, 0, fui);
    wchar_t wbuf[32], hbuf[32];
    _snwprintf(wbuf, 31, L"%d", app->cfg.width);
    _snwprintf(hbuf, 31, L"%d", app->cfg.height);
    app->edt_w = mk_ctrl(L"EDIT", wbuf, WS_BORDER | ES_NUMBER | ES_CENTER, 185, 295, 72, 24, hw, ID_EDT_WIDTH, fui);
    mk_ctrl(L"STATIC", L"x", SS_CENTER, 262, 298, 18, 22, hw, 0, fui);
    app->edt_h = mk_ctrl(L"EDIT", hbuf, WS_BORDER | ES_NUMBER | ES_CENTER, 284, 295, 72, 24, hw, ID_EDT_HEIGHT, fui);

    app->chk_vsync = mk_ctrl(L"BUTTON", L"", BS_AUTOCHECKBOX, 376, 296, 114, 24, hw, ID_CHK_VSYNC, fui);
    SendMessageW(app->chk_vsync, BM_SETCHECK, app->cfg.vsync ? BST_CHECKED : BST_UNCHECKED, 0);

    app->lbl_winmode = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 334, 145, 22, hw, 0, fui);
    app->cmb_winmode = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 185, 330, 305, 160, hw, ID_CMB_WINMODE, fui);

    app->lbl_aspect = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 370, 145, 22, hw, 0, fui);
    app->cmb_aspect = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 185, 366, 305, 180, hw, ID_CMB_ASPECT, fui);

    app->lbl_hudscale = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 406, 115, 22, hw, 0, fui);
    app->cmb_hudscale = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 150, 402, 130, 180, hw, ID_CMB_HUDSCALE, fui);

    app->lbl_fps = mk_ctrl(L"STATIC", L"", SS_LEFT, 294, 406, 92, 22, hw, 0, fui);
    app->cmb_fps = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 388, 402, 102, 160, hw, ID_CMB_FPS, fui);

    app->lbl_volume = mk_ctrl(L"STATIC", L"", SS_LEFT, 32, 444, 115, 22, hw, 0, fui);
    app->sld_volume = mk_ctrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 150, 440, 272, 26, hw, ID_SLD_VOLUME, fui);
    SendMessageW(app->sld_volume, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
    SendMessageW(app->sld_volume, TBM_SETTICFREQ, 10, 0);
    int init_vol = app->cfg.master_volume;
    if (init_vol < 0) init_vol = 0;
    if (init_vol > 100) init_vol = 100;
    SendMessageW(app->sld_volume, TBM_SETPOS, TRUE, init_vol);
    wchar_t vbuf[16];
    _snwprintf(vbuf, 15, L"%d%%", init_vol);
    app->lbl_volval = mk_ctrl(L"STATIC", vbuf, SS_RIGHT, 430, 444, 60, 22, hw, ID_LBL_VOLVAL, fb);

    /* 3. Localization (Launcher + Game) & Non-Destructive Mod Overlay Group */
    app->grp_lang_mods = mk_ctrl(L"BUTTON", L"", BS_GROUPBOX, 522, 196, 340, 288, hw, 0, fb);

    app->lbl_launcher_lang = mk_ctrl(L"STATIC", L"", SS_LEFT, 536, 224, 110, 22, hw, 0, fui);
    app->cmb_launcher_lang = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 650, 220, 198, 200, hw, ID_CMB_LAUNCHER_LANG, fui);
    for (int i = 0; i < LAUNCHER_UI_LANG_COUNT; ++i) {
        SendMessageW(app->cmb_launcher_lang, CB_ADDSTRING, 0, (LPARAM)k_ui_lang_labels[i]);
    }
    SendMessageW(app->cmb_launcher_lang, CB_SETCURSEL, ui_lang_index_from_id(app->cfg.launcher_language), 0);

    app->lbl_game_lang = mk_ctrl(L"STATIC", L"", SS_LEFT, 536, 256, 110, 22, hw, 0, fui);
    app->cmb_lang = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 650, 252, 198, 220, hw, ID_CMB_LANG, fui);
    for (int i = 0; i < HM2_LANG_COUNT; ++i) {
        wchar_t wlang[128] = {0};
        MultiByteToWideChar(CP_UTF8, 0, hm2_lang_native_name((Hm2LangId)i), -1, wlang, 127);
        SendMessageW(app->cmb_lang, CB_ADDSTRING, 0, (LPARAM)wlang);
    }
    SendMessageW(app->cmb_lang, CB_SETCURSEL, (WPARAM)app->cfg.language, 0);

    app->btn_open_locales = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 536, 286, 312, 26, hw, ID_BTN_OPEN_LOCALES, fui);

    app->lbl_mods = mk_ctrl(L"STATIC", L"", SS_LEFT, 536, 318, 312, 20, hw, 0, fui);
    app->lst_mods = mk_ctrl(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY, 536, 340, 312, 98, hw, ID_LST_MODS, fui);
    app->btn_mod_toggle   = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 536, 444, 84, 28, hw, ID_BTN_MOD_TOGGLE, fui);
    mk_ctrl(L"BUTTON", L"\x25B2", BS_PUSHBUTTON, 624, 444, 34, 28, hw, ID_BTN_MOD_UP, fui);
    mk_ctrl(L"BUTTON", L"\x25BC", BS_PUSHBUTTON, 662, 444, 34, 28, hw, ID_BTN_MOD_DOWN, fui);
    app->btn_mod_refresh  = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 700, 444, 72, 28, hw, ID_BTN_MOD_REFRESH, fui);
    app->btn_open_modsdir = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 776, 444, 72, 28, hw, ID_BTN_OPEN_MODSDIR, fui);

    /* 4. Bottom Action Bar (Launcher only configures and launches the playable game) */
    app->btn_gamepad = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 18, 498, 210, 46, hw, ID_BTN_GAMEPAD, fb);
    app->btn_save    = mk_ctrl(L"BUTTON", L"", BS_PUSHBUTTON, 238, 498, 170, 46, hw, ID_BTN_SAVE, fui);
    app->btn_launch  = mk_ctrl(L"BUTTON", L"", BS_DEFPUSHBUTTON, 418, 498, 444, 46, hw, ID_BTN_LAUNCH, fb);

    apply_launcher_language(app);
}

/* ============================================================================
 * Gamepad Configuration Modal Dialog (Xbox / PlayStation / Generic HID)
 * ============================================================================ */
typedef struct GamepadDlgState {
    HWND             hwnd;
    HWND             lbl_status;
    HWND             chk_enable;
    HWND             cmb_profile;
    HWND             sld_sens;
    HWND             lbl_sens_val;
    HWND             sld_dead;
    HWND             lbl_dead_val;
    HWND             chk_invy;
    HWND             cmb_binds[HM2_GP_BTN_COUNT];
    Hm2GamepadConfig work;
    bool             saved;
    bool             done;
} GamepadDlgState;

static GamepadDlgState g_gpdlg;

static void gp_dlg_refresh_status(void) {
    char name[128] = {0};
    Hm2GamepadProfile prof = HM2_GP_PROFILE_AUTO;
    wchar_t wbuf[256] = {0};
    if (hm2_gamepad_detect_connected(name, sizeof(name), &prof)) {
        wchar_t wname[128] = {0};
        MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 127);
        const wchar_t *pstr = (prof == HM2_GP_PROFILE_XBOX) ? L"Xbox"
                            : (prof == HM2_GP_PROFILE_PLAYSTATION) ? L"PlayStation"
                            : L"Gen\x00E9rico HID";
        _snwprintf(wbuf, 255, L"Conectado: %ls [%ls]", wname, pstr);
    } else {
        _snwprintf(wbuf, 255, L"Status: Nenhum controle detectado (conecte USB/Bluetooth e clique em Detectar)");
    }
    SetWindowTextW(g_gpdlg.lbl_status, wbuf);
}

static void gp_dlg_load_controls(const Hm2GamepadConfig *gp) {
    SendMessageW(g_gpdlg.chk_enable, BM_SETCHECK, gp->enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_gpdlg.cmb_profile, CB_SETCURSEL, (WPARAM)gp->profile, 0);

    int sens_i = (int)(gp->sensitivity * 2.0f + 0.5f); /* 8..64 -> 4.0..32.0 */
    if (sens_i < 8) sens_i = 8;
    if (sens_i > 64) sens_i = 64;
    SendMessageW(g_gpdlg.sld_sens, TBM_SETPOS, TRUE, sens_i);
    wchar_t sb[32];
    _snwprintf(sb, 31, L"%.1f", sens_i * 0.5f);
    SetWindowTextW(g_gpdlg.lbl_sens_val, sb);

    int dead_i = (int)(gp->deadzone * 100.0f + 0.5f); /* 5..35 -> 0.05..0.35 */
    if (dead_i < 5) dead_i = 5;
    if (dead_i > 35) dead_i = 35;
    SendMessageW(g_gpdlg.sld_dead, TBM_SETPOS, TRUE, dead_i);
    wchar_t db[32];
    _snwprintf(db, 31, L"%d%%", dead_i);
    SetWindowTextW(g_gpdlg.lbl_dead_val, db);

    SendMessageW(g_gpdlg.chk_invy, BM_SETCHECK, gp->invert_y ? BST_CHECKED : BST_UNCHECKED, 0);

    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        int aidx = hm2_gamepad_find_action_index(gp->bind_dik[i], gp->bind_mouse[i]);
        SendMessageW(g_gpdlg.cmb_binds[i], CB_SETCURSEL, (WPARAM)aidx, 0);
    }
}

static void gp_dlg_pull_controls(Hm2GamepadConfig *gp) {
    gp->enabled = (SendMessageW(g_gpdlg.chk_enable, BM_GETCHECK, 0, 0) == BST_CHECKED);
    int psel = (int)SendMessageW(g_gpdlg.cmb_profile, CB_GETCURSEL, 0, 0);
    gp->profile = (psel >= 0 && psel <= 3) ? (Hm2GamepadProfile)psel : HM2_GP_PROFILE_AUTO;
    gp->sensitivity = (float)SendMessageW(g_gpdlg.sld_sens, TBM_GETPOS, 0, 0) * 0.5f;
    gp->deadzone    = (float)SendMessageW(g_gpdlg.sld_dead, TBM_GETPOS, 0, 0) * 0.01f;
    gp->invert_y    = (SendMessageW(g_gpdlg.chk_invy, BM_GETCHECK, 0, 0) == BST_CHECKED);

    int opt_count = 0;
    const Hm2GamepadActionOption *opts = hm2_gamepad_action_options(&opt_count);
    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        int sel = (int)SendMessageW(g_gpdlg.cmb_binds[i], CB_GETCURSEL, 0, 0);
        if (sel >= 0 && sel < opt_count) {
            gp->bind_dik[i]   = opts[sel].dik;
            gp->bind_mouse[i] = opts[sel].mouse_btn;
        }
    }
}

static LRESULT CALLBACK gp_dlg_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wp;
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(28, 32, 38));
            return (LRESULT)g_lapp.br_bg;
        }
        case WM_HSCROLL: {
            if ((HWND)lp == g_gpdlg.sld_sens) {
                int v = (int)SendMessageW(g_gpdlg.sld_sens, TBM_GETPOS, 0, 0);
                wchar_t sb[32];
                _snwprintf(sb, 31, L"%.1f", v * 0.5f);
                SetWindowTextW(g_gpdlg.lbl_sens_val, sb);
            } else if ((HWND)lp == g_gpdlg.sld_dead) {
                int v = (int)SendMessageW(g_gpdlg.sld_dead, TBM_GETPOS, 0, 0);
                wchar_t db[32];
                _snwprintf(db, 31, L"%d%%", v);
                SetWindowTextW(g_gpdlg.lbl_dead_val, db);
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            if (id == ID_GP_BTN_DETECT) {
                gp_dlg_refresh_status();
                return 0;
            } else if (id == ID_GP_BTN_RESET) {
                hm2_gamepad_config_defaults(&g_gpdlg.work);
                gp_dlg_load_controls(&g_gpdlg.work);
                return 0;
            } else if (id == ID_GP_BTN_OK) {
                gp_dlg_pull_controls(&g_gpdlg.work);
                g_gpdlg.saved = true;
                g_gpdlg.done  = true;
                DestroyWindow(hwnd);
                PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
                return 0;
            } else if (id == ID_GP_BTN_CANCEL) {
                g_gpdlg.saved = false;
                g_gpdlg.done  = true;
                DestroyWindow(hwnd);
                PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            g_gpdlg.saved = false;
            g_gpdlg.done  = true;
            DestroyWindow(hwnd);
            PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void run_gamepad_config_dialog(LauncherApp *app) {
    memset(&g_gpdlg, 0, sizeof(g_gpdlg));
    g_gpdlg.work = app->cfg.gamepad;

    HINSTANCE hInst = GetModuleHandleW(NULL);
    static bool s_cls_reg = false;
    if (!s_cls_reg) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = gp_dlg_wndproc;
        wc.hInstance     = hInst;
        wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = app->br_bg;
        wc.lpszClassName = L"Hm2GamepadCfgDlg";
        RegisterClassExW(&wc);
        s_cls_reg = true;
    }

    RECT rc = { 0, 0, 780, 540 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&rc, style, FALSE);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    EnableWindow(app->hwnd, FALSE);
    HWND hw = CreateWindowExW(0, L"Hm2GamepadCfgDlg",
                              L"Configura\x00E7\x00E3o de Controles (Xbox / PlayStation / Gen\x00E9rico)",
                              style, sx, sy, ww, wh, app->hwnd, NULL, hInst, NULL);
    g_gpdlg.hwnd = hw;
    HFONT fui = app->f_ui, fb = app->f_bold;

    g_gpdlg.lbl_status = mk_ctrl(L"STATIC", L"", SS_LEFT, 18, 16, 600, 24, hw, 0, fb);
    mk_ctrl(L"BUTTON", L"Detectar", BS_PUSHBUTTON, 632, 12, 130, 28, hw, ID_GP_BTN_DETECT, fui);

    g_gpdlg.chk_enable = mk_ctrl(L"BUTTON", L"Ativar suporte a controles f\x00EDsicos (Xbox / PlayStation / Gen\x00E9rico)",
                                 BS_AUTOCHECKBOX, 18, 48, 430, 24, hw, ID_GP_CHK_ENABLE, fb);
    g_gpdlg.chk_invy   = mk_ctrl(L"BUTTON", L"Inverter Eixo Y da C\x00E2mera",
                                 BS_AUTOCHECKBOX, 470, 48, 280, 24, hw, ID_GP_CHK_INVY, fui);

    mk_ctrl(L"STATIC", L"Perfil:", SS_LEFT, 18, 84, 65, 22, hw, 0, fui);
    g_gpdlg.cmb_profile = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 86, 80, 220, 140, hw, ID_GP_CMB_PROFILE, fui);
    SendMessageW(g_gpdlg.cmb_profile, CB_ADDSTRING, 0, (LPARAM)L"Autom\x00E1tico (Auto)");
    SendMessageW(g_gpdlg.cmb_profile, CB_ADDSTRING, 0, (LPARAM)L"Xbox (XInput)");
    SendMessageW(g_gpdlg.cmb_profile, CB_ADDSTRING, 0, (LPARAM)L"PlayStation (DS4/DualSense)");
    SendMessageW(g_gpdlg.cmb_profile, CB_ADDSTRING, 0, (LPARAM)L"Gen\x00E9rico HID / USB");

    mk_ctrl(L"STATIC", L"Sensibilidade:", SS_LEFT, 322, 84, 92, 22, hw, 0, fui);
    g_gpdlg.sld_sens = mk_ctrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 416, 80, 120, 24, hw, ID_GP_SLD_SENS, fui);
    SendMessageW(g_gpdlg.sld_sens, TBM_SETRANGE, TRUE, MAKELPARAM(8, 64));
    g_gpdlg.lbl_sens_val = mk_ctrl(L"STATIC", L"15.5", SS_LEFT, 540, 84, 40, 22, hw, 0, fb);

    mk_ctrl(L"STATIC", L"Deadzone:", SS_LEFT, 586, 84, 68, 22, hw, 0, fui);
    g_gpdlg.sld_dead = mk_ctrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_AUTOTICKS, 654, 80, 74, 24, hw, ID_GP_SLD_DEAD, fui);
    SendMessageW(g_gpdlg.sld_dead, TBM_SETRANGE, TRUE, MAKELPARAM(5, 35));
    g_gpdlg.lbl_dead_val = mk_ctrl(L"STATIC", L"18%", SS_LEFT, 730, 84, 38, 22, hw, 0, fb);

    mk_ctrl(L"BUTTON", L" Mapeamento de Bot\x00F5" L"es (16 Bot\x00F5" L"es Remape\x00E1veis) ", BS_GROUPBOX, 14, 118, 752, 356, hw, 0, fb);

    int opt_count = 0;
    const Hm2GamepadActionOption *opts = hm2_gamepad_action_options(&opt_count);
    for (int i = 0; i < HM2_GP_BTN_COUNT; ++i) {
        int col = (i < 8) ? 0 : 1;
        int row = (i < 8) ? i : (i - 8);
        int x0  = (col == 0) ? 26 : 398;
        int y0  = 146 + row * 40;
        wchar_t wlbl[128] = {0};
        MultiByteToWideChar(CP_UTF8, 0, hm2_gamepad_slot_label(i), -1, wlbl, 127);
        mk_ctrl(L"STATIC", wlbl, SS_LEFT, x0, y0 + 3, 165, 22, hw, 0, fui);
        HWND cb = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, x0 + 168, y0, 186, 220, hw, ID_GP_CMB_BIND_BASE + i, fui);
        for (int j = 0; j < opt_count; ++j) {
            wchar_t wopt[128] = {0};
            MultiByteToWideChar(CP_UTF8, 0, opts[j].label, -1, wopt, 127);
            SendMessageW(cb, CB_ADDSTRING, 0, (LPARAM)wopt);
        }
        g_gpdlg.cmb_binds[i] = cb;
    }

    mk_ctrl(L"BUTTON", L"Restaurar Padr\x00E3o", BS_PUSHBUTTON, 18, 488, 165, 36, hw, ID_GP_BTN_RESET, fui);
    mk_ctrl(L"BUTTON", L"Cancelar", BS_PUSHBUTTON, 486, 488, 126, 36, hw, ID_GP_BTN_CANCEL, fui);
    mk_ctrl(L"BUTTON", L"Salvar Controle", BS_DEFPUSHBUTTON, 622, 488, 140, 36, hw, ID_GP_BTN_OK, fb);

    gp_dlg_refresh_status();
    gp_dlg_load_controls(&g_gpdlg.work);

    ShowWindow(hw, SW_SHOW);
    UpdateWindow(hw);

    MSG msg;
    while (!g_gpdlg.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    EnableWindow(app->hwnd, TRUE);
    SetForegroundWindow(app->hwnd);

    if (g_gpdlg.saved) {
        app->cfg.gamepad = g_gpdlg.work;
        pull_ui_into_config(app);
        hm2_config_save(&app->cfg, app->cfg_path);
    }
}

/* ============================================================================
 * First-Run Launcher Language Picker Modal (Shown Only Before First Selection)
 * ============================================================================ */
typedef struct PickerState {
    HWND      hwnd;
    HWND      lbl_prompt;
    HWND      cmb_lang;
    HWND      btn_ok;
    int       sel_idx;
    bool      confirmed;
    bool      done;
} PickerState;

static PickerState g_pick;

static void picker_apply_preview(void) {
    int idx = g_pick.sel_idx;
    if (idx < 0 || idx >= LAUNCHER_UI_LANG_COUNT) idx = 0;
    const LauncherStrings *s = &k_ui_strings[idx];
    SetWindowTextW(g_pick.hwnd, s->pick_title);
    SetWindowTextW(g_pick.lbl_prompt, s->pick_prompt);
    SetWindowTextW(g_pick.btn_ok, s->pick_btn_ok);
}

static LRESULT CALLBACK picker_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT banner = { 0, 0, 420, 48 };
            FillRect(hdc, &banner, g_lapp.br_banner);
            RECT accent = { 0, 46, 420, 50 };
            HBRUSH br_red = CreateSolidBrush(RGB(200, 30, 38));
            FillRect(hdc, &accent, br_red);
            DeleteObject(br_red);
            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, g_lapp.f_bold);
            SetTextColor(hdc, RGB(248, 249, 252));
            const wchar_t *hdr = L"HITMAN 2: SILENT ASSASSIN \x2014 LAUNCHER";
            TextOutW(hdc, 18, 15, hdr, (int)wcslen(hdr));
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wp;
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(28, 32, 38));
            return (LRESULT)g_lapp.br_bg;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == ID_PICK_CMB_LANG && code == CBN_SELCHANGE) {
                g_pick.sel_idx = (int)SendMessageW(g_pick.cmb_lang, CB_GETCURSEL, 0, 0);
                picker_apply_preview();
            } else if (id == ID_PICK_BTN_OK || id == IDOK) {
                g_pick.sel_idx = (int)SendMessageW(g_pick.cmb_lang, CB_GETCURSEL, 0, 0);
                g_pick.confirmed = true;
                g_pick.done = true;
                DestroyWindow(hwnd);
                PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
            } else if (id == IDCANCEL) {
                g_pick.confirmed = false;
                g_pick.done = true;
                DestroyWindow(hwnd);
                PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
            }
            return 0;
        }
        case WM_CLOSE:
            g_pick.confirmed = false;
            g_pick.done = true;
            DestroyWindow(hwnd);
            PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool run_first_time_language_picker(HINSTANCE hInst) {
    memset(&g_pick, 0, sizeof(g_pick));
    /* Default selection to English (0), or match existing game language if supported */
    g_pick.sel_idx = ui_lang_index_from_id(g_lapp.cfg.language);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = picker_wndproc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_lapp.br_bg;
    wc.lpszClassName = L"Hm2LauncherLangPicker";
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, 390, 195 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&rc, style, FALSE);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    g_pick.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Select Launcher Language",
                                  style, sx, sy, ww, wh, NULL, NULL, hInst, NULL);
    g_pick.lbl_prompt = mk_ctrl(L"STATIC", L"", SS_LEFT, 22, 66, 346, 24, g_pick.hwnd, 0, g_lapp.f_ui);
    g_pick.cmb_lang   = mk_ctrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                                22, 96, 346, 180, g_pick.hwnd, ID_PICK_CMB_LANG, g_lapp.f_ui);
    for (int i = 0; i < LAUNCHER_UI_LANG_COUNT; ++i) {
        SendMessageW(g_pick.cmb_lang, CB_ADDSTRING, 0, (LPARAM)k_ui_lang_labels[i]);
    }
    SendMessageW(g_pick.cmb_lang, CB_SETCURSEL, g_pick.sel_idx, 0);
    g_pick.btn_ok = mk_ctrl(L"BUTTON", L"", BS_DEFPUSHBUTTON | WS_TABSTOP,
                            115, 140, 160, 36, g_pick.hwnd, ID_PICK_BTN_OK, g_lapp.f_bold);
    picker_apply_preview();

    ShowWindow(g_pick.hwnd, SW_SHOW);
    UpdateWindow(g_pick.hwnd);
    SetFocus(g_pick.cmb_lang);

    MSG msg;
    while (!g_pick.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(g_pick.hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_pick.confirmed && g_pick.sel_idx >= 0 && g_pick.sel_idx < LAUNCHER_UI_LANG_COUNT) {
        g_lapp.cfg.launcher_language = k_ui_lang_ids[g_pick.sel_idx];
        g_lapp.cfg.launcher_language_set = true;
        hm2_config_save(&g_lapp.cfg, g_lapp.cfg_path);
        return true;
    }
    return false;
}

/* ============================================================================
 * Main Launcher Window Procedure
 * ============================================================================ */
static LRESULT CALLBACK launcher_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            const LauncherStrings *s = cur_str(&g_lapp);
            RECT banner = { 0, 0, 900, 68 };
            FillRect(hdc, &banner, g_lapp.br_banner);
            RECT accent = { 0, 66, 900, 70 };
            HBRUSH br_red = CreateSolidBrush(RGB(200, 30, 38));
            FillRect(hdc, &accent, br_red);
            DeleteObject(br_red);

            SetBkMode(hdc, TRANSPARENT);
            SelectObject(hdc, g_lapp.f_title);
            SetTextColor(hdc, RGB(248, 249, 252));
            TextOutW(hdc, 20, 12, s->banner_title, (int)wcslen(s->banner_title));

            SelectObject(hdc, g_lapp.f_sub);
            SetTextColor(hdc, RGB(205, 210, 222));
            TextOutW(hdc, 22, 42, s->banner_sub, (int)wcslen(s->banner_sub));
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wp;
            SetBkMode(hdc, TRANSPARENT);
            if ((HWND)lp == g_lapp.lbl_status) {
                if (g_lapp.val.status == HM2_VAL_OK) SetTextColor(hdc, RGB(20, 115, 45));
                else SetTextColor(hdc, RGB(175, 28, 32));
            } else {
                SetTextColor(hdc, RGB(28, 32, 38));
            }
            return (LRESULT)g_lapp.br_bg;
        }
        case WM_HSCROLL: {
            if ((HWND)lp == g_lapp.sld_volume) {
                int vol = (int)SendMessageW(g_lapp.sld_volume, TBM_GETPOS, 0, 0);
                wchar_t vbuf[16];
                _snwprintf(vbuf, 15, L"%d%%", vol);
                SetWindowTextW(g_lapp.lbl_volval, vbuf);
            }
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wp);
            int code = HIWORD(wp);
            if (id == ID_CMB_RES_PRESET && code == CBN_SELCHANGE) {
                int s = (int)SendMessageW(g_lapp.cmb_res, CB_GETCURSEL, 0, 0);
                if (s >= 0 && s < 7) {
                    wchar_t wb[32], hb[32];
                    _snwprintf(wb, 31, L"%d", k_res_presets[s].w);
                    _snwprintf(hb, 31, L"%d", k_res_presets[s].h);
                    SetWindowTextW(g_lapp.edt_w, wb);
                    SetWindowTextW(g_lapp.edt_h, hb);
                }
            } else if (id == ID_CMB_LAUNCHER_LANG && code == CBN_SELCHANGE) {
                int sel = (int)SendMessageW(g_lapp.cmb_launcher_lang, CB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < LAUNCHER_UI_LANG_COUNT) {
                    g_lapp.cfg.launcher_language = k_ui_lang_ids[sel];
                    g_lapp.cfg.launcher_language_set = true;
                    apply_launcher_language(&g_lapp);
                    pull_ui_into_config(&g_lapp);
                    hm2_config_save(&g_lapp.cfg, g_lapp.cfg_path);
                }
            } else if (id == ID_BTN_VERIFY) {
                run_validation_and_update_ui(&g_lapp, true);
            } else if (id == ID_BTN_OPEN_GAMEDIR) {
                CreateDirectoryA(g_lapp.cfg.game_dir, NULL);
                ShellExecuteA(hwnd, "open", g_lapp.cfg.game_dir, NULL, NULL, SW_SHOWNORMAL);
            } else if (id == ID_BTN_OPEN_LOCALES) {
                CreateDirectoryA(g_lapp.cfg.locales_dir, NULL);
                ShellExecuteA(hwnd, "open", g_lapp.cfg.locales_dir, NULL, NULL, SW_SHOWNORMAL);
            } else if (id == ID_BTN_OPEN_MODSDIR) {
                CreateDirectoryA(g_lapp.cfg.mods_dir, NULL);
                ShellExecuteA(hwnd, "open", g_lapp.cfg.mods_dir, NULL, NULL, SW_SHOWNORMAL);
            } else if (id == ID_BTN_MOD_TOGGLE || (id == ID_LST_MODS && code == LBN_DBLCLK)) {
                int sel = (int)SendMessageW(g_lapp.lst_mods, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < g_lapp.cfg.mod_count) {
                    g_lapp.cfg.mods[sel].enabled = !g_lapp.cfg.mods[sel].enabled;
                    refresh_mods_listbox(&g_lapp);
                    SendMessageW(g_lapp.lst_mods, LB_SETCURSEL, sel, 0);
                }
            } else if (id == ID_BTN_MOD_UP) {
                int sel = (int)SendMessageW(g_lapp.lst_mods, LB_GETCURSEL, 0, 0);
                if (sel > 0 && sel < g_lapp.cfg.mod_count) {
                    Hm2ModEntry tmp = g_lapp.cfg.mods[sel - 1];
                    g_lapp.cfg.mods[sel - 1] = g_lapp.cfg.mods[sel];
                    g_lapp.cfg.mods[sel] = tmp;
                    refresh_mods_listbox(&g_lapp);
                    SendMessageW(g_lapp.lst_mods, LB_SETCURSEL, sel - 1, 0);
                }
            } else if (id == ID_BTN_MOD_DOWN) {
                int sel = (int)SendMessageW(g_lapp.lst_mods, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel + 1 < g_lapp.cfg.mod_count) {
                    Hm2ModEntry tmp = g_lapp.cfg.mods[sel + 1];
                    g_lapp.cfg.mods[sel + 1] = g_lapp.cfg.mods[sel];
                    g_lapp.cfg.mods[sel] = tmp;
                    refresh_mods_listbox(&g_lapp);
                    SendMessageW(g_lapp.lst_mods, LB_SETCURSEL, sel + 1, 0);
                }
            } else if (id == ID_BTN_MOD_REFRESH) {
                hm2_config_scan_mods(&g_lapp.cfg);
                refresh_mods_listbox(&g_lapp);
            } else if (id == ID_BTN_GAMEPAD) {
                run_gamepad_config_dialog(&g_lapp);
            } else if (id == ID_BTN_SAVE) {
                const LauncherStrings *s = cur_str(&g_lapp);
                pull_ui_into_config(&g_lapp);
                hm2_config_save(&g_lapp.cfg, g_lapp.cfg_path);
                MessageBoxW(hwnd, s->msg_saved, s->msg_saved_title, MB_ICONINFORMATION | MB_OK);
            } else if (id == ID_BTN_LAUNCH) {
                launch_recomp_binary(&g_lapp);
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nShowCmd) {
    (void)hPrev; (void)nShowCmd;
    SetProcessDPIAware();

    memset(&g_lapp, 0, sizeof(g_lapp));
    get_root_dir(g_lapp.root_dir);
    hm2_config_init_defaults(&g_lapp.cfg, g_lapp.root_dir);
    snprintf(g_lapp.cfg_path, sizeof(g_lapp.cfg_path), "%s\\hm2_config.ini", g_lapp.cfg.userdata_dir);
    hm2_config_load(&g_lapp.cfg, g_lapp.cfg_path);

    /* CLI Verification Mode for Automated Testing (e.g. testing empty game_files/ warning vs valid hash) */
    if (lpCmdLine && strstr(lpCmdLine, "--verify-cli")) {
        const char *p = strstr(lpCmdLine, "--verify-cli") + 12;
        while (*p == ' ') p++;
        char target_dir[HM2_MAX_PATH];
        if (*p == '"') {
            p++;
            size_t i = 0;
            while (p[i] && p[i] != '"' && i + 1 < sizeof(target_dir)) { target_dir[i] = p[i]; i++; }
            target_dir[i] = '\0';
        } else if (*p) {
            snprintf(target_dir, sizeof(target_dir), "%s", p);
        } else {
            snprintf(target_dir, sizeof(target_dir), "%s", g_lapp.cfg.game_dir);
        }
        Hm2ValidationReport rep;
        Hm2ValidationStatus st = hm2_validate_game_files(target_dir, &rep);
        CreateDirectoryA(g_lapp.cfg.userdata_dir, NULL);
        char out_log[HM2_MAX_PATH];
        snprintf(out_log, sizeof(out_log), "%s\\launcher_verify_last.txt", g_lapp.cfg.userdata_dir);
        FILE *f = fopen(out_log, "wb");
        if (f) {
            fprintf(f, "STATUS=%d\nEDITION=%s\nSHA256=%s\nSCENES=%d\n%s\n",
                    (int)st, rep.detected_edition, rep.exe_sha256, rep.scene_zip_count, rep.summary);
            fclose(f);
        }
        return (int)st;
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    g_lapp.f_title   = CreateFontW(-22, 0, 0, 0, FW_BOLD,     FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_lapp.f_sub     = CreateFontW(-13, 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_lapp.f_ui      = CreateFontW(-14, 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_lapp.f_bold    = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_lapp.br_bg     = CreateSolidBrush(RGB(242, 244, 248));
    g_lapp.br_banner = CreateSolidBrush(RGB(20, 22, 28));

    /* First-run modal language picker: shown ONLY if launcher_language is not yet saved in hm2_config.ini */
    if (!g_lapp.cfg.launcher_language_set) {
        if (!run_first_time_language_picker(hInst)) {
            DeleteObject(g_lapp.f_title);
            DeleteObject(g_lapp.f_sub);
            DeleteObject(g_lapp.f_ui);
            DeleteObject(g_lapp.f_bold);
            DeleteObject(g_lapp.br_bg);
            DeleteObject(g_lapp.br_banner);
            return 0;
        }
    }

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = launcher_wndproc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = g_lapp.br_bg;
    wc.lpszClassName = L"Hm2LauncherWndClass";
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, 880, 564 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    g_lapp.hwnd = CreateWindowExW(0, wc.lpszClassName, cur_str(&g_lapp)->win_title,
                                  style, sx, sy, ww, wh, NULL, NULL, hInst, NULL);
    populate_launcher_controls(&g_lapp);
    ShowWindow(g_lapp.hwnd, SW_SHOW);
    UpdateWindow(g_lapp.hwnd);

    /* Automatically check game_files/ on boot and warn clearly if empty or incomplete! */
    run_validation_and_update_ui(&g_lapp, true);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(g_lapp.f_title);
    DeleteObject(g_lapp.f_sub);
    DeleteObject(g_lapp.f_ui);
    DeleteObject(g_lapp.f_bold);
    DeleteObject(g_lapp.br_bg);
    DeleteObject(g_lapp.br_banner);
    return 0;
}
