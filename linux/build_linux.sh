#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build script for Hitman 2: Silent Assassin — Native Linux x86_64
# Compiles the launcher, runtime AND (when game_files/ is present) runs the
# full static x86->C11 recompiler with live compilation progress counter.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

BUILD_DIR="${SCRIPT_DIR}/build_linux"
OUT_BIN="${SCRIPT_DIR}/hm2_recomp"
LAUNCHER_BIN="${SCRIPT_DIR}/hm2_launcher"
CC="${CC:-gcc}"
JOBS="${JOBS:-$(nproc)}"
CFLAGS="-std=c11 -O2 -fno-strict-aliasing -pthread -D_GNU_SOURCE -Iinclude -Wall -Wno-unused-parameter -Wno-unused-function -Wno-format-truncation"
GEN_OPT="${GEN_OPT:--O1}"
GEN_CFLAGS="-std=c11 ${GEN_OPT} -fno-strict-aliasing -pthread -D_GNU_SOURCE -Iinclude -w"
LDFLAGS="-pthread -ldl -lm"

FORCE_RECOMP=0
ALLOW_STUB=0
for arg in "$@"; do
    case "$arg" in
        --recomp)     FORCE_RECOMP=1 ;;
        --allow-stub) ALLOW_STUB=1 ;;
    esac
done

mkdir -p "$BUILD_DIR"

find_recomp_python() {
    if python3 -c "import iced_x86" >/dev/null 2>&1; then
        echo "python3"
        return 0
    fi
    if [ -x "${SCRIPT_DIR}/.venv_recomp/bin/python3" ] && "${SCRIPT_DIR}/.venv_recomp/bin/python3" -c "import iced_x86" >/dev/null 2>&1; then
        echo "${SCRIPT_DIR}/.venv_recomp/bin/python3"
        return 0
    fi
    return 1
}

