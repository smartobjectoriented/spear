# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# spearka-image config: read and change the image settings with a command, not
# an editor. Sourced by scripts/spearka-image, after the machine's local.conf.
#
# Each setting lives in one file. The machine-wide ones go in $MACHINE_CONF,
# local.conf of the configuration directory, below the local-additions
# marker, which spearka-configure carries over when it regenerates the rest. The project ones go in the project's own
# spearka-private/local.conf, found from the current directory.

IMAGE_CONFIG_KEYS="base-corpora project-corpora knowledge entity project-name registry entity-registry image"

image_config_usage() {
    cat <<'EOF'
spearka-image config                        every image setting, its value and its file
spearka-image config KEY                    one value
spearka-image config KEY VALUE              set it
spearka-image config KEY --add a,b          add corpora to a list (base-corpora, project-corpora, knowledge)
spearka-image config KEY --rm a,b           remove corpora from a list
spearka-image config KEY --unset            remove the setting

Keys:
  base-corpora     SPEARKA_BASE_CORPORA    the base's corpora                    machine
  knowledge        SPEARKA_KNOWLEDGE       workspaces seeding the base's knowledge  machine
  entity           SPEARKA_ENTITY          who the base is built for (reds)      machine
  registry         SPEARKA_REGISTRY_IMAGE  repository get/publish/update use     machine
  entity-registry  SPEARKA_<ENTITY>_REGISTRY  host a private image may go to     machine
  image            SPEARKA_IMAGE           the image the spearka launcher runs     machine
  project-corpora  SPEARKA_PROJECT_CORPORA the project's corpora                 project
  project-name     SPEARKA_PROJECT_NAME    tag suffix and licensee of a project  project

A corpus must be registered (spearka-chat corpus list). Project keys need the current
directory inside a project, the one holding spearka-private/local.conf and image.env.
EOF
}

# KEY -> variable name

image_config_var() {
    case "$1" in
        base-corpora) echo SPEARKA_BASE_CORPORA ;;
        project-corpora) echo SPEARKA_PROJECT_CORPORA ;;
        knowledge) echo SPEARKA_KNOWLEDGE ;;
        entity) echo SPEARKA_ENTITY ;;
        project-name) echo SPEARKA_PROJECT_NAME ;;
        registry) echo SPEARKA_REGISTRY_IMAGE ;;
        image) echo SPEARKA_IMAGE ;;
        entity-registry)
            local e="${SPEARKA_ENTITY:-local}"
            [ "$e" != local ] || die "entity-registry needs an entity: spearka-image config entity NAME"
            echo "SPEARKA_$(printf '%s' "$e" | tr '[:lower:]-' '[:upper:]_')_REGISTRY" ;;
        *) die "unknown setting '$1' (one of: $IMAGE_CONFIG_KEYS)" ;;
    esac
}

# KEY -> the file it is written in

image_config_file() {
    case "$1" in
        project-corpora|project-name)
            [ -n "${SPEARKA_PROJECT_CONFIG:-}" ] \
                || die "'$1' is a project setting: run this inside a project (spearka-init creates one)"
            echo "$SPEARKA_PROJECT_CONFIG" ;;
        *)
            [ -f "$MACHINE_CONF" ] || die "no $MACHINE_CONF: run spearka-configure first"
            readlink -f "$MACHINE_CONF" ;;
    esac
}

# The value FILE gives VAR, read in a subshell so nothing else leaks.

image_config_read() {
    ( . "$1" >/dev/null 2>&1
      printf '%s' "${!2:-}" )
}

# Rewrites FILE with VAR set to VALUE, or removed when VALUE is unset (no
# third argument). An existing line is changed where it stands; a new one goes
# at the end, which in the machine's local.conf is below the local-additions
# marker.

image_config_write() {
    local file="$1" var="$2" tmp line
    tmp="$(mktemp "$file.XXXXXX")"
    if [ $# -ge 3 ]; then
        case "$3" in
            *[!A-Za-z0-9._:/,@+-]*) line="export $var='${3//\'/\'\\\'\'}'" ;;
            *) line="export $var=$3" ;;
        esac
        LINE="$line" awk -v var="$var" '
            $0 ~ "^(export )?" var "=" { if (!done) print ENVIRON["LINE"]; done = 1; next }
            { print }
            END { if (!done) print ENVIRON["LINE"] }' "$file" > "$tmp"
    else
        awk -v var="$var" '$0 !~ "^(export )?" var "=" { print }' "$file" > "$tmp"
    fi
    chmod --reference="$file" "$tmp"
    mv "$tmp" "$file"
}

