#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Run the SPEARKA harness container against local checkouts.
#
#   scripts/docker/spearka-docker.sh [--reds] [--endpoint URL] [--state DIR]
#                          [--mount DIR]... [-- <harness args>]
#
# Every tree is bound at its OWN ABSOLUTE PATH, not remapped under a common
# root. That is not a preference: CMake caches, bitbake stamps and the
# toolchain paths they record are absolute, so a tree mounted elsewhere builds
# against compilers that are not there. ib.md states the same rule for
# dbuild.sh -- "-v $(pwd):$(pwd), the SAME absolute path, not /src". An
# identity mount keeps the container and the host in agreement, and makes the
# working directory need no translation at all.
#
# --mount adds a tree that is not a registered corpus but that a build needs;
# ~/soo/so3/build/tmp/toolchains is the standard example.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
# The release this is: "[spearka vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$HERE/../common/banner.sh" ] && . "$HERE/../common/banner.sh"
REPO="$(cd "$HERE/../.." && pwd)"
APP="${SPEARKA_APP:-$REPO/client}"
. "$REPO/scripts/common/spearka-bin.sh"
CONFIG_DIR="$(spearka_config_dir)"
# The workstation image: private, because this mode mounts the host's own
# registry and trees. No build ever produced the bare spearka:1.0 this was.
IMAGE="${SPEARKA_IMAGE:-spearka:$("$REPO/scripts/spearkaversion.sh")-private}"
API_BASE="${SPEARKA_API_BASE:-http://127.0.0.1:8082/v1}"
MODEL_NAME="${SPEARKA_MODEL_NAME:-qwen4}"
STATE="${SPEARKA_STATE_DIR:-$(spearka_state_dir)}"
REDS=0
EXTRA=()
ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --endpoint) API_BASE="$2"; shift 2 ;;
        --state)    STATE="$2"; shift 2 ;;
        --mount)    EXTRA+=("$2"); shift 2 ;;
        --reds)     REDS=1; shift ;;
        --)         shift; ARGS=("$@"); break ;;
        *)          ARGS+=("$1"); shift ;;
    esac
done

# The state lived in ~/.spear/state before it followed the XDG layout the
# programs use. Moved once when the new place is free; otherwise said, since
# two states cannot be merged here.

if [ -d "$HOME/.spear/state" ] && [ "$STATE" != "$HOME/.spear/state" ]; then
    if [ ! -e "$STATE" ]; then
        mkdir -p "$(dirname "$STATE")" && mv "$HOME/.spear/state" "$STATE" &&
            echo "spearka: moved the state from ~/.spear/state to $STATE" >&2
    else
        echo "spearka: ~/.spear/state is no longer used; the state is $STATE" >&2
    fi
fi
mkdir -p "$STATE"

# The inference host (REDS_HOST, REDS_PORT, REDS_MODEL, SPEARKA_REDS_KEY) comes
# from local.conf; a reds.conf left from before is no longer read.
#
# A failing last line of the file must not stop this script.
# shellcheck disable=SC1091
[ ! -r "$CONFIG_DIR/local.conf" ] || spearka_source "$CONFIG_DIR/local.conf" || true
for _old in reds.conf reds.local.conf; do
    [ ! -e "$CONFIG_DIR/$_old" ] ||
        echo "spearka-docker: $CONFIG_DIR/$_old is no longer read: move its lines to $CONFIG_DIR/local.conf" >&2
done
unset _old

# The SSH identity, read-only: the container needs it for the remote embedder
# and for ssh by hand. One key, not ~/.ssh. The command policy refuses any path
# matching a credential store, so it is there for ssh and denied to the model.
SSH_MOUNTS=()
if [ -n "${SPEARKA_REDS_KEY:-}" ] && [ -f "$SPEARKA_REDS_KEY" ]; then
    SSH_MOUNTS+=(-v "$(readlink -f "$SPEARKA_REDS_KEY"):/ssh/id_reds:ro"
                 -e "SPEARKA_REDS_KEY=/ssh/id_reds")
    [ -f "$HOME/.ssh/known_hosts" ] && SSH_MOUNTS+=(
        -v "$HOME/.ssh/known_hosts:/ssh/known_hosts:ro")
