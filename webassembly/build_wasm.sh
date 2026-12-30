#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# build_wasm.sh — Recompilador & Build WebAssembly (Emscripten + WebGL2 + WebAudio + Mod SDK v2.0) para Linux
#
# Uso:
#   ./build_wasm.sh                  # Compila web/hm2_recomp.js + hm2_recomp.wasm (com suporte a mods .wasm)
#   ./build_wasm.sh --recomp         # Gera src/recomp/gen/*.c a partir de game_files/hitman2.exe antes de compilar
#   ./build_wasm.sh --no-dlopen      # Desativa MAIN_MODULE=2 (gera .wasm menor; overrides VFS/locales continuam ativos)
#   ./build_wasm.sh --install-emsdk  # Instala e ativa o Emscripten SDK em ~/emsdk automaticamente
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

DO_RECOMP=0
ENABLE_DLOPEN=1
INSTALL_EMSDK=0

for arg in "$@"; do
  case "$arg" in
    --recomp)        DO_RECOMP=1 ;;
    --no-dlopen)     ENABLE_DLOPEN=0 ;;
    --install-emsdk) INSTALL_EMSDK=1 ;;
    -h|--help)
      echo "Uso: ./build_wasm.sh [--recomp] [--no-dlopen] [--install-emsdk]"
      exit 0
      ;;
  esac
done

if [[ "$INSTALL_EMSDK" -eq 1 ]]; then
  echo "[EMSDK] Instalando Emscripten SDK em \$HOME/emsdk..."
  if [[ ! -d "$HOME/emsdk" ]]; then
    git clone https://github.com/emscripten-core/emsdk.git "$HOME/emsdk"
  fi
  (cd "$HOME/emsdk" && ./emsdk install latest && ./emsdk activate latest)
fi

# Detecta emcc automaticamente no Linux
find_emcc() {
  if command -v emcc >/dev/null 2>&1; then return 0; fi
  for cand in "${EMSDK:-}/emsdk_env.sh" "$HOME/emsdk/emsdk_env.sh" "/opt/emsdk/emsdk_env.sh" "/usr/local/emsdk/emsdk_env.sh"; do
    if [[ -n "$cand" && -f "$cand" ]]; then
      # shellcheck disable=SC1090
      source "$cand" >/dev/null 2>&1
      if command -v emcc >/dev/null 2>&1; then return 0; fi
    fi
  done
  return 1
}

if ! find_emcc; then
  echo "[ERRO] Emscripten (emcc) nao encontrado no PATH nem em ~/emsdk." >&2
  echo "       Instale automaticamente com: ./build_wasm.sh --install-emsdk" >&2
  echo "       Ou instale manualmente: git clone https://github.com/emscripten-core/emsdk.git ~/emsdk && cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest" >&2
  exit 1
fi

echo "[WASM] Emscripten detectado: $(emcc --version | head -n 1)"

# Recompilacao estatica opcional (x86 -> C11) a partir do hitman2.exe do usuario (BYOG)
if [[ "$DO_RECOMP" -eq 1 ]]; then
  if [[ ! -f "$ROOT/game_files/hitman2.exe" ]]; then
    echo "[ERRO] --recomp requer game_files/hitman2.exe (BYOG)." >&2
    exit 1
  fi
  if [[ -f "$ROOT/tools/hm2_recompiler.py" ]]; then
    echo "[RECOMP] Executando recompilador estatico x86 -> C11..."
    python3 "$ROOT/tools/hm2_recompiler.py" --game-dir "$ROOT/game_files" --out-dir "$ROOT/src/recomp/gen"
  else
    echo "[AVISO] tools/hm2_recompiler.py nao encontrado; usando interpretador x86 ou gen/ existente."
  fi
fi

OBJ_DIR="$ROOT/build_wasm/obj"
WEB_DIR="$ROOT/web"
WEB_LOC="$WEB_DIR/locales"
mkdir -p "$OBJ_DIR" "$WEB_DIR" "$WEB_LOC"

