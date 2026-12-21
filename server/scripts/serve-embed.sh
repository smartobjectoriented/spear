#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Serve the embedding models on an OpenAI-compatible /v1/embeddings endpoint.
#
#     serve-embed.sh [--detach]
#
# One llama-server in router mode lists every model of the manifest whose GGUF
# is in the models directory, under the name the client's registry gives it
# ("BAAI/bge-m3"), and loads each one on its first use.
# The client sends a model's name with every request and refuses an endpoint
# that does not list it, so the name is the contract, not the file.
#
#     SPEARKA_EMBED_MODELS_DIR  the GGUF files (fetch-embed-models.sh); required
#     SPEARKA_EMBED_LLAMA_BIN   llama-server; else SPEARKA_SERVER_LLAMA_BIN, else
#                             the one on the PATH
#     SPEARKA_EMBED_HOST        127.0.0.1: the endpoint carries no key
#     SPEARKA_EMBED_PORT        8011
#     SPEARKA_EMBED_PRELOAD     a model to load at start, e.g. the active one
#     SPEARKA_EMBED_RUN_DIR     where the preset and the log are written
#
# --detach starts the server in the background, waits until it lists its
# models, prints its base URL and exits. An endpoint that already answers
# there is reused, never restarted.
set -euo pipefail

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
MANIFEST="${SPEARKA_RUNTIME_MANIFEST:-$HERE/../runtime/manifest.json}"
MODELS="${SPEARKA_EMBED_MODELS_DIR:-}"
HOST="${SPEARKA_EMBED_HOST:-$(jq -r .embedding.endpoint.host "$MANIFEST" 2>/dev/null || echo 127.0.0.1)}"
PORT="${SPEARKA_EMBED_PORT:-$(jq -r .embedding.endpoint.port "$MANIFEST" 2>/dev/null || echo 8011)}"
RUN="${SPEARKA_EMBED_RUN_DIR:-${XDG_RUNTIME_DIR:-/tmp}/spearka-embed-$(id -u)}"
URL="http://$HOST:$PORT"
DETACH=0

case "${1:-}" in
    --detach) DETACH=1 ;;
    -h|--help) sed -n '2,23p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    "") ;;
    *) echo "serve-embed.sh: unknown option: $1" >&2; exit 78 ;;
esac

die() { echo "serve-embed.sh: $*" >&2; exit 78; }

command -v jq >/dev/null || die "jq is required to read the manifest"
[ -r "$MANIFEST" ] || die "no readable manifest: $MANIFEST"
[ -n "$MODELS" ] && [ -d "$MODELS" ] || die "SPEARKA_EMBED_MODELS_DIR names no directory: '${MODELS}'"

LLAMA="${SPEARKA_EMBED_LLAMA_BIN:-${SPEARKA_SERVER_LLAMA_BIN:-$(command -v llama-server || true)}}"
[ -n "$LLAMA" ] && [ -x "$LLAMA" ] || die "no llama-server (SPEARKA_EMBED_LLAMA_BIN, SPEARKA_SERVER_LLAMA_BIN or the PATH)"

answering() { curl -sf -m 3 "$URL/v1/models" >/dev/null 2>&1; }

if [ "$DETACH" = 1 ] && answering; then
    echo "$URL"
    exit 0
fi

# The preset: one section per model present, the shared settings in [*].

mkdir -p "$RUN"
chmod 700 "$RUN"
PRESET="$RUN/models.ini"
{
    echo "version = 1"
    echo
    echo "[*]"
    echo "embedding = true"
    echo "c = $(jq -r .embedding.endpoint.ctx_size "$MANIFEST")"
    echo "b = $(jq -r .embedding.endpoint.batch_size "$MANIFEST")"
    echo "ub = $(jq -r .embedding.endpoint.batch_size "$MANIFEST")"
    echo "np = $(jq -r '.embedding.endpoint.parallel // 1' "$MANIFEST")"
} > "$PRESET"

count=0
while IFS=$'\t' read -r name file; do
    [ -f "$MODELS/$file" ] || continue
    {
        echo
        echo "[$name]"
        echo "model = $MODELS/$file"
        [ "$name" != "${SPEARKA_EMBED_PRELOAD:-}" ] || echo "load-on-startup = true"
    } >> "$PRESET"
    count=$((count + 1))
done < <(jq -r '.embedding.models[] | [.name, .file] | @tsv' "$MANIFEST")

[ "$count" -gt 0 ] || die "no model of the manifest in $MODELS: run fetch-embed-models.sh first"

# Shared libraries of a llama.cpp build sit beside its binary.

export LD_LIBRARY_PATH="$(dirname "$LLAMA")${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
CMD=("$LLAMA" --models-preset "$PRESET" --host "$HOST" --port "$PORT")

if [ "$DETACH" = 0 ]; then
    exec "${CMD[@]}"
fi

setsid "${CMD[@]}" > "$RUN/llama-server.log" 2>&1 < /dev/null &

for _ in $(seq 1 120); do
    if answering; then
        echo "$URL"
        exit 0
    fi
    kill -0 $! 2>/dev/null || break
    sleep 0.5
done

# Another program may have won the port at the same moment: its endpoint is
# as good as this one.

sleep 1
if answering; then
    echo "$URL"
    exit 0
fi

tail -n 15 "$RUN/llama-server.log" >&2
echo "serve-embed.sh: the endpoint did not answer on $URL (log: $RUN/llama-server.log)" >&2
exit 1
