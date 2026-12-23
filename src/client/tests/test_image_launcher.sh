#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Exercise how the launcher names an image and the volumes of its index, on
# its own code with a docker of fixtures: no image, no container.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spearka-checkout}" && pwd)
launcher="$repo/scripts/docker/spearka"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }
die() { echo "$*" >&2; exit 1; }

# What the fixture docker knows: labels as NAME=VALUE, volumes, local images.

LABELS=()
VOLUMES=""
IMAGES=""

docker() {
    local l
    case "$1 $2" in
        "image inspect")
            case "$*" in
                *"Config.Env"*) printf '%s\n' SPEARKA_SHIPPED_DB_PATH=/base SPEARKA_PROJECT_DB_PATH=/project ;;
                *"Config.Labels"*)
                    for l in "${LABELS[@]}"; do
                        case "$*" in *"\"${l%%=*}\""*) echo "${l#*=}" ;; esac
                    done ;;
                *) case " $IMAGES " in *" $3 "*) ;; *) return 1 ;; esac ;;
            esac ;;
        "volume inspect") case " $VOLUMES " in *" $3 "*) ;; *) return 1 ;; esac ;;
    esac
}

# --image

eval "$(sed -n '/^named_image() {/,/^}/p' "$launcher")"
declare -F named_image >/dev/null || fail "no named_image in the launcher"
CONFIG_DIR="$tmp"
SPEARKA_IMAGE_ACME=registry.example/spearka:1-acme
SPEARKA_IMAGE_TEST_LAB=spearka:1-lab
IMAGES="plain"

expect() {
    named_image "$1"
    [ "$IMAGE" = "$2" ] || fail "--image $1 gave $IMAGE"
}

expect acme registry.example/spearka:1-acme
expect test-lab spearka:1-lab
expect plain plain
expect spearka:1-base spearka:1-base
expect host:5000/a/b:1 host:5000/a/b:1
! (named_image nope) 2>"$tmp/err" || fail "an unknown name was accepted"
grep -q "acme test_lab" "$tmp/err" || fail "the names were not listed: $(cat "$tmp/err")"

# The index volumes: a base and its project never share one.

volumes() {
    INDEX=()
    eval "$(sed -n '/^INDEX=()$/,/^mount_index .*PROJECT_DB_PATH/p' "$launcher")" 2>/dev/null
    echo "${INDEX[*]}"
}

IMAGE=x
want="-v spearka-index-bbbbbbbbbbbb:/base -v spearka-index-project-cccccccccccc:/project"
LABELS=(spearka.content=sha256:cccccccccccccc spearka.index.base=sha256:bbbbbbbbbbbbbb)
[ "$(volumes)" = "$want" ] || fail "present labels: $(volumes)"
LABELS=(spearka.content=sha256:cccccccccccccc spear.index.base=sha256:bbbbbbbbbbbbbb)
[ "$(volumes)" = "$want" ] || fail "former base label: $(volumes)"
VOLUMES="spear-index-bbbbbbbbbbbb spear-index-cccccccccccc"
[ "$(volumes)" = "-v spear-index-bbbbbbbbbbbb:/base -v spear-index-cccccccccccc:/project" ] ||
    fail "volumes filled before 0.7: $(volumes)"

echo "image names and index volumes: ok"