fi

# git: the host's ssh-agent by its socket, known hosts read-only, and the
# host's git identity. SPEARKA_DOCKER_SSH_AGENT=0 keeps the agent out.
if [ "${SPEARKA_DOCKER_SSH_AGENT:-1}" != 0 ] && [ -S "${SSH_AUTH_SOCK:-}" ]; then
    SSH_MOUNTS+=(-v "$(readlink -f "$SSH_AUTH_SOCK"):/run/spearka/ssh-agent.sock"
                 -e SSH_AUTH_SOCK=/run/spearka/ssh-agent.sock)
fi
GIT_SSH="ssh -o StrictHostKeyChecking=accept-new"
if [ -r "$HOME/.ssh/known_hosts" ]; then
    SSH_MOUNTS+=(-v "$(readlink -f "$HOME/.ssh/known_hosts"):/run/spearka/known_hosts:ro")
    GIT_SSH="$GIT_SSH -o GlobalKnownHostsFile=/run/spearka/known_hosts"
fi
SSH_MOUNTS+=(-e "GIT_SSH_COMMAND=${GIT_SSH_COMMAND:-$GIT_SSH}")
for field in name email; do
    value="$(git config --global --get "user.$field" 2>/dev/null || true)"
    for var in "GIT_AUTHOR_${field^^}" "GIT_COMMITTER_${field^^}"; do
        [ -n "${!var:-}" ] || [ -z "$value" ] || export "$var=$value"
        [ -z "${!var:-}" ] || SSH_MOUNTS+=(-e "$var")
    done
done

# The SSH tunnel stays on the HOST: shipping keys into an image meant to be
# handed around is the opposite of the point, and --network host makes
# 127.0.0.1 the same thing on both sides.
#
# A VPN drop or a laptop suspend kills the forward without closing its
# listener: the port stays held, nothing answers. So the tunnel is watched
# for as long as the container runs -- an effective check (a GET on
# /models, not liveness) with bounded-backoff re-dials.

REDS_TUNNEL_LOG="$STATE/tunnel-watch.log"
REDS_TUNNEL_PID="$STATE/tunnel-watch.pid"
REDS_TUNNEL_DIR="$STATE/reds-tunnel"
REDS_FWD="$REDS_TUNNEL_DIR/forward"

