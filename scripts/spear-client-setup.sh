#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Prepares a workstation to run a project's SPEAR image from a private
# registry: trusts the registry, logs in, pulls the image and installs the
# spear launcher.
#
#   spear-client-setup.sh [spear-private] [image]
#
# The project's spear-private (by default the one this script is installed
# in) says everything: image.env names the image, local.conf may override it
# (SPEAR_IMAGE), and a registry-ca.crt beside them is trusted for the
# registry. The login is each person's own: SPEAR_REGISTRY_USER and
# SPEAR_REGISTRY_PASSWORD from the environment, else asked. The inference host (REDS_HOST,
# SPEAR_REDS_KEY) stays in the project's local.conf, which the launcher reads
# on every start: nothing is copied to ~/.config/spear.
#
# Needs docker (your user in the docker group) and sudo for the certificate.
# Run it again to update the image.

set -e

usage() {
    echo "usage: $0 [spear-private] [image]" >&2
    exit 1
}

PRIV="${1:-$(dirname "$(readlink -f "$0")")/..}"
[ -d "$PRIV" ] && [ -r "$PRIV/local.conf" ] && [ -r "$PRIV/image.env" ] || usage
PRIV="$(cd "$PRIV" && pwd -P)"
SPEAR_IMAGE=
SPEAR_REGISTRY_USER=${SPEAR_REGISTRY_USER:-}
SPEAR_PROJECT_REGISTRY_IMAGE=
SPEAR_PROJECT_LOCAL_IMAGE=
. "$PRIV/image.env"
. "$PRIV/local.conf"
IMAGE=${2:-${SPEAR_IMAGE:-${SPEAR_PROJECT_REGISTRY_IMAGE:-$SPEAR_PROJECT_LOCAL_IMAGE}}}
[ -n "$IMAGE" ] || { echo "$PRIV names no image; give it" >&2; exit 1; }

# The registry is the image name's first component, when it is a host.

REG=
case "${IMAGE%%/*}" in
    *.*|*:*|localhost) [ "$IMAGE" != "${IMAGE%%/*}" ] && REG=${IMAGE%%/*} ;;
esac

CA="$PRIV/registry-ca.crt"
if [ -n "$REG" ] && [ -r "$CA" ]; then
    sudo install -D -m 644 "$CA" "/etc/docker/certs.d/$REG/ca.crt"

    # Kept for the launcher, which trusts it again when run outside the clone.

    install -D -m 644 "$CA" "${XDG_CONFIG_HOME:-$HOME/.config}/spear/registry-ca.crt"
fi

if [ -n "$REG" ]; then
    login=(docker login "$REG")
    [ -n "$SPEAR_REGISTRY_USER" ] && login+=(-u "$SPEAR_REGISTRY_USER")
    if [ -n "${SPEAR_REGISTRY_PASSWORD:-}" ]; then
        printf '%s' "$SPEAR_REGISTRY_PASSWORD" | "${login[@]}" --password-stdin
    else
        "${login[@]}"
    fi
fi
docker pull "$IMAGE"

# The launcher travels in the image. Its --install writes a personal
# local.conf only when there is none.

tmp=$(mktemp)
docker run --rm --entrypoint cat "$IMAGE" /opt/spear/spear > "$tmp"
bash "$tmp" --install --image "$IMAGE"
rm -f "$tmp"

echo
echo "Done. Then, at the project root: . spear-private/env.sh; spear"
if [ -n "${REDS_HOST:-}" ]; then
    key=${SPEAR_REDS_KEY:-$HOME/.ssh/id_ed25519}
    [ -r "$key.pub" ] || echo "note: no $key.pub: run ssh-keygen, or set SPEAR_REDS_KEY in ${SPEAR_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/spear}/local.conf"
    echo "spear-chat needs that public key authorised on ${REDS_HOST#*@}"
fi
