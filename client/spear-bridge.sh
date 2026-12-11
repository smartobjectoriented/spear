#!/bin/bash
# spear-bridge — drive SPEAR sessions from ChatGPT (or any MCP client).
#
#   spear-bridge [--port 8765] [--root DIR]... [--spear-arg ARG]...
#                [--allow-arg FLAG]... [--new-token]
#
# An MCP server on the loopback that starts spear-chat.sh itself, sandbox and
# all, and serves back its console, its tool results in full and its trace.
# See bridge/chatgpt_bridge.py.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# The release this is: "[spear vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$SCRIPT_DIR/../scripts/common/banner.sh" ] && . "$SCRIPT_DIR/../scripts/common/banner.sh"

# The venv interpreter by absolute path, for the reason spear-chat.sh gives.
PY="$SCRIPT_DIR/bin/python3"
[ -x "$PY" ] || { echo "venv interpreter missing: $PY"; exit 1; }

# This machine's settings, as spear-chat.sh reads them: the bridge reads the
# state the sessions it starts write, so both must agree on SPEAR_STATE_DIR.
if [ -r "$SCRIPT_DIR/local.conf" ]; then
	. "$SCRIPT_DIR/local.conf"
elif [ -r "$SCRIPT_DIR/machine.env" ]; then
	. "$SCRIPT_DIR/machine.env"
fi

exec "$PY" "$SCRIPT_DIR/bridge/chatgpt_bridge.py" "$@"
