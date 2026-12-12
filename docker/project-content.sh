#!/bin/bash
# Sourced by entrypoint.sh before loading chat_settings.
# Local project content is trusted, but never copy through a symlink.
_spear_overlay="$(mktemp -d /tmp/spear-project-content.XXXXXXXX)"
_spear_merge() {
    local variable="$1" name="$2" base project dest
    base="${!variable:-$APP/$name}"
    project="$SPEAR_PROJECT_PRIVATE/$name"
    dest="$_spear_overlay/$name"
    [ -d "$project" ] || return 0
    [ -n "$(find "$project" -mindepth 1 -print -quit)" ] || return 0
    [ ! -L "$project" ] || { echo "SPEAR: symlinked project content: $project" >&2; return 1; }
    if [ -n "$(find "$project" -type l -print -quit)" ]; then
        echo "SPEAR: symlink in project content: $project" >&2
        return 1
    fi
    # The shipped resource tree is also copied without following symlinks.
    # Reject them rather than allowing an overlay write through a link.
    if [ -d "$base" ] && [ -n "$(find "$base" -type l -print -quit)" ]; then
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