# The names spearka-chat corpus knows: the machine registry, and the corpus
# declarations of the harness's knowledge and of the project's.

image_config_corpora() {
    {
        jq -r 'keys[]' "$CONFIG_DIR/projects.json" 2>/dev/null
        jq -r 'keys[]' "$HERE/../client/knowledge/rag/projects.json" 2>/dev/null
        [ -n "${SPEARKA_PROJECT_ROOT:-}" ] \
            && jq -r 'keys[]' "$(spearka_private "$SPEARKA_PROJECT_ROOT")/client/knowledge/rag/projects.json" \
                2>/dev/null
    } | sort -u
}

image_config_check_corpora() {
    local known name
    known="$(image_config_corpora)"
    for name in ${1//,/ }; do
        printf '%s\n' "$known" | grep -qxF -- "$name" \
            || die "'$name' is not a registered corpus (spearka-chat corpus list)"
    done
}

image_config_check() {
    case "$1" in
        base-corpora|project-corpora) image_config_check_corpora "$2" ;;
        knowledge) [ "$2" = all ] || image_config_check_corpora "$2" ;;
        entity|project-name)
            [[ "$2" =~ ^[a-z0-9][a-z0-9._-]{0,59}$ ]] \
                || die "$1 must be 1-60 lowercase letters, digits, dots, underscores or hyphens" ;;
        registry)
            case "$2" in
                *://*|*[[:space:]]*|"") die "registry is a repository path, such as host:5050/group/spearka" ;;
                */*:*) die "registry takes no tag: the version is added to it" ;;
            esac ;;
        image)
            case "$2" in
                *://*|*[[:space:]]*|"") die "image is a reference, such as spearka:0.5.0-project" ;;
            esac ;;
        entity-registry)
            case "$2" in
                *://*|*/*|*[[:space:]]*|"") die "entity-registry is a registry host, such as host:5050" ;;
            esac ;;
    esac
}

image_config_show() {
    local key var file
    for key in $IMAGE_CONFIG_KEYS; do
        case "$key" in
            entity-registry) [ "${SPEARKA_ENTITY:-local}" != local ] || continue ;;
            project-corpora|project-name) [ -n "${SPEARKA_PROJECT_CONFIG:-}" ] || continue ;;
        esac
        var="$(image_config_var "$key")"
        file="$(image_config_file "$key")"
        printf '%-16s %-24s %s\n' "$key" "$var" "$(image_config_read "$file" "$var")"
    done
    echo
    echo "machine  $(readlink -f "$MACHINE_CONF")"
    [ -z "${SPEARKA_PROJECT_CONFIG:-}" ] || echo "project  $SPEARKA_PROJECT_CONFIG"
}

# Merges or removes the names of LIST in the comma list CURRENT.

image_config_edit_list() {
    local op="$1" current="$2" list="$3" out=() name
    IFS=, read -r -a out <<<"$current"
    for name in ${list//,/ }; do
        local kept=() n
        for n in "${out[@]}"; do [ "$n" = "$name" ] || kept+=("$n"); done
        out=("${kept[@]}")
        [ "$op" = add ] && out+=("$name")
    done
    (IFS=,; printf '%s' "${out[*]}")
}

image_config() {
    case "${1:-}" in
        "") image_config_show; return ;;
        -h|--help) image_config_usage; return ;;
    esac

    local key="$1" var file value
    shift
    var="$(image_config_var "$key")"
    file="$(image_config_file "$key")"

    case "${1:-}" in
        "") image_config_read "$file" "$var"; echo; return ;;
        --unset)
            image_config_write "$file" "$var"
            echo "$key unset in $file"
            return ;;
        --add|--rm)
            case "$key" in base-corpora|project-corpora|knowledge) ;; *) die "$1 is for a list: base-corpora, project-corpora or knowledge" ;; esac
            [ -n "${2:-}" ] || die "$1 needs corpus names: a,b"
            [ "$1" = --rm ] || image_config_check "$key" "$2"
            value="$(image_config_edit_list "${1#--}" "$(image_config_read "$file" "$var")" "$2")" ;;
        -*) die "unknown option: $1" ;;
        *)
            [ $# -eq 1 ] || die "one value: a,b,c for a list"
            image_config_check "$key" "$1"
            value="$1" ;;
    esac

    image_config_write "$file" "$var" "$value"
    printf '%s = %s\n    in %s\n' "$key" "$value" "$file"
}
