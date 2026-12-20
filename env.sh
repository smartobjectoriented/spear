#!/bin/sh
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Put this tree's commands on PATH:   . ./env.sh   (from the tree's root)
#
# scripts/ and the built programs of bin/ go on PATH, not scripts/docker/.
# The latter holds a build.sh, and a shell that has also sourced another
# tree's env.sh with a build.sh of its own would then have two, the first one
# found winning. The image commands in scripts/docker/ are reached through `spearka-image`;
# scripts/spearka is the standalone launcher entry point.

if [ ! -f "$PWD/env.sh" ] || [ ! -d "$PWD/scripts/docker" ]; then
	echo "env.sh: source it from the SPEARKA tree's root (. ./env.sh)" >&2
	return 1 2>/dev/null || exit 1
fi

# Strip the previous tree's contribution first, so `cd ../other-spearka &&
# . ./env.sh` does not leave both on PATH with the older one winning.
if [ -n "$SPEARKA_ROOT_DIR" ] && [ "$SPEARKA_ROOT_DIR" != "$PWD" ]; then
	_escaped_root=$(printf '%s' "$SPEARKA_ROOT_DIR" | sed 's|[][\.*^$()+?{}\|]|\\&|g')
	PATH=$(printf '%s:' "$PATH" | \
		sed -e "s|$_escaped_root/scripts:||g" \
		    -e "s|$_escaped_root/bin:||g" \
		    -e 's/:$//')
	unset _escaped_root
fi

export SPEARKA_ROOT_DIR=$PWD

# Only once: re-sourcing in the same tree must not grow PATH. scripts/ goes
# first, bin/ last: an installed spearka-chat launcher must win over the
# program of the same name, which it starts.
case ":$PATH:" in
	*":$PWD/scripts:"*) ;;
	*) PATH="$PWD/scripts:$PATH" ;;
esac
case ":$PATH:" in
	*":$PWD/bin:"*) ;;
	*) PATH="$PATH:$PWD/bin" ;;
esac

export PATH

# This machine's settings, as the launchers read them, so that a program of
# bin/ started by hand sees the same state directory and trees.

if [ -r "${SPEARKA_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/spearka}/local.conf" ]; then
	. "${SPEARKA_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/spearka}/local.conf"
fi
