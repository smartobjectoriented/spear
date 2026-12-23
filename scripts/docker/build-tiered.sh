#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Build the tiered images: harness -> base -> project.
#
#   build-tiered.sh harness
#   build-tiered.sh code    [--tag IMAGE]...
#   build-tiered.sh base    [--base-corpora a,b,c] [--entity NAME] [--licensed]
#                           [--knowledge p,q|all] [--private DIR]
#   build-tiered.sh project [--from spearka:<ver>-base]
#                           [--project-corpora a,b] [--standards DIR] [--licensed] [--tag TAG]
#
# Every option but --private has an equivalent in local.conf (~/.config/spearka;
# SPEARKA_BASE_CORPORA, SPEARKA_ENTITY, SPEARKA_PROJECT_CORPORA, ...), read before
# the flags; a flag overrides the configured value. So on a machine whose
# local.conf names its base corpora and entity, `build-tiered.sh base` alone
# is enough.
#
# The knowledge an image carries is assembled from the knowledge layers,
# each a client/knowledge directory: the harness's, of this checkout; a base
# spearka-private's, named by --private (the spearka-private directory or the one
# holding it), without which a base carries the harness's alone; and for a
# project, its spearka-private's, the one above the current directory.
#
# A project adds its own standards too: --licensed takes the licensed documents
# of --standards DIR (a store holding, say, only one private standard), appended over the
# base's. So another entity's project image = the reds base + a private standard.
#
# Each tier is built as a content image, <tag>-content, and the harness code is
# laid on it last (Dockerfile.code): a new harness then changes one small layer
# of the base and of the project, not the tens of GB of content above it. The
# `code` tier does only that: it lays the current code on the content images
# already built, base and project, without restaging any content.
#
# Each tier is built FROM the one below it. The legacy flat profiles
# (public|reds|private) stay in build.sh, untouched; this script only knows the
# three new tiers and leaves everything else alone.
#
# It reuses the staging programs as they are. spearka-tools gen-registry takes any non-
# "public" profile as "the whole map", and spearka-tools stage-standards's profile is
# mapped here (base -> public, or private with --licensed; project -> private),
# so neither needs a new profile value.

set -e

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
[ -r "$REPO/scripts/common/banner.sh" ] && . "$REPO/scripts/common/banner.sh"
HERE="$REPO/scripts/docker"
# The staging programs (spearka-tools gen-registry, spearka-tools stage-*), as the build installs them.
BIN="${SPEARKA_BIN_DIR:-$REPO/bin}"
APP="${SPEARKA_APP:-$REPO/client}"
VERSION="$("$REPO/scripts/spearkaversion.sh")"
LABEL=spearka

die() { echo "build-tiered: $*" >&2; exit 1; }

# Buildkit's default provenance/SBOM attestations turn the image into a multi-
# manifest index whose attestation blob some registries (GitLab's) reject on
# push. These images record their own provenance in their manifest, so the
# buildkit attestations add nothing here -- off they go.

ATTEST=(--provenance=false --sbom=false)

TIER="${1:-}"; shift || true
case "$TIER" in
    harness|code|base|project) ;;
    ""|-h|--help) sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "tier must be harness, code, base or project, not '$TIER'" ;;
esac

# The machine's configuration, exactly as build.sh and the launchers read it:
# the tier choices that used to be flags (SPEARKA_BASE_CORPORA,
# SPEARKA_PROJECT_CORPORA, SPEARKA_ENTITY, ...), local.conf of the configuration
# directory.

. "$REPO/scripts/common/spearka-bin.sh"
CONF="$(spearka_config_dir)/local.conf"
if [ -r "$CONF" ]; then
    echo "   settings  $CONF"
    spearka_source "$CONF"
fi

. "$REPO/scripts/common/image-project-config.sh"
# Base and harness remain machine-wide; project builds layer local settings
# on top. A default code refresh needs only the current project's name.
case "$TIER" in
    project) spearka_image_project_config ;;
    code) [ "$#" -gt 0 ] || spearka_image_select_project ;;
esac

# The choices come from the configuration above; a flag below overrides it.

BASE_CORPORA="${SPEARKA_BASE_CORPORA:-}"
PROJECT_CORPORA="${SPEARKA_PROJECT_CORPORA:-}"
KNOWLEDGE="${SPEARKA_KNOWLEDGE:-}"
ENTITY="${SPEARKA_ENTITY:-local}"
FROM_BASE="${SPEARKA_FROM_BASE:-}"
TAG="${SPEARKA_TAG:-}"
STANDARDS_STORE="${SPEARKA_STANDARDS_STORE:-}"
LICENSED="${SPEARKA_LICENSED:-0}"
PRIVATE=""
LAY=()

