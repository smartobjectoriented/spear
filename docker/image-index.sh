# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Sourced by what serves Claude Code: its retrieval is the image's index alone.
# Neither the indexes of the user's state nor the corpora of the machine's
# registry count, which are shared by every image and can be another entity's.

if [ -n "${SPEARKA_SHIPPED_DB_PATH:-}" ]; then
    export SPEARKA_DB_PATH="$SPEARKA_SHIPPED_DB_PATH"
fi
unset SPEARKA_MACHINE_REGISTRY SPEARKA_SOURCE_REGISTRY
