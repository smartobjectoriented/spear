# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by the image's entry points before they start a harness program.
#
# The vectors of a search come from an OpenAI-compatible /v1/embeddings
# endpoint. One named by SPEARKA_EMBED_URL is the operator's and used as it
# is; otherwise the image's llama-server is started on loopback with the
# models baked at build time, once per container, and every later program
# reuses it. A failure is said, not fatal: a session still opens, without
# retrieval.

if [ -z "${SPEARKA_EMBED_URL:-}" ]; then
    if _spearka_embed_url="$(SPEARKA_EMBED_PRELOAD="${SPEARKA_EMBED_MODEL:-BAAI/bge-m3}" \
            SPEARKA_EMBED_RUN_DIR="${SPEARKA_EMBED_RUN_DIR:-/tmp/spearka-embed}" \
            /opt/spearka/server/scripts/serve-embed.sh --detach)"; then
        export SPEARKA_EMBED_URL="$_spearka_embed_url"
    else
        echo "SPEARKA: the embedding endpoint did not start: retrieval is unavailable" >&2
    fi
    unset _spearka_embed_url
fi