while [ $# -gt 0 ]; do
    case "$1" in
        --base-corpora)   BASE_CORPORA="$2"; shift 2 ;;
        --project-corpora) PROJECT_CORPORA="$2"; shift 2 ;;
        --knowledge) KNOWLEDGE="$2"; shift 2 ;;
        --entity)    ENTITY="$2"; shift 2 ;;
        --from)      FROM_BASE="$2"; shift 2 ;;
        --private)   PRIVATE="$2"; shift 2 ;;
        --tree)      die "--tree is gone: a project's knowledge is its spearka-private/client/knowledge, found from the current directory" ;;
        --standards) STANDARDS_STORE="$2"; shift 2 ;;
        --licensed)  LICENSED=1; shift ;;
        --tag)       TAG="$2"; LAY+=("$2"); shift 2 ;;
        *) die "unknown option: $1" ;;
    esac
done

[ -z "$PRIVATE" ] || [ "$TIER" = base ] || die "--private names a base's spearka-private: build-tiered.sh base --private DIR"
[ -f "$REPO/src/include/client/spearka-chat/chat.h" ] || die "no harness sources under $REPO/src"
[ -f "$APP/agent/tool_schemas.json" ] || die "no harness data under $APP — set SPEARKA_APP"

EMPTY="$(mktemp -d)"
STAGE="$(mktemp -d)"
trap 'rm -rf "$EMPTY" "$STAGE"' EXIT

exists() { docker image inspect "$1" >/dev/null 2>&1; }

# The harness's knowledge layer, and whether it holds a file git does not
# track: dropped there on this machine, it is no more publishable than a
# spearka-private's.

HARNESS_KNOWLEDGE="$APP/knowledge"
[ -d "$HARNESS_KNOWLEDGE" ] || die "no knowledge directory at $HARNESS_KNOWLEDGE"

harness_knowledge_untracked() {
    local rel
    rel="$(realpath -m --relative-to="$REPO" "$HARNESS_KNOWLEDGE")"
    case "$rel" in ../*|/*) return 0 ;; esac
    git -C "$REPO" rev-parse --git-dir >/dev/null 2>&1 || return 0
    [ -n "$(git -C "$REPO" ls-files --others -- "$rel")" ]
}

# --private DIR: the spearka-private directory itself, or the one holding it.
# Its knowledge layer must exist; spearka-init --base DIR makes one.

private_knowledge() {
    local dir="$1"
    [ -d "$dir" ] || die "--private: not a directory: $dir"
    dir="$(cd "$dir" && pwd -P)"
    if [ -d "$(spearka_private "$dir")/client/knowledge" ]; then
        dir="$(spearka_private "$dir")"
    elif [ ! -d "$dir/client/knowledge" ] || { [ "${dir##*/}" != spearka-private ] && [ "${dir##*/}" != spear-private ]; }; then
        die "--private: neither $dir nor $dir/spearka-private holds client/knowledge (spearka-init --base DIR makes one; spearka-init --base DIR --refresh migrates an old layout)"
    fi
    printf '%s/client/knowledge\n' "$dir"
}

# redistributable=true only if every baked corpus is public:true and no licensed
# standard travels. Reads projects.json; unknown or unmarked corpus => private.

all_public() {
    local list="$1"
    [ -n "$list" ] || return 0
    jq -e --arg names "$list" '
        . as $reg
        | [$names | split(",")[] | select(. != "")
           | ($reg[.] | type == "object" and .public == true)]
        | all' "$(spearka_config_dir)/projects.json" >/dev/null 2>&1
}

write_manifest() {
    # $1 = out file, $2 = corpus list
    local out="$1" corpora="$2"
    mkdir -p "$(dirname "$out")"
    jq -n --arg profile "$TIER" --arg entity "$ENTITY" --arg version "$VERSION" \
        --arg built "$(date -Iseconds)" --arg corpora "$corpora" \
        --argjson licensed "$([ "${LICENSED:-0}" != 0 ] && echo true || echo false)" \
        --arg harness "$HARNESS" --arg base "$FROM_BASE" '{
            profile: $profile,
            entity: $entity,
            version: $version,
            built: $built,
            corpora: [$corpora | split(",")[] | select(. != "")],
            licensed: $licensed,
            harness_image: $harness,
            base_image: $base
        }' > "$out"
    echo "   manifest  $out"
}

