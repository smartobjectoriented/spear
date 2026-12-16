#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by entrypoint.sh before loading chat_settings.
# Local project content is trusted, but never copy through a symlink.
_spear_overlay="$(mktemp -d "${TMPDIR:-/tmp}/spear-project-content.XXXXXXXX")"
_spear_merge() {
    local variable="$1" name="$2" base project dest
    base="${!variable:-$APP/$name}"
    project="$SPEAR_PROJECT_PRIVATE/$name"
    dest="$_spear_overlay/$name"
    [ -d "$project" ] || return 0
    [ ! -L "$project" ] || { echo "SPEAR: symlinked project content: $project" >&2; return 1; }
    [ -n "$(find "$project" -mindepth 1 -print -quit)" ] || return 0
    if [ -n "$(find "$project" -type l -print -quit)" ]; then
        echo "SPEAR: symlink in project content: $project" >&2
        return 1
    fi
    # Shipped content: nested symlinks are rejected, but -H follows the
    # starting root because source snapshots link the image resource dirs.

    if [ -d "$base" ] && [ -n "$(find -H "$base" -type l -print -quit)" ]; then
        echo "SPEAR: symlink in shipped content: $base" >&2
        return 1
    fi
    mkdir -p "$dest"
    if [ -d "$base" ]; then
        cp -R --no-preserve=mode,ownership "$base/." "$dest/"
        chmod -R u+rwX "$dest"
    fi
    cp -R --no-preserve=mode,ownership "$project/." "$dest/"
    export "$variable=$dest"
}
_spear_merge SPEAR_RULES_DIR rules.d
_spear_merge SPEAR_SKILLS_DIR skills
_spear_merge SPEAR_BENCH_DIR benches
unset -f _spear_merge
unset _spear_overlay

# The project's shared knowledge (spear-private/knowledge.sqlite3, published
# with spear-knowledge-publish) is merged over the image's common store, in a
# session-local common state whose other entries point at the image's.

_spear_knowledge="$SPEAR_PROJECT_PRIVATE/knowledge.sqlite3"
if [ -f "$_spear_knowledge" ] && [ ! -L "$_spear_knowledge" ]; then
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
