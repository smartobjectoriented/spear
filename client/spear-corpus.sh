#!/bin/bash
# spear-corpus — manage the SPEAR corpus registry (projects.json).
#
#   spear-corpus [list]
#   spear-corpus add <name> [path] [--kind K] [--indexer I]
#                                  [--autoindex] [--prompt-file F]
#                                             (path defaults to the cwd)
#   spear-corpus rm  <name>
#   spear-corpus scan [path] [--min N]          split a workspace by file count
#
# The same thing as /corpus inside spear-chat, and the same code: one
# registry, one notion of an indexable file, one SPEAR_CORPUS_ROOT.
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# The release this is: "[spear vX.Y.Z] <script> <args>" on stderr, once.
[ -r "$SCRIPT_DIR/../scripts/common/banner.sh" ] && . "$SCRIPT_DIR/../scripts/common/banner.sh"

# Settings specific to THIS machine (untracked), exactly as spear-chat.sh reads
# them: the command and the chat must agree on where a session's state lives
# (SPEAR_STATE_DIR) and on what a relative corpus path resolves against
# (SPEAR_CORPUS_ROOT).
if [ -r "$SCRIPT_DIR/local.conf" ]; then
	. "$SCRIPT_DIR/local.conf"
elif [ -r "$SCRIPT_DIR/machine.env" ]; then
	. "$SCRIPT_DIR/machine.env"
fi

# The registry command by absolute path, for the reason spear-chat.sh gives:
# the program and the data files it reads come from the same tree.
. "$SCRIPT_DIR/../scripts/common/spear-bin.sh"
CORPUS_COMMAND="$(spear_program spear-corpus)" || exit 1

exec "$CORPUS_COMMAND" command "$@"