RUNTIME="spearka:$VERSION-runtime"
TOOLS="spearka:$VERSION-tools"
CODE="spearka:$VERSION-code"

# The harness's targets: the runtime, the tools and the code alone. With
# arguments, only those targets: everything but the harness tier rebuilds the
# tools and the code, never the runtime, which a pruned build cache would
# otherwise rebuild from scratch.

build_harness() {
    local target tag targets=("$@")

    [ "${#targets[@]}" -gt 0 ] || targets=(runtime tools code)

    for target in "${targets[@]}"; do
        tag="spearka:$VERSION-$target"
        echo "== building $tag ($target) =="
        docker build -f "$REPO/docker/Dockerfile.harness" --target "$target" \
            "${ATTEST[@]}" \
            --build-context "repo=$REPO" \
            --label "$LABEL.profile=harness" \
            --label "$LABEL.built=$(date -Iseconds)" \
            --label "$LABEL.redistributable=true" \
            -t "$tag" "$APP"
    done
}

# $1 = the content image, $2 = the image it becomes with the code on top. The
# content image's labels are inherited; only the build date is new, and
# spearka.content names the content, so the launcher keeps the index volume it
# filled from it across code updates. $3, when given, is that name instead:
# the content of a finished image laid on again is the one it already names.

lay_code() {
    local root=/opt/spearka

    # A content image of before 0.7 keeps its tree under /opt/spear.

    if docker image inspect -f '{{range .Config.Env}}{{println .}}{{end}}' "$1" | grep -qx 'SPEAR_ROOT=/opt/spear' &&
            ! docker image inspect -f '{{range .Config.Env}}{{println .}}{{end}}' "$1" | grep -q '^SPEARKA_ROOT='; then
        root=/opt/spear
    fi
    echo "== laying $CODE on $1 -> $2 =="
    docker build -f "$REPO/docker/Dockerfile.code" \
        "${ATTEST[@]}" \
        --build-arg "CONTENT_IMAGE=$1" \
        --build-arg "ROOT=$root" \
        --build-context "tools=docker-image://$TOOLS" \
        --build-context "code=docker-image://$CODE" \
        --label "$LABEL.built=$(date -Iseconds)" \
        --label "$LABEL.content=${3:-$(docker image inspect -f '{{.Id}}' "$1")}" \
        -t "$2" "$EMPTY"
    echo "built $2"
}

# Claude Code over a finished base or project, when the machine asks for it
# (SPEARKA_CLAUDE=1). Never over the harness, which is redistributable.

lay_claude() {
    [ "${SPEARKA_CLAUDE:-0}" = 1 ] || return 0
    echo "== adding Claude Code to $1 =="
    "$HERE/add-claude.sh" "$1"
}

case "$TIER" in

harness)
    build_harness
    lay_code "$RUNTIME" "${TAG:-spearka:$VERSION-harness}"
    ;;

code)
    build_harness tools code
    exists "$RUNTIME" && lay_code "$RUNTIME" "spearka:$VERSION-harness"
    [ "${#LAY[@]}" -gt 0 ] || LAY=("spearka:$VERSION-base" "spearka:$VERSION-$(spearka_image_tier_suffix project)")

    # A pulled image comes without its content image. It becomes the content
    # image itself, once: Dockerfile.code replaces the code it carries, and
    # the next build lays on it again rather than on its own result.

    for image in "${LAY[@]}"; do
        if exists "$image-content"; then
            :
        elif exists "$image"; then
            echo "   $image-content not found -- $image becomes it"
            docker tag "$image" "$image-content"
        else
            echo "   neither $image-content nor $image found -- nothing laid"
            continue
        fi

        lay_code "$image-content" "$image" \
            "$(docker image inspect -f '{{ index .Config.Labels "spearka.content" }}' "$image-content")"
        lay_claude "$image"
    done
    ;;

