#!/bin/bash
# Fail loudly on the two things that make this container useless in silence.
set -e

# Print before any Python import, resource overlay or sandbox probe. A cold
# start can spend a long time in those steps before the banner is visible.
printf '%s\n' '  Starting SPEAR... Please wait (the first launch may take a while).' >&2

# The interpreter and its packages are the image's. The code it runs is the
# image's too, unless SPEAR_APP names another tree of the same layout:
# spear-chat-source points it at a snapshot of a checkout's code.

PY=/opt/spear/client/bin/python
APP="${SPEAR_APP:-/opt/spear/client}"

# Merge local project resources over the image's common resources in a
# session-local directory. Never overwrite the image or the host checkout.
if [ -n "${SPEAR_PROJECT_PRIVATE:-}" ]; then
    . /opt/spear/project-content.sh
fi

# 1. bubblewrap. Docker's default seccomp profile blocks clone(CLONE_NEWUSER),
#    so bwrap cannot start -- and the harness then refuses EVERY command with
#    "sandbox unavailable", which reads like a harness bug rather than a
#    missing run flag. Say it here, once, with the fix.
if ! /opt/spear/client/bin/python - <<'PYBWRAP' 2>/dev/null; then
import sys, tempfile
sys.path.insert(0, "/opt/spear/client")
from harness.sandbox import BubblewrapSandbox
from harness.sandbox.workspace import Workspace
# The harness's OWN sandbox, not a simpler bwrap invocation. A weaker probe
# passed while the real thing failed: `bwrap --unshare-user true` needs no
# /proc, so it said OK inside a container where mounting proc is forbidden,
# and every command in the session then died on "sandbox unavailable" -- after
# which the model edited files blind.
with tempfile.TemporaryDirectory() as tmp:
    result = BubblewrapSandbox().run(Workspace.from_path(tmp), ["/bin/true"])
sys.exit(0 if result.ok else 1)
PYBWRAP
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
printf '%s\n' '  Checking corpora and indexes...' >&2
"$PY" - <<'PY'
import os, sys
sys.path.insert(0, "/opt/spear/client")
from cli import chat_settings, corpus_registry, corpus_search
found = miss = 0
for name, spec in sorted(corpus_registry.load_projects().items()):
    if os.path.isdir(spec["path"]):
        found += 1
    else:
        miss += 1
        print(f"  missing: {name:16s} {spec['path']}")
print(f"corpora: {found} present, {miss} missing "
      f"(root {corpus_registry.CORPORA_ROOT or '/'})")

# The image SHIPS its index, so a corpus whose collection is absent is a
# packaging fault, not a user choice. Unchecked, the harness says "no index
# for this corpus yet (optional)" and starts with no retrieval at all -- which
# is the entire reason the tool exists.
import json
import textwrap

have = {c.name for c in corpus_search._db().list_collections()}
absent = sorted(n for n, spec in corpus_registry.load_projects().items()
                if os.path.isdir(spec["path"])
                and corpus_search.collection_name_for(spec) not in have)

# The image's own corpora and the ones the user registered are two cases: the
# first without an index is a fault of the image, the second is a tree nobody
# has indexed yet.

try:
    with open(corpus_registry.PROJECTS_FILE) as handle:
        shipped = set(json.load(handle))
except (OSError, ValueError):
    shipped = set()

faulty = [n for n in absent if n in shipped]
unindexed = [n for n in absent if n not in shipped]

if faulty:
    # Every name, not the first six. Announcing 11 and listing 6 reads as a
    # bug in the count -- the reader cannot tell which five are missing from
    # the list, and the whole point of the line is to say which corpora will
    # answer without retrieval.
    print(f"  WARNING: {len(faulty)} corpora of this image have no collection "
          f"in its index:")
    for line in textwrap.wrap(", ".join(faulty), 72):
        print(f"    {line}")
    print("  They will answer without retrieval. Re-index on the host and "
          "rebuild the image.")
else:
    print(f"index: every corpus of the image has its collection ({len(have)} total)")

if unindexed:
    print(f"  {len(unindexed)} of your own corpora are not indexed yet:")
    for line in textwrap.wrap(", ".join(unindexed), 72):
        print(f"    {line}")
    print("  To index one: cd into its tree, spear-chat, then /reindex.")
PY

# The normative store. An image that carries a standard nothing is bound to
# opens looking capable and answers every normative question from the source
# tree -- which is the failure this platform exists to prevent. So say what is
# there, and bind it when there is no ambiguity about which one is meant.
#
# The binding is computed by the harness, never written by hand: it carries
# fingerprints of the corpus and of the retrieval configuration, and a
# fabricated one passes inspection and fails later.
"$PY" - <<'PYSTD'
import sys
sys.path.insert(0, "/opt/spear/client")
from cli import chat_settings

operator = chat_settings.STANDARD_OPERATOR

try:
    ingested = list(operator.store.list_standards())
except Exception as exc:
    print(f"standards: store unavailable ({type(exc).__name__})")
    raise SystemExit(0)

if not ingested:
    print("standards: none in this image — normative answers are unavailable")
    raise SystemExit(0)

try:
    bound = operator.active_binding()
except Exception:
    bound = None

if bound is not None:
    print(f"standards: bound {bound.standard_id} {bound.revision} for registered "
          f"projects; other trees open unbound")
elif len(ingested) == 1:
    standard_id, revision = ingested[0]
    try:
        bound = operator.use(standard_id, revision)
        print(f"standards: bound {bound.standard_id} {bound.revision} "
              f"(the only one in this image)")
    except Exception as exc:
        print(f"standards: {standard_id} {revision} present but could not be "
              f"bound ({type(exc).__name__})")
else:
    print(f"standards: {len(ingested)} available, none bound — "
          f"/standard use <id> <revision>")
    for standard_id, revision in ingested:
        print(f"           {standard_id} {revision}")
PYSTD

# Chroma's MiniLM model, baked at build time (see the Dockerfile), made visible
# under whatever HOME this run was given. Best effort: an unwritable HOME only
# costs the download it would have cost anyway.
ONNX=/opt/spear/chroma-home/.cache/chroma/onnx_models
if [ -d "$ONNX" ] && [ ! -e "$HOME/.cache/chroma/onnx_models" ]; then
    mkdir -p "$HOME/.cache/chroma" 2>/dev/null \
        && ln -s "$ONNX" "$HOME/.cache/chroma/onnx_models" 2>/dev/null || true
fi

printf '%s\n' '  Loading the chat session...' >&2
exec "$PY" "$APP/cli/rag_chat.py" "$@"
