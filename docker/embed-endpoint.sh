# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by the image's entry points before they start a harness program.
#
# The vectors of a search come from an OpenAI-compatible /v1/embeddings
# endpoint. One named by SPEAR_EMBED_URL is the operator's and used as it
# is; otherwise the image's llama-server is started on loopback with the
# models baked at build time, once per container, and every later program
# reuses it. A failure is said, not fatal: a session still opens, without
# retrieval.

if [ -z "${SPEAR_EMBED_URL:-}" ]; then
    if _spear_embed_url="$(SPEAR_EMBED_PRELOAD="${SPEAR_EMBED_MODEL:-BAAI/bge-m3}" \
            SPEAR_EMBED_RUN_DIR="${SPEAR_EMBED_RUN_DIR:-/tmp/spear-embed}" \
            /opt/spear/server/scripts/serve-embed.sh --detach)"; then
        export SPEAR_EMBED_URL="$_spear_embed_url"
    else
        echo "SPEAR: the embedding endpoint did not start: retrieval is unavailable" >&2
    fi
    unset _spear_embed_url
fi