start_reds_tunnel_watch() {
    local watch
    watch="$(spearka_program spearka-network-watch 2>/dev/null)" || {
        echo "spearka-docker: no spearka-network-watch in ${SPEARKA_BIN_DIR:-bin/}: no tunnel watcher is started" >&2
        return 0
    }

    # One watch per state directory, held by a real lock rather than a
    # recorded pid: the watcher runs under flock for its whole life, so a
    # second launcher either takes over only after the first is gone, or
    # finds the lock held and starts nothing. Nothing shared -- the
    # recovery script, the socket's forward record -- is written before
    # that lock is taken, so a losing launcher cannot disturb the winner.

    mkdir -p "$REDS_TUNNEL_DIR"
    chmod 700 "$REDS_TUNNEL_DIR"

    if ! ( flock -n 200 || exit 1
           # The callback runs under /bin/sh with no functions from this
           # script, so it execs a small script written next to the state.
           # It touches only the ControlMaster this launcher opened on its
           # own socket: ssh -O exit on that socket, never a PID, never a
           # port scan. A port held by anything else is reported, never
           # signalled -- the one-time migration for an old unmanaged
           # tunnel: end it by hand once.
           cat > "$REDS_TUNNEL_DIR/recover.sh" <<EOF
#!/bin/sh
# Written by spearka-docker: one redial of the ssh forward :$LPORT -> $REDS_HOST:$REDS_PORT.
end() { echo "spearka-docker tunnel: \$*" >> "$REDS_TUNNEL_LOG"; }

if curl -sf -m 5 '$API_BASE/models' >/dev/null 2>&1; then exit 0; fi

if [ -S "$REDS_CM" ] && ssh ${REDS_SSH_ARGS[*]} -o ConnectTimeout=12 -S "$REDS_CM" -O check '$REDS_HOST' >/dev/null 2>&1; then
    fwd="\$(cat "$REDS_FWD" 2>/dev/null)"
    if [ "\$fwd" != "$REDS_HOST $LPORT $REDS_PORT" ]; then
        end "the master on the tunnel socket serves a different endpoint; not touching it"
        exit 1
    fi

    ssh ${REDS_SSH_ARGS[*]} -o ConnectTimeout=12 -S "$REDS_CM" -O exit '$REDS_HOST' 2>>"$REDS_TUNNEL_LOG"
    i=0
    while [ -S "$REDS_CM" ] && [ \$i -lt 10 ]; do sleep 1; i=\$((i + 1)); done
    rm -f "$REDS_CM"
elif [ -S "$REDS_CM" ]; then
    # A socket no master answers on: a dead master's remains.
    rm -f "$REDS_CM"
fi

if (exec 3<>/dev/tcp/127.0.0.1/$LPORT) 2>/dev/null; then
    end "port $LPORT is held by a process this launcher does not own; not signalled (end it once by hand, then the next window re-opens)"
    exit 1
fi

if ! ssh -o ConnectTimeout=12 -o ExitOnForwardFailure=yes -o ServerAliveInterval=15 -o ServerAliveCountMax=3 \
        ${REDS_SSH_ARGS[*]} -M -S "$REDS_CM" -L '$LPORT:localhost:$REDS_PORT' -N -f '$REDS_HOST' 2>>"$REDS_TUNNEL_LOG"; then
    end "ssh forward did not open (is $REDS_HOST reachable, VPN? key authorised?)"
    rm -f "$REDS_CM"
    exit 1
fi

printf '%s\n' "$REDS_HOST $LPORT $REDS_PORT" > "$REDS_FWD"
end "tunnel re-opened :$LPORT -> $REDS_HOST:$REDS_PORT"
EOF
           chmod 700 "$REDS_TUNNEL_DIR/recover.sh"

           # shellcheck disable=SC2086
           recover="exec /bin/bash '$REDS_TUNNEL_DIR/recover.sh'"

           SPEARKA_NET_CHECK_INFERENCE="$API_BASE" \
           SPEARKA_NET_RECOVER_CMD="$recover" \
           nohup setsid "$watch" watch \
               >>"$REDS_TUNNEL_LOG" 2>&1 &
           echo $! > "$REDS_TUNNEL_PID" ) 200>"$REDS_TUNNEL_DIR/watch.lock"; then
        echo "spearka-docker: a tunnel watcher already holds $REDS_TUNNEL_DIR: nothing started here" >&2
        return 0
    fi

    echo "spearka-docker: the inference tunnel re-opens itself while this runs (log: $REDS_TUNNEL_LOG)" >&2
}

