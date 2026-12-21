#!/bin/sh
# Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch
#
# Print the SPEARKA release version, e.g. "0.4.0".
#
# SPEARKA_VERSION below is the version this tree is released as: the release
# commit sets it before the tag is cut, so a tree prepared for a release
# reports that release even while the latest tag it carries is older.
#
# The latest git release tag (vX.Y.Z) wins when it is at least as recent, with
# only its base version kept: the "-<commits>-g<hash>" and "-dirty" suffixes
# git-describe adds past the tag are stripped, an "-rc" suffix is kept. A tree
# without git metadata (a tarball, a container image) prints SPEARKA_VERSION. See
# doc/source/contributing/release_process.rst.
#
# Used by the banner the entry points print (scripts/common/banner.sh), the
# image scripts and the documentation build (doc/source/conf.py).
#
# Usage: spearkaversion.sh

SPEARKA_VERSION="0.7.1"

_tree=$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)

if _v=$(git -C "$_tree" describe --tags --match 'v[0-9]*' 2>/dev/null) && [ -n "$_v" ]; then
	_v=$(printf '%s' "$_v" | sed -e 's/-[0-9][0-9]*-g[0-9a-f]*$//' -e 's/-dirty$//')
	_v=${_v#v}

	# Compare the X.Y.Z bases only: sort -V ranks "0.4.0" before "0.4.0-rc1".

	_newest=$(printf '%s\n%s\n' "${_v%%-*}" "${SPEARKA_VERSION%%-*}" | sort -V | tail -n 1)
	if [ "$_newest" = "${_v%%-*}" ]; then
		printf '%s\n' "$_v"
		exit 0
	fi
fi

printf '%s\n' "$SPEARKA_VERSION"