CORE_SOURCES=(
  "src/platform/hm2_platform_posix.c"
  "src/common/hm2_sha256.c"
  "src/common/hm2_config.c"
  "src/common/hm2_mod_hooks.c"
  "src/vfs/hm2_vfs.c"
  "src/formats/hm2_formats.c"
  "src/i18n/hm2_i18n.c"
  "src/audio/hm2_audio.c"
  "src/audio/hm2_dsound_webaudio.c"
  "src/render/hm2_gfx_common.c"
  "src/render/hm2_gfx_webgl2.c"
  "src/bridge/hm2_arena_rt.c"
  "src/bridge/hm2_gl1_webgl2.c"
  "src/bridge/hm2_wasm_bridge.c"
  "src/recomp/hm2_x86_core.c"
  "src/recomp/hm2_decompiled_core.c"
  "src/app/hm2_recomp_main.c"
)

shopt -s nullglob
GEN_FILES=("$ROOT"/src/recomp/gen/*.c)
shopt -u nullglob

if [[ "${#GEN_FILES[@]}" -eq 0 ]]; then
  CORE_SOURCES+=("src/recomp/hm2_recomp_stub_registry.c")
fi

MOD_CFLAGS=()
MOD_LDFLAGS=()
if [[ "$ENABLE_DLOPEN" -eq 1 ]]; then
  MOD_CFLAGS+=("-DHM2_WASM_MODS_DLOPEN=1" "-fPIC")
  MOD_LDFLAGS+=("-sMAIN_MODULE=2")
fi

OBJS=()
echo "[WASM] Compilando modulos core C11..."
for s in "${CORE_SOURCES[@]}"; do
  base="$(basename "$s" .c)"
  obj="$OBJ_DIR/${base}.o"
  OBJS+=("$obj")
  echo "  [EMCC] $s"
  emcc -std=gnu11 -O3 -pthread -DHM2_HAVE_PTHREADS=1 "${MOD_CFLAGS[@]}" \
    -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter \
    -I"$ROOT/include" -c "$ROOT/$s" -o "$obj"
done

if [[ "${#GEN_FILES[@]}" -gt 0 ]]; then
  JOBS="$(nproc 2>/dev/null || echo 4)"
  echo "[WASM] Compilando ${#GEN_FILES[@]} modulos estaticos em paralelo (${JOBS} threads)..."
  export ROOT OBJ_DIR ENABLE_DLOPEN
  printf '%s\n' "${GEN_FILES[@]}" | xargs -P "$JOBS" -I {} bash -c '
    f="$1"
    base="$(basename "$f" .c)"
    obj="$OBJ_DIR/${base}.o"
    extra=()
    if [[ "$ENABLE_DLOPEN" -eq 1 ]]; then extra+=("-fPIC"); fi
    echo "  [EMCC-GEN] ${base}.c"
    emcc -std=c11 -O2 -pthread -DHM2_HAVE_PTHREADS=1 "${extra[@]}" \
      -fno-strict-aliasing -Wno-unused-label -Wno-unused-parameter \
      -I"$ROOT/include" -c "$f" -o "$obj"
  ' _ {}
  for gf in "${GEN_FILES[@]}"; do
    base="$(basename "$gf" .c)"
    OBJS+=("$OBJ_DIR/${base}.o")
  done
fi

RSP_FILE="$OBJ_DIR/wasm_objs.rsp"
printf '"%s"\n' "${OBJS[@]}" > "$RSP_FILE"

echo "[WASM] Linkando web/hm2_recomp.js + hm2_recomp.wasm..."
emcc -O3 -pthread "@$RSP_FILE" -o "$WEB_DIR/hm2_recomp.js" \
  "${MOD_LDFLAGS[@]}" \
  -sPTHREAD_POOL_SIZE=12 \
  -sPROXY_TO_PTHREAD=1 \
  -sOFFSCREENCANVAS_SUPPORT=1 \
  -sOFFSCREENCANVASES_TO_PTHREAD="" \
  -sUSE_WEBGL2=1 \
  -sFULL_ES3=1 \
  -sALLOW_MEMORY_GROWTH=0 \
  -sINITIAL_MEMORY=640MB \
  -sSTACK_SIZE=8MB \
  -sDEFAULT_PTHREAD_STACK_SIZE=4MB \
  -sFORCE_FILESYSTEM=1 \
  -lidbfs.js \
  -sASSERTIONS=0 \
  -sGL_ASSERTIONS=0 \
  -sEXPORTED_RUNTIME_METHODS=ccall,cwrap,FS,IDBFS,callMain

cp -f "$ROOT"/locales/*.json "$WEB_LOC/" 2>/dev/null || true
echo "[OK] Build WebAssembly Linux concluida em $WEB_DIR"
echo "     Execute: python3 serve_web.py"
