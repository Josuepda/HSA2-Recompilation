#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# build_mod_wasm.sh — Compila qualquer mod C11 (hm2_mod_api.h) para WebAssembly (.wasm SIDE_MODULE)
#
# O MESMO codigo-fonte C11 usado no Windows (.dll) e Linux (.so) compila direto para WebAssembly (.wasm)!
# Uso:
#   ./mods/build_mod_wasm.sh mods/noclip_alt/src/noclip_alt.c mods/noclip_alt/noclip_alt.wasm
set -euo pipefail

if [[ $# -lt 2 ]]; then
  echo "Uso: $0 <fonte_mod.c> <saida_mod.wasm> [flags_extras...]" >&2
  exit 1
fi

SRC="$1"
OUT="$2"
shift 2

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if ! command -v emcc >/dev/null 2>&1; then
  for cand in "${EMSDK:-}/emsdk_env.sh" "$HOME/emsdk/emsdk_env.sh" "/opt/emsdk/emsdk_env.sh"; do
    if [[ -n "$cand" && -f "$cand" ]]; then
      # shellcheck disable=SC1090
      source "$cand" >/dev/null 2>&1
      break
    fi
  done
fi

if ! command -v emcc >/dev/null 2>&1; then
  echo "[ERRO] emcc nao encontrado. Instale o Emscripten SDK com: ./build_wasm.sh --install-emsdk" >&2
  exit 1
fi

mkdir -p "$(dirname "$OUT")"
echo "[MOD-WASM] Compilando $SRC -> $OUT"
emcc -std=c11 -O2 -fPIC -pthread -sSIDE_MODULE=2 \
  -I"$ROOT/include" \
  -Wall -Wextra \
  "$SRC" -o "$OUT" "$@"
echo "[OK] Plugin WebAssembly gerado: $OUT"
