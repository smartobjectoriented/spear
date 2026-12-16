#!/bin/sh
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Source from the project root (or a subdirectory): . spear-private/env.sh
_spear_dir=$(pwd -P)
while [ "$_spear_dir" != / ] && [ ! -f "$_spear_dir/spear-private/image.env" ]; do
    _spear_dir=$(dirname "$_spear_dir")
done
if [ "$_spear_dir" = / ]; then
    echo "SPEAR: source env.sh from the project tree" >&2
    unset _spear_dir
    return 1 2>/dev/null || exit 1
fi
_spear_new="$_spear_dir/spear-private/scripts"
if [ ! -x "$_spear_new/spear" ]; then
    echo "SPEAR: missing $_spear_new/spear; run spear-init --refresh" >&2
    unset _spear_dir _spear_new
    return 1 2>/dev/null || exit 1
fi
_spear_path=""
_spear_rest="$PATH:"
while [ -n "$_spear_rest" ]; do
    _spear_part=${_spear_rest%%:*}
    _spear_rest=${_spear_rest#*:}
    if [ "$_spear_part" != "$_spear_new" ] && [ "$_spear_part" != "$_spear_dir/spear-private" ] && [ "$_spear_part" != "${SPEAR_PROJECT_BIN:-/nonexistent}" ]; then
        _spear_path="$_spear_path:$_spear_part"
    fi
done
PATH="$_spear_new$_spear_path"
SPEAR_PROJECT_BIN="$_spear_new"
export PATH SPEAR_PROJECT_BIN
unset _spear_dir _spear_new _spear_path _spear_rest _spear_part
