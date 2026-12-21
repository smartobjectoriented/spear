#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Install the RAG stack on a target machine. Idempotent: safe to re-run.
# Run it ON the machine, from anywhere:
#     bash <checkout>/client/deploy/install.sh
#
# The programs are built INSIDE the checkout (bin/), beside the data
# files they read: spearka-chat.sh finds them there by absolute path. Run as
# root, the missing system packages are installed; otherwise they are named
# and the install stops.
set -euo pipefail

APP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ROOT="$(cd "$APP_DIR/.." && pwd)"
BUILD="${SPEARKA_BUILD_DIR:-$ROOT/build}"
. "$ROOT/scripts/common/spearka-bin.sh"
CONFIG_DIR="$(spearka_config_dir)"
CACHE="${XDG_CACHE_HOME:-$HOME/.cache}"
[ -e "$CACHE/spearka" ] || [ ! -d "$CACHE/spear" ] || SPEARKA_EMBED_MODELS_DIR="${SPEARKA_EMBED_MODELS_DIR:-$CACHE/spear/models}"
MODELS="${SPEARKA_EMBED_MODELS_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/spearka/models}"

step() { printf '\n\033[1m== %s\033[0m\n' "$1"; }

# Build-time libraries by pkg-config name, then the programs the harness runs,
# each with the Debian/Ubuntu package that provides it.

LIBS="libcurl:libcurl4-openssl-dev libpcre2-8:libpcre2-dev sqlite3:libsqlite3-dev
libxml-2.0:libxml2-dev openssl:libssl-dev bdw-gc:libgc-dev"
TOOLS="cmake:cmake cc:build-essential pkg-config:pkg-config git:git curl:curl wget:wget
jq:jq tar:tar pdftotext:poppler-utils"

step "system packages"
missing=()
for pair in $TOOLS; do
    command -v "${pair%%:*}" >/dev/null || missing+=("${pair#*:}")
done
for pair in $LIBS; do
    command -v pkg-config >/dev/null && pkg-config --exists "${pair%%:*}" 2>/dev/null \
        || missing+=("${pair#*:}")
done
if [ "${#missing[@]}" -eq 0 ]; then
    echo "  all present"
elif [ "$(id -u)" -eq 0 ] && command -v apt-get >/dev/null; then
    apt-get update -q && apt-get install -y --no-install-recommends "${missing[@]}"
else
    echo "  missing: ${missing[*]}"
    echo "  install them (sudo apt-get install ${missing[*]}), then re-run."
    exit 1
fi

step "harness ($BUILD)"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" -j"$(nproc)" >/dev/null
echo "  $(find "$ROOT/bin" -maxdepth 1 -type f -name 'spearka-*' | wc -l) programs in $ROOT/bin"

# The embeddings come from llama-server: the one the configuration names, the
# one on the PATH, or one built here from the manifest's pinned revision.

step "llama-server"
LLAMA="${SPEARKA_EMBED_LLAMA_BIN:-${SPEARKA_SERVER_LLAMA_BIN:-$(command -v llama-server || true)}}"
if [ -n "$LLAMA" ] && [ -x "$LLAMA" ]; then
    echo "  present -> $LLAMA"
else
    LLAMA="$("$ROOT/server/scripts/build-llama.sh" "$ROOT/llama.cpp-embed")"
    echo "  built -> $LLAMA"
fi
"$LLAMA" --list-devices 2>/dev/null | sed 's/^/    /' || true

# active-embedder.conf (configuration directory) names the embedder; empty,
# absent or naming a model the manifest does not serve, it means BAAI/bge-m3,
# as it does for the client.

step "embedding models ($MODELS)"
EMB="$(cat "$CONFIG_DIR/active-embedder.conf" 2>/dev/null || true)"
jq -e --arg n "$EMB" '.embedding.models[] | select(.name == $n)' \
    "$ROOT/server/runtime/manifest.json" >/dev/null 2>&1 || EMB=BAAI/bge-m3
echo "  active: $EMB"
"$ROOT/server/scripts/fetch-embed-models.sh" "$MODELS" "$EMB"

if [ -n "${SPEARKA_EMBED_URL:-}" ] || [ -s "$CONFIG_DIR/active-embed-url.conf" ]; then
    echo "  endpoint: ${SPEARKA_EMBED_URL:-$(head -1 "$CONFIG_DIR/active-embed-url.conf")}"
else
    echo "  endpoint: started by spearka-chat.sh on loopback when needed"
    echo "    (SPEARKA_EMBED_LLAMA_BIN=$LLAMA SPEARKA_EMBED_MODELS_DIR=$MODELS in local.conf)"
fi

step "verification"
cd "$APP_DIR"
"$ROOT/bin/spearka-chat" corpus status 2>/dev/null || echo "  (no index yet — copy them over or rebuild)"
echo
echo "Install complete. Run: $APP_DIR/spearka-chat.sh"
