#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Fetch the embedding models, as GGUF files, into one directory.
#
#     fetch-embed-models.sh [--manifest FILE] DEST [MODEL]...
#
# MODEL is a name of the client's embedder registry ("BAAI/bge-m3"), which the
# manifest maps to a GGUF conversion at a pinned revision. Without one, the
# manifest's default set: the active embedder of this profile and the vector
# store's own default model, which "store-default" names.
#
# A file already there with the size the manifest records is kept, so a
# second run downloads nothing. The download itself is fetch-model.sh's.
set -euo pipefail

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# The release this is: "[spear vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$HERE/../../scripts/common/banner.sh" ] && . "$HERE/../../scripts/common/banner.sh"
MANIFEST="${SPEAR_RUNTIME_MANIFEST:-$HERE/../runtime/manifest.json}"

if [ "${1:-}" = --manifest ]; then
    MANIFEST="${2:-}"
    shift 2
fi

case "${1:-}" in
    ""|-h|--help)
        sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
        [ -n "${1:-}" ] && exit 0
        exit 78 ;;
esac

DEST="$1"; shift
command -v jq >/dev/null || { echo "fetch-embed-models.sh: jq is required to read the manifest." >&2; exit 78; }
[ -r "$MANIFEST" ] || { echo "fetch-embed-models.sh: no readable manifest: $MANIFEST" >&2; exit 78; }

if [ $# -eq 0 ]; then
    mapfile -t names < <(jq -r '.embedding.default_models[]' "$MANIFEST")
else
    names=("$@")
fi

status=0
for name in "${names[@]}"; do
    case "$name" in store-default|chroma-default) name=all-MiniLM-L6-v2 ;; esac
    entry="$(jq -c --arg n "$name" '.embedding.models[] | select(.name == $n)' "$MANIFEST")"

    if [ -z "$entry" ]; then
        echo "fetch-embed-models.sh: $name has no GGUF in the manifest" >&2
        status=1
        continue
    fi

    file="$(jq -r .file <<< "$entry")"
    size="$(jq -r .size <<< "$entry")"

    if [ -f "$DEST/$file" ] && [ "$(stat -c %s "$DEST/$file")" = "$size" ]; then
        echo "== $name: $DEST/$file  (present)"
        continue
    fi

    SPEAR_SERVER_MODEL_REVISION="$(jq -r .revision <<< "$entry")" \
        "$HERE/fetch-model.sh" "$(jq -r .repository <<< "$entry")" "$file" "$DEST"

    if [ "$(stat -c %s "$DEST/$file" 2>/dev/null || echo 0)" != "$size" ]; then
        echo "fetch-embed-models.sh: $DEST/$file has not the $size bytes the manifest records" >&2
        status=1
    fi
done

exit "$status"
