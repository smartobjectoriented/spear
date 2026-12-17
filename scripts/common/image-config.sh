# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# spear-image config: read and change the image settings with a command, not
# an editor. Sourced by scripts/spear-image, after the machine's local.conf.
#
# Each setting lives in one file. The machine-wide ones go in $MACHINE_CONF,
# local.conf of the configuration directory, below the local-additions
# marker, which spear-configure carries over when it regenerates the rest. The project ones go in the project's own
# spear-private/local.conf, found from the current directory.

IMAGE_CONFIG_KEYS="base-corpora project-corpora knowledge entity project-name registry entity-registry image"

image_config_usage() {
    cat <<'EOF'
spear-image config                        every image setting, its value and its file
spear-image config KEY                    one value
spear-image config KEY VALUE              set it
spear-image config KEY --add a,b          add corpora to a list (base-corpora, project-corpora, knowledge)
spear-image config KEY --rm a,b           remove corpora from a list
spear-image config KEY --unset            remove the setting

Keys:
  base-corpora     SPEAR_BASE_CORPORA    the base's corpora                    machine
  knowledge        SPEAR_KNOWLEDGE       workspaces seeding the base's knowledge  machine
  entity           SPEAR_ENTITY          who the base is built for (reds)      machine
  registry         SPEAR_REGISTRY_IMAGE  repository get/publish/update use     machine
  entity-registry  SPEAR_<ENTITY>_REGISTRY  host a private image may go to     machine
  image            SPEAR_IMAGE           the image the spear launcher runs     machine
  project-corpora  SPEAR_PROJECT_CORPORA the project's corpora                 project
  project-name     SPEAR_PROJECT_NAME    tag suffix and licensee of a project  project

A corpus must be registered (spear-chat corpus list). Project keys need the current
directory inside a project, the one holding spear-private/local.conf.
EOF
}

# KEY -> variable name

image_config_var() {
    case "$1" in
        base-corpora) echo SPEAR_BASE_CORPORA ;;
        project-corpora) echo SPEAR_PROJECT_CORPORA ;;
        knowledge) echo SPEAR_KNOWLEDGE ;;
        entity) echo SPEAR_ENTITY ;;
        project-name) echo SPEAR_PROJECT_NAME ;;
        registry) echo SPEAR_REGISTRY_IMAGE ;;
        image) echo SPEAR_IMAGE ;;
        entity-registry)
            local e="${SPEAR_ENTITY:-local}"
            [ "$e" != local ] || die "entity-registry needs an entity: spear-image config entity NAME"
            echo "SPEAR_$(printf '%s' "$e" | tr '[:lower:]-' '[:upper:]_')_REGISTRY" ;;
        *) die "unknown setting '$1' (one of: $IMAGE_CONFIG_KEYS)" ;;
    esac
}

# KEY -> the file it is written in

image_config_file() {
    case "$1" in
        project-corpora|project-name)
            [ -n "${SPEAR_PROJECT_CONFIG:-}" ] \
                || die "'$1' is a project setting: run this inside a project (spear-init creates one)"
            echo "$SPEAR_PROJECT_CONFIG" ;;
        *)
            [ -f "$MACHINE_CONF" ] || die "no $MACHINE_CONF: run spear-configure first"
            readlink -f "$MACHINE_CONF" ;;
    esac
}

# The value FILE gives VAR, read in a subshell so nothing else leaks.

image_config_read() {
    ( . "$1" >/dev/null 2>&1
      [ "$2" != SPEAR_PROJECT_CORPORA ] || : "${SPEAR_PROJECT_CORPORA:=${SPEAR_BAKE:-}}"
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

# The names spear-chat corpus knows: the machine registry, and the corpus
# declarations of the harness's knowledge and of the project's.

image_config_corpora() {
    {
        jq -r 'keys[]' "$CONFIG_DIR/projects.json" 2>/dev/null
        jq -r 'keys[]' "$HERE/../client/knowledge/rag/projects.json" 2>/dev/null
        [ -n "${SPEAR_PROJECT_ROOT:-}" ] \
            && jq -r 'keys[]' "$SPEAR_PROJECT_ROOT/spear-private/client/knowledge/rag/projects.json" \
                2>/dev/null
    } | sort -u
}

image_config_check_corpora() {
    local known name
    known="$(image_config_corpora)"
    for name in ${1//,/ }; do
        printf '%s\n' "$known" | grep -qxF -- "$name" \
            || die "'$name' is not a registered corpus (spear-chat corpus list)"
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
                *://*|*[[:space:]]*|"") die "registry is a repository path, such as host:5050/group/spear" ;;
                */*:*) die "registry takes no tag: the version is added to it" ;;
            esac ;;
        image)
            case "$2" in
                *://*|*[[:space:]]*|"") die "image is a reference, such as spear:0.5.0-project" ;;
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
            entity-registry) [ "${SPEAR_ENTITY:-local}" != local ] || continue ;;
            project-corpora|project-name) [ -n "${SPEAR_PROJECT_CONFIG:-}" ] || continue ;;
        esac
        var="$(image_config_var "$key")"
        file="$(image_config_file "$key")"
        printf '%-16s %-24s %s\n' "$key" "$var" "$(image_config_read "$file" "$var")"
    done
    echo
    echo "machine  $(readlink -f "$MACHINE_CONF")"
    [ -z "${SPEAR_PROJECT_CONFIG:-}" ] || echo "project  $SPEAR_PROJECT_CONFIG"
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
    if [ "$key" = bake ]; then
        echo "spear-image: 'bake' is now 'project-corpora'" >&2
        key=project-corpora
    fi
    var="$(image_config_var "$key")"
    file="$(image_config_file "$key")"

    # A project file written before the rename keeps its list: the old line
    # is renamed where it stands.

    if [ "$key" = project-corpora ] && grep -qE '^(export )?SPEAR_BAKE=' "$file"; then
        sed -i -E 's/^(export )?SPEAR_BAKE=/\1SPEAR_PROJECT_CORPORA=/' "$file"
        echo "renamed SPEAR_BAKE to SPEAR_PROJECT_CORPORA in $file" >&2
    fi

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
