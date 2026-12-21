#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by entrypoint.sh before loading chat_settings.
#
# The project's knowledge layer, spearka-private/client/knowledge, needs no
# overlay: the launcher mounts the project tree, and the harness reads the
# nearest spearka-private/client/knowledge above the session's directory over
# the image's own. What it cannot read in place is the project's published
# knowledge, rag/knowledge.sqlite3 (spearka-knowledge-publish): it is merged
# over the image's common store, in a session-local common state whose other
# entries point at the image's. Never through a symlink.

_spearka_knowledge="$SPEARKA_PROJECT_PRIVATE/client/knowledge/rag/knowledge.sqlite3"
if [ -L "$_spearka_knowledge" ]; then
    echo "SPEARKA: symlinked project knowledge ignored: $_spearka_knowledge" >&2
elif [ -f "$_spearka_knowledge" ]; then
    _spearka_image_common="${SPEARKA_COMMON_STATE_DIR:-/opt/spearka/common}"
    _spearka_common="$(mktemp -d "${TMPDIR:-/tmp}/spearka-project-common.XXXXXXXX")"
    for _spearka_entry in "$_spearka_image_common"/*; do
        [ -e "$_spearka_entry" ] || continue
        [ "$(basename "$_spearka_entry")" = knowledge.sqlite3 ] && continue
        ln -s "$_spearka_entry" "$_spearka_common/"
    done
    [ -f "$_spearka_image_common/knowledge.sqlite3" ] \
        && cp "$_spearka_image_common/knowledge.sqlite3" "$_spearka_common/"
    if "${BIN:-/opt/spearka/bin}/spearka-chat" setup consolidate --into "$_spearka_common/knowledge.sqlite3" \
            "$_spearka_knowledge" --apply >/dev/null; then
        export SPEARKA_COMMON_STATE_DIR="$_spearka_common"
    else
        echo "SPEARKA: could not merge $_spearka_knowledge; the image's knowledge only" >&2
    fi
    unset _spearka_image_common _spearka_common _spearka_entry
fi
unset _spearka_knowledge