if [ "$REDS" = 1 ]; then
    REDS_PORT="${REDS_PORT:-8010}"
    [ -n "${REDS_HOST:-}" ] || { echo "--reds: set REDS_HOST in $CONFIG_DIR/local.conf (see client/local.conf.template)" >&2; exit 1; }
    read -r -a REDS_SSH_ARGS <<< "${REDS_SSH_OPTS:-}"
    if [ -n "${SPEARKA_REDS_KEY:-}" ] && [ -r "$SPEARKA_REDS_KEY" ]; then
        REDS_SSH_ARGS+=(-o IdentitiesOnly=yes -i "$SPEARKA_REDS_KEY")
    fi
    LPORT=8082
    API_BASE="http://127.0.0.1:$LPORT/v1"
    MODEL_NAME="${REDS_MODEL:-qwen4}"
    REDS_CM="$REDS_TUNNEL_DIR/cm-$(printf '%s' "$REDS_HOST" | tr -c 'A-Za-z0-9._-' '_')-$LPORT"
    if ! curl -sf "$API_BASE/models" >/dev/null 2>&1; then
        echo "Opening SSH tunnel :$LPORT -> $REDS_HOST:$REDS_PORT ..." >&2

        # A port held by anything is reported, never signalled: only the
        # ControlMaster opened here is ever ended, by the watcher.

        if (exec 3<>"/dev/tcp/127.0.0.1/$LPORT") 2>/dev/null; then
            echo "tunnel failed - port $LPORT is held by another program; end it once by hand" >&2
            exit 1
        fi

        mkdir -p "$REDS_TUNNEL_DIR" && chmod 700 "$REDS_TUNNEL_DIR"
        rm -f "$REDS_CM"

        # The forward is a ControlMaster on a socket named for the exact
        # endpoint, so the watcher's recovery ends THIS tunnel and
        # nothing else.

        # shellcheck disable=SC2086
        ssh -o ConnectTimeout=12 -o ExitOnForwardFailure=yes \
            -o ServerAliveInterval=15 -o ServerAliveCountMax=3 "${REDS_SSH_ARGS[@]}" \
            -M -S "$REDS_CM" \
            -L "$LPORT:localhost:$REDS_PORT" -N -f "$REDS_HOST" || {
                echo "tunnel failed - is '$REDS_HOST' reachable?" >&2
                rm -f "$REDS_CM"
                exit 1; }
        printf '%s\n' "$REDS_HOST $LPORT $REDS_PORT" > "$REDS_FWD"
    fi
    curl -sf "$API_BASE/models" >/dev/null 2>&1 || {
        echo "tunnel open, but nothing is serving on $REDS_HOST:$REDS_PORT." >&2
        exit 1; }
    start_reds_tunnel_watch
fi

# Mount set: every registered corpus at its own path, the repository itself,
# the cross-toolchains, and whatever --mount named. Derived from the registry
# so a corpus added on the host needs no change here.
#
# The WORKING TREE is not the same list as the corpora. Corpora are components
# -- so3, u-boot, avz -- while the build system that drives them sits in the
# umbrella above: env.sh, scripts/build.sh, build/tmp/toolchains. Mounting
# only the corpora left the model unable to see build.sh at all, so it went
# spelunking in CMake caches instead. Corpus is what retrieval indexes; the
# workspace is what the tools need present. Toolchains are mounted read-only,
# separately -- not here.

MOUNT_TREES="$(spearka_program spearka-chat)" || exit 1
mapfile -t TREES < <(SPEARKA_APP_DIR="$APP" "$MOUNT_TREES" corpus mount "$PWD")
MOUNTS=()
for tree in "${TREES[@]}" "${EXTRA[@]}"; do
    [ -d "$tree" ] && MOUNTS+=(-v "$tree:$tree")
done
# Read-only, and at their own paths like everything else. /usr/local/bin is
# where ib.md tells the operator to symlink each cross-toolchain's bin/, and
# those symlinks point into /opt/toolchains -- so one without the other is
# useless. Without both, the SO3 kernel build dies on "aarch64-none-elf-gcc:
# not found" while the compiler is mounted two directories away. Read-only
# because a toolchain is read by a build, never written by one.
for ro in /usr/local/bin /opt/toolchains; do
    [ -d "$ro" ] && MOUNTS+=(-v "$ro:$ro:ro")
