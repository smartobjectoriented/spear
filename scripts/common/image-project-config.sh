# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Project-specific image settings, layered over machine configuration.
# A project's local.conf, like the machine's, is trusted shell code.
#
# spearka_image_project_config [ROOT] reads the project at ROOT, else the
# nearest one above the current directory: a spearka-private holding local.conf
# and image.env. A base spearka-private has a local.conf and no image.env.

spearka_image_project_config() {
    local dir private
    dir="${1:-$(pwd -P)}" || return 1
    while [ "$dir" != / ]; do
        private="$(spearka_private "$dir")"
        if [ -f "$private/local.conf" ] && { [ -n "${1:-}" ] || [ -f "$private/image.env" ]; }; then
            [ -r "$private/local.conf" ] || {
                echo "spearka-image: inaccessible $private/local.conf" >&2
                return 1
            }
            export SPEARKA_PROJECT_ROOT="$dir"
            export SPEARKA_PROJECT_CONFIG="$private/local.conf"
            printf '   project settings  %s\n' "$SPEARKA_PROJECT_CONFIG" >&2
            spearka_source "$SPEARKA_PROJECT_CONFIG" || return 1
            break
        fi
        [ -z "${1:-}" ] || break
        dir="$(dirname "$dir")"
    done
    if [ -n "${SPEARKA_PROJECT_NAME:-}" ]; then
        if [[ ! "$SPEARKA_PROJECT_NAME" =~ ^[a-z0-9][a-z0-9._-]{0,59}$ ]]; then
            echo "spearka-image: invalid SPEARKA_PROJECT_NAME (1-60 lowercase letters, digits, dots, underscores or hyphens)" >&2
            return 1
        fi
    fi
}

# Keep the historical unnamed project tag; named projects can coexist.
spearka_image_tier_suffix() {
    if [ "$1" = project ] && [ -n "${SPEARKA_PROJECT_NAME:-}" ]; then
        printf 'project-%s' "$SPEARKA_PROJECT_NAME"
    else
        printf '%s' "$1"
    fi
}

# Non-build operations need only the name. Evaluate in a subshell so the
# project's settings cannot change machine-wide base/registry policy.
spearka_image_select_project() {
    SPEARKA_PROJECT_NAME="$(spearka_image_project_config >&2 || exit 1
        printf '%s' "${SPEARKA_PROJECT_NAME:-}")" || return 1
}
