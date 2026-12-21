#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Prepares a workstation to run a project's SPEARKA image from a private
# registry: trusts the registry, logs in, pulls the image and installs the
# spearka launcher.
#
#   spearka-client-setup.sh [spearka-private] [image]
#
# The project's spearka-private (by default the one this script is installed
# in) says everything: image.env names the image, local.conf may override it
# (SPEARKA_IMAGE), and a registry-ca.crt beside them is trusted for the
# registry. The login is each person's own: SPEARKA_REGISTRY_USER and
# SPEARKA_REGISTRY_PASSWORD from the environment, else asked. The inference host (REDS_HOST,
# SPEARKA_REDS_KEY) stays in the project's local.conf, which the launcher reads
# on every start: nothing is copied to ~/.config/spearka.
#
# Needs docker (your user in the docker group) and sudo for the certificate.
# Run it again to update the image.

set -e

usage() {
    echo "usage: $0 [spearka-private] [image]" >&2
    exit 1
}

# Settings written before 0.7 say SPEAR_*, in directories named spear.

former_names() {
    local v
    for v in ${!SPEAR_@}; do printf -v "SPEARKA_${v#SPEAR_}" '%s' "${!v}"; done
}

user_dir() {
    if [ ! -e "$1/spearka" ] && [ -d "$1/spear" ]; then echo "$1/spear"; else echo "$1/spearka"; fi
}

PRIV="${1:-$(dirname "$(readlink -f "$0")")/..}"
[ -d "$PRIV" ] && [ -r "$PRIV/local.conf" ] && [ -r "$PRIV/image.env" ] || usage
PRIV="$(cd "$PRIV" && pwd -P)"
former_names
SPEARKA_IMAGE=
SPEARKA_REGISTRY_USER=${SPEARKA_REGISTRY_USER:-}
SPEARKA_PROJECT_REGISTRY_IMAGE=
SPEARKA_PROJECT_LOCAL_IMAGE=
. "$PRIV/image.env"
. "$PRIV/local.conf"
former_names
IMAGE=${2:-${SPEARKA_IMAGE:-${SPEARKA_PROJECT_REGISTRY_IMAGE:-$SPEARKA_PROJECT_LOCAL_IMAGE}}}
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

    install -D -m 644 "$CA" "$(user_dir "${XDG_CONFIG_HOME:-$HOME/.config}")/registry-ca.crt"
fi

if [ -n "$REG" ]; then
    login=(docker login "$REG")
    [ -n "$SPEARKA_REGISTRY_USER" ] && login+=(-u "$SPEARKA_REGISTRY_USER")
    if [ -n "${SPEARKA_REGISTRY_PASSWORD:-}" ]; then
        printf '%s' "$SPEARKA_REGISTRY_PASSWORD" | "${login[@]}" --password-stdin
    else
        "${login[@]}"
    fi
fi
docker pull "$IMAGE"

# The launcher travels in the image. Its --install writes a personal
# local.conf only when there is none.

tmp=$(mktemp)
docker run --rm --entrypoint cat "$IMAGE" /opt/spearka/spearka > "$tmp"
bash "$tmp" --install --image "$IMAGE"
rm -f "$tmp"

echo
echo "Done. Then, at the project root: . spearka-private/env.sh; spearka"
if [ -n "${REDS_HOST:-}" ]; then
    key=${SPEARKA_REDS_KEY:-$HOME/.ssh/id_ed25519}
    [ -r "$key.pub" ] || echo "note: no $key.pub: run ssh-keygen, or set SPEARKA_REDS_KEY in ${SPEARKA_CONFIG_DIR:-$(user_dir "${XDG_CONFIG_HOME:-$HOME/.config}")}/local.conf"
    echo "spearka-chat needs that public key authorised on ${REDS_HOST#*@}"
fi
