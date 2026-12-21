# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Source me first thing from every user-facing SPEARKA script.
#
# Prints which SPEARKA release is running, on stderr so it never mixes with
# what a script writes on stdout:
#
#     [spearka v0.2.0] spearka-chat --reds --auto
#
# Once per invocation, not once per script: scripts call each other
# (spearka-image runs scripts/docker/build.sh), so the first one to print
# exports SPEARKA_BANNER_SHOWN and the nested ones stay quiet.
#
# The version comes from scripts/spearkaversion.sh (the git release tag). The
# callers live in three directories, so this file finds the helper from its
# own location, not from the caller's.

if [ -z "${SPEARKA_BANNER_SHOWN:-}" ]; then
	_spearka_banner_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

	printf '[spearka v%s] %s%s\n' \
		"$(sh "$_spearka_banner_dir/spearkaversion.sh")" \
		"$(basename "$0" .sh)" "${*:+ $*}" >&2

	SPEARKA_BANNER_SHOWN=1
	export SPEARKA_BANNER_SHOWN
	unset _spearka_banner_dir
fi
