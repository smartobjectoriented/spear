#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Build llama-server from the pinned llama.cpp revision of the manifest.
#
#     build-llama.sh SRC [--cpu | --cuda]
#
# SRC is where the checkout goes; the binary lands in SRC/build/bin. Built
# static (no shared libraries beside it), so the binary can be copied into an
# image or another directory and still start. --cuda builds for the
# manifest's architecture (SPEARKA_SERVER_CUDA_ARCH overrides it); the default
# is CUDA when an nvcc is found, CPU otherwise. SPEARKA_LLAMA_NATIVE=0 builds
# for any CPU of the architecture instead of this one, for a binary that
# runs on other machines (an image).
#
# A binary already built from the pinned revision is kept.
set -euo pipefail

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
MANIFEST="${SPEARKA_RUNTIME_MANIFEST:-$HERE/../runtime/manifest.json}"

die() { echo "build-llama.sh: $*" >&2; exit 78; }

case "${1:-}" in
    ""|-*) sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'; [ "${1:-}" = -h ] || [ "${1:-}" = --help ] && exit 0; exit 78 ;;
esac

SRC="$1"
ACCEL="${2:-auto}"
command -v jq >/dev/null || die "jq is required to read the manifest"
[ -r "$MANIFEST" ] || die "no readable manifest: $MANIFEST"

REPO="$(jq -r .llama_cpp.repository "$MANIFEST")"
REV="$(jq -r .llama_cpp.revision "$MANIFEST")"
BUILD="$(jq -r .llama_cpp.build_number "$MANIFEST")"
ARCH="${SPEARKA_SERVER_CUDA_ARCH:-$(jq -r .llama_cpp.cuda_architecture "$MANIFEST")}"
BIN="$SRC/build/bin/llama-server"

NVCC="$(command -v nvcc || true)"
[ -n "$NVCC" ] || { [ -x /usr/local/cuda/bin/nvcc ] && NVCC=/usr/local/cuda/bin/nvcc; } || true

case "$ACCEL" in
    --cpu)  CUDA=OFF ;;
    --cuda) [ -n "$NVCC" ] || die "--cuda: no nvcc found"; CUDA=ON ;;
    auto)   CUDA=OFF; [ -z "$NVCC" ] || CUDA=ON ;;
    *)      die "unknown option: $ACCEL" ;;
esac

if [ -x "$BIN" ] && [ "$(git -C "$SRC" rev-parse HEAD 2>/dev/null)" = "$REV" ] &&
   "$BIN" --version 2>&1 | grep -q "build $BUILD"; then
    echo "$BIN"
    exit 0
fi

[ -d "$SRC/.git" ] || git clone -q "$REPO" "$SRC"
git -C "$SRC" fetch -q origin "$REV" 2>/dev/null || git -C "$SRC" fetch -q --tags origin
git -C "$SRC" checkout -q --detach "$REV"

opts=(-DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DGGML_CUDA="$CUDA" -DLLAMA_CURL=OFF)
[ "${SPEARKA_LLAMA_NATIVE:-1}" != 0 ] || opts+=(-DGGML_NATIVE=OFF)
[ "$CUDA" = OFF ] || opts+=(-DCMAKE_CUDA_COMPILER="$NVCC" -DCMAKE_CUDA_ARCHITECTURES="$ARCH")

cmake -S "$SRC" -B "$SRC/build" "${opts[@]}" >&2
cmake --build "$SRC/build" -j"$(nproc)" --target llama-server >&2
[ -x "$BIN" ] || die "the build produced no $BIN"
echo "$BIN"
