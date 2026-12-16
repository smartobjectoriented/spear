#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Turn a fresh SPEAR checkout into an image-build host.
#
#     scripts/bootstrap-buildhost.sh
#     scripts/bootstrap-buildhost.sh --full
#     scripts/bootstrap-buildhost.sh --index-from /path/to/vector-store
#     scripts/bootstrap-buildhost.sh --projects /path/to/projects.json
#
# `spear-image build` reuses the staging tools (spear-tools gen-registry,
# spear-tools stage-*), programs of the harness's own build that read the corpus
# index -- so a checkout cannot build an image until it has three
# machine-local things the repository deliberately does not carry: the built
# programs (bin/), a corpus registry (client/projects.json) and a
# prebuilt index (client/vector-store). This sets them up, idempotently.
#
# What a build actually needs is narrow: the staging tools COPY an existing
# index, they do not embed, so the default configures and builds the harness
# with CMake and nothing more -- enough to build an image from an index that
# already exists. --full runs client/deploy/install.sh instead, which also
# builds llama-server and fetches the embedding models: what BUILDING an
# index or running spear-chat natively needs. --force reconfigures the build
# from scratch. The system packages the build needs are named when missing.
#
# The index itself is not built here -- that is the corpora's embeddings, hours
# of GPU work. Point --index-from at one to copy (another host's, or a release
# artifact), or build it afterwards with `spear-chat corpus add --autoindex` /
# `/reindex` (offloading embeddings with SPEAR_EMBED_REMOTE). Likewise the
# registry: --projects copies one, or `spear-chat corpus add` writes it corpus by
# corpus.
#
# After this, `spear-configure` writes client/local.conf; set SPEAR_ENTITY,
# SPEAR_COMMONS and the entity registry there (see client/local.conf.example).

set -e

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
# The release this is: "[spear vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$HERE/common/banner.sh" ] && . "$HERE/common/banner.sh"
REPO="$(cd "$HERE/.." && pwd)"
APP="$REPO/client"

usage() { sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }
die()   { echo "bootstrap-buildhost: $*" >&2; exit 1; }

BUILD="${SPEAR_BUILD_DIR:-$REPO/build}"
FULL=0
FORCE=0
INDEX_FROM=""
PROJECTS=""

while [ $# -gt 0 ]; do
    case "$1" in
        --full)       FULL=1; shift ;;
        --force)      FORCE=1; shift ;;
        --index-from) INDEX_FROM="$2"; shift 2 ;;
        --projects)   PROJECTS="$2"; shift 2 ;;
        -h|--help)    usage ;;
        *)            die "unknown option: $1 (see --help)" ;;
    esac
done

[ -f "$REPO/CMakeLists.txt" ] && [ -d "$APP/cli" ] || die "no harness under $REPO -- run this from a SPEAR checkout"

# ── the programs ─────────────────────────────────────────────────────────
# Idempotent: CMake rebuilds what changed. The launchers and the image
# scripts find the programs in bin/, or through SPEAR_BIN_DIR.

if [ "$FULL" = 1 ]; then
    echo "   build     client/deploy/install.sh (full: harness, llama-server, embedding models)"
    SPEAR_BUILD_DIR="$BUILD" bash "$APP/deploy/install.sh"
else
    missing=()
    for tool in cc cmake pkg-config; do
        command -v "$tool" >/dev/null || missing+=("$tool")
    done
    for lib in libcurl libpcre2-8 sqlite3 libxml-2.0 openssl bdw-gc; do
        command -v pkg-config >/dev/null && pkg-config --exists "$lib" || missing+=("$lib")
    done
    [ "${#missing[@]}" -eq 0 ] || die "missing to build the harness: ${missing[*]} (client/deploy/install.sh names their packages)"

    FRESH=()
    [ "$FORCE" = 1 ] && FRESH=(--fresh)
    echo "   build     $BUILD (cmake${FRESH:+ --fresh}; --full for llama-server and the models)"
    cmake "${FRESH[@]}" -S "$REPO" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$BUILD" -j"$(nproc)" >/dev/null
fi

# ── the corpus registry ──────────────────────────────────────────────────

if [ -n "$PROJECTS" ]; then
    [ -r "$PROJECTS" ] || die "--projects: cannot read $PROJECTS"
    cp "$PROJECTS" "$APP/projects.json"
    echo "   registry  copied $PROJECTS -> client/projects.json"
elif [ -r "$APP/projects.json" ]; then
    echo "   registry  client/projects.json (present)"
else
    echo "   registry  client/projects.json MISSING -- copy one (--projects FILE) or"
    echo "             register corpora with 'spear-chat corpus add'"
fi

# ── the index ────────────────────────────────────────────────────────────

# A tree indexed before the rename keeps its store under "chromadb".
IDX="$APP/vector-store"
[ ! -e "$IDX" ] && [ -f "$APP/chromadb/vector-store.sqlite3" ] && IDX="$APP/chromadb"

if [ -n "$INDEX_FROM" ]; then
    [ -d "$INDEX_FROM" ] || die "--index-from: not a directory: $INDEX_FROM"
    if [ -d "$IDX" ] && [ "$FORCE" = 0 ]; then
        echo "   index     client/${IDX##*/} (present; --force to replace)"
    else
        [ "$FORCE" = 1 ] && rm -rf "$IDX"
        IDX="$APP/vector-store"
        echo "   index     copying $INDEX_FROM -> client/vector-store"
        cp -a "$INDEX_FROM" "$IDX"
    fi
elif [ -d "$IDX" ]; then
    echo "   index     client/${IDX##*/} (present)"
else
    echo "   index     client/${IDX##*/} MISSING -- copy one (--index-from DIR), or build"
    echo "             it with 'spear-chat corpus add --autoindex' / '/reindex'"
fi

# ── report what a build would find ─────────────────────────────────────────

echo
[ -x "$REPO/bin/spear-chat" ] || die "the build produced no programs in $REPO/bin"
echo "   programs  $(find "$REPO/bin" -maxdepth 1 -type f -name 'spear-*' | wc -l) in $REPO/bin"

ready=1
[ -r "$APP/projects.json" ] || ready=0
[ -d "$IDX" ]      || ready=0

if [ "$ready" = 1 ]; then
    cat <<MSG

This checkout can build images. Next:
  - spear-configure            # writes client/local.conf
  - in local.conf: SPEAR_ENTITY, SPEAR_COMMONS and the entity registry
    (see client/local.conf.example)
  - spear-image build harness && spear-image build base
MSG
else
    cat <<MSG

Programs built; the registry and/or index are still missing (see above). Supply
them, then re-run this to confirm, and configure with spear-configure.
MSG
fi
