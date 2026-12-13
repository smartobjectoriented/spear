#!/bin/bash
# Build the documentation with Sphinx, whose configuration and local
# extension live beside this script (source/conf.py, source/rstFlatTable.py).
#
#     archive/doc/build-docs.sh [SPHINX-BUILD ARGUMENTS]
#
# The arguments are sphinx-build's own; -c pointing at this configuration is
# added in front of them. Without any, the strict HTML build the CI
# publishes: doc/source into doc/build/html, every warning an error
# (-W, --keep-going reporting them all).
#
# The requirements (requirements.txt) are installed into a throwaway virtual
# environment, removed at exit; SPEAR_DOCS_VENV names a kept one instead.
set -euo pipefail

HERE="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"

if [ $# -eq 0 ]; then
    set -- -W --keep-going -b html "$REPO/doc/source" "$REPO/doc/build/html"
fi

VENV="${SPEAR_DOCS_VENV:-}"
if [ -z "$VENV" ]; then
    VENV="$(mktemp -d)"
    trap 'rm -rf "$VENV"' EXIT
fi

[ -x "$VENV/bin/python" ] || python3 -m venv "$VENV"
"$VENV/bin/python" -m pip install --quiet --upgrade pip -r "$HERE/requirements.txt"
exec "$VENV/bin/sphinx-build" -c "$HERE/source" "$@"