base)
    [ -n "$BASE_CORPORA" ] || die "base needs --base-corpora a,b,c (the common corpora, the build system included)"
    HARNESS="spearka:$VERSION-harness"
    exists "$RUNTIME" || build_harness runtime
    TAG="${TAG:-spearka:$VERSION-base}"

    # The knowledge layers: the harness's, and the base spearka-private's.

    LAYERS=(--knowledge "$HARNESS_KNOWLEDGE")
    BASE_PRIVATE=""
    if [ -n "$PRIVATE" ]; then
        BASE_PRIVATE="$(private_knowledge "$PRIVATE")"
        LAYERS+=(--knowledge "$BASE_PRIVATE")
        echo "   private   ${BASE_PRIVATE%/client/knowledge}"
    fi

    # The registry (whole map, with the layers' declarations), then the base
    # corpora staged: index cut to them, the knowledge, the standards, the
    # knowledge seed, and the baked corpora.

    "$BIN/spearka-tools" gen-registry --profile private "${LAYERS[@]}" || echo "   (some corpora skipped)" >&2

    IDX="${SPEARKA_INDEX_DIR:-${SPEARKA_DB_PATH:-$(spearka_state_dir)/vector-store}}"
    if [ -d "$IDX" ]; then
        "$BIN/spearka-tools" stage-index --bake "$BASE_CORPORA" --index "$IDX" "$STAGE/index"
    else
        echo "   index    (absent — base carries no prebuilt index)"; mkdir -p "$STAGE/index"
    fi

    "$BIN/spearka-tools" stage-content --bake "$BASE_CORPORA" "${LAYERS[@]}" "$STAGE/knowledge"

    # A document licensed to the entity (/standard license ID REV reds) is
    # carried by its base, without the PDF; then the base is not redistributable.

    STD_ARGS=(--profile public)
    [ "$ENTITY" != local ] && STD_ARGS=(--profile reds --licensee "$ENTITY")
    [ "$LICENSED" = 1 ] && STD_ARGS=(--profile private)
    "$BIN/spearka-tools" stage-standards "${STD_ARGS[@]}" "$STAGE/standards"

    SPEARKA_COMMON_STATE_DIR="${SPEARKA_COMMON_STATE_DIR:-}" \
        "$BIN/spearka-tools" stage-knowledge --workspaces "$KNOWLEDGE" "$STAGE/common"

    # What the base spearka-private published (rag/knowledge.sqlite3) is merged
    # over that seed, as a container merges a project's at its start.

    PUBLISHED="${BASE_PRIVATE:+$BASE_PRIVATE/rag/knowledge.sqlite3}"
    if [ -n "$PUBLISHED" ] && [ -f "$PUBLISHED" ]; then
        "$BIN/spearka-chat" setup consolidate --into "$STAGE/common/knowledge.sqlite3" \
            "$PUBLISHED" --apply >/dev/null || die "cannot merge $PUBLISHED"
        echo "   knowledge $PUBLISHED  (merged)"
    fi

    "$BIN/spearka-tools" stage-corpora --bake "$BASE_CORPORA" --restrict-registry "${LAYERS[@]}" \
        "$STAGE/baked" || true

    NOTES="${SPEARKA_NOTES_DIR:-$REPO/claude}"; [ -d "$NOTES" ] || NOTES="$EMPTY"

    write_manifest "$STAGE/manifest/base-manifest.json" "$BASE_CORPORA"

    # A base spearka-private's knowledge, the harness's untracked files and the
    # notes are a deployment's own: a base carrying any of them is not
    # redistributable either.

    REDIST=false
    if [ "$LICENSED" = 0 ] && all_public "$BASE_CORPORA" \
        && [ -z "$BASE_PRIVATE" ] && ! harness_knowledge_untracked && [ "$NOTES" = "$EMPTY" ] \
        && ! grep -qs '"source_origin": *"LICENSED_STANDARD"' "$STAGE"/standards/*/*/manifest.json; then
        REDIST=true
    fi

    echo "== building $TAG (base, entity=$ENTITY, redistributable=$REDIST) =="
    docker build -f "$REPO/docker/Dockerfile.base" \
        "${ATTEST[@]}" \
        --build-arg "RUNTIME_IMAGE=$RUNTIME" \
        --build-context "repo=$REPO" \
        --build-context "index=$STAGE/index" \
        --build-context "knowledge=$STAGE/knowledge" \
        --build-context "notes=$NOTES" \
        --build-context "standards=$STAGE/standards" \
        --build-context "common=$STAGE/common" \
        --build-context "baked=$STAGE/baked" \
        --build-context "manifest=$STAGE/manifest" \
        --label "$LABEL.profile=base" \
        --label "$LABEL.entity=$ENTITY" \
        --label "$LABEL.built=$(date -Iseconds)" \
        --label "$LABEL.redistributable=$REDIST" \
        -t "$TAG-content" "$APP"
    build_harness tools code
    lay_code "$TAG-content" "$TAG"
    lay_claude "$TAG"
    ;;

