#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Add Claude Code to a SPEARKA image that is already built:
#
#     add-claude.sh IMAGE [TAG]
#
# TAG defaults to IMAGE itself: the image gains a layer and keeps its name.
# The image has to be built from a harness that has the `claude` command.

set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
IMAGE="$1"
TAG="${2:-$1}"

[ -n "$IMAGE" ] || { sed -n '2,7p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }

# Names the image's own directory of Claude Code's state: its entity and its
# tier, and the project when the tag names one.

label() {
    docker image inspect -f "{{ or (index .Config.Labels \"spearka.$1\") (index .Config.Labels \"spear.$1\") }}" "$IMAGE"
}

KEY="$(label entity)-$(label profile)"
case "${TAG##*:}" in *-project-*) KEY="$KEY-${TAG##*-project-}" ;; esac
KEY="$(printf '%s' "$KEY" | tr -c 'A-Za-z0-9._-' '_')"

# Claude Code is not ours to hand out: push.sh reads this label.

docker build --build-arg "BASE=$IMAGE" --build-arg "STATE_KEY=$KEY" --provenance=false --sbom=false \
    --label spearka.redistributable=false -t "$TAG" - < "$HERE/../../docker/Dockerfile.claude"

echo "built $TAG"
