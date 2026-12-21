#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Run the private image registry the workstations pull SPEARKA images from.
#
#     server/registry/run-registry.sh --host NAME [--san NAME|IP]... \
#         [--dir DIR] [--port PORT] [--user NAME] [--name CONTAINER]
#
# DIR (default ~/spearka/registry) holds the three things the container mounts:
#
#     data/            the images; kept across runs
#     certs/           domain.crt and domain.key, TLS for --host
#     auth/htpasswd    the accounts, bcrypt
#
# What is missing is created: a self-signed certificate for --host and every
# --san, valid ten years, and an account --user (default spearka) whose password
# is SPEARKA_REGISTRY_PASSWORD, or one generated here and printed once. What
# exists is kept, so a rerun only restarts the container. The secrets stay in
# DIR: workstations receive certs/domain.crt as their registry-ca.crt
# (scripts/spearka-client-setup.sh) and the password from the operator.

set -euo pipefail

DIR="$HOME/spearka/registry" HOST="" PORT=5000 USER_NAME=spearka NAME=spearka-registry

# A registry set up before 0.7 keeps its files in ~/spear/registry, its
# account and its container under the former names.

if [ ! -e "$DIR" ] && [ -d "$HOME/spear/registry" ]; then
	DIR="$HOME/spear/registry" USER_NAME=spear NAME=spear-registry
fi

SANS=()

die() { echo "run-registry.sh: $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
	case "$1" in
	--dir)  DIR="${2:?}"; shift 2 ;;
	--host) HOST="${2:?}"; shift 2 ;;
	--san)  SANS+=("${2:?}"); shift 2 ;;
	--port) PORT="${2:?}"; shift 2 ;;
	--user) USER_NAME="${2:?}"; shift 2 ;;
	--name) NAME="${2:?}"; shift 2 ;;
	-h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) die "unknown argument: $1" ;;
	esac
done

[ -n "$HOST" ] || die "--host is required: the name workstations reach the registry by"
command -v docker >/dev/null || die "docker is required"
command -v openssl >/dev/null || die "openssl is required"

mkdir -p "$DIR/data" "$DIR/certs" "$DIR/auth"

if [ ! -s "$DIR/certs/domain.crt" ] || [ ! -s "$DIR/certs/domain.key" ]; then
	san="DNS:$HOST"
	for name in "${SANS[@]}"; do
		case "$name" in
		*[!0-9.]*) san="$san,DNS:$name" ;;
		*)         san="$san,IP:$name" ;;
		esac
	done
	openssl req -x509 -newkey rsa:4096 -sha256 -days 3650 -nodes \
		-subj "/CN=$HOST" -addext "subjectAltName=$san" \
		-keyout "$DIR/certs/domain.key" -out "$DIR/certs/domain.crt" 2>/dev/null
	chmod 600 "$DIR/certs/domain.key"
	echo "wrote     $DIR/certs/domain.crt ($san): hand it to workstations as registry-ca.crt"
fi

if [ ! -s "$DIR/auth/htpasswd" ]; then
	password="${SPEARKA_REGISTRY_PASSWORD:-}"
	generated=
	if [ -z "$password" ]; then
		password="$(openssl rand -hex 12)"
		generated=1
	fi
	docker pull -q httpd:2.4-alpine >/dev/null
	docker run --rm --entrypoint htpasswd httpd:2.4-alpine -Bbn "$USER_NAME" "$password" \
		> "$DIR/auth/htpasswd"
	chmod 600 "$DIR/auth/htpasswd"
	echo "wrote     $DIR/auth/htpasswd (account $USER_NAME)"
	[ -z "$generated" ] || echo "password  $password  (shown once; give it to the workstations' operators)"
fi

if docker container inspect "$NAME" >/dev/null 2>&1; then
	docker rm -f "$NAME" >/dev/null
fi

docker run -d --name "$NAME" --restart always -p "$PORT:5000" \
	-v "$DIR/data:/var/lib/registry" \
	-v "$DIR/certs:/certs:ro" \
	-v "$DIR/auth:/auth:ro" \
	-e REGISTRY_HTTP_TLS_CERTIFICATE=/certs/domain.crt \
	-e REGISTRY_HTTP_TLS_KEY=/certs/domain.key \
	-e REGISTRY_AUTH=htpasswd \
	-e REGISTRY_AUTH_HTPASSWD_REALM=spearka \
	-e REGISTRY_AUTH_HTPASSWD_PATH=/auth/htpasswd \
	-e REGISTRY_STORAGE_DELETE_ENABLED=true \
	registry:2 >/dev/null
echo "serving   https://$HOST:$PORT (container $NAME)"
