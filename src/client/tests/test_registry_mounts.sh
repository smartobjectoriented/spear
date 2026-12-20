#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Exercise the launcher's binds of the machine's registry and the move of a
# state directory's registry into it, on the launcher's own functions with
# temporary fixtures: no docker, no image.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spearka-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

for fn in host_jq path_within registry_refusal migrate_state_registry registry_binds; do
    eval "$(sed -n "/^$fn() {/,/^}/p" "$repo/scripts/docker/spearka")"
    declare -F "$fn" >/dev/null || fail "no function $fn in the launcher"
done

HOME="$tmp/home"
CONFIG_DIR="$HOME/.config/spearka"
STATE="$tmp/state"
SOURCE=""
mkdir -p "$STATE/sub" "$HOME/work/a/inner" "$HOME/work/b" "$HOME/proj" "$CONFIG_DIR" "$STATE" "$tmp/srcroot/rel"
STATE_REAL="$STATE"
CONFIG_REAL="$CONFIG_DIR"
HOME_REAL="$HOME"

# The move of the state's registry: kept when the host has the tree and the
# machine's registry lacks the name, the image's paths dropped, once only.

printf '{"b": {"path": "%s"}}\n' "$HOME/work/b" > "$CONFIG_DIR/projects.json"
cat > "$STATE/projects.json" <<EOF
{"a": {"path": "$HOME/work/a", "kind": "generic"},
 "b": {"path": "$HOME/proj"},
 "img": {"path": "/corpora/x"},
 "gone": {"path": "$HOME/nowhere"},
 "legacy": "$HOME/proj"}
EOF
out="$(migrate_state_registry 2>&1)"
case "$out" in *"moved 2 of the 5 corpora"*) ;; *) fail "migration said: $out" ;; esac
[ ! -e "$STATE/projects.json" ] || fail "the state's registry is still there"
ls "$STATE"/migrated-from-client/projects.json.* >/dev/null || fail "the state's registry was not kept"
ls "$CONFIG_DIR"/projects.json.bak-* >/dev/null || fail "no backup of the machine's registry"
[ "$(jq -r 'keys | join(",")' "$CONFIG_DIR/projects.json")" = "a,b,legacy" ] ||
    fail "merged registry: $(cat "$CONFIG_DIR/projects.json")"
[ "$(jq -r .b.path "$CONFIG_DIR/projects.json")" = "$HOME/work/b" ] || fail "the machine's entry was replaced"
[ -z "$(migrate_state_registry 2>&1)" ] || fail "a second run did something"

# The binds: at their own paths, nothing twice, a tree inside another bind
# left to it, the forbidden places refused, relative paths rooted.

cat > "$CONFIG_DIR/projects.json" <<EOF
{"a": {"path": "$HOME/work/a"}, "inner": {"path": "$HOME/work/a/inner"},
 "b": "$HOME/work/b", "here": {"path": "$HOME/proj"},
 "home": {"path": "$HOME"}, "conf": {"path": "$CONFIG_DIR"}, "state": {"path": "$STATE/sub"},
 "missing": {"path": "$HOME/nowhere"}, "rel": {"path": "rel"}}
EOF
BINDS=(-v "$HOME/proj:$HOME/proj" -v "$tmp/srcroot:/opt/llm/spear")
HOST_TREES=()
SPEARKA_CORPUS_ROOT="$tmp/srcroot"
err="$(registry_binds 2>&1 >/dev/null)"
registry_binds 2>/dev/null

targets="$(printf '%s\n' "${BINDS[@]}" | sed -n 's/.*target=//p' | sort | tr '\n' ' ')"
[ "$targets" = "$HOME/work/a $HOME/work/b $tmp/srcroot/rel " ] || fail "bound: $targets"
case "$err" in *"home ($HOME) is not mounted: it would expose the whole home"*) ;; *) fail "home: $err" ;; esac
case "$err" in *"conf ($CONFIG_DIR) is not mounted: it would cover"*) ;; *) fail "conf: $err" ;; esac
case "$err" in *"state ($STATE/sub) is not mounted: it would cover $STATE"*) ;; *) fail "state: $err" ;; esac
case "$err" in *missing*|*inner*|*here*) fail "noise: $err" ;; esac
[ "$(printf '%s\n' "${HOST_TREES[@]}" | sort | tr '\n' ' ')" = "$HOME/proj $HOME/work/a $HOME/work/b $tmp/srcroot/rel " ] ||
    fail "host trees: ${HOST_TREES[*]}"

echo "registry mounts: ok"
