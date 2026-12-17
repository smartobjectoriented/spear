#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by entrypoint.sh before loading chat_settings.
#
# The project's knowledge layer, spear-private/client/knowledge, needs no
# overlay: the launcher mounts the project tree, and the harness reads the
# nearest spear-private/client/knowledge above the session's directory over
# the image's own. What it cannot read in place is the project's published
# knowledge, rag/knowledge.sqlite3 (spear-knowledge-publish): it is merged
# over the image's common store, in a session-local common state whose other
# entries point at the image's. Never through a symlink.

_spear_knowledge="$SPEAR_PROJECT_PRIVATE/client/knowledge/rag/knowledge.sqlite3"
if [ -L "$_spear_knowledge" ]; then
    echo "SPEAR: symlinked project knowledge ignored: $_spear_knowledge" >&2
elif [ -f "$_spear_knowledge" ]; then
    _spear_image_common="${SPEAR_COMMON_STATE_DIR:-/opt/spear/common}"
    _spear_common="$(mktemp -d "${TMPDIR:-/tmp}/spear-project-common.XXXXXXXX")"
    for _spear_entry in "$_spear_image_common"/*; do
        [ -e "$_spear_entry" ] || continue
        [ "$(basename "$_spear_entry")" = knowledge.sqlite3 ] && continue
        ln -s "$_spear_entry" "$_spear_common/"
    done
    [ -f "$_spear_image_common/knowledge.sqlite3" ] \
        && cp "$_spear_image_common/knowledge.sqlite3" "$_spear_common/"
    if "${BIN:-/opt/spear/bin}/spear-chat" setup consolidate --into "$_spear_common/knowledge.sqlite3" \
            "$_spear_knowledge" --apply >/dev/null; then
        export SPEAR_COMMON_STATE_DIR="$_spear_common"
    else
        echo "SPEAR: could not merge $_spear_knowledge; the image's knowledge only" >&2
    fi
    unset _spear_image_common _spear_common _spear_entry
fi
unset _spear_knowledge
