#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Exercise what the launcher tells the container about the GPU host that
# embeds the corpora, on its own function with fixtures: no docker, no ssh.

set -e
repo=$(cd "${1:?usage: $0 /path/to/spearka-checkout}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

eval "$(sed -n '/^embed_remote_args() {/,/^}/p' "$repo/scripts/docker/spearka")"
declare -F embed_remote_args >/dev/null || fail "no embed_remote_args in the launcher"

HOME="$tmp/home"
CONFIG_DIR="$HOME/.config/spearka"
STATE="$tmp/state"
mkdir -p "$CONFIG_DIR" "$HOME/.ssh" "$STATE/home/.ssh"
unset SPEARKA_EMBED_REMOTE SPEARKA_EMBED_REMOTE_SSH_OPTS SPEARKA_EMBED_REMOTE_CMD

run() {
    ENVS=()
    BINDS=()
    embed_remote_args 2>"$tmp/err"
}

run
[ ${#ENVS[@]} -eq 0 ] || fail "nothing configured, yet: ${ENVS[*]}"

# A target without a worker command is said, and not passed.

printf 'op@gpu\n-o IdentitiesOnly=yes -i $HOME/.ssh/key\n' > "$CONFIG_DIR/active-embed-remote.conf"
run
[ ${#ENVS[@]} -eq 0 ] || fail "no command, yet: ${ENVS[*]}"
grep -q "names no command" "$tmp/err" || fail "the missing command was not said"

# The host's key is never bound: its public half is.

printf '# the worker\n\n~/embed/run-worker.sh --x\n' > "$CONFIG_DIR/active-embed-remote-cmd.conf"
touch "$HOME/.ssh/key" "$HOME/.ssh/key.pub"
run
case " ${ENVS[*]} " in
    *" SPEARKA_EMBED_REMOTE=op@gpu "*"SSH_OPTS=-o IdentitiesOnly=yes -i /run/spearka/embed-remote.pub "*"REMOTE_CMD=~/embed/run-worker.sh --x "*) ;;
    *) fail "passed: ${ENVS[*]}" ;;
esac
[ "${BINDS[*]}" = "-v $HOME/.ssh/key.pub:/run/spearka/embed-remote.pub:ro" ] || fail "bound: ${BINDS[*]}"

# The container's own key is preferred, and the known hosts follow.

touch "$STATE/home/.ssh/key" "$HOME/.ssh/known_hosts"
run
case " ${ENVS[*]} " in
    *"-i /state/home/.ssh/key -o GlobalKnownHostsFile=/run/spearka/known_hosts "*) ;;
    *) fail "with the container's key: ${ENVS[*]}" ;;
esac
[ ${#BINDS[@]} -eq 0 ] || fail "bound: ${BINDS[*]}"

# The environment wins, and an empty one keeps the embedding local.

SPEARKA_EMBED_REMOTE="other@gpu"
run
case " ${ENVS[*]} " in *" SPEARKA_EMBED_REMOTE=other@gpu "*) ;; *) fail "environment: ${ENVS[*]}" ;; esac
SPEARKA_EMBED_REMOTE=""
run
[ "${ENVS[*]}" = "-e SPEARKA_EMBED_REMOTE=" ] || fail "disabled, yet: ${ENVS[*]}"

echo "embedding host: ok"
