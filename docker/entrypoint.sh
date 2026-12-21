#!/bin/bash
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Fail loudly on what makes this container useless in silence.
set -e

# Print before the resource overlay, the corpus checks or the embedding
# endpoint. A cold start can spend a long time in those steps before the
# banner is visible.
printf '%s\n' '  Starting SPEARKA... Please wait (the first launch may take a while).' >&2

# The programs and the data files they read are the image's, unless SPEARKA_APP
# names another tree of the same layout, with its programs in bin/:
# spearka-chat-source points it at a snapshot of a checkout's code.

APP="${SPEARKA_APP:-/opt/spearka/client}"
BIN=/opt/spearka/bin
if [ -n "${SPEARKA_APP:-}" ] && [ -x "$SPEARKA_APP/bin/spearka-chat" ]; then
    BIN="$SPEARKA_APP/bin"
fi
export SPEARKA_APP_DIR="$APP" SPEARKA_BIN_DIR="$BIN"

# Merge the project's published knowledge over the image's common store in a
# session-local directory. Never overwrite the image or the host checkout.
if [ -n "${SPEARKA_PROJECT_PRIVATE:-}" ]; then
    . /opt/spearka/project-content.sh
fi

# 1. The corpora. An empty mount point is the difference between "the model
#    answers from the index" and "the model cites files that do not exist".
if [ -z "$(ls -A "${SPEARKA_CORPUS_ROOT:-/corpora}" 2>/dev/null)" ]; then
    echo "Nothing mounted at ${SPEARKA_CORPUS_ROOT:-/corpora}." >&2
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
# spearka-chat corpus check reports the two apart, every name included.
printf '%s\n' '  Checking corpora and indexes...' >&2
"$BIN/spearka-chat" corpus check

# The normative store. An image that carries a standard nothing is bound to
# opens looking capable and answers every normative question from the source
# tree -- which is the failure this platform exists to prevent. So say what is
# there, and bind it when there is no ambiguity about which one is meant.
#
# The binding is computed by the harness, never written by hand: it carries
# fingerprints of the corpus and of the retrieval configuration, and a
# fabricated one passes inspection and fails later.
"$BIN/spearka-chat" standard check

# 2. The embedding endpoint every search goes through: the operator's
#    SPEARKA_EMBED_URL, or the image's llama-server started on loopback.
. /opt/spearka/embed-endpoint.sh

printf '%s\n' '  Loading the chat session...' >&2
exec "$BIN/spearka-chat" "$@"
