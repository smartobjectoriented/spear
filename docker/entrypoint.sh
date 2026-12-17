#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Fail loudly on the two things that make this container useless in silence.
set -e

# Print before the resource overlay, the sandbox probe or the embedding
# endpoint. A cold start can spend a long time in those steps before the
# banner is visible.
printf '%s\n' '  Starting SPEAR... Please wait (the first launch may take a while).' >&2

# The programs and the data files they read are the image's, unless SPEAR_APP
# names another tree of the same layout, with its programs in bin/:
# spear-chat-source points it at a snapshot of a checkout's code.

APP="${SPEAR_APP:-/opt/spear/client}"
BIN=/opt/spear/bin
if [ -n "${SPEAR_APP:-}" ] && [ -x "$SPEAR_APP/bin/spear-chat" ]; then
    BIN="$SPEAR_APP/bin"
fi
export SPEAR_APP_DIR="$APP" SPEAR_BIN_DIR="$BIN"

# Merge the project's published knowledge over the image's common store in a
# session-local directory. Never overwrite the image or the host checkout.
if [ -n "${SPEAR_PROJECT_PRIVATE:-}" ]; then
    . /opt/spear/project-content.sh
fi

# 1. bubblewrap. Docker's default seccomp profile blocks clone(CLONE_NEWUSER),
#    so bwrap cannot start -- and the harness then refuses EVERY command with
#    "sandbox unavailable", which reads like a harness bug rather than a
#    missing run flag. Say it here, once, with the fix.
#
#    The probe is the harness's OWN sandbox, not a simpler bwrap invocation:
#    `bwrap --unshare-user true` needs no /proc, so it says OK inside a
#    container where mounting proc is forbidden, and every command in the
#    session then dies on "sandbox unavailable".
if ! "$BIN/spear-chat" setup sandbox-probe 2>/dev/null; then
    cat >&2 <<'MSG'
bubblewrap cannot start in this container.

The harness runs every command inside bwrap and will refuse to run any
without it. Re-run with:

    --security-opt seccomp=unconfined \
    --security-opt apparmor=unconfined \
    --security-opt systempaths=unconfined

The first two let an UNPRIVILEGED namespace be created inside the container;
the third un-masks the /proc paths Docker hides, without which bwrap cannot
mount a fresh proc inside that namespace. None of them gives the container new
privileges on the host. scripts/docker/spear-docker.sh passes all three.
MSG
    exit 1
fi

# 2. The corpora. An empty mount point is the difference between "the model
#    answers from the index" and "the model cites files that do not exist".
if [ -z "$(ls -A "${SPEAR_CORPUS_ROOT:-/corpora}" 2>/dev/null)" ]; then
    echo "Nothing mounted at ${SPEAR_CORPUS_ROOT:-/corpora}." >&2
    echo "Mount your checkouts there -- see docker/README.md." >&2
    exit 1
fi

# Report what actually resolved, so a missing tree is visible at startup and
# not three questions later as an empty retrieval.
#
# The image ships its index, so a corpus of the image whose collection is
# absent is a packaging fault, not a user choice: unchecked, the harness says
# "no index for this corpus yet (optional)" and starts with no retrieval at
# all. A corpus the user registered without one is a tree nobody indexed yet.
# spear-chat corpus check reports the two apart, every name included.
printf '%s\n' '  Checking corpora and indexes...' >&2
"$BIN/spear-chat" corpus check

# The normative store. An image that carries a standard nothing is bound to
# opens looking capable and answers every normative question from the source
# tree -- which is the failure this platform exists to prevent. So say what is
# there, and bind it when there is no ambiguity about which one is meant.
#
# The binding is computed by the harness, never written by hand: it carries
# fingerprints of the corpus and of the retrieval configuration, and a
# fabricated one passes inspection and fails later.
"$BIN/spear-chat" standard check

# 3. The embedding endpoint every search goes through: the operator's
#    SPEAR_EMBED_URL, or the image's llama-server started on loopback.
. /opt/spear/embed-endpoint.sh

printf '%s\n' '  Loading the chat session...' >&2
exec "$BIN/spear-chat" "$@"
