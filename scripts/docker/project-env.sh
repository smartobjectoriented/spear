#!/bin/sh
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Source from the project root (or a subdirectory): . spearka-private/env.sh
# The private tree is spearka-private, or spear-private as named before 0.7.

_spearka_dir=$(pwd -P)
_spearka_priv=spearka-private
while [ "$_spearka_dir" != / ]; do
    if [ -f "$_spearka_dir/spearka-private/image.env" ]; then
        break
    fi
    if [ -f "$_spearka_dir/spear-private/image.env" ]; then
        _spearka_priv=spear-private
        break
    fi
    _spearka_dir=$(dirname "$_spearka_dir")
done
if [ "$_spearka_dir" = / ]; then
    echo "SPEARKA: source env.sh from the project tree" >&2
    unset _spearka_dir
    return 1 2>/dev/null || exit 1
fi
_spearka_new="$_spearka_dir/$_spearka_priv/scripts"
if [ ! -x "$_spearka_new/spearka" ]; then
    echo "SPEARKA: missing $_spearka_new/spearka; run spearka-init --refresh" >&2
    unset _spearka_dir _spearka_priv _spearka_new
    return 1 2>/dev/null || exit 1
fi
_spearka_path=""
_spearka_rest="$PATH:"
while [ -n "$_spearka_rest" ]; do
    _spearka_part=${_spearka_rest%%:*}
    _spearka_rest=${_spearka_rest#*:}
    if [ "$_spearka_part" != "$_spearka_new" ] && [ "$_spearka_part" != "$_spearka_dir/$_spearka_priv" ] && [ "$_spearka_part" != "${SPEARKA_PROJECT_BIN:-/nonexistent}" ]; then
        _spearka_path="$_spearka_path:$_spearka_part"
    fi
done
PATH="$_spearka_new$_spearka_path"
SPEARKA_PROJECT_BIN="$_spearka_new"
export PATH SPEARKA_PROJECT_BIN
unset _spearka_dir _spearka_priv _spearka_new _spearka_path _spearka_rest _spearka_part