project)
    [ -n "$FROM_BASE" ] || FROM_BASE="spearka:$VERSION-base"
    exists "$FROM_BASE-content" \
        || die "$FROM_BASE-content not found — build the base first: spearka-image build base ..."
    [ -n "${SPEARKA_PROJECT_ROOT:-}" ] \
        || die "project runs inside a project: a tree with spearka-private/local.conf and image.env (spearka-init)"
    PROJECT_KNOWLEDGE="$(spearka_private "$SPEARKA_PROJECT_ROOT")/client/knowledge"
    [ -d "$PROJECT_KNOWLEDGE" ] \
        || die "no $PROJECT_KNOWLEDGE: spearka-init --refresh, at $SPEARKA_PROJECT_ROOT, migrates an old spearka-private"
    TAG="${TAG:-spearka:$VERSION-$(spearka_image_tier_suffix project)}"
    HARNESS=""

    # The project's knowledge layer is staged alone and laid over the
    # base's; the registry also reads the harness's declarations.

    "$BIN/spearka-tools" gen-registry --profile private --knowledge "$HARNESS_KNOWLEDGE" \
        --knowledge "$PROJECT_KNOWLEDGE" || echo "   (some corpora skipped)" >&2

    # Keep the base's immutable index layer; export only the project delta.
    IDX="${SPEARKA_INDEX_DIR:-${SPEARKA_DB_PATH:-$(spearka_state_dir)/vector-store}}"
    if [ -d "$IDX" ] && [ -n "$PROJECT_CORPORA" ]; then
        "$BIN/spearka-tools" stage-index --bake "$PROJECT_CORPORA" --index "$IDX" "$STAGE/index"
    else
        mkdir -p "$STAGE/index"
    fi

    # Read the actual parent registry. It may have been built on another host.
    docker run --rm --entrypoint cat "$FROM_BASE-content" /opt/spearka/client/projects.json > "$STAGE/base-registry.json"
    BASE_CONTENT_ID="$(docker image inspect -f '{{.Id}}' "$FROM_BASE-content")"
    [ -n "$BASE_CONTENT_ID" ] || die "cannot identify base content"

    "$BIN/spearka-tools" stage-content --bake "$PROJECT_CORPORA" --knowledge "$PROJECT_KNOWLEDGE" \
        "$STAGE/knowledge"

    "$BIN/spearka-tools" stage-corpora --bake "$PROJECT_CORPORA" --restrict-registry \
        --knowledge "$HARNESS_KNOWLEDGE" --knowledge "$PROJECT_KNOWLEDGE" \
        --inherit-registry "$STAGE/base-registry.json" "$STAGE/baked" || die "project corpus staging failed"

    # The project's own standards, appended over the base's: a licensed
    # document it is entitled to (--licensed), from its own store (--standards),
    # or else the documents licensed to the project by name
    # (/standard license ID REV <SPEARKA_PROJECT_NAME>). Empty otherwise.

    if [ -n "$STANDARDS_STORE" ] || [ "$LICENSED" = 1 ]; then
        STD_PROFILE=public; [ "$LICENSED" = 1 ] && STD_PROFILE=private
        STORE_ARG=(); [ -n "$STANDARDS_STORE" ] && STORE_ARG=(--store "$STANDARDS_STORE")
        "$BIN/spearka-tools" stage-standards --profile "$STD_PROFILE" "${STORE_ARG[@]}" "$STAGE/standards"
    elif [ -n "${SPEARKA_PROJECT_NAME:-}" ]; then
        "$BIN/spearka-tools" stage-standards --profile reds --licensee "$SPEARKA_PROJECT_NAME" \
            --licensed-only "$STAGE/standards"
    else
        mkdir -p "$STAGE/standards"
    fi

    write_manifest "$STAGE/manifest/project-manifest.json" "$PROJECT_CORPORA"

    echo "== building $TAG (project, FROM $FROM_BASE) =="
    docker build -f "$REPO/docker/Dockerfile.project" \
        "${ATTEST[@]}" \
        --build-arg "BASE_IMAGE=$FROM_BASE-content" \
        --build-context "repo=$REPO" \
        --build-context "index=$STAGE/index" \
        --build-context "knowledge=$STAGE/knowledge" \
        --build-context "baked=$STAGE/baked" \
        --build-context "standards=$STAGE/standards" \
        --build-context "manifest=$STAGE/manifest" \
        --label "$LABEL.profile=project" \
        --label "$LABEL.index.base=$BASE_CONTENT_ID" \
        --label "$LABEL.entity=$ENTITY" \
        --label "$LABEL.built=$(date -Iseconds)" \
        --label "$LABEL.redistributable=false" \
        -t "$TAG-content" "$APP"
    build_harness tools code
    lay_code "$TAG-content" "$TAG"
    lay_claude "$TAG"
    ;;
esac