done
[ ${#MOUNTS[@]} -gt 0 ] || { echo "no tree to mount" >&2; exit 1; }
echo "mounting ${#MOUNTS[@]} trees at their own paths · state $STATE · $API_BASE" >&2

# The registry itself: the host's, so the paths inside it are the paths that
# exist, and read-write, so that /corpus add declares a tree on this machine;
# the harness rewrites it in place, as a bind of one file requires.
# SPEARKA_DOCKER_REGISTRY_MOUNTS=0 binds it read-only. The image ships one as a
# fallback for a machine that has none. SPEARKA_CORPUS_ROOT (set below) points
# at the mounted repository rather than the image's own copy of the harness:
# the corpora registered relatively live in the repository, and the image
# carries only the harness.
REGISTRY_MODE=""
[ "${SPEARKA_DOCKER_REGISTRY_MOUNTS:-1}" != 0 ] || REGISTRY_MODE=":ro"
[ -f "$CONFIG_DIR/projects.json" ] && MOUNTS+=(
    -v "$CONFIG_DIR/projects.json:/opt/spearka/client/projects.json$REGISTRY_MODE")

# -t only when there IS a terminal: docker refuses to allocate one otherwise,
# which would make the container unusable from a script or a CI job.
TTY=(-i); [ -t 0 ] && TTY=(-i -t)

# Keep the host terminal's palette capability and opt-out in the container.
# Forward only these display settings, and only for an interactive launch.
TERMINAL_ENV=()
if [ -t 0 ]; then
    for var in TERM COLORTERM NO_COLOR; do
        if [[ -v $var ]]; then
            TERMINAL_ENV+=(-e "$var=${!var}")
        fi
    done
fi

# Docker, not the harness, confines and bounds the session and its commands:
# no capability, no privilege gain, the user's own uid, and limits for the
# whole container. --memory holds the harness too, which maps its vector
# index: a large corpus alone exceeds a per-command bound. local.conf sets
# SPEARKA_DOCKER_MEMORY, SPEARKA_DOCKER_PIDS, SPEARKA_DOCKER_CPUS, SPEARKA_DOCKER_NETWORK
# (host by default: the tunnel listens on the host's loopback) and
# SPEARKA_DOCKER_ARGS, further docker run options split on blanks.

MEMORY="${SPEARKA_DOCKER_MEMORY:-8g}"
LIMITS=(--memory "$MEMORY" --memory-swap "$MEMORY" --pids-limit "${SPEARKA_DOCKER_PIDS:-256}"
        --cpus "${SPEARKA_DOCKER_CPUS:-8}")
# shellcheck disable=SC2206
DOCKER_ARGS=(${SPEARKA_DOCKER_ARGS:-})

# The image itself is read-only: what a session writes goes to its state, the
# mounted trees, or the tmpfs below, which programs built there must be able
# to run from. SPEARKA_DOCKER_READ_ONLY=0 lifts it.

ROOTFS=()
[ "${SPEARKA_DOCKER_READ_ONLY:-1}" = 0 ] || ROOTFS=(--read-only --tmpfs /tmp:exec --tmpfs /var/tmp:exec
    --tmpfs /run/spearka-browser/requests:mode=1777)

exec docker run --rm "${TTY[@]}" \
    "${TERMINAL_ENV[@]}" \
    --cap-drop ALL --security-opt no-new-privileges \
    "${ROOTFS[@]}" "${LIMITS[@]}" \
    --network "${SPEARKA_DOCKER_NETWORK:-host}" \
    --user "$(id -u):$(id -g)" \
    -e "SPEARKA_API_BASE=$API_BASE" \
    -e "SPEARKA_MODEL_NAME=$MODEL_NAME" \
    -e "SPEARKA_STATE_DIR=/state" \
    -e "SPEARKA_CORPUS_ROOT=$REPO" \
    -e "HOME=/state/home" \
    -v "$STATE:/state" \
    -w "$PWD" \
    "${MOUNTS[@]}" "${SSH_MOUNTS[@]}" \
    "${DOCKER_ARGS[@]}" \
    "$IMAGE" "${ARGS[@]}"
