#!/bin/sh
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Source from the project root (or a subdirectory): . spear-private/env.sh
_spearka_dir=$(pwd -P)
while [ "$_spearka_dir" != / ] && [ ! -f "$_spearka_dir/spear-private/image.env" ]; do
    _spearka_dir=$(dirname "$_spearka_dir")
done
if [ "$_spearka_dir" = / ]; then
    echo "SPEARKA: source env.sh from the project tree" >&2
    unset _spearka_dir
    return 1 2>/dev/null || exit 1
fi
_spearka_new="$_spearka_dir/spear-private/scripts"
if [ ! -x "$_spearka_new/spearka" ]; then
    echo "SPEARKA: missing $_spearka_new/spearka; run spearka-init --refresh" >&2
    unset _spearka_dir _spearka_new
    return 1 2>/dev/null || exit 1
fi
_spearka_path=""
_spearka_rest="$PATH:"
while [ -n "$_spearka_rest" ]; do
    _spearka_part=${_spearka_rest%%:*}
    _spearka_rest=${_spearka_rest#*:}
    if [ "$_spearka_part" != "$_spearka_new" ] && [ "$_spearka_part" != "$_spearka_dir/spear-private" ] && [ "$_spearka_part" != "${SPEARKA_PROJECT_BIN:-/nonexistent}" ]; then
        _spearka_path="$_spearka_path:$_spearka_part"
    fi
done
PATH="$_spearka_new$_spearka_path"
SPEARKA_PROJECT_BIN="$_spearka_new"
export PATH SPEARKA_PROJECT_BIN
unset _spearka_dir _spearka_new _spearka_path _spearka_rest _spearka_part