shopt -s nullglob
GEN_SOURCES=(src/recomp/gen/*.c)
shopt -u nullglob

HAS_GAME_FILES=0
if [ -f "game_files/hitman2.exe" ] && [ -f "game_files/RenderOpenGL.dll" ]; then
    HAS_GAME_FILES=1
fi

# Step 1: Run full static recompiler if src/recomp/gen/ is missing (or --recomp requested)
if [ "$FORCE_RECOMP" -eq 1 ] || [ ${#GEN_SOURCES[@]} -eq 0 ]; then
    if [ "$HAS_GAME_FILES" -eq 1 ]; then
        RECOMP_PY=""
        if ! RECOMP_PY="$(find_recomp_python)"; then
            echo "[HM2 LINUX] Dependência 'iced-x86' não encontrada. Tentando instalar em .venv_recomp..."
            if python3 -m venv "${SCRIPT_DIR}/.venv_recomp" >/dev/null 2>&1 && \
               "${SCRIPT_DIR}/.venv_recomp/bin/pip" install --quiet iced-x86; then
                RECOMP_PY="${SCRIPT_DIR}/.venv_recomp/bin/python3"
            elif command -v pip3 >/dev/null 2>&1 && pip3 install --user --break-system-packages iced-x86 >/dev/null 2>&1; then
                RECOMP_PY="python3"
            else
                echo "[HM2 LINUX] ERRO: não foi possível instalar 'iced-x86'."
                echo "            No Linux Mint/Ubuntu, rode: sudo apt install -y python3-venv python3-pip"
                echo "            e depois execute novamente: bash build_linux.sh"
                if [ "$ALLOW_STUB" -ne 1 ]; then
                    exit 1
                fi
            fi
        fi

        if [ -n "$RECOMP_PY" ]; then
            echo "[HM2 LINUX] Etapa 1/3 — Executando recompilador estático (hitman2.exe + RenderOpenGL.dll -> C11)..."
            "$RECOMP_PY" tools/recompiler/hm2_recomp_gen.py --game-dir game_files
            rm -f "${BUILD_DIR}"/src_recomp_gen_*.o "${BUILD_DIR}"/src_recomp_hm2_recomp_stub_registry.c.o
            shopt -s nullglob
            GEN_SOURCES=(src/recomp/gen/*.c)
            shopt -u nullglob
        fi
    else
        echo "[HM2 LINUX] AVISO: game_files/hitman2.exe ou RenderOpenGL.dll não encontrado."
        echo "            Copie seus arquivos originais do jogo para game_files/ e rode ./build_linux.sh novamente"
        echo "            para gerar a recompilação completa (sem lag)."
    fi
fi

SOURCES=(
    src/platform/hm2_platform_posix.c
    src/platform/hm2_sdl2_dyn.c
    src/common/hm2_sha256.c
    src/common/hm2_config.c
    src/common/hm2_gamepad.c
    src/common/hm2_mod_hooks.c
    src/app/hm2_recomp_main.c
    src/vfs/hm2_vfs.c
    src/formats/hm2_formats.c
    src/i18n/hm2_i18n.c
    src/audio/hm2_audio.c
    src/audio/hm2_dsound_linux.c
    src/render/hm2_gl1_linux.c
    src/bridge/hm2_arena_rt.c
    src/bridge/hm2_linux_bridge.c
    src/recomp/hm2_x86_core.c
    src/recomp/hm2_decompiled_core.c
)

if [ ${#GEN_SOURCES[@]} -gt 0 ]; then
    echo "[HM2 LINUX] Etapa 2/3 — Modo COMPLETO: incluindo ${#GEN_SOURCES[@]} módulos C11 recompilados."
    SOURCES+=("${GEN_SOURCES[@]}")
else
    echo "[HM2 LINUX] Etapa 2/3 — Modo STUB (interpretador lento): src/recomp/gen/ vazio."
    SOURCES+=(src/recomp/hm2_recomp_stub_registry.c)
fi

TOTAL=${#SOURCES[@]}
DONE=0
COMPILED=0
ACTIVE=0
START_TS=$(date +%s)
declare -A PID_FILE=()
OBJS=()

print_progress() {
    local label="$1"
    local pct=$(( DONE * 100 / TOTAL ))
    local bar_w=20
    local filled=$(( DONE * bar_w / TOTAL ))
    local empty=$(( bar_w - filled ))
    local bar
    bar="$(printf '%*s' "$filled" '' | tr ' ' '#')$(printf '%*s' "$empty" '' | tr ' ' '-')"
    local elapsed=$(( $(date +%s) - START_TS ))
    printf "[HM2 LINUX] [%s] %2d/%2d (%3d%%) | %3ds | %s\n" "$bar" "$DONE" "$TOTAL" "$pct" "$elapsed" "$label"
}

wait_one_job() {
    local finished_pid=""
    if ! wait -n -p finished_pid; then
        echo "[HM2 LINUX] ERRO durante a compilação! Verifique as mensagens acima."
        exit 1
    fi
    ACTIVE=$(( ACTIVE - 1 ))
    DONE=$(( DONE + 1 ))
    local fname="${PID_FILE[$finished_pid]:-ok}"
    unset "PID_FILE[$finished_pid]"
    print_progress "OK: $(basename "$fname")"
}

echo "[HM2 LINUX] Compilando ${TOTAL} arquivos com ${CC} (-j${JOBS})..."

for src in "${SOURCES[@]}"; do
    obj="${BUILD_DIR}/$(echo "$src" | tr '/' '_').o"
    OBJS+=("$obj")
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ]; then
        if [[ "$src" == src/recomp/gen/* ]]; then
            "$CC" $GEN_CFLAGS -c "$src" -o "$obj" &
        else
            "$CC" $CFLAGS -c "$src" -o "$obj" &
        fi
        pid=$!
        PID_FILE[$pid]="$src"
        ACTIVE=$(( ACTIVE + 1 ))
        COMPILED=$(( COMPILED + 1 ))
        if [ "$ACTIVE" -ge "$JOBS" ]; then
            wait_one_job
        fi
    else
        DONE=$(( DONE + 1 ))
        print_progress "CACHE: $(basename "$src")"
    fi
done

while [ "$ACTIVE" -gt 0 ]; do
    wait_one_job
done

TOTAL_TIME=$(( $(date +%s) - START_TS ))
echo "[HM2 LINUX] Etapa 3/3 — Linkando ${OUT_BIN} (compilados: ${COMPILED}, tempo: ${TOTAL_TIME}s)..."
"$CC" "${OBJS[@]}" -o "$OUT_BIN" $LDFLAGS
echo "[HM2 LINUX] Buildando launcher ${LAUNCHER_BIN}..."
"$CC" -std=c11 -O2 -D_GNU_SOURCE src/launcher/hm2_launcher_linux.c -o "$LAUNCHER_BIN"

# Build standalone independent Linux mod plugins in mods/*/src/*.c -> mods/<id>/<id>.so
for mod_dir in mods/*/; do
    [ -d "${mod_dir}src" ] || continue
    mod_id="$(basename "$mod_dir")"
    shopt -s nullglob
    mod_srcs=("${mod_dir}"src/*.c)
    shopt -u nullglob
    if [ ${#mod_srcs[@]} -gt 0 ]; then
        echo "[HM2 LINUX] Compilando plugin mod ${mod_id}.so..."
        "$CC" -std=c11 -O2 -shared -fPIC -D_GNU_SOURCE -Iinclude -Wall -Wno-unused-parameter \
            "${mod_srcs[@]}" -o "${mod_dir}${mod_id}.so" -lm
    fi
done

echo "[HM2 LINUX] Build succeeded: ${OUT_BIN} & ${LAUNCHER_BIN}"
