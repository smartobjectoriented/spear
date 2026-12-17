# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Project-specific image settings, layered over machine configuration.
# A project's local.conf, like the machine's, is trusted shell code.
#
# spear_image_project_config [ROOT] reads the project at ROOT, else the
# nearest one above the current directory: a spear-private holding local.conf
# and image.env. A base spear-private has a local.conf and no image.env.

spear_image_project_config() {
    local dir
    dir="${1:-$(pwd -P)}" || return 1
    while [ "$dir" != / ]; do
        if [ -f "$dir/spear-private/local.conf" ] && { [ -n "${1:-}" ] || [ -f "$dir/spear-private/image.env" ]; }; then
            [ -r "$dir/spear-private/local.conf" ] || {
                echo "spear-image: inaccessible $dir/spear-private/local.conf" >&2
                return 1
            }
            export SPEAR_PROJECT_ROOT="$dir"
            export SPEAR_PROJECT_CONFIG="$dir/spear-private/local.conf"
            printf '   project settings  %s\n' "$SPEAR_PROJECT_CONFIG" >&2
            . "$SPEAR_PROJECT_CONFIG" || return 1
            break
        fi
        [ -z "${1:-}" ] || break
        dir="$(dirname "$dir")"
    done
    if [ -n "${SPEAR_PROJECT_NAME:-}" ]; then
        if [[ ! "$SPEAR_PROJECT_NAME" =~ ^[a-z0-9][a-z0-9._-]{0,59}$ ]]; then
            echo "spear-image: invalid SPEAR_PROJECT_NAME (1-60 lowercase letters, digits, dots, underscores or hyphens)" >&2
            return 1
        fi
    fi
}

# Keep the historical unnamed project tag; named projects can coexist.
spear_image_tier_suffix() {
    if [ "$1" = project ] && [ -n "${SPEAR_PROJECT_NAME:-}" ]; then
        printf 'project-%s' "$SPEAR_PROJECT_NAME"
    else
        printf '%s' "$1"
    fi
}

# Non-build operations need only the name. Evaluate in a subshell so the
# project's settings cannot change machine-wide base/registry policy.
spear_image_select_project() {
    SPEAR_PROJECT_NAME="$(spear_image_project_config >&2 || exit 1
        printf '%s' "${SPEAR_PROJECT_NAME:-}")" || return 1
}
